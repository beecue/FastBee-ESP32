// Host-only substitutes for IDF calls. Exercise the actual T06/T07 decision paths.
#include "network.h"
#include <cassert>
#include <cstdio>
#include <string>
#include <vector>
#include <deque>

namespace FastBee {
struct MemoryBudget {
    static constexpr unsigned GUARD_SEVERE_DRAM_FREE = 24576, GUARD_SEVERE_LARGEST_BLOCK = 4096;
    static constexpr unsigned GUARD_WARN_DRAM_FREE = 30720;
    static unsigned dram8Free() { return 200000; }
    static unsigned dram8Largest() { return 60000; }
};
}
using esp_event_base_t = int;
using esp_netif_t = int;
using portMUX_TYPE = int;
#define portMUX_INITIALIZER_UNLOCKED 0
#define WIFI_NVS_ENABLED 0
#define CONFIG_ESP_WIFI_REMOTE_LIBRARY_HOSTED 1
#define CONFIG_WIFI_RMT_SOFTAP_SUPPORT 1
#define WIFI_INIT_CONFIG_DEFAULT() {1}
enum { ESP_OK, WIFI_EVENT, IP_EVENT, ESP_HOSTED_EVENT, WIFI_EVENT_AP_START, WIFI_EVENT_AP_STOP,
       WIFI_EVENT_STA_CONNECTED, WIFI_EVENT_STA_DISCONNECTED, WIFI_EVENT_STA_STOP, IP_EVENT_STA_GOT_IP,
       IP_EVENT_STA_LOST_IP, ESP_HOSTED_EVENT_TRANSPORT_FAILURE, ESP_HOSTED_EVENT_TRANSPORT_DOWN,
       ESP_HOSTED_EVENT_CP_INIT, ESP_LOG_NONE, ESP_EVENT_ANY_ID, WIFI_STORAGE_RAM, WIFI_MODE_APSTA,
       WIFI_MODE_AP, WIFI_AUTH_WPA2_PSK, WIFI_CIPHER_TYPE_CCMP, WIFI_IF_AP, WIFI_IF_STA,
       MALLOC_CAP_INTERNAL, MALLOC_CAP_8BIT, MALLOC_CAP_SPIRAM };
struct wifi_init_config_t { int nvs_enable; };
struct wifi_event_sta_connected_t { uint8_t ssid[32], ssid_len; };
struct wifi_config_t {
    struct { uint8_t ssid[32], password[64]; int ssid_len, channel, max_connection, authmode, pairwise_cipher; } ap;
    struct { uint8_t ssid[32], password[64]; struct { int authmode; } threshold; struct { bool capable; } pmf_cfg; } sta;
};
struct esp_hosted_coprocessor_fwver_t { unsigned major1, minor1, patch1; };
struct esp_netif_ip_info_t { struct { uint32_t addr; } ip, netmask; };
using Callback = void (*)(void*, int, int, void*);
Callback notify;
int64_t tick;
int apIf, staIf, mode, fault, connects, configurations;
bool web, hostedUp, radio, ram;
uint32_t stationIp = 0xc0a82311;

void portENTER_CRITICAL(int*) {}
void portEXIT_CRITICAL(int*) {}
int64_t esp_timer_get_time() { return tick; }
int pdMS_TO_TICKS(int ms) { return ms; }
void vTaskDelay(int ms) { tick += ms * 1000; }
void esp_log_level_set(const char*, int) {}
int esp_netif_init() { return 0; }
int esp_event_loop_create_default() { return 0; }
int esp_hosted_init() { hostedUp = true; return 0; }
int esp_hosted_connect_to_slave() { return fault == 1; }
int esp_hosted_deinit() { hostedUp = false; return 0; }
int esp_hosted_get_coprocessor_fwversion(esp_hosted_coprocessor_fwver_t* v) {
    *v = {2, 3, unsigned(fault == 2 ? 0 : 2)};
    return fault == 3;
}
int esp_event_handler_register(int, int, Callback cb, void*) { notify = cb; return 0; }
void esp_event_handler_unregister(int, int, Callback) {}
int* esp_netif_create_default_wifi_ap() { return &apIf; }
int* esp_netif_create_default_wifi_sta() { return &staIf; }
void esp_netif_destroy_default_wifi(int*) {}
int esp_wifi_init(wifi_init_config_t* c) { assert(!c->nvs_enable); radio = fault != 4; return !radio; }
int esp_wifi_deinit() { radio = ram = false; return 0; }
int esp_wifi_set_storage(int value) { assert(value == WIFI_STORAGE_RAM && radio); ram = fault != 5; return !ram; }
int esp_wifi_set_mode(int m) { assert(ram); mode = m; return fault == 6; }
int esp_wifi_set_config(int iface, wifi_config_t* c) {
    assert(ram);
    if (iface == WIFI_IF_AP) {
        assert(mode == WIFI_MODE_AP && c->ap.max_connection == 1 && c->ap.authmode == WIFI_AUTH_WPA2_PSK);
    } else {
        assert(mode == WIFI_MODE_APSTA);
    }
    ++configurations;
    return fault == 7;
}
int esp_wifi_start() {
    if (fault != 8) notify(nullptr, WIFI_EVENT, WIFI_EVENT_AP_START, nullptr);
    return fault == 9;
}
int esp_wifi_stop() { return 0; }
int esp_wifi_connect() { ++connects; return 0; }
int esp_wifi_disconnect() { return 0; }
bool esp_netif_is_netif_up(int*) { return true; }
int esp_netif_get_ip_info(int* iface, esp_netif_ip_info_t* info) {
    info->ip.addr = iface == &apIf ? Jc::Net::apIp : stationIp;
    info->netmask.addr = 0xffffff00U;
    return 0;
}
uint32_t ntohl(uint32_t n) { return n; }
unsigned heap_caps_get_minimum_free_size(int) { return 32000; }
unsigned heap_caps_get_free_size(int) { return 12000000; }
unsigned uxTaskGetStackHighWaterMark(void*) { return 2000; }
namespace Jc::Net {
bool startWeb() { web = fault != 10; return web; }
bool stopWeb() { web = false; return true; }
}
#include "network.cpp"

