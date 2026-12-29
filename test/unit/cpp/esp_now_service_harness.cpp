#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include "network/EspNowTelemetry.h"

using FastBee::EspNowTelemetry::Frame;
uint32_t clockMs = UINT32_MAX - 25000, nonce = 10;
uint32_t millis() { return clockMs; }
uint32_t esp_random() { return ++nonce; }
void esp_fill_random(void* p, size_t n) { static unsigned counter; memset(p, ++counter, n); }
void mbedtls_platform_zeroize(void* p, size_t n) { memset(p, 0, n); }
bool psramFound() { return true; }
size_t esp_psram_get_size() { return 8u << 20; }
struct {
    unsigned getFlashChipSize() const { return 16u << 20; }
    unsigned getPsramSize() const { return 8u << 20; }
} ESP;
struct {
    std::string in, out;
    int available() const { return int(in.size()); }
    int read() { int c = uint8_t(in.at(0)); in.erase(0, 1); return c; }
    void println(const char* s) { out += s; out += '\n'; }
    template<class... Args> void printf(const char* fmt, Args... args) {
        char line[100];
        snprintf(line, sizeof(line), fmt, args...);
        out += line;
    }
} Serial;
enum { WIFI_MODE_STA, WL_CONNECTED, WIFI_SCAN_RUNNING, WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED,
       WIFI_IF_STA, ESP_ERR_ESPNOW_NOT_INIT, portMUX_INITIALIZER_UNLOCKED = 0, ESP_OK = 0 };
using portMUX_TYPE = int;
bool locked = false;
void portENTER_CRITICAL(int*) { assert(!locked); locked = true; }
void portEXIT_CRITICAL(int*) { assert(locked); locked = false; }
struct {
    int getMode() const { return WIFI_MODE_STA; }
    int status() const { return WL_CONNECTED; }
    int scanComplete() const { return -2; }
} WiFi;
enum class NetworkType { NET_WIFI };
class FBNetworkManager {
public:
    NetworkType getNetworkType() const { return NetworkType::NET_WIFI; }
} net;
class OTAManager {
public:
    bool busy = false;
    bool busyForWifiTrial() const { return busy; }
} ota;
namespace FastBee {
struct RuntimeFeatureManager {
    static RuntimeFeatureManager& instance() { static RuntimeFeatureManager f; return f; }
    bool enabled = false;
    bool shouldEnable(const char* key) const { return enabled && !strcmp(key, "espNow"); }
    bool configReadBlocked() const { return false; }
};
struct MemoryBudget {
    static inline unsigned largest = 16384;
    static unsigned dram8Free() { return 49152; }
    static unsigned dram8Largest() { return largest; }
};
}

using esp_event_handler_instance_t = void*;
using esp_event_base_t = int;
using wifi_second_chan_t = int;
using Handler = void (*)(void*, int, int32_t, void*);
Handler disconnectHandler;
void* eventToken;
bool failUnregister = false;
int esp_event_handler_instance_register(int, int, Handler fn, void* arg, void** handle) {
    assert(!locked && !eventToken);
    disconnectHandler = fn;
    *handle = eventToken = arg;
    return ESP_OK;
}
int esp_event_handler_instance_unregister(int, int, void* handle) {
    assert(!locked && eventToken == handle);
    if (failUnregister) return -1;
    eventToken = nullptr;
    return ESP_OK;
}
uint8_t local[6]{2, 0, 0, 0, 0, 1}, node[6]{2, 0, 0, 0, 0, 2}, channel = 6;
int esp_wifi_get_mac(int, uint8_t* p) { memcpy(p, local, 6); return ESP_OK; }
int esp_wifi_get_channel(uint8_t* p, int*) { *p = channel; return ESP_OK; }
struct esp_now_peer_info_t { uint8_t peer_addr[6], lmk[16], channel; int ifidx; bool encrypt; };
struct esp_now_recv_info_t { uint8_t *src_addr, *des_addr; };
using Callback = void (*)(const esp_now_recv_info_t*, const uint8_t*, int);
Callback recvCb;
bool active = false, failCleanup = false, failPeer = false;
unsigned sends = 0, stops = 0;
Frame pollFrame;
int esp_now_init() { assert(!locked && !active); active = true; return ESP_OK; }
int esp_now_set_pmk(const uint8_t* pmk) { assert(pmk[0] == 13); return ESP_OK; }
int esp_now_add_peer(const esp_now_peer_info_t* p) {
    assert(p->encrypt && p->lmk[0] == 14 && !memcmp(p->peer_addr, node, 6));
    assert(p->channel == channel && p->ifidx == WIFI_IF_STA);
    return failPeer ? -1 : ESP_OK;
}
int esp_now_register_recv_cb(Callback fn) { recvCb = fn; return ESP_OK; }
int esp_now_unregister_recv_cb() { recvCb = nullptr; return ESP_OK; }
int esp_now_deinit() {
    assert(!locked && active);
    ++stops;
    if (failCleanup) return -1;
    active = false;
    return ESP_OK;
}
int esp_now_send(const uint8_t* dest, const uint8_t* p, size_t n) {
    assert(!locked && active && !memcmp(dest, node, 6) && n == sizeof(Frame));
    memcpy(&pollFrame, p, n);
    assert(pollFrame.valid(false));
    ++sends;
    return ESP_OK;
}
#include "network/EspNowService.cpp"

