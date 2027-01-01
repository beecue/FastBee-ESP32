// JC1060P470C_I_W_Y New Panel only. The profile is an opt-in P4 experiment.
#if FASTBEE_JC_P4_DISPLAY
#include "screen/ScreenBackend.h"
#include "core/FeatureFlags.h"

#if FASTBEE_ENABLE_SCREEN_UI && defined(ARDUINO_ARCH_ESP32)
#if !CHIP_IS_ESP32P4
#error "FASTBEE_JC_P4_DISPLAY requires ESP32-P4"
#endif

#include "JcJd9165Init.h"
#if FASTBEE_JC_V3_APP
#include "screen/JcV3Panel.h"
#endif
#include <algorithm>
#include <atomic>
#include <cstring>
#include <new>
#include <driver/gpio.h>
#include <esp32-hal-periman.h>
#include <esp_cache.h>
#include <esp_heap_caps.h>
#include <esp_lcd_mipi_dsi.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_ldo_regulator.h>

namespace FastBee::Screen {
namespace {

constexpr uint16_t kWidth = 1024, kHeight = 600;
constexpr size_t kPixels = size_t(kWidth) * kHeight;
#if FASTBEE_JC_V3_APP
constexpr gpio_num_t kReset = static_cast<gpio_num_t>(kJcV3LcdReset);
constexpr uint32_t kPwmHz = kJcV3BacklightHz;
#else
constexpr gpio_num_t kReset = GPIO_NUM_5;
constexpr uint32_t kPwmHz = 20000;
#endif
constexpr gpio_num_t kLight = GPIO_NUM_23;
// IDF 5.5 does not arbitrate its single fixed DSI bus. Recreating the bus
// while teardown is pending would reset a DMA engine still using its buffer.
std::atomic<uint32_t> dsiOwner{0};
#if FASTBEE_JC_V3_APP
// The single DSI owner is exclusive. Keep ISR state independent of the
// dynamically allocated backend, including during teardown.
static_assert(std::atomic<uint32_t>::is_always_lock_free);
std::atomic<uint32_t> scanFrames{0};
bool IRAM_ATTR countRefresh(esp_lcd_panel_handle_t, esp_lcd_dpi_panel_event_data_t*, void*) {
    scanFrames.fetch_add(1, std::memory_order_relaxed);
    return false;
}
#endif

bool pinsAvailable(uint8_t channel, bool softwareReset) {
    if ((!softwareReset && perimanGetPinBusType(kReset) != ESP32_BUS_TYPE_INIT) ||
        perimanGetPinBusType(kLight) != ESP32_BUS_TYPE_INIT) return false;
    // ledcAttachChannel otherwise silently joins an existing PWM channel.
    for (uint8_t pin = 0; pin < SOC_GPIO_PIN_COUNT; ++pin) {
        if (perimanPinIsValid(pin) && perimanGetPinBusType(pin) == ESP32_BUS_TYPE_LEDC &&
            perimanGetPinBusNum(pin) == channel) return false;
    }
    return true;
}

class JcDisplayBackend final : public IDisplayBackend {
public:
    ~JcDisplayBackend() override { end(); }

    bool begin(const DisplayConfigParams& config, String& error) override {
#if FASTBEE_JC_V3_APP
        if (!config.matchesJcV3()) {
#else
        if (!config.matchesJcBoard()) {
#endif
            error = "SCREEN_JC_PROFILE_MISMATCH";
            return false;
        }
        // IDF applies DMA alignment when allocating a PSRAM buffer. Heap
        // queries match region flags directly, without that conversion.
        if (heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) <
            kPixels * sizeof(uint16_t)) {
            error = "SCREEN_JC_DMA_PSRAM_LOW";
            return false;
        }
        uint32_t expected = 0;
        if (!dsiOwner.compare_exchange_strong(expected, 1U)) {
            error = "SCREEN_JC_DSI_BUSY";
            return false;
        }
        _owned = true;
        _channel = config.backlightChannel;
        _rotation = config.rotation;
        _brightness = config.brightness;
        _rows = 0;
        _ramp = 0;
        _sleeping = false;
#if FASTBEE_JC_V3_APP
        _lightWrites = 0;
        _scanPixels = 0;
        _bootDark = false;
        _rampFault = {};
#endif
        if (const char* failure = initialize(config.rst == -1 && !FASTBEE_JC_V3_APP)) {
            String cleanup;
            error = failure;
            if (!stop(cleanup)) {
                error += " / ";
                error += cleanup;
            }
            return false;
        }
        _ready = true;
        error = "";
        return true;
    }

