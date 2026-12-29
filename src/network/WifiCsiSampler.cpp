#include "network/WifiCsiSampler.h"

#if FASTBEE_ENABLE_WIFI_CSI
#include "core/ChipConfig.h"
#include "network/WifiCsiAnalysis.h"
#include "network/WifiCsiLease.h"
#include <esp_event.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <string.h>

#if !CHIP_IS_ESP32S3 || !CONFIG_SOC_WIFI_CSI_SUPPORT || !CONFIG_ESP_WIFI_CSI_ENABLED
#error "WiFi CSI requires an ESP32-S3 SDK with CSI enabled"
#endif

namespace FastBee::WifiCsiSampler {
namespace {

using namespace Analysis;
using FastBee::WifiCsiService::Lease;
constexpr Snapshot Stopped{"stopped", 0, 0, 0};

uint32_t clockMsNow() {
    return static_cast<uint32_t>(esp_timer_get_time() / 1000ULL);
}

struct Link {
    uint8_t ap[6];
    uint8_t sta[6];
    uint8_t channel;
    uint8_t secondary;
};

bool unicast(const uint8_t* address) {
    constexpr uint8_t zero[6]{};
    return !(address[0] & 1) && memcmp(address, zero, 6) != 0;
}

bool currentLink(Link& link) {
    wifi_mode_t mode{};
    wifi_ap_record_t ap{};
    bool promiscuous = false;
    wifi_second_chan_t secondary{};
    if (esp_wifi_get_mode(&mode) != ESP_OK || mode != WIFI_MODE_STA ||
        esp_wifi_get_promiscuous(&promiscuous) != ESP_OK || promiscuous ||
        esp_wifi_sta_get_ap_info(&ap) != ESP_OK || !unicast(ap.bssid) ||
        esp_wifi_get_mac(WIFI_IF_STA, link.sta) != ESP_OK || !unicast(link.sta) ||
        !memcmp(ap.bssid, link.sta, 6) ||
        esp_wifi_get_channel(&link.channel, &secondary) != ESP_OK ||
        !link.channel || link.channel != ap.primary || secondary > WIFI_SECOND_CHAN_BELOW)
        return false;
    memcpy(link.ap, ap.bssid, 6);
    link.secondary = static_cast<uint8_t>(secondary);
    return true;
}

// 回调和 STA 事件只访问此区。临界区内不调用 SDK、不做能量计算或窗口判定。
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
struct Guard {
    Guard() { portENTER_CRITICAL(&mux); }
    ~Guard() { portEXIT_CRITICAL(&mux); }
};

struct Shared {
    Link link{};
    Window window{};
    Window next{}; // 跨过 10 秒边界后，所有者尚未取走上一窗时继续接收。
    uint32_t generation = 0;
    uint32_t expires = 0;
    bool ready = false;
    bool busy = false;
} shared;

// 除 revoke 外，所有公开方法均由会话所有者串行调用。
struct Owner {
    Calibration calibration{};
    Snapshot result = Stopped;
    esp_event_handler_instance_t disconnect = nullptr;
    uint32_t lastCheck = 0;
    bool claimed = false;
    bool attached = false;
    bool enabled = false;
} owner;
uint32_t serial = 0;
static_assert(sizeof(shared) + sizeof(owner) + sizeof(mux) + sizeof(serial) <= 256);

void closeGate() {
    shared.generation = 0;
    shared.ready = false;
    shared.link = {};
}

// 仅持锁时使用。到期即封闭，不能通过迟到的续期重新开放。
bool liveAt(uint32_t now) {
    if (!shared.ready) return false;
    if (static_cast<int32_t>(now - shared.expires) < 0) return true;
    closeGate();
    return false;
}

// 持锁调用。两份统计窗都已结束时，上一份摘要不再代表最近一窗。
bool missedWindow(uint32_t now) {
    return static_cast<int32_t>(now - (shared.window.started + 2 * WindowMs)) >= 0;
}

void disconnected(void* context, esp_event_base_t, int32_t, void*) {
    Guard guard;
    if (reinterpret_cast<uintptr_t>(context) == shared.generation) closeGate();
}

void receive(void* context, wifi_csi_info_t* info) {
    const uintptr_t generation = reinterpret_cast<uintptr_t>(context);
    if (!info || !generation) return;
    const uint32_t now = clockMsNow();
    bool next = false;
    {
        Guard guard;
        if (generation != shared.generation || !liveAt(now)) return;
        const auto& link = shared.link;
        if (memcmp(info->mac, link.ap, 6) || memcmp(info->dmac, link.sta, 6) ||
            info->rx_ctrl.channel != link.channel) return;
        next = now - shared.window.started >= WindowMs;
        auto& window = next ? shared.next : shared.window;
        // 只有已匹配本机链路的样本才能影响诊断。格式不兼容不占用抽样槽。
        if (info->rx_ctrl.secondary_channel != link.secondary ||
            info->rx_ctrl.cwb || info->rx_ctrl.sig_mode > 1) {
            if (now - window.started < WindowMs) window.unsupported = true;
            return;
        }
        if (!window.reserve(now)) return;
        if (shared.busy) {
            ++window.dropped;
            return;
        }
        shared.busy = true;
    }
    Profile value{};
    const bool valid = !info->rx_ctrl.rx_state &&
                       extract(info->buf, info->len, info->rx_ctrl.secondary_channel != 0, value);
    const uint32_t finished = clockMsNow();
    Guard guard;
    if (generation == shared.generation && liveAt(finished)) {
        auto& window = next ? shared.next : shared.window;
        if (valid) window.add(now, value);
        else ++window.dropped;
    }
    shared.busy = false;
}

} // namespace

void revoke() {
    Guard guard;
    closeGate();
}

bool stop() {
    revoke();
    owner.result = Stopped;
    owner.calibration = {};
    if (owner.enabled) {
        const auto status = esp_wifi_set_csi(false);
        if (status != ESP_OK && status != ESP_ERR_WIFI_NOT_INIT && status != ESP_ERR_WIFI_NOT_STARTED)
            return false;
        // 驱动已停仍可能保留回调。注销失败时保留禁用步骤，防止重试前驱动已重启。
        owner.enabled = status == ESP_ERR_WIFI_NOT_STARTED;
        if (status == ESP_ERR_WIFI_NOT_INIT) owner.attached = false;
    }
    if (owner.attached) {
        const auto status = esp_wifi_set_csi_rx_cb(nullptr, nullptr);
        if (status != ESP_OK && status != ESP_ERR_WIFI_NOT_INIT) return false;
        owner.attached = false;
        owner.enabled = false;
    }
    if (owner.disconnect) {
        if (esp_event_handler_instance_unregister(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED,
                                                  owner.disconnect) != ESP_OK) return false;
        owner.disconnect = nullptr;
    }
    Guard guard;
    if (shared.busy) return false;
    shared = {};
    owner = {};
    return true;
}

bool start(uint32_t now, uint32_t validForMs) {
    if (!validForMs || validForMs > Lease::SilenceMs || owner.claimed || serial == UINT32_MAX) return false;
    owner.claimed = true;
    // 只把不复用的代次作为 SDK 透传值，不传递会话或可释放内存的地址。
    const auto generation = ++serial;
    {
        Guard guard;
        shared.generation = generation;
    }
    const auto fail = []() { stop(); return false; };
    void* context = reinterpret_cast<void*>(static_cast<uintptr_t>(generation));
    if (esp_event_handler_instance_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED,
                                            disconnected, context, &owner.disconnect) != ESP_OK) return fail();
    Link link{};
    wifi_csi_config_t config{};
    config.lltf_en = true;
    if (!currentLink(link) || esp_wifi_set_csi_config(&config) != ESP_OK) return fail();
    // 专用构建中本模块独占 CSI。失败也按已尝试的最高阶段回收。
    owner.attached = true;
    if (esp_wifi_set_csi_rx_cb(receive, context) != ESP_OK) return fail();
    bool current;
    {
        Guard guard;
        current = shared.generation == generation;
    }
    if (!current || clockMsNow() - now >= validForMs) return fail();
    owner.enabled = true;
    if (esp_wifi_set_csi(true) != ESP_OK) return fail();
    const uint32_t enabledAt = clockMsNow();
    {
        Guard guard;
        if (shared.generation == generation && enabledAt - now < validForMs) {
            shared.link = link;
            shared.expires = now + validForMs;
            shared.window.started = now;
            shared.next.started = now + WindowMs;
            shared.ready = true;
            owner.lastCheck = now;
            owner.result = {"calibrating", 0, 0, 0};
            return true;
        }
    }
    return fail();
}

