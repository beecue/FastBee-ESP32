#include "core/FeatureFlags.h"
#if FASTBEE_JC_V3_APP
#include "camera/boards/JcStill.h"
#include "camera/boards/JcOv02c10.h"
#if FASTBEE_JC_V3_GB
#include "camera/p4/JcGbFrame.h"
#endif
#include "core/AudioService.h"
#include "core/I2CBusManager.h"
#include <driver/isp.h>
#include <esp_cache.h>
#include <esp_cam_ctlr.h>
#include <esp_cam_ctlr_csi.h>
#include <esp_heap_caps.h>
#include <esp_ldo_regulator.h>
#include <esp_attr.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace FastBee::Camera::JcStill {
namespace {
struct Register { uint16_t reg; uint8_t value; };
using ov02c10_reginfo_t = Register;
constexpr uint16_t OV02C10_REG_SLEEP_MODE = 0x0100, OV02C10_REG_END = 0xFFFF;
#include "ov02c10_mipi_1lane_24Minput_1288x728_raw10_30fps.h"
constexpr auto& mode = ov02c10_mipi_2lane_24Minput_1288x728_raw10_10fps;
constexpr size_t frameBytes = width * height * sizeof(uint16_t);
constexpr size_t previewPixels = previewWidth * previewHeight;
constexpr size_t monitorBytes = previewPixels * sizeof(uint16_t) + sharedBytes;
constexpr uint32_t monitorMs = 60000, frameTimeoutMs = 1500, frameIntervalMs = 200;
using Identity = Boards::JcOv02c10Identity;
static_assert(frameBytes % 128 == 0);
static_assert(previewWidth == 2 * sharedWidth && previewHeight == 2 * sharedHeight);
static_assert(width == 2 * previewWidth + 8 && height == 2 * previewHeight + 8);
enum class State { Idle, Configure, Warmup, Wait, Show, Error, Cleanup, Live };
enum class CsiRun : uint8_t { Stopped, Starting, Started };
struct Session {
    State state = State::Idle;
    uint32_t revision = 0, since = 0, began = 0, queuedGrant = 0;
    uint8_t page = 0, address = 0x36;
    bool visible = false, previewShown = false;
    bool reserved = false, monitor = false, share = false, interrupted = false;
    char status[40]{};
    const char* error = nullptr;
    size_t next = 0;
    unsigned retries = 0;
    Identity identity;
    bool streaming = false, enabled = false, processing = false;
    CsiRun run = CsiRun::Stopped;
    esp_cam_ctlr_handle_t csi = nullptr;
    isp_proc_handle_t isp = nullptr;
    esp_ldo_channel_handle_t phy = nullptr;
    uint16_t* frame = nullptr;
    uint16_t* preview = nullptr;
};
static Session session;

// Only this small, non-DMA image crosses tasks. The reader holds the lock
// for one memory copy, never while sending a response. Revocation invalidates
// the grant before waiting for an in-flight copy to finish.
struct Publication {
    std::mutex lock;
    std::atomic<uint32_t> id{0}, began{0};
    uint32_t sequence = 0, captured = 0;
    uint16_t* image = nullptr;
};
static Publication published;

void wipe(volatile uint16_t* data, size_t bytes) {
    for (size_t i = 0; i < bytes / sizeof(uint16_t); ++i) data[i] = 0;
}

void revoke() {
    session.share = false;
    session.queuedGrant = 0;
    if (!published.id.exchange(0)) return;
    std::lock_guard<std::mutex> guard(published.lock);
    if (published.image) wipe(published.image, sharedBytes);
    published.image = nullptr;
}

bool live() {
    return session.state == State::Live ||
           (session.monitor && session.state == State::Wait && session.previewShown);
}

void updateStatus(uint32_t now) {
    const uint32_t age = now - session.began;
    std::snprintf(session.status, sizeof(session.status), "%s %u 秒",
                  session.share ? "局域网共享" : "本机监控",
                  age >= monitorMs ? 0U : unsigned((monitorMs - age + 999U) / 1000U));
}

void updatePreview() {
    auto& s = session;
    // Centre crop 1280x720, then decimate. The stripe renderer must never
    // sample the full-size transaction once it has gone back to the CSI.
    for (unsigned y = 0; y < previewHeight; ++y) {
        const auto* src = s.frame + (2 * y + 4) * width + 4;
        auto* dst = s.preview + y * previewWidth;
        for (unsigned x = 0; x < previewWidth; ++x) dst[x] = src[2 * x];
    }
    // A transaction queued before consent cannot be published, even when
    // it finishes after the user has re-enabled sharing.
    if (!s.queuedGrant || s.queuedGrant != shareId()) return;
    std::unique_lock<std::mutex> guard(published.lock, std::try_to_lock);
    if (!guard.owns_lock()) return;
    published.image = s.preview + previewPixels;
    published.captured = s.since;
    for (unsigned y = 0; y < sharedHeight; ++y) {
        const auto* src = s.preview + 2 * y * previewWidth;
        auto* dst = published.image + y * sharedWidth;
        for (unsigned x = 0; x < sharedWidth; ++x) dst[x] = src[2 * x];
    }
}

void event(const char* name) {
    Serial.printf("JC_V3_STILL_EVENT event=%s\n", name);
}
static DRAM_ATTR uint32_t complete;
static bool IRAM_ATTR finished(esp_cam_ctlr_handle_t, esp_cam_ctlr_trans_t* transaction, void* arg) {
    if (transaction->buffer == static_cast<Session*>(arg)->frame)
        __atomic_store_n(&complete, transaction->received_size == frameBytes ? 1U : 2U, __ATOMIC_RELEASE);
    return false;
}

bool send(Session& s, const Register& reg) {
    const auto address = s.address;
    I2CBusLock lock(20);
    auto& manager = I2CBusManager::instance();
    TwoWire* wire = lock.locked() && manager.ownsAddress(&s.identity, address)
        ? manager.wire(&s.identity) : nullptr;
    if (!wire) return false;
    wire->beginTransmission(address);
    const uint8_t packet[] = {uint8_t(reg.reg >> 8), uint8_t(reg.reg), reg.value};
    const bool sent = wire->write(packet, sizeof(packet)) == sizeof(packet);
    return wire->endTransmission(true) == 0 && sent;
}

Identity::Result identify(Identity& sensor, uint8_t& address, bool retain) {
    address = 0x36;
    const auto result = sensor.check(address, retain);
    if (result != Identity::Result::Transfer) return result;
    // Transfer guarantees that the first lease was released. Only try
    // the alternate documented SID, never scan the shared bus.
    address = 0x10;
    return sensor.check(address, retain);
}

// The display retains its own lease on the same 2.5 V D-PHY rail.
const char* prepare(Session& s) {
    // IDF heap queries match the region, while DMA is an allocation constraint.
    constexpr uint32_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    if (heap_caps_get_free_size(caps) < 2 * frameBytes + (s.monitor ? monitorBytes : 0) + 512 * 1024 ||
        heap_caps_get_largest_free_block(caps) < frameBytes + 128 ||
        heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) < 48 * 1024 ||
        heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) < 32768)
        return "可用内存不足";
    const auto result = identify(s.identity, s.address, true);
    if (result == Identity::Result::Busy) return "相机总线忙";
    if (result == Identity::Result::Mismatch) return "相机型号不匹配";
    if (result != Identity::Result::Match) return "相机无响应 请检查连接";
    esp_ldo_channel_config_t supply{};
    supply.chan_id = 3;
    supply.voltage_mv = 2500;
    if (esp_ldo_acquire_channel(&supply, &s.phy) != ESP_OK) return "相机供电申请失败";
    esp_cam_ctlr_csi_config_t cfg{};
    cfg.h_res = width;
    cfg.v_res = height;
    cfg.data_lane_num = 1;
    cfg.lane_bit_rate_mbps = 400;
    cfg.input_data_color_type = CAM_CTLR_COLOR_RAW10;
    cfg.output_data_color_type = CAM_CTLR_COLOR_RGB565;
    cfg.queue_items = 1; // Driver backup between explicitly queued single transactions.
    // Reserve IDF's backup first. If only one contiguous frame fits, a
    // fully initialized controller can be deleted before the next try.
    if (esp_cam_new_csi_ctlr(&cfg, &s.csi) != ESP_OK) return "CSI 初始化失败";
    s.frame = static_cast<uint16_t*>(heap_caps_aligned_alloc(128, frameBytes, caps | MALLOC_CAP_DMA));
    if (!s.frame) return "图像内存不足";
    if (s.monitor) {
        s.preview = static_cast<uint16_t*>(heap_caps_malloc(monitorBytes, caps));
        if (!s.preview) return "监控预览内存不足";
    }
    esp_cam_ctlr_evt_cbs_t events{};
    events.on_trans_finished = finished;
    __atomic_store_n(&complete, 0U, __ATOMIC_RELEASE);
    if (esp_cam_ctlr_register_event_callbacks(s.csi, &events, &s) != ESP_OK ||
        esp_cam_ctlr_enable(s.csi) != ESP_OK) return "CSI 启用失败";
    s.enabled = true;
    esp_isp_processor_cfg_t isp{};
    isp.clk_src = ISP_CLK_SRC_PLL240;
    isp.clk_hz = 240000000;
    isp.input_data_source = ISP_INPUT_DATA_SOURCE_CSI;
    isp.input_data_color_type = ISP_COLOR_RAW10;
    isp.output_data_color_type = ISP_COLOR_RGB565;
    isp.h_res = width;
    isp.v_res = height;
    isp.bayer_order = COLOR_RAW_ELEMENT_ORDER_GBRG;
    if (esp_isp_new_processor(&isp, &s.isp) != ESP_OK || esp_isp_enable(s.isp) != ESP_OK)
        return "ISP 初始化失败";
    s.processing = true;
    s.next = 0;
    return nullptr;
}