namespace Radio = FastBee::WifiTrialRadio;
namespace Service = FastBee::EspNowService;
void tick(unsigned ms = 50, bool released = true) {
    clockMs += ms;
    Service::update(&net, &ota, released);
}
void state(const char* expected) { assert(!strcmp(Service::snapshot().state, expected)); }
std::string packet() {
    Serial.in = "FB_NOW?\n";
    Serial.out.clear();
    tick();
    assert(Serial.out.find("FB_NOW_READY 020000000001 6 ") == 0);
    std::string b = "FBN1";
    b.append(reinterpret_cast<char*>(&nonce), 4);
    b += '\1';
    b += char(channel);
    b.append(reinterpret_cast<char*>(local), 6);
    b.append(reinterpret_cast<char*>(node), 6);
    return b + std::string(16, 13) + std::string(16, 14);
}
void pairUp() {
    Serial.in = packet();
    tick();
    assert(active && recvCb && Radio::reserved() && Serial.out.find("PAIRED_LOCAL") != std::string::npos);
    state("waiting");
    tick();
}
void stopped() {
    state("stopped");
    assert(!Radio::reserved() && !eventToken && !active && !recvCb);
}
int main() {
    Service::registerObserver();
    auto& features = FastBee::RuntimeFeatureManager::instance();
    Serial.in = "FB_NOW?\n";
    tick();
    features.enabled = true;
    tick(50, false);
    assert(Serial.in == "FB_NOW?\n" && Serial.out.empty());
    for (int index : {4, 8, 9, 10, 16}) {
        Serial.in = packet();
        Serial.in[index] ^= 1;
        tick();
        stopped();
    }
    Serial.in = packet();
    tick(30000); // nonce expiration, across clock wrap
    stopped();
    failPeer = true;
    Serial.in = packet();
    tick();
    stopped();
    failPeer = false;
    pairUp();
    assert(sends == 1);
    auto callback = recvCb;
    auto token = eventToken;
    auto submit = [&](uint8_t* src, uint8_t* dst, Frame reply) {
        esp_now_recv_info_t info{src, dst};
        callback(&info, reinterpret_cast<const uint8_t*>(&reply), sizeof(reply));
    };
    Frame answer = pollFrame;
    answer.kind = 1;
    answer.seconds = 42;
    submit(local, local, answer);
    submit(node, node, answer);
    state("waiting");
    submit(node, local, answer);
    answer.seconds = 99;
    submit(node, local, answer);
    state("fresh");
    assert(Service::snapshot().uptimeSeconds == 42);
    tick(30000); // The loop never observed the first reply while fresh.
    state("stale");
    assert(Serial.out.find("STALE\n") != std::string::npos);
    submit(node, local, answer); // last request, no longer valid
    tick(10000);
    state("stale");
    assert(Serial.out.find("NO_REPLY\n") == std::string::npos);
    assert(Serial.out.find("UPTIME_S ") == std::string::npos);
    failCleanup = true;
    assert(!Radio::beginScan());
    state("stopping");
    tick();
    auto attempts = stops;
    tick(999);
    assert(stops == attempts && Radio::reserved() && active);
    failCleanup = false;
    tick();
    stopped();
    assert(Radio::beginScan());
    Serial.in = packet();
    tick();
    Radio::endScan();
    stopped();
    pairUp();
    disconnectHandler(token, 0, 0, nullptr); // retired registration
    submit(node, local, answer);
    state("waiting");
    disconnectHandler(eventToken, 0, 0, nullptr);
    state("stopping");
    tick();
    tick(10000);
    stopped();

    // The first poll was 50 ms after pairing. First-reply timeout can fall
    // between polls and must fire only once, even when the peer stays silent.
    pairUp();
    tick(29900);
    state("waiting");
    assert(Serial.out.find("NO_REPLY\n") == std::string::npos);
    tick();
    state("stale");
    const auto firstTimeout = Serial.out.find("NO_REPLY\n");
    assert(firstTimeout != std::string::npos);
    tick(10000);
    assert(Serial.out.rfind("NO_REPLY\n") == firstTimeout);
    assert(Serial.out.find("STALE\n") == std::string::npos);
    Frame recovered = pollFrame;
    recovered.kind = 1;
    recovered.seconds = 73;
    submit(node, local, recovered);
    tick();
    state("fresh");
    assert(Serial.out.find("UPTIME_S 73\n") != std::string::npos);
    tick(30000);
    state("stale");
    assert(Serial.out.find("STALE\n") != std::string::npos);
    tick(10000);
    assert(Serial.out.rfind("NO_REPLY\n") == firstTimeout);
    Serial.in = "X";
    tick();
    stopped();

    pairUp(); ota.busy = true; tick(1000); stopped(); ota.busy = false;
    pairUp(); FastBee::MemoryBudget::largest--; tick(1000); stopped(); FastBee::MemoryBudget::largest++;
    pairUp(); channel++; tick(1000); stopped(); channel--;
    pairUp(); features.enabled = false; tick(1000); stopped(); features.enabled = true;

    // Health check just before a poll. Neither a channel change nor a smaller
    // contiguous DRAM block may allow the next request through during that gap.
    for (bool changeChannel : {false, true}) {
        pairUp();
        const unsigned before = sends;
        tick(FastBee::EspNowTelemetry::Period - 1);
        state("waiting");
        if (changeChannel) ++channel;
        else --FastBee::MemoryBudget::largest;
        tick();
        assert(sends == before);
        stopped();
        if (changeChannel) --channel;
        else ++FastBee::MemoryBudget::largest;
    }

    // A pending event unregistration still owns the radio even after SDK deinit.
    pairUp();
    failUnregister = true;
    Serial.in = "X";
    tick();
    state("stopping");
    assert(!active && !recvCb && eventToken && !Radio::beginScan());
    const unsigned deinitialized = stops;
    failUnregister = false;
    tick(999);
    assert(eventToken && Radio::reserved());
    tick(1);
    stopped();
    assert(stops == deinitialized);
    pairUp(); Serial.in = "X"; tick(); stopped();
    pairUp(); tick(300000); stopped();
}
