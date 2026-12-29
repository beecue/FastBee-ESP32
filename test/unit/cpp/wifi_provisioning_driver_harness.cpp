#include <Arduino.h>
#include <IPAddress.h>
#include <cstdint>
#include <iostream>
#include <mutex>
#include <thread>
#include "systems/ConfigTransaction.h"
#include <string>
#include <vector>

static unsigned long fakeNow = 1000;
static std::vector<std::string> events;

static unsigned long fakeMillis() { return fakeNow; }
[[maybe_unused]] static void fakeDelay(unsigned long duration) {
    events.push_back("delay:" + std::to_string(duration));
    fakeNow += duration;
}
#define millis fakeMillis
#define delay fakeDelay

#define pdMS_TO_TICKS(value) (value)
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_8BIT 2
#define LOG_INFOF(...) ((void)0)
#define LOG_INFO(...) ((void)0)
#define LOG_ERROR(...) ((void)0)
#define LOG_WARNINGF(...) ((void)0)
static constexpr uint32_t WIFI_CONNECT_MIN_DRAM = 16384;
static uint32_t internal8Free = 65536;
static uint32_t heap_caps_get_free_size(int caps) {
    return caps == (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) ? internal8Free : 65536;
}

static void (*onLock)() = nullptr;
class RecursiveMutexGuard {
public:
    RecursiveMutexGuard(std::recursive_mutex* mutex, int) : mutex_(mutex) {
        if (mutex_) {
            mutex_->lock();
            if (onLock) onLock();
            locked_ = true;
        }
    }
    ~RecursiveMutexGuard() { if (locked_) mutex_->unlock(); }
    bool isLocked() const { return locked_; }
private:
    std::recursive_mutex* mutex_;
    bool locked_ = false;
};

class PeripheralManager {
public:
    static PeripheralManager& getInstance() { static PeripheralManager instance; return instance; }
    std::recursive_mutex* getMutex() { return &mutex_; }
private:
    std::recursive_mutex mutex_;
};

enum wifi_mode_t : uint8_t { WIFI_MODE_AP = 2, WIFI_MODE_STA = 1, WIFI_MODE_APSTA = 3 };
enum wl_status_t : uint8_t {
    WL_IDLE_STATUS = 0,
    WL_NO_SSID_AVAIL = 1,
    WL_CONNECTED = 3,
    WL_CONNECT_FAILED = 4,
    WL_DISCONNECTED = 6,
};

class WiFiFixture {
public:
    wifi_mode_t modeValue = WIFI_MODE_APSTA;
    wl_status_t statusValue = WL_DISCONNECTED;
    IPAddress ip{192, 168, 1, 88};
    int beginCalls = 0;

    wifi_mode_t getMode() { return modeValue; }
    wl_status_t status() { return statusValue; }
    wl_status_t begin(const char* ssid, const char*) {
        ++beginCalls;
        events.push_back("begin:" + std::string(ssid));
        if (modeValue == WIFI_MODE_AP) modeValue = WIFI_MODE_APSTA;
        return statusValue;
    }
    void disconnect(bool) {
        events.push_back("disconnect");
        statusValue = WL_DISCONNECTED;
    }
    void mode(wifi_mode_t value) {
        events.push_back("mode:" + std::to_string(value));
        modeValue = value;
    }
    IPAddress localIP() { return ip; }
};

static WiFiFixture WiFi;

class WiFiManager {
public:
    uint8_t reason = 0;
    void clearLastDisconnectReason() {
        events.push_back("clear-reason");
        reason = 0;
    }
    uint8_t getLastDisconnectReason() const { return reason; }
};

class DNSManager {
public:
    bool started = false;
    bool isMDNSStarted() const { return started; }
    void stopMDNS() { started = false; }
    void startMDNS(const String&) { started = true; }
};

struct NetworkUtils {
    static bool isValidSSID(const String& value) { return !value.isEmpty() && value.length() <= 32; }
};

enum class NetworkType : uint8_t { NET_WIFI, NET_4G };
enum class NetworkMode : uint8_t { NETWORK_AP, NETWORK_STA };
enum class NetworkStatus : uint8_t { DISCONNECTED, AP_MODE, CONNECTED };

struct WiFiConfig {
    static constexpr unsigned long RECONNECT_MAX_INTERVAL_MS = 60000;
    NetworkType networkType = NetworkType::NET_WIFI;
    NetworkMode mode = NetworkMode::NETWORK_AP;
    uint32_t connectTimeout = 20000;
    String staSSID;
    String staPassword;
    String customDomain = "fastbee";
};

