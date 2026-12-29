#include "core/FeatureFlags.h"
#if FASTBEE_JC_V3_APP
#include "camera/boards/JcStill.h"
#include "camera/boards/JcOv02c10.h"
#include "core/AudioService.h"
#include "core/I2CBusManager.h"
#include <driver/isp.h>
#include <esp_cache.h>
#include <esp_cam_ctlr.h>
#include <esp_cam_ctlr_csi.h>
#include <esp_heap_caps.h>
#include <esp_ldo_regulator.h>
#include <esp_attr.h>
#include <cstring>

namespace FastBee::Camera::JcStill {
namespace {
struct Register { uint16_t reg; uint8_t value; };
using ov02c10_reginfo_t = Register;
constexpr uint16_t OV02C10_REG_SLEEP_MODE = 0x0100, OV02C10_REG_END = 0xFFFF;
#include "ov02c10_mipi_1lane_24Minput_1288x728_raw10_30fps.h"
constexpr auto& mode = ov02c10_mipi_2lane_24Minput_1288x728_raw10_10fps;
constexpr size_t frameBytes = width * height * sizeof(uint16_t);
constexpr uint8_t address = 0x36;
static_assert(frameBytes % 128 == 0);
enum class State { Idle, Confirm, Configure, Warmup, Wait, Show, Error, Cleanup };
struct Session {
    State state = State::Idle;
    uint32_t revision = 0, since = 0;
    uint8_t page = 0;
    size_t next = 0;
    unsigned retries = 0;
    Boards::JcOv02c10Identity identity;
    bool streaming = false, enabled = false, started = false, processing = false;
    esp_cam_ctlr_handle_t csi = nullptr;
    isp_proc_handle_t isp = nullptr;
    esp_ldo_channel_handle_t phy = nullptr;
    uint16_t* frame = nullptr;
};
static Session session;
static DRAM_ATTR uint32_t complete;
static bool IRAM_ATTR finished(esp_cam_ctlr_handle_t, esp_cam_ctlr_trans_t* transaction, void* arg) {
    if (transaction->buffer == static_cast<Session*>(arg)->frame && transaction->received_size == frameBytes)
        __atomic_store_n(&complete, 1U, __ATOMIC_RELEASE);
    return false;
}

bool send(const Register& reg) {
    I2CBusLock lock(20);
    auto& manager = I2CBusManager::instance();
    TwoWire* wire = lock.locked() && manager.ownsAddress(&session.identity, address)
        ? manager.wire(&session.identity) : nullptr;
    if (!wire) return false;
    wire->beginTransmission(address);
    const uint8_t packet[] = {uint8_t(reg.reg >> 8), uint8_t(reg.reg), reg.value};
    const bool sent = wire->write(packet, sizeof(packet)) == sizeof(packet);
    return wire->endTransmission(true) == 0 && sent;
}

// The display retains its own lease on the same 2.5 V D-PHY rail.
bool prepare() {
    auto& s = session;
    // IDF heap queries match the region, while DMA is an allocation constraint.
    constexpr uint32_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    if (heap_caps_get_free_size(caps) < 2 * frameBytes + 512 * 1024 ||
        heap_caps_get_largest_free_block(caps) < frameBytes ||
        heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) < 32768)
        return false;
    if (s.identity.check(address, true) != Boards::JcOv02c10Identity::Result::Match) return false;
    esp_ldo_channel_config_t supply{};
    supply.chan_id = 3;
    supply.voltage_mv = 2500;
    if (esp_ldo_acquire_channel(&supply, &s.phy) != ESP_OK) return false;
    s.frame = static_cast<uint16_t*>(heap_caps_aligned_alloc(128, frameBytes, caps | MALLOC_CAP_DMA));
    if (!s.frame) return false;
    esp_cam_ctlr_csi_config_t cfg{};
    cfg.h_res = width;
    cfg.v_res = height;
    cfg.data_lane_num = 1;
    cfg.lane_bit_rate_mbps = 400;
    cfg.input_data_color_type = CAM_CTLR_COLOR_RAW10;
    cfg.output_data_color_type = CAM_CTLR_COLOR_RGB565;
    cfg.queue_items = 1; // Driver backup for warm-up, then one owned transaction.
    if (esp_cam_new_csi_ctlr(&cfg, &s.csi) != ESP_OK) return false;
    esp_cam_ctlr_evt_cbs_t events{};
    events.on_trans_finished = finished;
    __atomic_store_n(&complete, 0U, __ATOMIC_RELEASE);
    if (esp_cam_ctlr_register_event_callbacks(s.csi, &events, &s) != ESP_OK ||
        esp_cam_ctlr_enable(s.csi) != ESP_OK) return false;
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
    if (esp_isp_new_processor(&isp, &s.isp) != ESP_OK || esp_isp_enable(s.isp) != ESP_OK) return false;
    s.processing = true;
    s.next = 0;
    return true;
}

bool release(bool keep) {
    auto& s = session;
    // Retain any failed handle until the next cleanup attempt. Never free
    // DMA memory while the controller may still own the queued transaction.
    if (s.streaming && send({OV02C10_REG_SLEEP_MODE, 0})) s.streaming = false;
    if (s.started && esp_cam_ctlr_stop(s.csi) != ESP_OK) return false;
    s.started = false;
    if (s.enabled && esp_cam_ctlr_disable(s.csi) != ESP_OK) return false;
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
        volatile uint16_t* data = s.frame;
        for (size_t i = 0; i < frameBytes / 2; ++i) data[i] = 0;
        heap_caps_free(s.frame);
        s.frame = nullptr;
    }
    return !s.streaming && s.identity.stop();
}
bool fail(uint32_t now) {
    session.since = now;
    session.state = release(false) ? State::Error : State::Cleanup;
    return true;
}
} // namespace

