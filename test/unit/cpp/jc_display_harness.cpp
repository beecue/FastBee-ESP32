// Host-only IDF/Arduino doubles. All pixel, control, selection and lifecycle
// decisions below run the same backend that is compiled for the JC candidate.
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using String = std::string;
static const char* failure = nullptr;
static bool fail(const char* stage) {
    if (!failure || strcmp(stage, failure)) return false;
    failure = nullptr;
    return true;
}

enum { ESP_OK = 0, MALLOC_CAP_SPIRAM = 1, MALLOC_CAP_DMA = 2, MALLOC_CAP_8BIT = 4,
       ESP_CACHE_MSYNC_FLAG_DIR_C2M = 1, ESP_CACHE_MSYNC_FLAG_UNALIGNED = 2,
       LCD_COLOR_FMT_RGB565 = 16, GPIO_MODE_INPUT = 0, GPIO_MODE_OUTPUT = 1, GPIO_PULLDOWN_ENABLE = 1,
       ESP32_BUS_TYPE_INIT = 0, ESP32_BUS_TYPE_LEDC = 1, SOC_GPIO_PIN_COUNT = 55 };
enum gpio_num_t { GPIO_NUM_0 = 0, GPIO_NUM_5 = 5, GPIO_NUM_23 = 23 };
constexpr int expectedReset = FASTBEE_JC_V3_APP ? 0 : 5;
static bool resetBusy = false;
struct gpio_config_t { uint64_t pin_bit_mask; int mode, pull_down_en; };
using esp_ldo_channel_handle_t = int*;
using esp_lcd_dsi_bus_handle_t = int*;
using esp_lcd_panel_io_handle_t = int*;
using esp_lcd_panel_handle_t = int*;
#if FASTBEE_JC_V3_APP
#define IRAM_ATTR
struct esp_lcd_dpi_panel_event_data_t {};
struct esp_lcd_dpi_panel_event_callbacks_t {
    bool (*on_refresh_done)(int*, esp_lcd_dpi_panel_event_data_t*, void*);
};
static esp_lcd_dpi_panel_event_callbacks_t callbacks{};
#endif
struct esp_ldo_channel_config_t { int chan_id, voltage_mv; };
struct esp_lcd_dsi_bus_config_t { int num_data_lanes, lane_bit_rate_mbps; };
struct esp_lcd_dbi_io_config_t { int lcd_cmd_bits, lcd_param_bits; };
struct esp_lcd_dpi_panel_config_t {
    int dpi_clock_freq_mhz, in_color_format, out_color_format, num_fbs;
    struct { bool use_dma2d; } flags;
    struct {
        int h_size, v_size, hsync_pulse_width, hsync_back_porch, hsync_front_porch;
        int vsync_pulse_width, vsync_back_porch, vsync_front_porch;
    } video_timing;
};

