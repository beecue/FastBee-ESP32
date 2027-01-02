#include "network.h"
#include "core/MemoryBudget.h"
#include "esp_event.h"
#include "esp_hosted.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/def.h"
#include <cstdio>

#if CONFIG_ESP_WIFI_NVS_ENABLED || CONFIG_WIFI_RMT_NVS_ENABLED || CONFIG_ESP_HOSTED_WIFI_AUTO_CONNECT_ON_STA_START
#error "Flash-backed Wi-Fi and automatic association are forbidden"
#endif
static_assert(!WIFI_NVS_ENABLED && CONFIG_ESP_WIFI_REMOTE_LIBRARY_HOSTED && CONFIG_WIFI_RMT_SOFTAP_SUPPORT);

namespace Jc::Net {
namespace {
using Budget = FastBee::MemoryBudget;
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
Metrics published;
Request pending;
bool accepting = false;
uint8_t expectedSsid[32]{};
struct Events {
    bool failed = false, ap = false, associated = false, gotIp = false;
    unsigned losses = 0;
} events;

void onEvent(void*, esp_event_base_t base, int32_t id, void* data) {
    portENTER_CRITICAL(&mux);
    if (base == ESP_HOSTED_EVENT) {
        if (id == ESP_HOSTED_EVENT_TRANSPORT_FAILURE || id == ESP_HOSTED_EVENT_TRANSPORT_DOWN ||
            id == ESP_HOSTED_EVENT_CP_INIT) events.failed = true;
    } else if (base == WIFI_EVENT) {
        if (id == WIFI_EVENT_AP_START) events.ap = true;
        if (id == WIFI_EVENT_AP_STOP) events.ap = false;
        if (id == WIFI_EVENT_STA_CONNECTED) {
            const auto* link = static_cast<const wifi_event_sta_connected_t*>(data);
            events.associated = link && link->ssid_len && link->ssid_len < sizeof(expectedSsid) &&
                                !expectedSsid[link->ssid_len] &&
                                !std::memcmp(link->ssid, expectedSsid, link->ssid_len);
            if (!events.associated) events.failed = true;
        }
        if (id == WIFI_EVENT_STA_DISCONNECTED || id == WIFI_EVENT_STA_STOP) {
            events.associated = events.gotIp = false;
            ++events.losses;
        }
    } else if (base == IP_EVENT) {
        if (id == IP_EVENT_STA_GOT_IP && events.associated) events.gotIp = true;
        if (id == IP_EVENT_STA_LOST_IP) events.gotIp = false;
    }
    portEXIT_CRITICAL(&mux);
}

Events capture() {
    portENTER_CRITICAL(&mux);
    Events result = events;
    portEXIT_CRITICAL(&mux);
    return result;
}

void report(Metrics& m, bool enable) {
    m.dram = Budget::dram8Free();
    m.largest = Budget::dram8Largest();
    m.low = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    m.psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    m.stack = uxTaskGetStackHighWaterMark(nullptr);
    portENTER_CRITICAL(&mux);
    published = m;
    accepting = enable;
    if (!enable) pending.clear();
    portEXIT_CRITICAL(&mux);
}

Route routeOf(esp_netif_t* iface) {
    esp_netif_ip_info_t info{};
    if (!iface || !esp_netif_is_netif_up(iface) || esp_netif_get_ip_info(iface, &info) != ESP_OK) return {};
    return {ntohl(info.ip.addr), ntohl(info.netmask.addr)};
}

struct Session {
    esp_netif_t *ap = nullptr, *sta = nullptr;
    bool hosted = false, wifi = false, started = false;
    Metrics m;
    Retry retry;
    unsigned losses = 0;
    bool wanted = false;
    int64_t deadline = 0;