#if JC_NETWORK_STAGE == 7
#include "mqtt.inc"
#include "telemetry.cpp"
#endif

using namespace Jc::Net;
void resetSession() {
    events = {};
    stationIp = 0xc0a82311;
    tick = connects = configurations = fault = 0;
    assert(!web && !hostedUp && !radio);
}

bool begin(Session& session) {
    char data[24]{};
    std::memset(data, 'x', 18);
    return session.begin(data, sizeof(data));
}
void connectStation(Session& s) {
    assert(begin(s) && configurations == 1 && mode == WIFI_MODE_AP && !connects);
    Request req;
    req.action = Action::Join;
    req.ssid[0] = 'a';
    std::memset(req.password, 'y', 8);
    assert(submit(req) && !submit(req));
    pending.clear();
    assert(s.step(req, 100) && mode == WIFI_MODE_APSTA && connects == 1 && !req.password[0]);
    notify(nullptr, IP_EVENT, IP_EVENT_STA_GOT_IP, nullptr);
    assert(s.step(req, 110) && !s.m.ipReady);
    wifi_event_sta_connected_t linked{{'a'}, 1};
    notify(nullptr, WIFI_EVENT, WIFI_EVENT_STA_CONNECTED, &linked);
    assert(s.step(req, 120) && !s.m.ipReady);
    notify(nullptr, IP_EVENT, IP_EVENT_STA_GOT_IP, nullptr);
    assert(s.step(req, 130) && s.m.ipReady);
}

int main() {
    for (int i = 1; i <= 10; ++i) {
        resetSession();
        fault = i;
        Session s;
        assert(!begin(s));
        assert(!web && (i >= 7 || configurations == 0));
        s.close();
    }
    resetSession();
    Session normal;
    connectStation(normal);
    Request r;
    r.action = Action::Leave;
    assert(normal.step(r, 200) && !normal.m.ipReady && mode == WIFI_MODE_AP);
    normal.close();
    resetSession();
    Session retrying;
    connectStation(retrying);
    r.clear();
    int64_t now = 500;
    for (int i = 0; i < 4; ++i) {
        notify(nullptr, WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, nullptr);
        assert(retrying.step(r, now) && !retrying.m.ipReady);
        now += (2 << i) * second;
        assert(retrying.step(r, now));
    }
    assert(connects == 4 && !retrying.wanted && mode == WIFI_MODE_AP);
    retrying.close();
    resetSession();
    Session conflict;
    connectStation(conflict);
    stationIp = apIp + 4;
    assert(!conflict.step(r, 300));
    conflict.close();
    resetSession();
    Session wrong;
    connectStation(wrong);
    wifi_event_sta_connected_t other{{'b'}, 1};
    notify(nullptr, WIFI_EVENT, WIFI_EVENT_STA_CONNECTED, &other);
    assert(!wrong.step(r, 300));
    wrong.close();
    resetSession();
    Session dropped;
    connectStation(dropped);
    notify(nullptr, ESP_HOSTED_EVENT, ESP_HOSTED_EVENT_TRANSPORT_FAILURE, nullptr);
    assert(!dropped.step(r, 300));
    dropped.close();
    resetSession();
    Session expiry;
    assert(begin(expiry));
    expiry.manage();
    assert(tick == window);
    expiry.close();
    resetSession();
#if JC_NETWORK_STAGE == 7
    exerciseClient();
#endif
    std::printf("PASS T0%d session: 10 gate failures, single inbox, association, DHCP, 3 retries, conflict, wrong SSID, loss, expiry, cleanup\n", JC_NETWORK_STAGE);
}
