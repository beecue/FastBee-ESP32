// Host-only fake CSI/ISP and SCCB for the real board state machine.
#include <cassert>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <cstdio>
#define DRAM_ATTR
#define IRAM_ATTR
#define FASTBEE_JC_V3_APP 1
namespace FastBee {
static struct Diagnostics {
    char line[160]{};
    template<class... Args>
    void printf(const char* fmt, Args... args) { std::snprintf(line, sizeof(line), fmt, args...); }
} Serial;
struct AudioService {
    static AudioService& instance() { static AudioService a; return a; }
    bool busy = false;
    bool capturing() const { return busy; }
};
struct I2CBusLock {
    explicit I2CBusLock(int ms) { assert(ms == 20); }
    bool locked() { return true; }
};
static bool owned, writing, streaming, releaseFails, mismatch, busy, mipi;
static uint8_t sid = 0x36;
static int writes, failAt, allocations, checks;
struct TwoWire {
    void beginTransmission(uint8_t a) { assert(!writing && a == sid && owned); writing = true; }
    size_t write(const uint8_t* data, size_t len) {
        assert(writing && len == 3);
        if (data[0] == 0x48 && !data[1]) mipi = data[2] == 0x64;
        if (data[0] == 1 && !data[1]) {
            if (data[2]) assert(mipi);
            if (streaming && !data[2]) assert(!mipi);
            streaming = data[2] == 1;
        }
        return len;
    }
    int endTransmission(bool stop) { assert(writing && stop); writing = false; return ++writes == failAt; }
};
struct I2CBusManager {
    static I2CBusManager& instance() { static I2CBusManager m; return m; }
    bool ownsAddress(void*, uint8_t a) { return a == sid && owned; }
    TwoWire* wire(void*) { static TwoWire w; return &w; }
};
namespace Camera::Boards {
struct JcOv02c10Identity {
    enum class Result { Match, UnsupportedAddress, Busy, Transfer, Mismatch, Cleanup };
    uint32_t chipId() const { return 0x560243; }
    Result check(uint8_t a, bool retain) {
        assert((a == 0x36 || a == 0x10) && !owned);
        ++checks;
        if (busy) return Result::Busy;
        if (mismatch) return Result::Mismatch;
        if (a != sid) return Result::Transfer;
        owned = retain;
        return Result::Match;
    }
    bool stop() {
        if (owned && releaseFails) return false;
        owned = false;
        return true;
    }
};
}
}
using namespace FastBee;
constexpr int ESP_OK=0, MALLOC_CAP_SPIRAM=1, MALLOC_CAP_DMA=2, MALLOC_CAP_8BIT=4, MALLOC_CAP_INTERNAL=8;
constexpr int CAM_CTLR_COLOR_RAW10=1, CAM_CTLR_COLOR_RGB565=2, ISP_CLK_SRC_PLL240=1, ISP_INPUT_DATA_SOURCE_CSI=1;
constexpr int ISP_COLOR_RAW10=1, ISP_COLOR_RGB565=2, COLOR_RAW_ELEMENT_ORDER_GBRG=1, ESP_CACHE_MSYNC_FLAG_DIR_M2C=1;
static size_t available = 8 << 20;
static bool allocatedCsi, noFrame, startFail;
size_t heap_caps_get_free_size(unsigned caps) { return (caps & MALLOC_CAP_DMA) ? 0 : available; }
size_t heap_caps_get_largest_free_block(unsigned caps) { return (caps & MALLOC_CAP_DMA) ? 0 : available; }
void* heap_caps_aligned_alloc(size_t alignment, size_t size, unsigned caps) {
    assert(alignment == 128 && caps == 7 && allocatedCsi);
    if (noFrame) return nullptr;
    ++allocations;
    return std::calloc(1, size);
}
void heap_caps_free(void* data) { assert(!streaming && allocations == 1); --allocations; std::free(data); }
using esp_cam_ctlr_handle_t = void*;
using isp_proc_handle_t = void*;
using esp_ldo_channel_handle_t = void*;
struct esp_ldo_channel_config_t { int chan_id, voltage_mv; };
struct esp_cam_ctlr_csi_config_t { int h_res, v_res, data_lane_num, lane_bit_rate_mbps;
                                  int input_data_color_type, output_data_color_type, queue_items; };
struct esp_isp_processor_cfg_t { int clk_src, clk_hz, input_data_source, input_data_color_type,
                                     output_data_color_type, h_res, v_res, bayer_order; };