    bool stop(String& error) override {
        error = "";
        if (!_owned) return true;
        _ready = false;
        // Retain every failed stage and its dependencies for ScreenDevice's
        // next stop attempt. A failed cleanup must not start another owner.
        if (_lightPin && !releaseLight()) {
            _lightFault = true;
            error = "SCREEN_JC_BACKLIGHT_RELEASE_FAILED";
            return false;
        }
        _lightFault = false;
        if (_panel && esp_lcd_panel_del(_panel) != ESP_OK) {
            error = "SCREEN_JC_PANEL_RELEASE_FAILED";
            return false;
        }
        _frame = nullptr;
        _panel = nullptr;
        if (_io && esp_lcd_panel_io_del(_io) != ESP_OK) {
            error = "SCREEN_JC_DBI_RELEASE_FAILED";
            return false;
        }
        _io = nullptr;
        if (_bus && esp_lcd_del_dsi_bus(_bus) != ESP_OK) {
            error = "SCREEN_JC_DSI_RELEASE_FAILED";
            return false;
        }
        _bus = nullptr;
        if (_resetPin && (perimanGetPinBusType(kReset) != ESP32_BUS_TYPE_INIT ||
                          gpio_reset_pin(kReset) != ESP_OK)) {
            error = "SCREEN_JC_RESET_RELEASE_FAILED";
            return false;
        }
        _resetPin = false;
        if (_phy && esp_ldo_release_channel(_phy) != ESP_OK) {
            error = "SCREEN_JC_PHY_RELEASE_FAILED";
            return false;
        }
        _phy = nullptr;
        _owned = false;
        dsiOwner.store(0);
        return true;
    }

    void end() override {
        String ignored;
        stop(ignored);
    }

    bool ready() const override { return _ready; }
    DisplayCapabilities capabilities() const override {
        DisplayCapabilities caps;
        caps.width = (_rotation & 1) ? kHeight : kWidth;
        caps.height = (_rotation & 1) ? kWidth : kHeight;
        caps.brightness = caps.brightnessContinuous = true;
        return caps;
    }

    void snapshotBacklightResource(BacklightResourceSnapshot& result) const override {
        result = {};
        result.available = true;
        result.retained = _lightPin;
        result.cleanupFailed = _lightFault;
        if (_lightPin) {
            result.pin = kLight;
            result.channel = _channel;
        }
    }

    bool setBuzzer(bool) override { return false; }

    bool setBrightness(uint8_t percent) override {
        if (!_ready) return false;
        percent = normalizeBrightnessPercent(percent);
#if FASTBEE_JC_V3_APP
        const uint32_t writes = _lightWrites;
#endif
        if (!_sleeping && _ramp && !writeLight(percent, _ramp)) return false;
#if FASTBEE_JC_V3_APP
        // An actual change during wake starts a new dwell interval. Repeated
        // requests for the same duty must not keep postponing the next step.
        if (_lightWrites != writes && _ramp < kSteps) markStep();
#endif
        _brightness = percent;
        return true;
    }

#if FASTBEE_JC_V3_APP
    bool holdBootBacklight(bool hold) override {
        if (!_ready || _sleeping || _ramp || !ownsLight() || ledcRead(kLight) != 0) return false;
        _bootDark = hold;
        // Discard stripe coverage from the boot page. Only a complete new
        // frame after handoff may start the ramp, even on the offline path.
        _rows = 0;
        return true;
    }
#endif

    bool setSleep(bool sleeping) override {
        if (!_ready) return false;
        if (_sleeping == sleeping) return true;
        // Like RGB, blank the panel while preserving scanout and its image.
#if FASTBEE_JC_V3_APP
        // A completed image is required on wake just as at cold start.
        const bool restart = !sleeping && _ramp;
        if (!writeLight(_brightness, restart ? 1 : 0)) return false;
        _rampFault = {};
        if (restart) {
            _ramp = 1;
            markStep();
        }
#else
        if (!writeLight(_brightness, sleeping ? 0 : _ramp)) return false;
#endif
        _sleeping = sleeping;
        return true;
    }

