// Exercise the production commit against volatile storage, including disconnect during save.
#include <ArduinoJson.h>
#include <cassert>
#include <string>
#include <vector>
#include "network/BleProvisionWindow.h"
#include "network/BleWifiPacket.h"

using String = std::string;
using Window = FastBee::BleProvisionWindow;
enum class NetworkMode { NETWORK_STA, NETWORK_AP };
enum class NetworkType { NET_WIFI, OTHER };
constexpr auto NETWORK_CONFIG_FILE = "memory";
static Window slot;
static uint32_t clockMs;
static bool cancelBefore, cancelDuring;
uint32_t millis() { return clockMs; }

struct BLEProvisioner {
    static bool validWindow(uint32_t id) {
        return id == 9 && slot.peer != Window::none && slot.state == Window::State::Joining;
    }
    static bool claimCommit(uint32_t id) {
        if (cancelBefore) slot.disconnect(4);
        return validWindow(id) && slot.claimCommit(millis());
    }
    static void committed(uint32_t id, bool saved) {
        assert(id == 9 && slot.committing);
        slot.committed(saved);
    }
};
struct ConfigStorage {
    enum class JsonLoad { Ok, Fault };
    JsonDocument disk{};
    int writes = 0;
    bool readable = true, writable = true;
    static ConfigStorage& getInstance() {
        static ConfigStorage s;
        return s;
    }
    JsonLoad loadJSONConfigChecked(const char*, JsonDocument& d) {
        d = disk;
        return readable ? JsonLoad::Ok : JsonLoad::Fault;
    }
    bool saveJSONConfig(const char*, const JsonDocument& d) {
        assert(slot.committing && !slot.persisted && !writes);
        ++writes;
        if (cancelDuring) slot.disconnect(4);
        if (writable) disk = d;
        return writable;
    }
};
struct FBNetworkManager {
    bool networkReadBlocked_ = false, _apFallbackAuto = false;
    struct Config {
        NetworkMode mode = NetworkMode::NETWORK_AP;
        NetworkType networkType = NetworkType::NET_WIFI;
        std::vector<int> networks;
        String staSSID, staPassword, apPassword = String(15, 'a');
    } wifiConfig;
    String _wifiProvSsid = String(8, 'T'), _wifiProvPassword = String(12, 'P');
    uint32_t _wifiProvBleWindow = 9, _wifiProvStartedAt = UINT32_MAX - 42;
    bool commitBleTrial();
};

#define isEmpty empty
#include "ble_commit.inc"
#undef isEmpty

int main() {
    // Exercise the actual mutable-buffer ArduinoJson decoder used by apply().
    char escaped[] = R"({"ssid":"\u4e2d\uD83C\uDF0D"})";
    assert(FastBee::BleWifiPacket::valid(escaped, sizeof(escaped) - 1));
    JsonDocument decoded;
    assert(!deserializeJson(decoded, escaped, sizeof(escaped) - 1));
    const auto name = decoded["ssid"].as<JsonString>();
    assert(name.size() == 7 && std::string(name.c_str()) == "\xe4\xb8\xad\xf0\x9f\x8c\x8d");
    for (int scenario = 0; scenario < 18; ++scenario) {
        auto& storage = ConfigStorage::getInstance();
        storage.disk.clear();
        storage.writes = 0;
        storage.readable = storage.writable = true;
        FBNetworkManager net;
        auto& cfg = net.wifiConfig;
        auto& disk = storage.disk;
        disk["apPassword"] = cfg.apPassword;
        disk["mode"] = 1;
        disk["networkType"] = 0;
        disk["other"]["future"] = 7;
        disk["networks"].to<JsonArray>();
        slot = Window{};
        slot.state = Window::State::Joining;
        slot.peer = 4;
        slot.since = net._wifiProvStartedAt;
        clockMs = 42;
        cancelBefore = cancelDuring = false;
        bool ok = false;
        switch (scenario) {
            case 0: ok = true; break;
            case 1: cancelDuring = ok = true; break;
            case 2: cancelBefore = true; break;
            case 3: storage.writable = false; break;
            case 4: storage.readable = false; break;
            case 5: slot.disconnect(4); break;
            case 6: net._wifiProvBleWindow++; break;
            case 7: clockMs = slot.since + Window::joinMs; break;
            case 8: net.networkReadBlocked_ = true; break;
            case 9: net._apFallbackAuto = true; break;
            case 10: disk["networks"].add(1); break;
            case 11: disk["staSSID"] = String(5,'A'); break;
            case 12: disk["mode"] = 0; break;
            case 13: disk["apPassword"] = String(12,'B'); break;
            case 14: disk["networkType"] = 1; break;
            case 15: cfg.networks.push_back(1); break;
            case 16: disk["staPassword"] = false; break;
            case 17: cfg.networkType = NetworkType::OTHER; break;
        }
        JsonDocument expected = disk;
        if (ok) {
            expected["mode"] = 0;
            expected["staSSID"] = net._wifiProvSsid;
            expected["staPassword"] = net._wifiProvPassword;
        }
        assert(net.commitBleTrial() == ok);
        assert(!slot.committing && slot.persisted == ok);
        assert(storage.writes == (ok || scenario == 3 ? 1 : 0));
        assert(disk.as<JsonVariantConst>() == expected.as<JsonVariantConst>());
        assert((cfg.mode == NetworkMode::NETWORK_STA) == ok);
        assert(ok ? cfg.staSSID == net._wifiProvSsid : cfg.staSSID.empty());
        assert(ok ? cfg.staPassword == net._wifiProvPassword : cfg.staPassword.empty());
        if (ok) {
            assert(!net.commitBleTrial());
            assert(storage.writes == 1);
        }
    }
}
