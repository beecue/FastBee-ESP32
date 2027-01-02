// Host-only fake CSI/ISP and SCCB for the real board state machine.
#include <cassert>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <initializer_list>
#define DRAM_ATTR
#define IRAM_ATTR
#define FASTBEE_JC_V3_APP 1
namespace FastBee {
static struct Diagnostics {
    char line[160]{};
    template<class... Args>
    void printf(const char* fmt, Args... args) { std::snprintf(line, sizeof(line), fmt, args...); }
} Serial;
static bool owned, writing, streaming, releaseFails, mismatch, busy, mipi;
struct AudioService {
    static AudioService& instance() { static AudioService a; return a; }
    bool busy = false, camera = false;
    bool capturing() const { return busy; }
    bool reserveCamera() {
#if FASTBEE_JC_V3_GB
        if (camera) return false;
#else
        assert(!camera);
#endif
        camera = !busy;
        return camera;
    }
    void releaseCamera() { assert(camera && !owned); camera = false; }
};
struct I2CBusLock {
    explicit I2CBusLock(int ms) { assert(ms == 20); }
    bool locked() { return true; }
};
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
constexpr int ESP_ERR_INVALID_STATE = 0x103;
constexpr int CAM_CTLR_COLOR_RAW10=1, CAM_CTLR_COLOR_RGB565=2, ISP_CLK_SRC_PLL240=1, ISP_INPUT_DATA_SOURCE_CSI=1;
constexpr int ISP_COLOR_RAW10=1, ISP_COLOR_RGB565=2, COLOR_RAW_ELEMENT_ORDER_GBRG=1, ESP_CACHE_MSYNC_FLAG_DIR_M2C=1;
static size_t available = 8 << 20;
static bool running, allocatedCsi, noFrame, noPreview, startFail, queueFail, syncFail;
static bool failBeforeStart, disableFail;
static int stops, stopError;
static unsigned queued;
static void* preview;
static uint32_t now = UINT32_MAX - 700;
static uint32_t millis() { return now; }
size_t heap_caps_get_free_size(unsigned caps) { return (caps & MALLOC_CAP_DMA) ? 0 : available; }
size_t heap_caps_get_largest_free_block(unsigned caps) { return (caps & MALLOC_CAP_DMA) ? 0 : available; }
void* heap_caps_aligned_alloc(size_t alignment, size_t size, unsigned caps) {
    assert(alignment == 128 && caps == 7 && allocatedCsi);
#if FASTBEE_JC_V3_GB
    if (size == sizeof(gbStorage)) {
        assert(!gbAllocated && allocations == 1);
        if (noGbBuffer) return nullptr;
        gbAllocated = true;
        return gbStorage;
    }
#endif
    if (noFrame) return nullptr;
    ++allocations;
    return std::calloc(1, size);
}
void* heap_caps_malloc(size_t size, unsigned caps) {
    assert(size == 640 * 360 * 2 + 320 * 180 * 2 && caps == 5 && allocatedCsi && allocations == 1 && !preview);
    if (noPreview) return nullptr;
    ++allocations;
    preview = std::malloc(size);
    std::memset(preview, 0xab, size);
    return preview;
}
void heap_caps_free(void* data) {
#if FASTBEE_JC_V3_GB
    if (data == gbStorage) {
        assert(gbAllocated && !encoderOpen);
        for (const auto v : gbStorage) assert(!v);
        gbAllocated = false;
        return;
    }
#endif
    if (data == preview) {
        assert(allocations == 2);
        for (unsigned i = 0; i < 640 * 360 + 320 * 180; ++i) assert(!static_cast<uint16_t*>(data)[i]);
        preview = nullptr;
    } else {
        assert(!running && !allocatedCsi && allocations == 1);
    }
    --allocations;
    std::free(data);
}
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
static bool csiFail;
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
int esp_cam_ctlr_start(void*) {
    assert(streaming && !running);
    if (failBeforeStart) return 1;
    running = true;
    return startFail;
}
int esp_cam_ctlr_stop(void*) {
    ++stops;
    if (!running) { assert(failBeforeStart); return ESP_ERR_INVALID_STATE; }
    if (stopError) return stopError;
    running = false;
    return 0;
}
int esp_cam_ctlr_disable(void*) {
    if (running) { assert(startFail && stopError == ESP_ERR_INVALID_STATE); return ESP_ERR_INVALID_STATE; }
    return disableFail;
}
int esp_cam_ctlr_del(void*) { assert(allocatedCsi && !running); allocatedCsi = false; return 0; }
int esp_cam_ctlr_receive(void*, esp_cam_ctlr_trans_t* item, unsigned wait) {
    assert(!wait && running && item->buflen == 1288 * 728 * 2);
    if (queueFail) return 1;
    ++queued;
    frame = *item; return 0;
}
int esp_isp_new_processor(esp_isp_processor_cfg_t*, void** h) { *h = &cookie; return 0; }
int esp_isp_enable(void*) { return 0; }
int esp_isp_disable(void*) { return 0; }
int esp_isp_del_processor(void*) { return 0; }
int esp_cache_msync(void* data, size_t size, unsigned flags) {
    assert(data == frame.buffer && size == frame.buflen && flags == ESP_CACHE_MSYNC_FLAG_DIR_M2C);
    return syncFail;
}

#include "screen/JcStill.cpp"
namespace still = FastBee::Camera::JcStill;
#if !FASTBEE_JC_V3_GB
int main() {
    auto tick = [&](uint32_t ms, bool hide = false) { now += ms; return still::service(7, 2, now, hide); };
    using still::Button;
    auto tap = [&](Button button) { still::tap(button, 7, 2, now); };
    auto draw = [&]() { still::presented(7, 2, true); };
    auto shoot = [&]() { draw(); tap(still::primary()); };
    auto idle = []() {
        assert(!running && !streaming && !owned && !allocatedCsi && !allocations && !still::pixels());
        assert(!preview && !AudioService::instance().camera && !still::sharing() && !still::shareId());
    };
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
    // start() may fail on either side of the driver's STARTED transition.
    stops = 0; failBeforeStart = true; shoot();
    for (unsigned i = 0; i < 100 && owned; ++i) tick(20);
    error("CSI 启动"); assert(stops == 1); failBeforeStart = false;
    for (int failure : {1, ESP_ERR_INVALID_STATE}) {
        stops = 0; startFail = true; stopError = failure; shoot();
        for (unsigned i = 0; i < 100 && !stops; ++i) tick(20);
        assert(stops == 1 && running && owned && allocatedCsi && allocations == 1);
        assert(AudioService::instance().camera && !tick(499) && stops == 1);
        stopError = 0; disableFail = true;
        assert(!tick(1) && stops == 2 && !running && allocatedCsi && allocations == 1);
        disableFail = false;
        assert(tick(500) && stops == 2); // Retry disable without a second successful stop.
        error("CSI 启动"); startFail = false;
    }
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
    assert(still::primary() == Button::Capture && still::secondary() == Button::Monitor);

    static uint8_t image[still::sharedBytes];
    auto read = [&]() { return still::copyShared(image, sizeof(image)); };
    auto monitor = [&]() { draw(); tap(Button::Monitor); };
    const auto before = writes;
    assert(!read() && !still::sharing());
    tap(Button::Monitor); idle(); // No freshly presented page.
    draw(); tap(Button::Share); idle();
    still::tap(Button::Monitor, 7, 1, now); idle();
    AudioService::instance().busy = true;
    monitor(); error("录音"); AudioService::instance().busy = false;
    available = 2 * 1288 * 728 * 2 + 512 * 1024;
    monitor(); error("内存");
    shoot(); assert(owned && allocations == 1); draw(); tap(Button::Cancel); idle();
    available = 8 << 20;
    noPreview = true; monitor(); error("预览内存"); noPreview = false;
    monitor(); draw(); tap(Button::Cancel); idle();
    assert(writes == before);

    auto deliver = [&](uint16_t marker) {
        auto* raw = static_cast<uint16_t*>(frame.buffer);
        raw[4 * 1288 + 4] = marker;
        raw[4 * 1288 + 8] = 0x07e0;
        raw[(179 * 4 + 4) * 1288 + 319 * 4 + 4] = 0x1f;
        callbacks.on_trans_finished(nullptr, &frame, cookie);
        assert(tick(20));
    };
    auto startLive = [&]() {
        const auto began = now;
        monitor();
        assert(owned && allocations == 2 && AudioService::instance().camera);
        assert(still::primary() == Button::None && still::secondary() == Button::Cancel);
        draw(); tap(Button::Share); tap(Button::Monitor);
        frame = {};
        for (unsigned i = 0; i < 100 && !frame.buffer; ++i) tick(20);
        assert(running && streaming && frame.buffer && !still::pixels() && !read());
        deliver(0x1234);
        assert(still::pixels() == preview && still::pixels()[0] == 0x1234);
        assert(still::primary() == Button::Share && still::secondary() == Button::Stop);
        tap(Button::Share); // The monitor controls have not reached the screen.
        draw();
        assert(!read() && !still::sharing() && std::strstr(still::caption(), "本机监控"));
        return began;
    };
    auto grant = [&]() {
        tap(Button::Share);
        assert(!still::sharing() && !read()); // Await transfer of the sharing indicator.
        draw();
        assert(still::sharing() && !read() && std::strstr(still::caption(), "局域网共享"));
        return still::shareId();
    };
    auto next = [&]() {
        const auto prior = queued;
        assert(!tick(179) && queued == prior);
        assert(!tick(1) && queued == prior + 1 && still::pixels() == preview);
        assert(!tick(0)); // Previous completion was consumed.
    };
    now = UINT32_MAX - 1400;
    const auto began = startLive();
    const auto configured = writes;
    next();
    const auto initialId = grant();
    deliver(0xabcd); // This DMA transaction was queued before consent.
    assert(still::pixels()[0] == 0xabcd && !read());
    next();
    deliver(0xf800);
    assert(!still::copyShared(nullptr, sizeof(image)) && !still::copyShared(image, sizeof(image) - 1));
    assert(read() && image[0] == 0 && image[1] == 0xf8 && image[2] == 0xe0 && image[3] == 7);
    assert(image[sizeof(image) - 2] == 0x1f && !image[sizeof(image) - 1]);
    next();
    tap(Button::Unshare);
    assert(!still::shareId() && !read() && running);
    draw();
    const auto newId = grant();
    assert(newId && newId != initialId);
    deliver(0x1111);
    assert(!read()); // An old grant cannot authorize this frame.
    next();
    deliver(0x2222);
    assert(read() && image[0] == 0x22 && image[1] == 0x22 && writes == configured);
    assert(running && streaming && queued && allocations == 2);
    now += 60000 - (now - began); // Roll over, expire even when the worker stalls.
    assert(!still::shareId() && !read() && tick(0));
    idle();

    startLive(); grant(); next(); deliver(0x3333); assert(read());
    now += 1480;
    assert(!read()); tick(0); error("监控图像超时");
    startLive(); grant(); next(); deliver(0x4444); assert(read());
    still::presented(7, 2, false);
    assert(!still::sharing() && !read()); tick(20); idle();
    startLive(); tap(Button::Share); still::presented(7, 2, false);
    assert(!still::sharing() && !read()); tick(20); idle();
    startLive(); grant(); next(); tick(20, true); idle();
    startLive(); grant(); still::service(7, 3, now, false); idle();
    startLive(); grant(); still::service(8, 2, now, false); idle();
    startLive(); grant(); tap(Button::Stop); idle();
    startLive(); grant(); next(); deliver(0x4545); assert(read()); next();
    stops = 0; stopError = 1; tap(Button::Stop);
    assert(!read() && !still::sharing() && !preview && running && allocations == 1);
    for (unsigned i = 0; i < 3; ++i) tick(500);
    assert(still::primary() == Button::Recover && !tick(500) && stops == 4);
    assert(owned && AudioService::instance().camera && allocatedCsi && !read());
    stopError = 0; draw(); tap(Button::Recover); idle();
    startLive(); grant(); AudioService::instance().busy = true;
    tick(20); error("录音"); AudioService::instance().busy = false;
    startLive(); grant(); queueFail = true;
    tick(180); error("接收"); queueFail = false;
    startLive(); grant(); next(); syncFail = true;
    deliver(0x5555); error("同步"); syncFail = false;
    startLive(); grant(); next();
    --frame.received_size; deliver(0x6666); error("不完整");
    startLive(); grant(); next(); deliver(0x7777); assert(read());
    releaseFails = true; tap(Button::Stop);
    assert(owned && AudioService::instance().camera && !read() && !still::sharing() && !allocations);
    for (unsigned i = 0; i < 3; ++i) tick(501);
    assert(still::primary() == Button::Recover && !read());
    releaseFails = false;
    still::presented(8, 3, true);
    still::tap(Button::Monitor, 8, 3, now); assert(owned && !allocations);
    still::tap(Button::Recover, 8, 3, now); idle();
    startLive(); tap(Button::Stop); idle();
}
#endif