bool release(Session& s, bool keep, bool handBack = true) {
    if (&s == &session) revoke();
    if (s.preview) {
        wipe(s.preview, monitorBytes);
        heap_caps_free(s.preview);
        s.preview = nullptr;
    }
    // Retain any failed handle until the next cleanup attempt. Never free
    // DMA memory while the controller may still own the queued transaction.
    if (s.streaming) {
        send(s, {0x4800, 0}); // Quiesce MIPI first. Always attempt standby.
        if (send(s, {OV02C10_REG_SLEEP_MODE, 0})) s.streaming = false;
    }
    if (s.run != CsiRun::Stopped) {
        // A failed start may have left CSI enabled without ever starting.
        // Only a successful disable confirms that case. Otherwise retry stop.
        const auto result = esp_cam_ctlr_stop(s.csi);
        if (result == ESP_OK) s.run = CsiRun::Stopped;
        else if (s.run != CsiRun::Starting || result != ESP_ERR_INVALID_STATE) return false;
    }
    if (s.enabled && esp_cam_ctlr_disable(s.csi) != ESP_OK) return false;
    s.run = CsiRun::Stopped;
    s.enabled = false;
    if (s.csi && esp_cam_ctlr_del(s.csi) != ESP_OK) return false;
    s.csi = nullptr;
    if (s.processing && esp_isp_disable(s.isp) != ESP_OK) return false;
    s.processing = false;
    if (s.isp && esp_isp_del_processor(s.isp) != ESP_OK) return false;
    s.isp = nullptr;
    if (s.phy && esp_ldo_release_channel(s.phy) != ESP_OK) return false;
    s.phy = nullptr;
    if (s.frame && (!keep || s.streaming)) {
        wipe(s.frame, frameBytes);
        heap_caps_free(s.frame);
        s.frame = nullptr;
    }
    if (s.streaming || !s.identity.stop()) return false;
    if (s.reserved && handBack) {
        AudioService::instance().releaseCamera();
        s.reserved = false;
    }
    return true;
}