struct NetworkStatusInfo {
    NetworkStatus status = NetworkStatus::AP_MODE;
    String ipAddress;
    unsigned long lastConnectionTime = 0;
};

class FBNetworkManager {
public:
    enum class WifiProvisioningState : uint8_t { IDLE, CONNECTING, CONNECTED, FAILED };

    WiFiConfig wifiConfig;
    NetworkStatusInfo statusInfo;
    WiFiManager wifiManagerInstance;
    WiFiManager* wifiManager = &wifiManagerInstance;
    DNSManager dnsManagerInstance;
    DNSManager* dnsManager = &dnsManagerInstance;
    WifiProvisioningState _wifiProvState = WifiProvisioningState::IDLE;
    String _wifiProvSsid;
    String _wifiProvPassword;
    String _wifiProvError;
    unsigned long _wifiProvStartedAt = 0;
    unsigned long _wifiProvFinishedAt = 0;
    bool _wifiProvApOnly = true;
    static constexpr unsigned long WIFI_PROV_MIN_TIMEOUT_MS = 45000;
    static constexpr unsigned long WIFI_PROV_AP_HOLD_MS = 60000;
    int _bootConnectRetries = 0;
    bool connecting = false;
    unsigned long connectingStartTime = 0;
    int saveCalls = 0;
    int stopApCalls = 0;
    bool _apStartFailed = false;
    unsigned long lastReconnectAttempt = 0;

    bool staRetryDue(uint32_t now, uint32_t intervalMs) const;
    uint32_t _wifiProvTrial = 0;
    bool readWifiProvisioningTrial(uint32_t trial, WifiProvisioningState& state, String& error) const;
    bool beginWifiProvisioning(const String& ssid, const String& password, String& error,
                               uint32_t* serialTrial = nullptr);
    void updateWifiProvisioning(uint32_t nowMs);
    void failWifiProvisioning(const char* safeCode, uint32_t nowMs);
    bool saveNetworkConfig() { ++saveCalls; return true; }
    void resetBootStaRetryScan() {}
    void resetApModeWifiProbe() {}
    void resetStaAuthBackoff() {}
    void stopAPMode() { ++stopApCalls; }
    bool shouldRunMDNS() const { return false; }
};

#include "wifi_provisioning_driver_methods.inc"
#undef delay
#undef millis

static void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL " << message << '\n';
        std::exit(1);
    }
}

static int countEvent(const std::string& value) {
    int count = 0;
    for (const auto& event : events) if (event == value) ++count;
    return count;
}

static void resetDriver(wl_status_t status, wifi_mode_t mode = WIFI_MODE_APSTA) {
    WiFi = WiFiFixture();
    WiFi.statusValue = status;
    WiFi.modeValue = mode;
    events.clear();
    fakeNow = 1000;
}

static void begin(FBNetworkManager& manager, int expectedCalls = 1) {
    String error;
    require(manager.beginWifiProvisioning("Office", "secret", error), "begin rejected");
    require(error.isEmpty(), "begin returned an error");
    require(WiFi.beginCalls == expectedCalls, "unexpected WiFi.begin count");
}

static void requireFirstAttemptStillConnecting(FBNetworkManager& manager) {
    manager.updateWifiProvisioning(fakeNow + 1);
    require(manager._wifiProvState == FBNetworkManager::WifiProvisioningState::CONNECTING,
        "stale driver status failed the new attempt");
    require(manager._wifiProvError.isEmpty(), "new attempt inherited an error");
    require(manager.saveCalls == 0, "configuration saved before connection");
}

static void completeConnection(FBNetworkManager& manager) {
    WiFi.statusValue = WL_CONNECTED;
    manager.updateWifiProvisioning(fakeNow + 2);
    require(manager._wifiProvState == FBNetworkManager::WifiProvisioningState::CONNECTED,
        "valid first connection did not succeed");
    require(manager.saveCalls == 1, "successful connection was not persisted once");
    require(manager.wifiConfig.staSSID == "Office", "wrong SSID persisted");
    require(manager.wifiConfig.staPassword == "secret", "wrong password persisted");
    require(manager._wifiProvPassword.isEmpty(), "trial password retained after success");
}