    bool begin(char* key, size_t capacity) {
        if (Budget::dram8Free() < 128 * 1024 || Budget::dram8Largest() < 32768) return false;
        if (esp_netif_init() != ESP_OK || esp_event_loop_create_default() != ESP_OK) return false;
        // No SDK debug, packet dumps, or RPC logs containing network configuration.
        esp_log_level_set("*", ESP_LOG_NONE);
        hosted = esp_hosted_init() == ESP_OK;
        esp_hosted_coprocessor_fwver_t ver{};
        if (!hosted || esp_hosted_connect_to_slave() != ESP_OK ||
            esp_hosted_get_coprocessor_fwversion(&ver) != ESP_OK) return false;
        std::printf("C6 RPC version %u.%u.%u\n", unsigned(ver.major1), unsigned(ver.minor1), unsigned(ver.patch1));
        if (!versionAllowed(ver.major1, ver.minor1, ver.patch1)) return false;
        m.minor = ver.minor1;
        m.patch = ver.patch1;
        ap = esp_netif_create_default_wifi_ap();
        sta = esp_netif_create_default_wifi_sta();
        if (!ap || !sta ||
            esp_event_handler_register(ESP_HOSTED_EVENT, ESP_EVENT_ANY_ID, onEvent, nullptr) != ESP_OK ||
            esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, onEvent, nullptr) != ESP_OK ||
            esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, onEvent, nullptr) != ESP_OK) return false;
        wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
        init.nvs_enable = 0;
        wifi = esp_wifi_init(&init) == ESP_OK;
        if (!wifi || esp_wifi_set_storage(WIFI_STORAGE_RAM) != ESP_OK || capture().failed ||
            esp_wifi_set_mode(WIFI_MODE_AP) != ESP_OK) return false;
        wifi_config_t config{};
        constexpr char ssid[] = "FastBee-JC-Lab";
        std::memcpy(config.ap.ssid, ssid, sizeof(ssid));
        config.ap.ssid_len = sizeof(ssid) - 1;
        config.ap.channel = 1;
        config.ap.max_connection = 1;
        config.ap.authmode = WIFI_AUTH_WPA2_PSK;
        config.ap.pairwise_cipher = WIFI_CIPHER_TYPE_CCMP;
        std::memcpy(config.ap.password, key, std::strlen(key));
        wipe(key, capacity);
        bool configured = !capture().failed && esp_wifi_set_config(WIFI_IF_AP, &config) == ESP_OK;
        wipe(&config, sizeof(config));
        if (!configured || capture().failed) return false;
        started = true;  // Request may take effect even if the reply is lost.
        if (esp_wifi_start() != ESP_OK) return false;
        const int64_t until = esp_timer_get_time() + 6 * second;
        while (esp_timer_get_time() < until) {
            const auto state = capture();
            if (state.failed || state.associated) return false;
            const Route local = routeOf(ap);
            if (state.ap && local.ip == apIp && local.mask == apMask) {
                losses = state.losses;
                m.left = unsigned(window / second);
                report(m, true);
                return startWeb();
            }
            vTaskDelay(pdMS_TO_TICKS(50));
        }
        return false;
    }

    bool connect(int64_t now) {
        if (capture().failed || esp_wifi_connect() != ESP_OK) return false;
        deadline = now + 20 * second;
        m.wifi = "joining";
        return true;
    }

    bool join(Request& req, int64_t now) {
        if (wanted || capture().associated) return true; // No credential replacement mid-flight.
        wifi_config_t conf{};
        std::memcpy(conf.sta.ssid, req.ssid, sizeof(conf.sta.ssid));
        std::memcpy(conf.sta.password, req.password, sizeof(conf.sta.password));
        req.clear();
        conf.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
        conf.sta.pmf_cfg.capable = true;
        portENTER_CRITICAL(&mux);
        std::memcpy(expectedSsid, conf.sta.ssid, sizeof(expectedSsid));
        portEXIT_CRITICAL(&mux);
        bool ok = !capture().failed && esp_wifi_set_storage(WIFI_STORAGE_RAM) == ESP_OK &&
                  esp_wifi_set_mode(WIFI_MODE_APSTA) == ESP_OK &&
                  !capture().failed && esp_wifi_set_config(WIFI_IF_STA, &conf) == ESP_OK;
        wipe(&conf, sizeof(conf));
        if (!ok) return false;
        wanted = true;
        retry = {};
        losses = capture().losses;
        return connect(now);
    }

    bool leave(const char* reason) {
        const bool active = wanted;
        wanted = m.ipReady = false;
        deadline = 0;
        retry = {};
        m.wifi = reason;
        if (!active) return true;
        portENTER_CRITICAL(&mux);
        wipe(expectedSsid, sizeof(expectedSsid));
        events.gotIp = events.associated = false;
        portEXIT_CRITICAL(&mux);
        wifi_config_t blank{};
        return !capture().failed && esp_wifi_disconnect() == ESP_OK &&
               esp_wifi_set_storage(WIFI_STORAGE_RAM) == ESP_OK &&
               esp_wifi_set_config(WIFI_IF_STA, &blank) == ESP_OK &&
               esp_wifi_set_mode(WIFI_MODE_AP) == ESP_OK;
    }