const char* configure(Session& s, uint32_t now) {
    for (unsigned i = 0; i < 6; ++i) {
        if (s.next >= sizeof(mode) / sizeof(mode[0])) return "相机配置表错误";
        const auto& reg = mode[s.next++];
        if (reg.reg == OV02C10_REG_END) {
            if (!send(s, {0x4800, 0x64})) return "相机接口配置失败";
            s.streaming = true; // The bus may fail after accepting the start byte.
            if (!send(s, {OV02C10_REG_SLEEP_MODE, 1})) return "相机启动失败";
            // IDF can enter STARTED before the DMA setup returns.
            s.run = CsiRun::Starting;
            if (esp_cam_ctlr_start(s.csi) != ESP_OK) return "CSI 启动失败";
            s.run = CsiRun::Started;
            s.state = State::Warmup;
            s.since = now;
            if (&s == &session) event("stream");
            break;
        }
        if ((reg.reg == OV02C10_REG_SLEEP_MODE && reg.value != 0) || !send(s, reg))
            return "写入相机配置失败";
        if (reg.reg == 0x0103) break; // Allow reset to settle until the next worker tick.
    }
    return nullptr;
}

bool queueFrame(Session& s, uint32_t now) {
    esp_cam_ctlr_trans_t frame{};
    frame.buffer = s.frame;
    frame.buflen = frame.received_size = frameBytes;
    __atomic_store_n(&complete, 0U, __ATOMIC_RELEASE);
    if (esp_cam_ctlr_receive(s.csi, &frame, 0) != ESP_OK) return false;
    s.since = now;
    s.state = State::Wait;
    return true;
}