struct esp_cam_ctlr_trans_t { void* buffer; size_t buflen, received_size; };
struct esp_cam_ctlr_evt_cbs_t { bool (*on_trans_finished)(void*, esp_cam_ctlr_trans_t*, void*); };
static esp_cam_ctlr_evt_cbs_t callbacks;
static void* cookie;
static esp_cam_ctlr_trans_t frame;
static bool running, csiFail;
int esp_ldo_acquire_channel(esp_ldo_channel_config_t* cfg, void** h) {
    assert(cfg->chan_id == 3 && cfg->voltage_mv == 2500); *h = &cookie; return 0;
}
int esp_ldo_release_channel(void*) { return 0; }
int esp_cam_new_csi_ctlr(esp_cam_ctlr_csi_config_t* cfg, void** h) {
    assert(cfg->data_lane_num == 1 && cfg->lane_bit_rate_mbps == 400 && cfg->queue_items == 1);
    assert(!allocatedCsi && !allocations);
    if (csiFail) return 1;
    allocatedCsi = true;
    *h = &cookie; return 0;
}
int esp_cam_ctlr_register_event_callbacks(void*, esp_cam_ctlr_evt_cbs_t* cb, void* arg) {
    callbacks = *cb; cookie = arg; return 0;
}
int esp_cam_ctlr_enable(void*) { return 0; }
int esp_cam_ctlr_start(void*) { assert(streaming); running = true; return startFail; }
int esp_cam_ctlr_stop(void*) { assert(running); running = false; return 0; }
int esp_cam_ctlr_disable(void*) { assert(!running); return 0; }
int esp_cam_ctlr_del(void*) { assert(allocatedCsi && !running); allocatedCsi = false; return 0; }
int esp_cam_ctlr_receive(void*, esp_cam_ctlr_trans_t* item, unsigned wait) {
    assert(!wait && running && item->buflen == 1288 * 728 * 2);
    frame = *item; return 0;
}
int esp_isp_new_processor(esp_isp_processor_cfg_t*, void** h) { *h = &cookie; return 0; }
int esp_isp_enable(void*) { return 0; }
int esp_isp_disable(void*) { return 0; }
int esp_isp_del_processor(void*) { return 0; }
int esp_cache_msync(void*, size_t, unsigned) { return 0; }

#include "screen/JcStill.cpp"
namespace still = FastBee::Camera::JcStill;
int main() {
    uint32_t now = UINT32_MAX - 700;
    auto tick = [&](uint32_t ms, bool hide = false) { now += ms; return still::service(7, 2, now, hide); };
    using still::Button;
    auto tap = [&](Button button) { still::tap(button, 7, 2, now); };
    auto draw = [&]() { still::presented(7, 2, true); };
    auto shoot = [&]() { draw(); tap(still::primary()); };
    auto idle = []() { assert(!running && !streaming && !owned && !allocatedCsi && !allocations && !still::pixels()); };
    auto error = [&](const char* part) { idle(); assert(std::strstr(still::caption(), part)); };
    still::reportIdentity(); idle();
    assert(!writes && checks == 1 && !strcmp(Serial.line, "JC_V3_OV02C10_ID address=36 id=560243 result=0\n"));
    tap(Button::Capture); idle();
    still::presented(8, 2, true); tap(Button::Capture); idle();
    still::presented(7, 1, true); tap(Button::Capture); idle();
    draw(); still::presented(7, 2, false); tap(Button::Capture); idle();
    draw(); tap(Button::None); tap(Button::Retake); idle();
    assert(checks == 1);
    AudioService::instance().busy = true;
    shoot(); error("录音"); AudioService::instance().busy = false;
    tick(5000); error("录音"); assert(still::primary() == Button::Retry);
    mismatch = true; shoot(); error("型号"); mismatch = false;
    busy = true; shoot(); error("总线忙"); busy = false;
    assert(!writes && checks == 3);
    sid = 0; shoot(); error("无响应"); assert(!writes && checks == 5);
    sid = 0x36;
    available = 65536; shoot(); error("内存"); available = 8 << 20;
    csiFail = true; shoot(); error("CSI"); csiFail = false;
    noFrame = true; shoot(); error("图像内存"); noFrame = false;
    failAt = 2; shoot(); tick(20); tick(20); error("写入");
    shoot(); assert(owned); tick(20, true); idle();
    shoot(); still::service(8, 2, now, false); idle();
    shoot(); draw(); tap(Button::Cancel); idle();
    shoot(); releaseFails = true; tick(20, true);
    assert(owned && !allocations); releaseFails = false; tick(501); idle();
    startFail = true; shoot();
    for (unsigned i = 0; i < 100 && owned; ++i) tick(20);
    error("CSI 启动"); startFail = false;
    for (int pass = 0; pass < 6; ++pass) {
        sid = pass == 2 ? 0x10 : 0x36;
        shoot();
        assert(owned && allocations == 1 && still::primary() == Button::None);
        draw(); tap(Button::Capture); tap(Button::Retake); tap(Button::None);
        assert(owned && still::secondary() == Button::Cancel);
        frame = {};
        for (unsigned i = 0; i < 100 && !frame.buffer; ++i) tick(20);
        assert(running && owned && frame.buffer && !still::pixels());
        if (pass == 4) { tick(3001); error("等待图像超时"); continue; }
        if (pass == 5) { tap(Button::Cancel); idle(); continue; }
        if (!pass) --frame.received_size;
        callbacks.on_trans_finished(nullptr, &frame, cookie);
        tick(pass == 2 ? 3020 : 20);
        if (!pass) { error("图像不完整"); tick(3100); }
        else {
            assert(still::pixels() && !running && !owned && !streaming);
            assert(still::primary() == Button::Retake && still::secondary() == Button::Clear);
            tap(Button::Retake); assert(still::pixels());
            draw(); tap(Button::Cancel); tap(Button::Capture); tap(Button::None);
            assert(still::pixels());
            if (pass == 1) continue; // the next click retakes directly
            if (pass == 2) { tick(7999); assert(still::pixels()); tick(1); }
            else tap(Button::Clear);
        }
        idle();
    }
    assert(still::primary() == Button::Capture);
}