    void service(uint32_t now) override {
#if FASTBEE_JC_V3_APP
        if (!_ready) return;
        // Sample the existing ISR counter in the screen task. A long time
        // between services and repeated observations of the same count are
        // different signals. Neither measures physical light output.
        const uint32_t sample = millis();
        const uint32_t frames = scanFrames.load(std::memory_order_relaxed);
        _window.taskGapMs = std::max(_window.taskGapMs, sample - _window.lastService);
        _window.lastService = sample;
        if (frames != _window.frames) {
            _window.frames = frames;
            _window.lastChange = sample;
        } else {
            _window.flatMs = std::max(_window.flatMs, sample - _window.lastChange);
        }
        const uint32_t elapsed = sample - _lastScanMs;
        if (elapsed >= 15000U && elapsed < 0x80000000U) {
            Serial.printf("JC_V3_SCAN ms=%u frames=%u sleep=%u pixels=%u taskGapMs=%u flatMs=%u\n",
                          unsigned(elapsed), unsigned(frames - _lastScanFrames), unsigned(_sleeping),
                          unsigned(_scanPixels), unsigned(_window.taskGapMs), unsigned(_window.flatMs));
            _scanPixels = 0;
            _lastScanFrames = frames;
            _lastScanMs = sample;
            _window = {sample, sample, frames, 0, 0};
        }
        // After settling, a constant duty can outlive the clock's half-range.
        // Reject stale timestamps relative to the most recent report instead.
        const uint32_t lightElapsed = now - (_lightChanged ? _lastLightWrite : _lastLightReport);
        if (_ready && (_sleeping || _ramp == kSteps) &&
            lightElapsed < 0x80000000U && lightElapsed >= (_lightChanged ? 50U : 15000U)) {
            _lastLightReport = now;
            _lightChanged = false;
            const bool owned = ownsLight();
            const uint32_t actual = owned ? ledcRead(kLight) : 0;
            // Arduino reports zero frequency at zero duty.
            const uint32_t hz = owned ? ledcReadFreq(kLight) : 0;
            const bool match = owned && actual == _targetDuty &&
                (_sleeping ? actual == 0 : actual > 0 && hz == kPwmHz);
            Serial.printf("JC_V3_LIGHT hz=%u level=%u duty=%u target=%u writes=%u sleep=%u ok=%u\n",
                          unsigned(hz), unsigned(_brightness), unsigned(actual), unsigned(_targetDuty),
                          unsigned(_lightWrites), unsigned(_sleeping), unsigned(match));
            // Only a settled, matching controller readback confirms recovery.
            if (_rampFault.reported && !_sleeping && match) {
                reportRamp(now, "recovered");
                _rampFault = {};
            }
        }
#endif
        if (!_ready || _sleeping || !_ramp || _ramp >= kSteps || now - _lastStep < 16U) return;
#if FASTBEE_JC_V3_APP
        // A service timestamp can predate the transfer that started the ramp.
        // Advance at most once per completed scan, including on touch wake.
        const uint32_t age = now - _lastStep;
        if (age >= 0x80000000U) return;
        if (frames == _stepFrame) {
            if (age >= 1000U) {
                reportRamp(now, "scan");
                // Keep the elapsed time valid even during a prolonged stall.
                // Any previous write backoff has already elapsed.
                _lastStep = now - 1000U;
            }
            return;
        }
        if (age < _rampFault.retryMs) return;
#else
        _lastStep = now;
#endif
        const bool advanced = writeLight(_brightness, _ramp + 1);
        if (advanced) ++_ramp;
#if FASTBEE_JC_V3_APP
        markStep();
        if (advanced) {
            _rampFault.retryMs = 0;
        } else {
            // Retry the same step at 250, 500, then 1000 ms while scans continue.
            // Explicit sleep and teardown must always be able to blank immediately.
            if (_rampFault.failures != UINT32_MAX) ++_rampFault.failures;
            _rampFault.retryMs = _rampFault.retryMs ?
                std::min<uint32_t>(1000U, 2U * _rampFault.retryMs) : 250U;
            reportRamp(_lastStep, "write");
        }
#endif
    }

