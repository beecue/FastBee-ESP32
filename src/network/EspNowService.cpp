#include "network/EspNowService.h"

#if FASTBEE_ENABLE_ESP_NOW
#include "core/ChipConfig.h"
#include "network/EspNowTelemetry.h"
#include "network/WifiTrialRadio.h"
#include "network/NetworkManager.h"
#include "network/OTAManager.h"
#include "core/FeatureInstanceRegistry.h"
#include "core/RuntimeFeatureManager.h"
#include "core/MemoryBudget.h"
#include <WiFi.h>
#include <esp_event.h>
#include <esp_now.h>
#include <esp_psram.h>
#include <esp_random.h>
#include <esp_wifi.h>
#include <mbedtls/platform_util.h>

#if !CHIP_IS_ESP32S3
#error "The trial ESP-NOW collector is limited to ESP32-S3"
#endif

namespace FastBee::EspNowService {
namespace {
using namespace EspNowTelemetry;
constexpr uint32_t SessionMs = 300000;
constexpr uint32_t ChallengeMs = 30000;
constexpr uint32_t InputMs = 1500;
constexpr char Hello[] = "FB_NOW?\n";

struct PairInput {
    uint8_t bytes[54]{};
    size_t used = 0;
    uint32_t firstByte = 0;
    uint32_t nonce = 0;
    uint32_t issued = 0;
    uint32_t revision = 0;