constexpr size_t nPixels = 1024 * 600;
static uint16_t buffer[nPixels];
static size_t largest = sizeof(buffer), syncedBytes = 0;
static unsigned duty = 0, commands = 0, resetSteps = 0;
static bool software = false, swSent = false;
static unsigned failCommand = 0;
static uint32_t nowMs = 0, resetAt = 0, hashValue = 0;
static int phy = 0, bus = 0, io = 0, panel = 0;
static bool attached = false, held = false, scanning = false, foreign = false;
uint32_t millis() { return nowMs; }
void delay(uint32_t ms) { nowMs += ms; }
size_t heap_caps_get_largest_free_block(int caps) { assert(caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)); return largest; }
int esp_cache_msync(void* addr, size_t len, int flags) {
    auto p = static_cast<uint16_t*>(addr);
    assert(scanning && flags == 3 && len > 0 && !(len & 1) && p >= buffer && p + len / 2 <= buffer + nPixels);
    if (fail("sync")) return -1;
    syncedBytes += len;
    return ESP_OK;
}
bool perimanPinIsValid(int pin) { return pin < SOC_GPIO_PIN_COUNT; }
int perimanGetPinBusType(int pin) {
    if (resetBusy && pin == expectedReset) return ESP32_BUS_TYPE_LEDC;
    return (attached && pin == 23) || (foreign && pin == 14) ? ESP32_BUS_TYPE_LEDC : ESP32_BUS_TYPE_INIT;
}
int perimanGetPinBusNum(int pin) { assert(perimanGetPinBusType(pin) == ESP32_BUS_TYPE_LEDC); return 0; }
int gpio_set_level(gpio_num_t pin, int high) {
    if (pin == 23) { assert(!high && !attached); return ESP_OK; }
    assert(!software && pin == expectedReset && panel && !duty);
    if (fail("reset")) return -1;
    if (resetSteps == 0) resetAt = nowMs;
    assert(resetSteps < 3 && high == (resetSteps != 1));
    assert(nowMs - resetAt == (resetSteps == 0 ? 0U : resetSteps == 1 ? 5U : 15U));
    ++resetSteps;
    return ESP_OK;
}
int gpio_set_direction(gpio_num_t pin, int mode) {
    assert(pin == 23 && mode == GPIO_MODE_OUTPUT);
    return fail("direction") ? -1 : ESP_OK;
}
int gpio_hold_en(gpio_num_t pin) { assert(pin == 23 && !held); held = true; return ESP_OK; }
int gpio_hold_dis(gpio_num_t pin) {
    assert(pin == 23 && held && !duty);
    if (fail("unhold")) return -1;
    held = false;
    return ESP_OK;
}
int gpio_reset_pin(gpio_num_t pin) {
    assert(!software && pin == expectedReset && !bus && !io && !panel);
    if (fail("reset_release")) return -1;
    resetSteps = 0;
    return ESP_OK;
}
int gpio_config(const gpio_config_t* c) {
    if (c->mode == GPIO_MODE_OUTPUT) {
        assert(c->pin_bit_mask == (1ULL << expectedReset) && resetSteps == 1 && !duty);
        return fail("reset_mux") ? -1 : ESP_OK;
    }
    assert(c->pin_bit_mask == (1ULL << 23) && !attached && !duty &&
           c->mode == GPIO_MODE_INPUT && c->pull_down_en == GPIO_PULLDOWN_ENABLE);
    return fail("gpio_release") ? -1 : ESP_OK;
}
static unsigned writes = 0;
#if FASTBEE_JC_V3_APP
static unsigned reports = 0, rampReports = 0, writeAttempts = 0;
static uint32_t writeDelayMs = 0;
static std::string lastReport, scanReport, rampReport;
struct LightSerial {
    template<typename... Args> void printf(const char* fmt, Args... args) {
        char line[128];
        std::snprintf(line, sizeof(line), fmt, args...);
        if (std::strstr(fmt, "JC_V3_SCAN")) {
            scanReport = line;
            return;
        }
        if (std::strstr(fmt, "JC_V3_RAMP")) {
            rampReport = line;
            ++rampReports;
            return;
        }
        lastReport = line;
        ++reports;
    }
} Serial;
uint32_t ledcRead(int pin) { assert(pin == 23 && attached); return duty == 1023 ? 1024 : duty; }
static uint32_t frequency = 0;
uint32_t ledcReadFreq(int pin) { return ledcRead(pin) ? frequency : 0; }
#endif
bool ledcAttachChannel(int pin, unsigned freq, unsigned bits, int channel) {
    assert(pin == 23 && freq == (FASTBEE_JC_V3_APP ? 19531 : 20000) && bits == 10 && channel == 0 && !attached && held);
    if (fail("attach")) return false;
#if FASTBEE_JC_V3_APP
    frequency = freq;
#endif
    attached = true;
    return true;
}
bool ledcWrite(int pin, unsigned d) {
    assert(pin == 23 && d <= 1023 && attached);
    if (d) assert(scanning && !held);
#if FASTBEE_JC_V3_APP
    ++writeAttempts;
    if (writeDelayMs) {
        assert(d && scanning);
        nowMs += writeDelayMs;
        writeDelayMs = 0;
        assert(!callbacks.on_refresh_done(&panel, nullptr, nullptr));
    }
#endif
    if (fail("duty")) return false;
    ++writes;
    duty = d;
    return true;
}
bool ledcDetach(int pin) {
    assert(pin == 23 && attached && !duty);
    if (fail("detach")) return false;
    attached = false;
    return true;
}
int esp_ldo_acquire_channel(const esp_ldo_channel_config_t* c, int** out) {
    assert(c->chan_id == 3 && c->voltage_mv == 2500 && !phy && attached && !duty);
    if (fail("phy")) return -1;
    phy = 1;
    *out = &phy;
    return ESP_OK;
}
int esp_lcd_new_dsi_bus(const esp_lcd_dsi_bus_config_t* c, int** out) {
    assert(phy && !bus && c->num_data_lanes == 2 && c->lane_bit_rate_mbps == 750);
    if (fail("bus")) return -1;
    bus = 1;
    *out = &bus;
    return ESP_OK;
}
int esp_lcd_new_panel_io_dbi(int* b, const esp_lcd_dbi_io_config_t* c, int** out) {
    assert(bus && b == &bus && !io && c->lcd_cmd_bits == 8 && c->lcd_param_bits == 8);
    if (fail("io")) return -1;
    io = 1;
    *out = &io;
    return ESP_OK;
}
int esp_lcd_new_panel_dpi(int* b, const esp_lcd_dpi_panel_config_t* c, int** out) {
    assert(bus && io && b == &bus && !panel && c->num_fbs == 1 && !c->flags.use_dma2d);
    assert(c->in_color_format == 16 && c->out_color_format == 16 && c->dpi_clock_freq_mhz == 52);
    auto& t = c->video_timing;
    assert(t.h_size == 1024 && t.v_size == 600 && t.hsync_pulse_width == 24 &&
           t.hsync_back_porch == 136 && t.hsync_front_porch == 160 &&
           t.vsync_pulse_width == 2 && t.vsync_back_porch == 21 && t.vsync_front_porch == 12);
    if (fail("panel")) return -1;
    panel = 1;
    *out = &panel;
    commands = 0;
    swSent = false;
    hashValue = 2166136261U;
    std::fill_n(buffer, nPixels, 0);
    return ESP_OK;
}
int esp_lcd_dpi_panel_get_frame_buffer(int* p, unsigned count, void** out, ...) {
    assert(p == &panel && panel && count == 1);
    if (fail("buffer")) return -1;
    *out = buffer;
    return ESP_OK;
}
int esp_lcd_panel_io_tx_param(int* p, int cmd, const void* arg, size_t len) {
    assert(p == &io && io && panel && !duty && !scanning && len <= 14);
    if (software && !swSent) {
        assert(!commands && !resetSteps && cmd == 1 && !arg && !len);
        if (fail("swreset")) return -1;
        resetAt = nowMs;
        swSent = true;
        return ESP_OK;
    }
    assert(resetSteps == (software ? 0U : 3U) && len);
    const unsigned spacing = (software ? 0U : 15U) +
                             ((software || FASTBEE_JC_V3_APP) ? (commands < 59 ? commands : 59U) : 0U);
    assert(nowMs - resetAt == (commands == 60 ? 240U : 120U) + spacing);
    if (commands == failCommand && fail("command")) return -1;
    ++commands;
    auto mix = [](uint32_t n) { hashValue = (hashValue ^ n) * 16777619U; };
    mix(cmd);
    mix(len);
    for (size_t i = 0; i < len; ++i) mix(static_cast<const uint8_t*>(arg)[i]);
    return ESP_OK;
}
#if FASTBEE_JC_V3_APP
int esp_lcd_dpi_panel_register_event_callbacks(int* p, const esp_lcd_dpi_panel_event_callbacks_t* cb, void* ctx) {
    assert(p == &panel && panel && !scanning && !callbacks.on_refresh_done && cb->on_refresh_done && !ctx);
    if (fail("scan_callback")) return -1;
    callbacks = *cb;
    return ESP_OK;
}
#endif
int esp_lcd_panel_init(int* p) {
    // Hash of vendor v8/v9 MADCTL + 60 (register, length, payload) records.
    assert(p == &panel && commands == 61 && hashValue == 0xe4724b23U);
    assert(nowMs - resetAt == (FASTBEE_JC_V3_APP ? 334U : software ? 319U : 275U));
    if (fail("scan")) return -1;
    scanning = true;
    return ESP_OK;
}
int esp_lcd_panel_del(int* p) {
    assert(p == &panel && panel && !attached && io && bus && phy);
    if (fail("panel_release")) return -1;
#if FASTBEE_JC_V3_APP
    callbacks = {};
#endif
    scanning = false;
    panel = 0;
    return ESP_OK;
}
int esp_lcd_panel_io_del(int* p) {
    assert(p == &io && io && !panel && bus && phy);
    if (fail("io_release")) return -1;
    io = 0;
    return ESP_OK;
}
int esp_lcd_del_dsi_bus(int* p) {
    assert(p == &bus && bus && !io && phy);
    if (fail("bus_release")) return -1;
    bus = 0;
    return ESP_OK;
}
int esp_ldo_release_channel(int* p) {
    assert(p == &phy && phy && !bus);
    if (fail("phy_release")) return -1;
    phy = 0;
    return ESP_OK;
}