bool fail(uint32_t now, const char* reason) {
    session.error = reason;
    session.visible = false;
    Serial.printf("JC_V3_STILL_ERROR stage=%u index=%u reason=%s\n",
                  unsigned(session.state), unsigned(session.next), reason);
    session.since = now;
    session.state = release(session, false) ? State::Error : State::Cleanup;
    return true;
}
} // namespace

#if FASTBEE_JC_V3_GB
#include "JcGbCapture.inc"
#endif

uint32_t shareId() {
    const auto id = published.id.load();
    if (!id || uint32_t(millis() - published.began.load()) >= monitorMs) return 0;
    return id == published.id.load() ? id : 0;
}

bool sharing() { return shareId() != 0; }

bool copyShared(uint8_t* out, size_t capacity) {
    if (!out || capacity < sharedBytes) return false;
    const auto id = shareId();
    if (!id) return false;
    std::unique_lock<std::mutex> guard(published.lock, std::try_to_lock);
    if (!guard.owns_lock() || !published.image || id != shareId() ||
        uint32_t(millis() - published.captured) >= frameTimeoutMs) return false;
    std::memcpy(out, published.image, sharedBytes);
    if (id == shareId() && uint32_t(millis() - published.captured) < frameTimeoutMs) return true;
    std::memset(out, 0, sharedBytes);
    return false;
}

void reportIdentity() {
#if FASTBEE_JC_V3_GB
    if (gbActive()) return;
#endif
    Identity sensor;
    uint8_t address;
    const auto result = identify(sensor, address, false);
    Serial.printf("JC_V3_OV02C10_ID address=%02X id=%06X result=%u\n",
                  unsigned(address), unsigned(sensor.chipId()), unsigned(result));
}

bool close() {
    session.visible = false;
    session.monitor = false;
    session.interrupted = false;
    session.error = nullptr;
    session.since = millis();
    session.state = release(session, false) ? State::Idle : State::Cleanup;
    return session.state == State::Idle;
}

Button primary() {
    if (live()) return session.share ? Button::Unshare : Button::Share;
    switch (session.state) {
    case State::Idle: return Button::Capture;
    case State::Show: return Button::Retake;
    case State::Error: return session.monitor ? Button::Capture : Button::Retry;
    case State::Cleanup: return session.retries >= 3 ? Button::Recover : Button::None;
    default: return Button::None;
    }
}

Button secondary() {
    if (live()) return Button::Stop;
    switch (session.state) {
    case State::Idle:
    case State::Error: return Button::Monitor;
    case State::Show: return Button::Clear;
    case State::Configure:
    case State::Warmup:
    case State::Wait: return Button::Cancel;
    default: return Button::None;
    }
}

void presented(uint32_t revision, uint8_t page, bool visible) {
    auto& s = session;
    // Cleanup can outlive its page. Only the recovery action becomes
    // available after a layout change, never a new capture.
    if (s.state == State::Idle || s.state == State::Cleanup) {
        s.revision = revision;
        s.page = page;
    }
    s.visible = visible && s.revision == revision && s.page == page;
    if (!s.visible && s.monitor) {
        revoke();
        s.interrupted = true;
    }
    if (s.visible && (s.state == State::Show || live()) && !s.previewShown) {
        s.previewShown = true;
        event(s.monitor ? "monitor-shown" : "shown");
    }
    // The local sharing indicator must have reached the display before a
    // newly queued transaction can be used for LAN viewing.
    if (s.visible && live() && s.share && !published.id.load()) {
        if (++published.sequence == 0) ++published.sequence;
        published.began.store(s.began);
        published.id.store(published.sequence);
        event("share");
    }
}