    bool pushPixels(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                    const uint16_t* pixels, size_t count) override {
        const auto caps = capabilities();
        if (!_ready || _sleeping || !pixels || !w || !h || x + w > caps.width ||
            y + h > caps.height || count < size_t(w) * h) return false;

        // Inverse of Gt911TouchBackend::transform. Write the DMA-owned frame
        // in native scanline order. No transpose buffer or queued stripe.
        const bool portrait = _rotation & 1;
        const uint16_t left = _rotation == 1 ? kWidth - y - h :
                              _rotation == 2 ? kWidth - x - w : portrait ? y : x;
        const uint16_t top = _rotation == 2 ? kHeight - y - h :
                             _rotation == 3 ? kHeight - x - w : portrait ? x : y;
        const uint16_t rows = portrait ? w : h;
        const uint16_t cols = portrait ? h : w;
        uint16_t* first = _frame + size_t(top) * kWidth + left;
        for (uint16_t row = 0; row < rows; ++row) {
            uint16_t* dst = first + size_t(row) * kWidth;
            switch (_rotation) {
                case 0:
                    std::memcpy(dst, pixels + size_t(row) * w, w * sizeof(uint16_t));
                    break;
                case 1:
                    for (unsigned i = 0; i < cols; ++i) dst[i] = pixels[(h - 1U - i) * w + row];
                    break;
                case 2:
                    std::reverse_copy(pixels + (h - 1U - row) * w, pixels + (h - row) * w, dst);
                    break;
                case 3:
                    for (unsigned i = 0; i < cols; ++i) dst[i] = pixels[i * w + w - 1U - row];
                    break;
            }
            if (cols != kWidth && !syncRange(dst, cols)) return false;
        }
        if (cols == kWidth && !syncRange(first, size_t(rows) * cols)) return false;
#if FASTBEE_JC_V3_APP
        _scanPixels += uint32_t(w) * h;
#endif
        if (x == 0 && w == caps.width && y <= _rows) return completeThrough(y + h, caps.height);
        return true;
    }

    bool fill(uint16_t color) override {
        if (!_ready || _sleeping) return false;
        std::fill_n(_frame, kPixels, color);
        const auto height = capabilities().height;
        if (!syncRange(_frame, kPixels)) return false;
#if FASTBEE_JC_V3_APP
        _scanPixels += kPixels;
#endif
        return completeThrough(height, height);
    }

private:
    static constexpr uint8_t kSteps = 8;

#if FASTBEE_JC_V3_APP
    // The task timestamp and the last completed scan can both predate the
    // LEDC transfer. Start dwell/backoff only after the attempt returns.
    void markStep() {
        _stepFrame = scanFrames.load(std::memory_order_relaxed);
        _lastStep = millis();
    }

    void reportRamp(uint32_t now, const char* state) {
        // A stalled ramp never reaches the normal steady-state LIGHT report.
        if (_ramp < kSteps && _rampFault.reported && now - _rampFault.lastReport < 15000U) return;
        _rampFault.reported = true;
        _rampFault.lastReport = now;
        const uint32_t duty = ownsLight() ? ledcRead(kLight) : 0;
        Serial.printf("JC_V3_RAMP state=%s step=%u failures=%u level=%u duty=%u target=%u\n",
                      state, unsigned(_ramp), unsigned(_rampFault.failures), unsigned(_brightness),
                      unsigned(duty), unsigned(_targetDuty));
    }
#endif

    static bool syncRange(uint16_t* start, size_t pixels) {
        return esp_cache_msync(start, pixels * sizeof(uint16_t),
            ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED) == ESP_OK;
    }

    bool ownsLight() const {
        return _attached && perimanGetPinBusType(kLight) == ESP32_BUS_TYPE_LEDC &&
               perimanGetPinBusNum(kLight) == _channel;
    }

    bool writeLight(uint8_t percent, unsigned step) {
        if (!ownsLight()) return false;
        const uint32_t duty = (MIN_VISIBLE_BRIGHTNESS_PERCENT * 100U +
            percent * (100U - MIN_VISIBLE_BRIGHTNESS_PERCENT)) * 1023U;
#if FASTBEE_JC_V3_APP
        // Use the same visible floor for the first frame and touch wake.
        constexpr uint32_t floorDuty = (MIN_VISIBLE_BRIGHTNESS_PERCENT * 1023U + 50U) / 100U;
        const uint32_t full = (duty + 5000U) / 10000U;
        const uint32_t requested = !step ? 0U :
            floorDuty + ((full - floorDuty) * (step - 1U) + (kSteps - 1U) / 2U) / (kSteps - 1U);
        // Arduino maps full brightness to a constant high output (1024 ticks).
        const uint32_t target = requested == 1023U ? 1024U : requested;
        if (target && target == _targetDuty && ledcRead(kLight) == target) return true;
        if (!ledcWrite(kLight, requested)) return false;
        _targetDuty = target;
        _lastLightWrite = millis();
        _lightChanged = true;
        ++_lightWrites;
        return true;
#else
        const uint32_t requested = (duty * step + 5000U * kSteps) / (10000U * kSteps);
        return ledcWrite(kLight, requested);
#endif
    }