#include "JcDisplayBackend.cpp"
#include "SpiTftDisplayBackend.cpp"
using namespace FastBee::Screen;

static DisplayConfigParams jc() {
    DisplayConfigParams c{};
    strcpy(c.backend, "dsi");
    strcpy(c.driver, "jd9165");
    strcpy(c.controlBackend, "none");
    strcpy(c.touchBackend, "gt911");
    c.width = 1024;
    c.height = 600;
    c.colorDepth = 16;
    c.bufferLines = 16;
    c.brightness = 80;
    c.backlightActiveHigh = true;
    c.rst = 5;
    c.backlight = 23;
    c.mosi = c.sclk = c.cs = c.dc = -1;
    for (auto& pin : c.rgbDataPins) pin = -1;
    c.rgbDe = c.rgbVsync = c.rgbHsync = c.rgbPclk = -1;
    c.controlSda = c.controlScl = -1;
    c.touchSda = 7;
    c.touchScl = 8;
    c.touchInt = c.touchRst = -1;
    c.touchBuzzerDurationMs = 40;
    c.i2cFrequency = 100000;
    return c;
}

static void released() {
    assert(!failure && !panel && !io && !bus && !phy && !scanning && !duty && !attached && !held && !resetSteps);
}

#if FASTBEE_JC_V3_APP
static void exerciseLateSteps() {
    auto c = jc();
    c.rst = -1;
    c.brightness = 58;
    String error;
    auto d = createDisplayBackend(c, error);
    assert(d && d->begin(c, error));
    auto scan = []() { assert(!callbacks.on_refresh_done(&panel, nullptr, nullptr)); };

    // A refresh during LEDC programming cannot qualify the next step.
    nowMs = UINT32_MAX - 20U;
    writeDelayMs = 16;
    assert(d->fill(0) && duty == 102 && !writeDelayMs);
    d->service(nowMs += 16);
    assert(duty == 102);
    scan();
    writeDelayMs = 24;
    d->service(nowMs);
    assert(duty == 178 && !writeDelayMs);
    d->service(nowMs += 16);
    assert(duty == 178);

    // A task can arrive late even when the transfer itself is fast.
    scan();
    const uint32_t oldTick = nowMs;
    nowMs += 36;
    d->service(oldTick);
    const auto third = duty;
    assert(third > 178);
    scan();
    d->service(nowMs += 15);
    assert(duty == third);
    d->service(++nowMs);
    assert(duty > third);

    // Mid-ramp user changes need a full interval too. A duplicate does not.
    nowMs += 20;
    scan();
    assert(d->setBrightness(40));
    const auto changed = duty;
    scan();
    d->service(nowMs += 15);
    assert(duty == changed && d->setBrightness(40));
    d->service(++nowMs);
    assert(duty > changed);

    // Failed writes cannot consume their own backoff while blocked.
    failure = "duty";
    writeDelayMs = 30;
    scan();
    d->service(nowMs += 16);
    assert(!failure && !writeDelayMs);
    const auto attempts = writeAttempts;
    scan();
    d->service(nowMs += 249);
    assert(writeAttempts == attempts);
    d->service(++nowMs);
    assert(writeAttempts == attempts + 1);
    assert(d->stop(error));
    released();
}