    void clear() { mbedtls_platform_zeroize(this, sizeof(*this)); }
} input;

// Only the main loop enters the SDK. The callback copies a single matching
// answer under the same small lock used by the read-only observation.
struct Link {
    uint8_t local[6]{};
    uint8_t peer[6]{};
    uint8_t channel = 0;
};
struct Session {
    Link link{};
    uint32_t revision = 0;
    uint32_t started = 0;
    uint32_t checked = 0;
    uint32_t lastPoll = 0;
    bool initialized = false;
    bool announced = false;
    bool cleaning = false;
    esp_event_handler_instance_t disconnect = nullptr;
} session;
struct Shared {
    Link link{};
    Receiver receiver{};
    uint32_t revision = 0;
    uint32_t started = 0;
    uint32_t seconds = 0;
    bool awaitingFirst = true;
    bool report = false;
    bool live = false;
} shared;
std::atomic<uint32_t> epoch{1};
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
struct Guard {
    Guard() { portENTER_CRITICAL(&mux); }
    ~Guard() { portEXIT_CRITICAL(&mux); }
};
static_assert(sizeof(input) + sizeof(session) + sizeof(shared) + sizeof(mux) + sizeof(epoch) <= 512);

bool live(uint32_t now) {
    return shared.live && shared.revision == epoch.load() && now - shared.started < SessionMs;
}

void disconnected(void* context, esp_event_base_t, int32_t, void*) {
    uint32_t expected = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(context));
    epoch.compare_exchange_strong(expected, expected + 1);
}

void receive(const esp_now_recv_info_t* info, const uint8_t* data, int length) {
    if (!info || !info->src_addr || !info->des_addr || !data || length != int(sizeof(Frame))) return;
    Frame reply;
    memcpy(&reply, data, sizeof(reply));
    const uint32_t now = millis();
    Guard guard;
    if (!live(now) || memcmp(info->src_addr, shared.link.peer, 6) ||
        memcmp(info->des_addr, shared.link.local, 6) || !shared.receiver.accept(reply, now)) return;
    // The first accepted reply may already be stale when the loop next runs.
    shared.awaitingFirst = false;
    shared.seconds = reply.seconds;
    shared.report = true;
}

FeatureInstanceSnapshot observe(const void*) {
    if (!WifiTrialRadio::reserved()) return FeatureInstanceSnapshot::lifecycle(FeatureInstanceState::Stopped);
    Guard guard;
    return FeatureInstanceSnapshot::lifecycle(live(millis()) ? FeatureInstanceState::Running
                                                            : FeatureInstanceState::CleanupPending);
}

bool ready(FBNetworkManager* network, OTAManager* ota) {
    auto& features = RuntimeFeatureManager::instance();
    if (!network || network->getNetworkType() != NetworkType::NET_WIFI ||
        features.configReadBlocked() || !features.shouldEnable("espNow")) return false;
#if FASTBEE_ENABLE_OTA
    if (!ota || ota->busyForWifiTrial()) return false;
#else
    (void)ota;
#endif
    return WiFi.getMode() == WIFI_MODE_STA && WiFi.status() == WL_CONNECTED &&
           WiFi.scanComplete() != WIFI_SCAN_RUNNING && MemoryBudget::dram8Free() >= 48u * 1024 &&
           MemoryBudget::dram8Largest() >= 16u * 1024;
}

bool station(Link& link) {
    wifi_second_chan_t secondary{};
    return esp_wifi_get_mac(WIFI_IF_STA, link.local) == ESP_OK &&
           esp_wifi_get_channel(&link.channel, &secondary) == ESP_OK &&
           link.channel >= 1 && link.channel <= 11;
}

// Close admission first. A failed deinit keeps the radio occupied and is
// retried at most once a second, never by the WiFi callback itself.
void finish(uint32_t now) {
    const bool retry = session.cleaning;
    session.cleaning = true;
    session.checked = now;
    {
        Guard guard;
        shared = {};
    }
    if (session.initialized) {
        esp_now_unregister_recv_cb();
        const auto result = esp_now_deinit();
        if (result == ESP_OK || result == ESP_ERR_ESPNOW_NOT_INIT) session.initialized = false;
    }
    if (session.disconnect &&
        esp_event_handler_instance_unregister(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, session.disconnect) == ESP_OK)
        session.disconnect = nullptr;
    if (session.initialized || session.disconnect) {
        if (!retry) Serial.println("CLEANUP_FAILED");
        return;
    }
    const bool started = session.announced;
    session = {};
    WifiTrialRadio::release();
    Serial.println(started ? "STOPPED" : "PAIR_FAILED");
}

bool attach(uint32_t now) {
    // FBN1 | nonce LE | role | channel | collector MAC | node MAC | PMK | LMK.
    const uint8_t* b = input.bytes;
    const uint8_t zero[16]{};
    if (!input.nonce || now - input.issued >= ChallengeMs || input.revision != epoch.load() ||
        memcmp(b, "FBN1", 4) || memcmp(b + 4, &input.nonce, 4) || b[8] != 1 ||
        (b[16] & 1) || !memcmp(b + 16, zero, 6) || !memcmp(b + 16, b + 10, 6) ||
        !memcmp(b + 22, zero, 16) || !memcmp(b + 38, zero, 16) || !memcmp(b + 22, b + 38, 16) ||
        ESP.getFlashChipSize() != 16u * 1024 * 1024 || !psramFound() ||
        esp_psram_get_size() != 8u * 1024 * 1024 || !ESP.getPsramSize()) return false;
    session.revision = input.revision;
    session.started = session.checked = now;
    session.lastPoll = now - Period;
    auto& link = session.link;
    void* token = reinterpret_cast<void*>(static_cast<uintptr_t>(session.revision));
    if (esp_event_handler_instance_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, disconnected,
                                             token, &session.disconnect) != ESP_OK ||
        !station(link) || link.channel != b[9] || memcmp(link.local, b + 10, 6) ||
        esp_now_init() != ESP_OK) return false;
    session.initialized = true;
    memcpy(link.peer, b + 16, 6);
    esp_now_peer_info_t peer{};
    memcpy(peer.peer_addr, link.peer, 6);
    memcpy(peer.lmk, b + 38, 16);
    peer.channel = link.channel;
    peer.ifidx = WIFI_IF_STA;
    peer.encrypt = true;
    const bool attached = esp_now_set_pmk(b + 22) == ESP_OK && esp_now_add_peer(&peer) == ESP_OK &&
                          esp_now_register_recv_cb(receive) == ESP_OK;
    mbedtls_platform_zeroize(peer.lmk, sizeof(peer.lmk));
    if (!attached || session.revision != epoch.load()) return false;
    Guard guard;
    shared.link = link;
    shared.revision = session.revision;
    shared.started = now;
    shared.live = true;
    return true;
}

void hello(uint32_t now) {
    input.clear();
    Link link{};
    if (!station(link)) return;
    input.revision = ++epoch;
    input.nonce = esp_random();
    if (!input.nonce) return;
    input.issued = now;
    Serial.printf("FB_NOW_READY %02X%02X%02X%02X%02X%02X %u %08lX\n", link.local[0], link.local[1],
                  link.local[2], link.local[3], link.local[4], link.local[5], unsigned(link.channel),
                  (unsigned long)input.nonce);
}