    bool completeThrough(uint16_t rows, uint16_t total) {
        // The renderer submits full-width stripes in ascending order. Gaps
        // and failed cache writes must never expose an incomplete first page.
        if (!_ramp && rows == total) {
#if FASTBEE_JC_V3_APP
            if (_bootDark) return true;
#endif
            if (!writeLight(_brightness, 1)) return false;
            _ramp = 1;
#if FASTBEE_JC_V3_APP
            markStep();
#else
            _lastStep = millis();
#endif
        }
        _rows = std::max(_rows, rows);
        return true;
    }

    bool releaseLight() {
        if (_attached) {
            if (!writeLight(0, 0) || !ledcDetach(kLight)) return false;
            _attached = false;
        }
        gpio_config_t inactive{};
        inactive.pin_bit_mask = 1ULL << kLight;
        inactive.mode = GPIO_MODE_INPUT;
        inactive.pull_down_en = GPIO_PULLDOWN_ENABLE;
        if (perimanGetPinBusType(kLight) != ESP32_BUS_TYPE_INIT || gpio_config(&inactive) != ESP_OK ||
            (_held && gpio_hold_dis(kLight) != ESP_OK)) return false;
        _held = _lightPin = false;
        return true;
    }

    const char* initialize(bool softwareReset) {
        if (!pinsAvailable(_channel, softwareReset)) return "SCREEN_JC_PIN_OR_LEDC_BUSY";
        // The Arduino core can inherit a previous channel's duty during
        // attach. Hold the pad low until the new PWM is explicitly blanked.
        _lightPin = true;
        if (gpio_set_level(kLight, 0) != ESP_OK || gpio_set_direction(kLight, GPIO_MODE_OUTPUT) != ESP_OK ||
            gpio_hold_en(kLight) != ESP_OK) return "SCREEN_JC_BACKLIGHT_HOLD_FAILED";
        _held = true;
        _attached = ledcAttachChannel(kLight, kPwmHz, 10, _channel);
        if (!writeLight(0, 0) || gpio_hold_dis(kLight) != ESP_OK) return "SCREEN_JC_BACKLIGHT_INIT_FAILED";
        _held = false;

        // Non-adjustable IDF leases share only identical voltages. Releasing
        // this reference leaves the PHY powered for any other valid holder.
        esp_ldo_channel_config_t phy{};
        phy.chan_id = 3;
        phy.voltage_mv = 2500;
        if (esp_ldo_acquire_channel(&phy, &_phy) != ESP_OK) return "SCREEN_JC_PHY_UNAVAILABLE";
        esp_lcd_dsi_bus_config_t bus{};
        bus.num_data_lanes = 2;
        bus.lane_bit_rate_mbps = 750;
        if (esp_lcd_new_dsi_bus(&bus, &_bus) != ESP_OK) return "SCREEN_JC_DSI_INIT_FAILED";
        esp_lcd_dbi_io_config_t io{};
        io.lcd_cmd_bits = io.lcd_param_bits = 8;
        if (esp_lcd_new_panel_io_dbi(_bus, &io, &_io) != ESP_OK) return "SCREEN_JC_DBI_INIT_FAILED";

        esp_lcd_dpi_panel_config_t dpi{};
        dpi.dpi_clock_freq_mhz = 52;
        dpi.in_color_format = dpi.out_color_format = LCD_COLOR_FMT_RGB565;
        dpi.num_fbs = 1;
        dpi.flags.use_dma2d = false;
        auto& timing = dpi.video_timing;
        timing.h_size = kWidth;
        timing.v_size = kHeight;
        timing.hsync_pulse_width = 24;
        timing.hsync_back_porch = 136;
        timing.hsync_front_porch = 160;
        timing.vsync_pulse_width = 2;
        timing.vsync_back_porch = 21;
        timing.vsync_front_porch = 12;
        if (esp_lcd_new_panel_dpi(_bus, &dpi, &_panel) != ESP_OK) return "SCREEN_JC_DPI_INIT_FAILED";
        void* frame = nullptr;
        if (esp_lcd_dpi_panel_get_frame_buffer(_panel, 1, &frame, static_cast<void**>(nullptr)) != ESP_OK ||
            !frame) return "SCREEN_JC_FRAME_UNAVAILABLE";
        _frame = static_cast<uint16_t*>(frame);

        // Hardware and software reset are mutually exclusive. Never try
        // another GPIO or replay a command after a partial transfer.
        if (softwareReset) {
            if (esp_lcd_panel_io_tx_param(_io, 0x01, nullptr, 0) != ESP_OK)
                return "SCREEN_JC_SWRESET_FAILED";
        } else {
            _resetPin = true;
            gpio_config_t reset{};
            reset.pin_bit_mask = 1ULL << kReset;
            reset.mode = GPIO_MODE_OUTPUT;
            if (gpio_set_level(kReset, 1) != ESP_OK || gpio_config(&reset) != ESP_OK)
                return "SCREEN_JC_RESET_FAILED";
            delay(5);
            if (gpio_set_level(kReset, 0) != ESP_OK) return "SCREEN_JC_RESET_FAILED";
            delay(10);
            if (gpio_set_level(kReset, 1) != ESP_OK) return "SCREEN_JC_RESET_FAILED";
        }
        delay(120);
#if FASTBEE_JC_V3_APP && defined(ESP_PLATFORM)
        Serial.println("JC_V3_LCD_RESET_DONE");
#endif
        // IDF 5.5.4's DCS read can wait forever for a missing panel. A panel
        // revision must be verified separately before authorizing a trial.
        for (const auto& cmd : kJcNewPanelInit) {
            const auto result = esp_lcd_panel_io_tx_param(_io, cmd.command, cmd.bytes, cmd.length);
            if (result != ESP_OK) {
#if FASTBEE_JC_V3_APP && defined(ESP_PLATFORM)
                Serial.printf("JC_V3_DSI_COMMAND index=%u cmd=%u len=%u err=%d\n",
                              unsigned(&cmd - kJcNewPanelInit), unsigned(cmd.command), unsigned(cmd.length), int(result));
#endif
                return "SCREEN_JC_COMMAND_FAILED";
            }
            if (cmd.delayMs) delay(cmd.delayMs);
            // DRAIN describes the host FIFOs. Allow the PHY to finish the
            // preceding LP transfer before submitting another V3 command.
            else if (softwareReset || FASTBEE_JC_V3_APP) delay(1);
        }
#if FASTBEE_JC_V3_APP
        esp_lcd_dpi_panel_event_callbacks_t callbacks{};
        callbacks.on_refresh_done = countRefresh;
        if (esp_lcd_dpi_panel_register_event_callbacks(_panel, &callbacks, nullptr) != ESP_OK)
            return "SCREEN_JC_SCAN_CALLBACK_FAILED";
#endif
        if (esp_lcd_panel_init(_panel) != ESP_OK) return "SCREEN_JC_SCAN_INIT_FAILED";
#if FASTBEE_JC_V3_APP
        _lastScanFrames = scanFrames.load(std::memory_order_relaxed);
        _lastScanMs = millis();
        _window = {_lastScanMs, _lastScanMs, _lastScanFrames, 0, 0};
#endif
        return nullptr;
    }