void tap(Button button, uint32_t revision, uint8_t page, uint32_t now) {
    auto& s = session;
#if FASTBEE_JC_V3_GB
    if (gbActive()) return;
#endif
    if (!s.visible || revision != s.revision || page != s.page || button == Button::None) return;
    if (button != primary() && button != secondary()) return;
    s.visible = false;
    if (button == Button::Share || button == Button::Unshare) {
        if (button == Button::Share) {
            s.share = true;
        } else {
            revoke();
            event("unshare");
        }
        updateStatus(now);
        return;
    }
    if (button == Button::Cancel || button == Button::Clear || button == Button::Recover || button == Button::Stop) {
        event(button == Button::Cancel ? "cancel" : button == Button::Clear ? "clear" :
              button == Button::Stop ? "stop" : "recover");
        close();
        return;
    }
    // Repeated shutter taps cannot stop a capture. Only the separate cancel
    // button can do so. A retake first wipes the previous local preview.
    s.previewShown = false;
    s.interrupted = false;
    s.monitor = button == Button::Monitor;
    s.retries = 0;
    s.error = nullptr;
    if (button == Button::Retake && !close()) return;
    s.began = s.since = now;
    event(s.monitor ? "monitor" : button == Button::Retake ? "retake" : "capture");
    s.reserved = AudioService::instance().reserveCamera();
    if (const char* reason = !s.reserved ? "录音或语音忙 请重试" : prepare(s)) {
        fail(now, reason);
        return;
    }
    s.state = State::Configure;
}

bool service(uint32_t revision, uint8_t page, uint32_t now, bool hidden) {
    auto& s = session;
    if (s.state == State::Idle) return false;
    const uint32_t age = now - s.since;
    if (s.state == State::Cleanup) {
        if (age < 500 || s.retries >= 3) return false;
        ++s.retries;
        s.since = now;
        s.visible = false;
        if (!release(s, false)) return s.retries == 3;
        s.state = s.error ? State::Error : State::Idle;
        return true;
    }
    if (hidden || s.interrupted || revision != s.revision || page != s.page) {
        event("leave");
        close();
        return true;
    }
    if (s.state == State::Show && age >= 8000) {
        if (!s.previewShown) return fail(now, "预览未显示 请重试");
        event("expired");
        close();
        return true;
    }
    if (s.state == State::Show || s.state == State::Error) return false;
    if (s.monitor && now - s.began >= monitorMs) {
        event("monitor-expired");
        close();
        return true;
    }
    if (AudioService::instance().capturing()) return fail(now, "录音中 已关闭相机");
    if (s.monitor && (s.state == State::Wait || s.state == State::Live) && age >= frameTimeoutMs)
        return fail(now, "监控图像超时");
    if (age > 3000 && s.state != State::Wait)
        return fail(now, s.state == State::Configure ? "相机配置超时" : "等待图像超时");
    if (s.state == State::Configure) {
        if (const auto* error = configure(s, now)) return fail(now, error);
    } else if ((s.state == State::Warmup && age >= 220) ||
               (s.state == State::Live && s.visible && age >= frameIntervalMs)) {
        s.queuedGrant = shareId();
        if (!queueFrame(s, now)) return fail(now, "图像接收请求失败");
        if (!s.previewShown) event("queued");
    } else if (s.state == State::Wait) {
        const auto status = __atomic_load_n(&complete, __ATOMIC_ACQUIRE);
        // A late UI tick must not discard a frame already delivered by DMA.
        if (!status) return age > 3000 ? fail(now, "等待图像超时") : false;
        if (status != 1U) return fail(now, "相机图像不完整");
        if (!s.monitor && !release(s, true)) return fail(now, "相机关闭失败");
        if (esp_cache_msync(s.frame, frameBytes, ESP_CACHE_MSYNC_FLAG_DIR_M2C) != ESP_OK)
            return fail(now, "图像同步失败");
        if (s.monitor) {
            updatePreview();
            updateStatus(now);
            s.state = State::Live;
            if (!s.previewShown) s.visible = false;
            return true;
        }
        s.state = State::Show;
        s.visible = false;
        s.since = now;
        event("frame");
        return true;
    }
    return false;
}

const uint16_t* pixels() {
    return live() ? session.preview : session.state == State::Show ? session.frame : nullptr;
}
const char* caption() {
    if (live()) return session.status;
    switch (session.state) {
    case State::Idle: return "拍照与监控";
    case State::Show: return "8 秒后自动清除";
    case State::Error: return session.error;
    case State::Cleanup: return session.retries < 3 ? "相机正在关闭" : "相机关闭未确认";
    default: return session.monitor ? "正在启动监控" : "正在拍摄";
    }
}
} // namespace FastBee::Camera::JcStill
#endif