static void exerciseScanWindows() {
    auto c = jc();
    c.rst = -1;
    String error;
    auto d = createDisplayBackend(c, error);
    nowMs = UINT32_MAX - 600U;
    assert(d && d->begin(c, error));
    const auto attempts = writeAttempts;
    // Both windows have the same mean refresh rate. First hold callbacks,
    // then withhold task service while refreshes continue independently.
    for (unsigned window = 0; window < 2; ++window) {
        unsigned frames = 0;
        for (unsigned ms = 10; ms <= 15000; ms += 10) {
            nowMs += 10;
            if (window || ms < 1000 || ms >= 1050) {
                while (frames < ms * 914U / 15000U) {
                    assert(!callbacks.on_refresh_done(&panel, nullptr, nullptr));
                    ++frames;
                }
            }
            if (!window || ms <= 1000 || ms >= 1050) d->service(nowMs);
        }
        assert(scanReport.find("ms=15000 frames=914 sleep=0 pixels=0 ") != std::string::npos);
        assert(scanReport.find(window ? "taskGapMs=50 flatMs=10\n" : "taskGapMs=10 flatMs=50\n") != std::string::npos);
        assert(writeAttempts == attempts);
    }
    assert(d->stop(error));
    released();
}

static void exerciseRampRecovery() {
    auto c = jc();
    c.rst = -1;
    c.brightness = 58;
    String error;
    auto d = createDisplayBackend(c, error);
    assert(d && d->begin(c, error) && !duty && !rampReports);
    auto scan = [&](uint32_t ms) {
        assert(!callbacks.on_refresh_done(&panel, nullptr, nullptr));
        d->service(nowMs += ms);
    };
    auto finish = [&](unsigned step) {
        for (; step < 8; ++step) {
            const auto previous = duty;
            scan(16);
            assert(duty > previous && duty <= 636);
        }
        assert(duty == 636);
    };

    // A missing refresh must never be bypassed by elapsed time or a stale timestamp.
    nowMs = UINT32_MAX - 500U;
    assert(d->fill(0) && duty == 102);
    const auto initial = writeAttempts;
    d->service(nowMs - 1U);
    d->service(nowMs += 999U);
    assert(!rampReports);
    d->service(++nowMs);
    assert(rampReports == 1 && rampReport ==
           "JC_V3_RAMP state=scan step=1 failures=0 level=58 duty=102 target=102\n");
    d->service(nowMs += 14999U);
    assert(rampReports == 1);
    d->service(++nowMs);
    assert(rampReports == 2 && duty == 102 && writeAttempts == initial);
    finish(1);
    d->service(nowMs += 49U);
    assert(rampReports == 2);
    d->service(++nowMs);
    assert(rampReports == 3 && rampReport ==
           "JC_V3_RAMP state=recovered step=8 failures=0 level=58 duty=636 target=636\n");

    // A callback permits one step only. Repeated write failures retain the last
    // successful duty, even when the first retry crosses the millisecond wrap.
    assert(d->setSleep(true) && !duty);
    nowMs = UINT32_MAX - 100U;
    assert(d->setSleep(false) && duty == 102);
    failure = "duty";
    scan(16);
    assert(!failure && duty == 102 && rampReports == 4 && rampReport ==
           "JC_V3_RAMP state=write step=1 failures=1 level=58 duty=102 target=102\n");
    for (uint32_t delayMs : {250U, 500U, 1000U, 1000U}) {
        const auto attempts = writeAttempts;
        failure = "duty";
        scan(delayMs - 1U);
        assert(failure && writeAttempts == attempts);
        scan(1);
        assert(!failure && writeAttempts == attempts + 1 && duty == 102 && rampReports == 4);
    }
    scan(999);
    assert(duty == 102);
    scan(1);
    assert(duty == 178);
    finish(2);
    duty = 500;
    d->service(nowMs += 50U);
    assert(rampReports == 4 && lastReport.find("sleep=0 ok=0") != std::string::npos);
    assert(d->setBrightness(58) && duty == 636);
    d->service(nowMs += 50U);
    assert(rampReports == 5 && rampReport ==
           "JC_V3_RAMP state=recovered step=8 failures=5 level=58 duty=636 target=636\n");

    // Fault state must not delay blanking or leak to a later wake or owner.
    for (bool stop : {false, true}) {
        assert(d->setSleep(true) && d->setSleep(false));
        failure = "duty";
        scan(16);
        assert(!failure && duty == 102);
        const auto warnings = rampReports;
        if (stop) {
            assert(d->stop(error) && !duty && d->begin(c, error) && d->fill(0));
        } else {
            assert(d->setSleep(true) && !duty && d->setSleep(false));
        }
        finish(1);
        d->service(nowMs += 50U);
        assert(rampReports == warnings && lastReport.find("sleep=0 ok=1") != std::string::npos);
    }
    assert(d->stop(error));
    released();
}
#endif