    esp_ldo_channel_handle_t _phy = nullptr;
    esp_lcd_dsi_bus_handle_t _bus = nullptr;
    esp_lcd_panel_io_handle_t _io = nullptr;
    esp_lcd_panel_handle_t _panel = nullptr;
    uint16_t* _frame = nullptr;
    uint32_t _lastStep = 0;
#if FASTBEE_JC_V3_APP
    uint32_t _targetDuty = 0, _lightWrites = 0, _lastLightWrite = 0, _lastLightReport = 0;
    uint32_t _lastScanFrames = 0, _lastScanMs = 0;
    uint32_t _stepFrame = 0, _scanPixels = 0;
    struct {
        uint32_t lastService, lastChange, frames, taskGapMs, flatMs;
    } _window{};
    struct {
        uint32_t lastReport = 0, failures = 0;
        uint16_t retryMs = 0;
        bool reported = false;
    } _rampFault;
    bool _lightChanged = false;
    bool _bootDark = false;
#endif
    uint16_t _rows = 0;
    uint8_t _channel = 0, _rotation = 0, _brightness = 0, _ramp = 0;
    bool _owned = false, _ready = false, _sleeping = false;
    bool _lightPin = false, _held = false, _attached = false, _lightFault = false, _resetPin = false;
};
}  // namespace

std::unique_ptr<IDisplayBackend> createJcDisplayBackend(const DisplayConfigParams& config, String& error) {
    if (!config.matchesJcBoard()) {
        error = "SCREEN_JC_PROFILE_MISMATCH";
        return nullptr;
    }
    std::unique_ptr<IDisplayBackend> display(new (std::nothrow) JcDisplayBackend());
    error = display ? "" : "SCREEN_DISPLAY_ALLOCATION_FAILED";
    return display;
}
}  // namespace FastBee::Screen
#endif
#endif