void readPairing(uint32_t now, FBNetworkManager* network, OTAManager* ota) {
    for (int count = 0; count < 64 && Serial.available() > 0; ++count) {
        const int next = Serial.read();
        if (next < 0) return;
        if (!input.used) input.firstByte = now;
        input.bytes[input.used++] = uint8_t(next);
        if (input.used == sizeof(Hello) - 1 && !memcmp(input.bytes, Hello, input.used)) {
            hello(now);
            return;
        }
        if (input.used <= 4 && memcmp(input.bytes, "FBN1", input.used) && memcmp(input.bytes, Hello, input.used)) {
            input.clear();
            continue;
        }
        if (input.used != sizeof(input.bytes)) continue;
        const bool claimed = input.nonce && WifiTrialRadio::reserve();
        const bool ok = claimed && ready(network, ota) && attach(now);
        input.clear();
        if (!claimed) Serial.println("PAIR_FAILED");
        else if (!ok || session.revision != epoch.load() || !ready(network, ota)) finish(now);
        else {
            session.announced = true;
            Serial.println("PAIRED_LOCAL");
        }
        return;
    }
}

void poll(bool due) {
    Frame request;
    bool send = false, report = false, stale = false, missing = false;
    uint32_t seconds = 0;
    if (due) esp_fill_random(request.challenge, sizeof(request.challenge));
    {
        Guard guard;
        // A WiFi task may have accepted a reply since update() read the clock.
        const uint32_t observedAt = millis();
        if (!live(observedAt)) return;
        auto& rx = shared.receiver;
        stale = rx.expired(observedAt);
        report = shared.report && rx.fresh;
        shared.report = false;
        seconds = shared.seconds;
        if (shared.awaitingFirst && observedAt - shared.started >= 3 * Period) {
            shared.awaitingFirst = false;
            missing = true;
        }
        if (due) {
            session.lastPoll = observedAt;
            rx.poll = request;
            rx.sent = observedAt;
            send = rx.waiting = request.valid(false);
        }
    }
    if (report) Serial.printf("UPTIME_S %lu\n", (unsigned long)seconds);
    if (stale) Serial.println("STALE");
    else if (missing) Serial.println("NO_REPLY");
    if (send && session.revision == epoch.load()) {
        const auto result = esp_now_send(session.link.peer, reinterpret_cast<const uint8_t*>(&request), sizeof(request));
        if (result != ESP_OK) {
            Guard guard;
            shared.receiver.waiting = false;
        }
        Serial.println(result == ESP_OK ? "POLL_QUEUED" : "SEND_FAILED");
    }
}
} // namespace

void registerObserver() {
    static const FeatureInstanceObserver observer{"espNow", observe, nullptr};
    FeatureInstanceRegistry::instance().registerObserver(&observer);
}

void cancel() { ++epoch; }

Snapshot snapshot() {
    Guard guard;
    const uint32_t now = millis();
    if (!live(now)) return {WifiTrialRadio::reserved() ? "stopping" : "stopped", 0, 0};
    const auto& rx = shared.receiver;
    const uint32_t age = now - rx.last;
    if (rx.fresh && age < 3 * Period) return {"fresh", shared.seconds, age};
    return {now - shared.started < 3 * Period ? "waiting" : "stale", 0, 0};
}

void update(FBNetworkManager* network, OTAManager* ota, bool consoleReleased) {
    const uint32_t now = millis();
    if (session.cleaning) {
        if (now - session.checked >= 1000) finish(now);
        return;
    }
    // Nothing to drain while idle. Bound the active loop even on a busy console.
    static uint32_t serviced = 0;
    if (now - serviced < 50) return;
    serviced = now;
    if (!session.announced) {
        if ((input.used && now - input.firstByte >= InputMs) ||
            (input.nonce && (input.revision != epoch.load() || now - input.issued >= ChallengeMs))) input.clear();
        if (!consoleReleased) {
            if (input.used || input.nonce) input.clear();
            return;
        }
        if (!Serial.available()) return;
        if (!ready(network, ota)) {
            input.clear();
            return;
        }
        readPairing(now, network, ota);
        return;
    }
    if (!consoleReleased || session.revision != epoch.load() || now - session.started >= SessionMs ||
        (Serial.available() && Serial.read() == 'X')) {
        finish(now);
        return;
    }
    // A poll can fall between health checks. Recheck the radio and DRAM before each request.
    const bool due = now - session.lastPoll >= Period;
    if (due || now - session.checked >= 1000) {
        session.checked = now;
        Link link{};
        if (!ready(network, ota) || !station(link) || link.channel != session.link.channel ||
            memcmp(link.local, session.link.local, 6)) {
            finish(now);
            return;
        }
    }
    poll(due);
}
} // namespace FastBee::EspNowService
#endif