static void exercisePixels(unsigned rotation) {
    auto c = jc();
    if (software || FASTBEE_JC_V3_APP) c.rst = -1;
    c.rotation = rotation;
    String error;
    auto d = createDisplayBackend(c, error);
    assert(d && d->begin(c, error) && d->ready() && !duty);
    const auto caps = d->capabilities();
    assert(caps.width == (rotation & 1 ? 600 : 1024) && caps.height == (rotation & 1 ? 1024 : 600));
    assert(caps.colorDepth == 16 && caps.partialFlush && caps.sleep && caps.brightnessContinuous && !caps.buzzer);
    assert(!d->setBuzzer(true) && d->setBrightness(100) && !duty);
    uint16_t pixels[] = {1, 2, 3, 4, 5, 6};
    assert(!d->pushPixels(0, 0, 2, 3, nullptr, 6));
    assert(!d->pushPixels(0, 0, 2, 3, pixels, 5));
    assert(!d->pushPixels(65535, 0, 2, 3, pixels, 6));
    assert(!d->pushPixels(0, caps.height - 2, 2, 3, pixels, 6));
    assert(!d->pushPixels(0, 0, 0, 3, pixels, 6));
    // Compare every physical pixel to the inverse GT911 coordinates.
    std::vector<uint16_t> stripe(caps.width * 16);
    syncedBytes = 0;
    for (unsigned y = 0; y < caps.height; y += 16) {
        unsigned rows = std::min(16U, caps.height - y);
        for (unsigned i = 0; i < caps.width * rows; ++i)
            stripe[i] = static_cast<uint16_t>((y + i / caps.width) * 47 + i % caps.width);
        assert(!duty);
        if (y + rows == caps.height) {
            failure = "sync";
            assert(!d->pushPixels(0, y, caps.width, rows, stripe.data(), stripe.size()) && !duty);
        }
        assert(d->pushPixels(0, y, caps.width, rows, stripe.data(), stripe.size()));
    }
    assert(syncedBytes == sizeof(buffer) && duty > 0 && duty < 1023);
#if FASTBEE_JC_V3_APP
    assert(duty == 102 && callbacks.on_refresh_done);
#endif
    for (unsigned y = 0; y < 600; ++y) {
        for (unsigned x = 0; x < 1024; ++x) {
            const unsigned lx[] = {x, y, 1023 - x, 599 - y};
            const unsigned ly[] = {y, 1023 - x, 599 - y, x};
            assert(buffer[y * 1024 + x] == uint16_t(ly[rotation] * 47 + lx[rotation]));
        }
    }
    for (unsigned i = 0; i < 8; ++i) {
#if FASTBEE_JC_V3_APP
        assert(!callbacks.on_refresh_done(&panel, nullptr, nullptr));
#endif
        d->service(nowMs += 16);
    }
    assert(duty == 1023 && d->fill(0x4321));
#if FASTBEE_JC_V3_APP
    const auto steady = writes;
    d->service(nowMs += 60);
    assert(lastReport.find("hz=19531 level=100 duty=1024 target=1024") != std::string::npos);
    const auto count = reports;
    for (int i = 0; i < 100; ++i) {
        assert(d->setBrightness(100));
        d->service(nowMs += 16);
    }
    assert(reports == count && writes == steady);
    for (unsigned i = 0; i < 906; ++i) assert(!callbacks.on_refresh_done(&panel, nullptr, nullptr));
    duty = 500;
    d->service(nowMs += 15000);
    assert(scanReport.find("frames=914 sleep=0") != std::string::npos);
    assert(scanReport.find("pixels=1228800 taskGapMs=") != std::string::npos);
    assert(lastReport.find("sleep=0 ok=0") != std::string::npos);
    assert(d->setBrightness(100) && duty == 1023 && writes == steady + 1);
    failure = "duty";
    assert(!d->setBrightness(55) && duty == 1023);
    assert(d->setBrightness(55) && duty == 609 && writes == steady + 2);
    assert(d->setBrightness(55) && writes == steady + 2);
    for (unsigned level = 0; level <= 100; ++level) {
        assert(d->setBrightness(level));
        assert(duty == ((1000U + 90U * level) * 1023U + 5000U) / 10000U);
    }
    assert(d->setBrightness(54) && duty == 599);
    const auto beforeChangeReport = reports;
    d->service(nowMs - 1U);
    d->service(nowMs += 49U);
    assert(reports == beforeChangeReport);
    d->service(++nowMs);
    assert(reports == beforeChangeReport + 1 && lastReport.find("level=54 duty=599") != std::string::npos);
    assert(d->setSleep(true) && !duty);
    failure = "duty";
    assert(!d->setSleep(false) && !duty);
    d->service(nowMs += 15000);
    assert(scanReport.find("frames=0 sleep=1 pixels=0 taskGapMs=") != std::string::npos);
    assert(d->setSleep(false) && duty == 102);
    for (unsigned step = 1; step < 8; ++step) {
        const auto previous = duty;
        d->service(nowMs += 20);
        assert(duty == previous);
        assert(!callbacks.on_refresh_done(&panel, nullptr, nullptr));
        d->service(nowMs += 16);
        assert(duty > previous && duty <= 599);
    }
    assert(duty == 599);
#endif
    assert(std::all_of(buffer, buffer + nPixels, [](uint16_t p) { return p == 0x4321; }));
    syncedBytes = 0;
    assert(d->pushPixels(caps.width - 2, caps.height - 3, 2, 3, pixels, 6));
    assert(syncedBytes == 12 && std::count(buffer, buffer + nPixels, 0x4321) == int(nPixels - 6));
    assert(d->setSleep(true) && !duty && d->setBrightness(0) && !duty);
#if FASTBEE_JC_V3_APP
    d->service(nowMs += 60);
    assert(lastReport.find("hz=0 level=0 duty=0 target=0") != std::string::npos);
    assert(lastReport.find("sleep=1 ok=1") != std::string::npos);
#endif
    assert(!d->fill(0) && !d->pushPixels(0, 0, 2, 3, pixels, 6) && syncedBytes == 12);
    assert(d->setSleep(false) && duty == 102);
#if FASTBEE_JC_V3_APP
    for (int i = 0; i < 7; ++i) {
        assert(!callbacks.on_refresh_done(&panel, nullptr, nullptr));
        d->service(nowMs - 1);
        if (!i) assert(duty == 102);
        d->service(nowMs += 16);
    }
    d->service(nowMs += 60);
    assert(lastReport.find("hz=19531 level=0 duty=102 target=102") != std::string::npos);
    assert(lastReport.find("sleep=0 ok=1") != std::string::npos);
    d->service(nowMs += 15000);
    assert(scanReport.find("pixels=6 taskGapMs=") != std::string::npos);
    d->service(nowMs += 15000);
    assert(scanReport.find("pixels=0 taskGapMs=") != std::string::npos);
    // A steady backlight still reports after 2^31 ms and across millis() wrap.
    const auto idleWrites = writes;
    const auto idleReports = reports;
    for (unsigned i = 1; i <= 4; ++i) {
        d->service(nowMs += 0x40000000U);
        assert(reports == idleReports + i && writes == idleWrites && duty == 102);
        d->service(nowMs - 1U);
        d->service(nowMs + 14999U);
        assert(reports == idleReports + i);
    }
    d->service(nowMs += 15000U);
    assert(reports == idleReports + 5 && writes == idleWrites);
#endif
    assert(d->stop(error) && !d->ready() && d->stop(error));
    released();
}