bool renew(uint32_t now, uint32_t validForMs) {
    const uint32_t current = clockMsNow();
    Guard guard;
    if (!liveAt(current) || !validForMs || validForMs > Lease::SilenceMs || current - now >= validForMs) {
        closeGate();
        return false;
    }
    shared.expires = now + validForMs;
    return true;
}

bool poll(uint32_t now) {
    if (!owner.enabled) return false;
    const bool checkLink = now - owner.lastCheck >= 1000;
    Link current{};
    if (checkLink && !currentLink(current)) {
        revoke();
        return false;
    }
    Window completed{};
    bool overrun = false;
    const uint32_t checkedAt = clockMsNow();
    {
        Guard guard;
        if (!liveAt(now) || !liveAt(checkedAt)) return false;
        if (checkLink) {
            owner.lastCheck = now;
            if (memcmp(&current, &shared.link, sizeof(Link))) {
                closeGate();
                return false;
            }
        }
        // 检查链路期间也可能跨窗。按回绕安全的较晚时刻统一判断和对齐窗口。
        const uint32_t handoff = static_cast<int32_t>(checkedAt - now) > 0 ? checkedAt : now;
        const uint32_t elapsed = handoff - shared.window.started;
        if (elapsed < WindowMs || shared.busy) return true;
        // 调度停顿跨过完整窗口，不能把更早的结果当成刚刚完成的窗口。
        if (!missedWindow(handoff)) {
            completed = shared.window;
            shared.window = shared.next;
        } else {
            overrun = true;
            shared.window = {};
            shared.window.started = handoff - elapsed % WindowMs;
        }
        shared.next = {};
        shared.next.started = shared.window.started + WindowMs;
    }
    if (overrun) owner.calibration.interrupt();
    uint32_t duration = WindowMs;
    const char* reason = "overrun";
    const char* state = overrun ? "insufficient" : owner.calibration.evaluate(completed, reason, duration);
    owner.result = {state, completed.samples, completed.dropped, completed.gap(duration), reason, duration};
    Guard guard;
    return shared.ready;
}

Snapshot snapshot() {
    const uint32_t now = clockMsNow();
    Guard guard;
    if (!liveAt(now)) return Stopped;
    // 续期可能先于维护任务到达。此处只隐藏过期摘要，由 poll 统一清理统计窗和校准候选。
    if (missedWindow(now)) return {"insufficient", 0, 0, WindowMs, "overrun"};
    return owner.result;
}

} // namespace FastBee::WifiCsiSampler
#endif