static void staleFirstSuccess(wl_status_t status) {
    resetDriver(status);
    FBNetworkManager manager;
    begin(manager);
    require(countEvent("disconnect") == 1, "stale STA was not disconnected");
    require(countEvent("delay:100") == 1, "stale STA did not settle before begin");
    requireFirstAttemptStillConnecting(manager);
    completeConnection(manager);
}

int main(int argc, char** argv) {
    require(argc == 2, "scenario argument required");
    const std::string mode = argv[1];

    if (mode == "ap-failure-cooldown-rollover") {
        FBNetworkManager manager;
        for (uint32_t start : {uint32_t(2000), uint32_t(0xfffffff0)}) {
            manager.lastReconnectAttempt = start;
            manager._apStartFailed = true;
            require(!manager.staRetryDue(start, 5000), "immediate retry");
            require(!manager.staRetryDue(start + 59999, 5000), "AP cooldown cut short");
            require(manager.staRetryDue(start + 60000, 5000), "AP cooldown never expires");
            require(!manager.staRetryDue(start + 60000, 300000), "authentication backoff lost");
            require(manager.staRetryDue(start + 300000, 300000), "authentication cooldown never expires");
            manager._apStartFailed = false;
            require(manager.staRetryDue(start + 5000, 5000), "ordinary retry delayed");
        }
    } else if (mode == "provisioning-internal-byte-heap-only") {
        resetDriver(WL_DISCONNECTED);
        FBNetworkManager manager;
        String error;
        internal8Free = WIFI_CONNECT_MIN_DRAM - 1;
        require(!manager.beginWifiProvisioning("Office", "secret", error), "other heap admitted provision");
        require(error == "no_memory" && WiFi.beginCalls == 0, "denied request changed driver");
        require(manager._wifiProvState == FBNetworkManager::WifiProvisioningState::IDLE,
                "denied request changed provisioning state");
        internal8Free = WIFI_CONNECT_MIN_DRAM;
        begin(manager);
    } else if (mode == "transaction-busy-retries") {
        resetDriver(WL_DISCONNECTED);
        FBNetworkManager manager;
        begin(manager);
        WiFi.statusValue = WL_CONNECTED;
        {
            std::lock_guard<std::recursive_mutex> transaction(FastBee::ConfigTransaction::mutex());
            std::thread worker([&]{ manager.updateWifiProvisioning(fakeNow + 1); });
            worker.join();
            require(manager.saveCalls == 0, "busy transaction persisted credentials");
            require(manager._wifiProvState == FBNetworkManager::WifiProvisioningState::CONNECTING,
                    "busy transaction cancelled trial");
        }
        completeConnection(manager);
    } else if (mode == "stale-no-ssid-first-success") {
        staleFirstSuccess(WL_NO_SSID_AVAIL);
    } else if (mode == "stale-connect-failed-first-success") {
        staleFirstSuccess(WL_CONNECT_FAILED);
    } else if (mode == "stale-idle-is-reset") {
        resetDriver(WL_IDLE_STATUS);
        FBNetworkManager manager;
        begin(manager);
        require(countEvent("disconnect") == 1, "connecting STA was not disconnected");
        require(countEvent("delay:100") == 1, "connecting STA did not settle");
        requireFirstAttemptStillConnecting(manager);
    } else if (mode == "clean-disconnected-is-not-reset") {
        resetDriver(WL_DISCONNECTED);
        FBNetworkManager manager;
        begin(manager);
        require(countEvent("disconnect") == 0, "clean STA was disconnected unnecessarily");
        require(countEvent("delay:100") == 0, "clean STA incurred an unnecessary delay");
        requireFirstAttemptStillConnecting(manager);
    } else if (mode == "fresh-no-ssid-still-fails" || mode == "fresh-connect-failed-still-fails") {
        resetDriver(WL_DISCONNECTED, WIFI_MODE_AP);
        FBNetworkManager manager;
        begin(manager);
        WiFi.statusValue = mode == "fresh-no-ssid-still-fails" ? WL_NO_SSID_AVAIL : WL_CONNECT_FAILED;
        manager.updateWifiProvisioning(fakeNow + 1);
        require(manager._wifiProvState == FBNetworkManager::WifiProvisioningState::FAILED,
            "fresh driver failure was hidden");
        require(manager._wifiProvError == (mode == "fresh-no-ssid-still-fails" ?
            "ssid_not_found" : "connect_failed"), "wrong safe failure code");
        require(manager._wifiProvPassword.isEmpty(), "trial password retained after failure");
        require(WiFi.modeValue == WIFI_MODE_AP, "original AP mode was not restored");
    } else if (mode == "connecting-submission-is-single-flight") {
        resetDriver(WL_DISCONNECTED);
        FBNetworkManager manager;
        begin(manager);
        String error;
        require(manager.beginWifiProvisioning("Other", "other-secret", error),
            "connecting submission was rejected");
        require(error.isEmpty(), "single-flight submission returned an error");
        uint32_t serialTrial = 0;
        require(!manager.beginWifiProvisioning("Other", "other-secret", error, &serialTrial),
            "serial request took ownership of another trial");
        require(!serialTrial && error == "PROVISION_IN_PROGRESS", "serial request was not isolated");
        require(WiFi.beginCalls == 1, "duplicate submission restarted the driver");
        require(manager._wifiProvSsid == "Office", "duplicate submission replaced the active SSID");
        require(manager._wifiProvPassword == "secret", "duplicate submission replaced the active password");
        completeConnection(manager);
    } else if (mode == "disconnected-sta-rejects-provisioning") {
        resetDriver(WL_DISCONNECTED, WIFI_MODE_STA);
        FBNetworkManager manager;
        String error;
        uint32_t serialTrial = 0;
        require(!manager.beginWifiProvisioning("Office", "secret", error, &serialTrial),
            "STA accepted serial provisioning");
        require(!serialTrial && !WiFi.beginCalls, "invalid mode started a trial");
        WiFi.modeValue = WIFI_MODE_APSTA;
        onLock = [] { WiFi.statusValue = WL_CONNECTED; };
        require(!manager.beginWifiProvisioning("Office", "secret", error, &serialTrial),
            "stale status before mutex wait accepted");
        require(!serialTrial && !WiFi.beginCalls, "interleaved connection was restarted");
        onLock = nullptr;
        WiFi.statusValue = WL_DISCONNECTED;
        require(manager.beginWifiProvisioning("Office", "secret", error, &serialTrial), "APSTA trial failed");
        FBNetworkManager::WifiProvisioningState result;
        require(manager.readWifiProvisioningTrial(serialTrial, result, error) &&
            result == FBNetworkManager::WifiProvisioningState::CONNECTING, "own trial missing");
        require(manager.readWifiProvisioningTrial(serialTrial + 1, result, error) &&
            result == FBNetworkManager::WifiProvisioningState::IDLE, "other trial leaked");
    } else if (mode == "connected-state-rejects-provisioning") {
        resetDriver(WL_CONNECTED, WIFI_MODE_APSTA);
        FBNetworkManager manager;
        String error;
        require(!manager.beginWifiProvisioning("Office", "secret", error),
            "connected device accepted a new provisioning attempt");
        require(error == "invalid_state", "connected rejection used the wrong error");
        require(WiFi.beginCalls == 0, "connected device restarted the WiFi driver");
        require(manager.saveCalls == 0, "connected device saved a new configuration");
    } else if (mode == "connected-without-ip-does-not-succeed") {
        resetDriver(WL_DISCONNECTED);
        FBNetworkManager manager;
        begin(manager);
        WiFi.statusValue = WL_CONNECTED;
        WiFi.ip = IPAddress(0, 0, 0, 0);
        manager.updateWifiProvisioning(fakeNow + 1);
        require(manager._wifiProvState == FBNetworkManager::WifiProvisioningState::CONNECTING,
            "zero IP was treated as a completed connection");
        require(manager.saveCalls == 0, "zero IP connection was persisted");
        WiFi.ip = IPAddress(192, 168, 1, 88);
        completeConnection(manager);
    } else if (mode == "real-failure-allows-one-explicit-retry") {
        for (unsigned trial = 0; trial < 50; ++trial) {
            resetDriver(WL_DISCONNECTED, WIFI_MODE_AP);
            FBNetworkManager manager;
            begin(manager);
            WiFi.statusValue = WL_CONNECT_FAILED;
            manager.updateWifiProvisioning(fakeNow + 1);
            require(manager._wifiProvState == FBNetworkManager::WifiProvisioningState::FAILED,
                "first real failure did not settle");
            begin(manager, 2);
            requireFirstAttemptStillConnecting(manager);
            completeConnection(manager);
            require(WiFi.beginCalls == 2, "explicit retry did not start exactly one new connection");
        }
    } else {
        require(false, "unknown scenario");
    }

    std::cout << "PASS " << mode << '\n';
    return 0;
}