int main() {
    auto c = jc();
    if (FASTBEE_JC_V3_APP) c.rst = -1;
    String error;
    auto invalid = c;
    invalid.rst = 33;
    assert(!createDisplayBackend(invalid, error));
    invalid = c;
    strcpy(invalid.driver, "ek79007");
    assert(!createDisplayBackend(invalid, error));
    auto d = createDisplayBackend(c, error);
    assert(d && !d->begin(invalid, error));
    --largest;
    assert(!d->begin(c, error) && error == "SCREEN_JC_DMA_PSRAM_LOW");
    ++largest;
    foreign = true;
    assert(!d->begin(c, error) && error == "SCREEN_JC_PIN_OR_LEDC_BUSY");
    foreign = false;
    released();
    resetBusy = true;
    assert(!d->begin(c, error) && error == "SCREEN_JC_PIN_OR_LEDC_BUSY");
    resetBusy = false;
    released();
    for (auto stage : {"direction", "attach", "duty", "unhold", "phy", "bus", "io",
                       "panel", "buffer", "reset", "reset_mux", "scan"}) {
        failure = stage;
        assert(!d->begin(c, error) && !error.empty() && !d->ready());
        released();
    }
#if FASTBEE_JC_V3_APP
    failure = "scan_callback";
    assert(!d->begin(c, error) && error == "SCREEN_JC_SCAN_CALLBACK_FAILED");
    released();
#endif
    auto other = createDisplayBackend(c, error);
    // Every failed register transfer, including Sleep Out and Display On,
    // must abort before scanout and allow a fresh owner to replay from MADCTL.
    for (failCommand = 0; failCommand < 61; ++failCommand) {
        failure = "command";
        assert(!d->begin(c, error) && error == "SCREEN_JC_COMMAND_FAILED");
        assert(commands == failCommand && !d->ready() && !d->fill(1));
        released();
        assert(other->begin(c, error) && !duty && commands == 61 && other->stop(error));
        released();
    }
    for (auto stage : {"detach", "gpio_release", "panel_release", "io_release",
                       "bus_release", "reset_release", "phy_release"}) {
        assert(d->begin(c, error) && d->fill(0x1234));
        assert(!other->begin(c, error) && error == "SCREEN_JC_DSI_BUSY");
        failure = stage;
        assert(!d->stop(error) && !error.empty() && !d->ready() && !duty);
        FastBee::BacklightResourceSnapshot state;
        d->snapshotBacklightResource(state);
        assert(state.available && state.retained == state.cleanupFailed);
        assert(state.retained == (!strcmp(stage, "detach") || !strcmp(stage, "gpio_release")));
        assert(!other->begin(c, error) && !d->begin(c, error));
        assert(d->stop(error) && error.empty());
        released();
    }
    nowMs = UINT32_MAX - 280U;
#if FASTBEE_JC_V3_APP
    exercisePixels(0);
    assert(!d->holdBootBacklight(true));
    assert(d->begin(c, error) && d->holdBootBacklight(true));
    const auto beforeBoot = writes;
    assert(d->fill(0x4321) && d->setBrightness(54));
    for (int i = 0; i < 200; ++i) d->service(nowMs += 20);
    assert(!duty && writes == beforeBoot);
    duty = 1;
    assert(!d->holdBootBacklight(false));
    duty = 0;
    assert(d->holdBootBacklight(false) && !duty);
    std::vector<uint16_t> row(1024);
    assert(d->pushPixels(0, 599, 1024, 1, row.data(), row.size()) && !duty);
    failure = "sync";
    assert(!d->fill(0x1111) && !duty);
    assert(d->fill(0x1111) && duty == 102 && !d->holdBootBacklight(true));
    for (int i = 0; i < 7; ++i) {
        assert(!callbacks.on_refresh_done(&panel, nullptr, nullptr));
        d->service(nowMs - 1);
        if (!i) assert(duty == 102);
        d->service(nowMs += 16);
    }
    assert(duty == 599 && d->stop(error));
    assert(d->begin(c, error) && d->holdBootBacklight(true) && d->fill(0) && !duty);
    assert(d->stop(error) && d->begin(c, error) && d->fill(0) && duty == 102);
    assert(d->stop(error));
    released();
    exerciseRampRecovery();
    exerciseLateSteps();
    exerciseScanWindows();
    for (int pin : {0, 5}) {
        c.rst = pin;
        assert(!d->begin(c, error) && error == "SCREEN_JC_PROFILE_MISMATCH");
        released();
    }
    std::puts("JC V3: board reset 0, conflicts, cleanup and command order passed");
#else
    for (unsigned r = 0; r < 4; ++r) exercisePixels(r);
    software = true;
    c.rst = 0;
    assert(!createDisplayBackend(c, error));
    c.rst = -1;
    failure = "swreset";
    assert(!d->begin(c, error) && error == "SCREEN_JC_SWRESET_FAILED" && !commands);
    released();
    nowMs = UINT32_MAX - 80U;
    for (unsigned r = 0; r < 4; ++r) exercisePixels(r);
    std::puts("JC display: 4 rotations, lifecycle and faults passed");
#endif
}