bool close() {
    session.state = release(false) ? State::Idle : State::Cleanup;
    return session.state == State::Idle;
}

void tap(uint32_t revision, uint8_t page, uint32_t now) {
    auto& s = session;
    if (s.state == State::Confirm && s.revision == revision && s.page == page && now - s.since < 5000) {
        if (now - s.since < 350) return;
        if (AudioService::instance().capturing() || !prepare()) {
            fail(now);
            return;
        }
        s.since = now;
        s.state = State::Configure;
    } else if (s.state == State::Idle || s.state == State::Error) {
        s.retries = 0;
        s.revision = revision;
        s.page = page;
        s.since = now;
        s.state = State::Confirm;
    } else close();
}

bool service(uint32_t revision, uint8_t page, uint32_t now, bool hidden) {
    auto& s = session;
    if (s.state == State::Idle) return false;
    const uint32_t age = now - s.since;
    if (s.state == State::Cleanup) {
        if (age < 500 || s.retries >= 3) return false;
        ++s.retries;
        s.since = now;
        return close();
    }
    if (hidden || revision != s.revision || page != s.page ||
        (s.state == State::Show && age >= 8000) ||
        (s.state == State::Confirm && age >= 5000) || (s.state == State::Error && age >= 3000)) {
        close();
        return true;
    }
    if (s.state == State::Confirm || s.state == State::Show || s.state == State::Error) return false;
    if (age > 3000 || AudioService::instance().capturing()) return fail(now);
    if (s.state == State::Configure) {
        for (unsigned i = 0; i < 6; ++i) {
            if (s.next >= sizeof(mode) / sizeof(mode[0])) return fail(now);
            const auto& reg = mode[s.next++];
            if (reg.reg == OV02C10_REG_END) {
                s.streaming = true; // The bus may fail after accepting the start byte.
                if (!send({OV02C10_REG_SLEEP_MODE, 1}) || esp_cam_ctlr_start(s.csi) != ESP_OK)
                    return fail(now);
                s.started = true;
                s.state = State::Warmup;
                s.since = now;
                break;
            }
            if ((reg.reg == OV02C10_REG_SLEEP_MODE && reg.value != 0) || !send(reg)) return fail(now);
            if (reg.reg == 0x0103) break; // Allow reset to settle until the next worker tick.
        }
    } else if (s.state == State::Warmup && age >= 220) {
        esp_cam_ctlr_trans_t frame{};
        frame.buffer = s.frame;
        frame.buflen = frame.received_size = frameBytes;
        if (esp_cam_ctlr_receive(s.csi, &frame, 0) != ESP_OK) return fail(now);
        s.state = State::Wait;
    } else if (s.state == State::Wait && __atomic_load_n(&complete, __ATOMIC_ACQUIRE)) {
        if (!release(true) || esp_cache_msync(s.frame, frameBytes, ESP_CACHE_MSYNC_FLAG_DIR_M2C) != ESP_OK)
            return fail(now);
        s.state = State::Show;
        s.since = now;
        return true;
    }
    return false;
}

const uint16_t* pixels() { return session.state == State::Show ? session.frame : nullptr; }
const char* caption() {
    switch (session.state) {
    case State::Idle: return "点按拍照 · 仅本机";
    case State::Confirm: return "再次点按确认拍照";
    case State::Show: return "点按清除 · 8 秒自动清除";
    case State::Error: return "拍摄失败 · 请检查模组";
    case State::Cleanup: return session.retries < 3 ? "相机正在关闭" : "关闭未确认 · 点按重试";
    default: return "正在拍摄 · 点按取消";
    }
}
} // namespace FastBee::Camera::JcStill
#endif