    bool step(Request& req, int64_t now) {
        auto state = capture();
        if (state.failed || !state.ap || req.action == Action::End) return false;
        if (req.action == Action::Leave || req.action == Action::Join) {
#if JC_NETWORK_STAGE == 7
            telemetry(Action::StopMqtt, 0, {}, now, m);
#endif
            return req.action == Action::Leave ? leave("idle") : join(req, now);
        }
        Route route{};
        if (wanted && state.associated && state.gotIp) {
            route = routeOf(sta);
            if (!route.valid()) return false; // DHCP overlaps management subnet or is invalid.
            if (!m.ipReady) retry = {};
            m.ipReady = true;
            m.wifi = "online";
            losses = state.losses;
            deadline = 0;
        } else if (wanted) {
            m.ipReady = false;
            if (losses != state.losses) {
#if JC_NETWORK_STAGE == 7
                telemetry(Action::None, 0, {}, now, m);
#endif
                losses = state.losses;
                deadline = 0;
                if (!retry.later(now)) return leave("exhausted");
                m.wifi = "retry";
            }
            if (retry.take(now) && !connect(now)) return false;
            if (!deadline && !retry.due) deadline = now + 20 * second;
            if (deadline && now >= deadline) return leave("timeout");
        }
#if JC_NETWORK_STAGE == 7
        telemetry(req.action, req.address, route, now, m);
#endif
        return true;
    }

    void manage() {
        std::puts("JC AP management ready for 600s.");
        const int64_t until = esp_timer_get_time() + window;
        while (true) {
            const auto now = esp_timer_get_time();
            if (now >= until || Budget::dram8Free() < Budget::GUARD_SEVERE_DRAM_FREE ||
                Budget::dram8Largest() < Budget::GUARD_SEVERE_LARGEST_BLOCK) break;
            Request req;
            portENTER_CRITICAL(&mux);
            req = pending;
            pending.clear();
            portEXIT_CRITICAL(&mux);
            bool ok = step(req, now);
            req.clear();
            if (!ok) break;
            m.left = unsigned((until - now + second - 1) / second);
            m.retries = retry.attempts;
            m.active = wanted;
            report(m, true);
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    }

    void close() {
        report(m, false);
        bool released = stopWeb();
#if JC_NETWORK_STAGE == 7
        telemetry(Action::End, 0, {}, esp_timer_get_time(), m);
#endif
        if (started && esp_wifi_stop() != ESP_OK) released = false;
        if (wifi && esp_wifi_deinit() != ESP_OK) released = false;
        if (ap || sta) {
            esp_event_handler_unregister(ESP_HOSTED_EVENT, ESP_EVENT_ANY_ID, onEvent);
            esp_event_handler_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, onEvent);
            esp_event_handler_unregister(IP_EVENT, ESP_EVENT_ANY_ID, onEvent);
        }
        if (sta) esp_netif_destroy_default_wifi(sta);
        if (ap) esp_netif_destroy_default_wifi(ap);
        if (hosted && esp_hosted_deinit() != ESP_OK) released = false;
        portENTER_CRITICAL(&mux);
        wipe(expectedSsid, sizeof(expectedSsid));
        portEXIT_CRITICAL(&mux);
        report(m, false);
        std::printf("JC local cleanup=%d DRAM=%u largest=%u stack=%u\n", released, m.dram, m.largest, m.stack);
    }
};
}  // namespace

bool submit(const Request& request) {
    portENTER_CRITICAL(&mux);
    const bool valid = accepting && !events.failed && pending.action == Action::None &&
                       (request.action != Action::StartMqtt || published.ipReady) &&
                       (request.action != Action::Join || (!published.active && !events.associated));
    if (valid) {
        pending = request;
        accepting = false;
    }
    portEXIT_CRITICAL(&mux);
    return valid;
}

Metrics snapshot() {
    portENTER_CRITICAL(&mux);
    Metrics view = published;
    portEXIT_CRITICAL(&mux);
    return view;
}

void run(char* key, size_t capacity) {
    Session session;
    if (session.begin(key, capacity)) session.manage();
    else std::puts("HOLD. C6 version, transport, RAM or AP gate failed.");
    wipe(key, capacity);
    session.close();
}
}  // namespace Jc::Net
