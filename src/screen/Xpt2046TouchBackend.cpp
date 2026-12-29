#include "screen/ScreenBackend.h"
#include "core/FeatureFlags.h"

#if FASTBEE_ENABLE_SCREEN_UI && CHIP_IS_ESP32S3 && !FASTBEE_BOARD_OSPTEK_4PRO
#include <SPI.h>
#include <new>
#include "core/SpiBusInitializer.h"

namespace FastBee {
namespace Screen {
namespace {

// XPT2046, differential 12-bit conversions. PD0=0 restores PENIRQ after
// the last conversion. No probe writes or controller discovery on other CSes.
class Xpt2046TouchBackend final : public ITouchBackend {
public:
    explicit Xpt2046TouchBackend(const void* owner) : _owner(owner) {}

    bool begin(const DisplayConfigParams& config, String& error) override {
        end();
        if (!_owner || !config.usesXpt2046() || !config.xptCalibrationValid() ||
            !config.width || !config.height || config.rotation > 3) {
            error = "DISPLAY_XPT2046_INVALID";
            return false;
        }
        _cs = config.touchCs;
        _irq = config.touchInt;
        _width = config.width;
        _height = config.height;
        _rotation = config.rotation;
        _swap = config.touchSwapXY;
        _x0 = config.touchXMin;
        _x1 = config.touchXMax;
        _y0 = config.touchYMin;
        _y1 = config.touchYMax;
        uint16_t x, y;
        if (sample(x, y) == Result::Failed) {
            error = "SCREEN_TOUCH_XPT2046_UNAVAILABLE";
            return false;
        }
        _ready = true;
        _waitForIdle = true;
        error = "";
        return true;
    }

    void end() override {
        _ready = false;
        _failures = 0;
        _waitForIdle = true;
        _last = {};
    }
    bool ready() const override { return _ready; }

    bool poll(TouchPoint& point) override {
        if (!_ready) return false;
        const uint32_t now = millis();
        if (_last.pressed && now - _last.timestampMs >= 500U) return cancel(point, now);
        uint16_t x = 0, y = 0;
        const auto state = sample(x, y);
        if (state == Result::Failed) {
            if (++_failures >= 5) _ready = false;
            return cancel(point, now);
        }
        _failures = 0;
        if (state == Result::Idle) {
            if (!_last.pressed && !_waitForIdle) return false;
            point = _last;
            point.pressed = false;
            point.timestampMs = now;
            _last = {};
            _waitForIdle = false;
            return true;
        }
        if (_waitForIdle) return false;
        uint16_t px, py;
        if (state == Result::Invalid ||
            !mapAxis(_swap ? y : x, _x0, _x1, _width, px) ||
            !mapAxis(_swap ? x : y, _y0, _y1, _height, py)) return cancel(point, now);
        point = {};
        switch (_rotation) {
            case 1: point.x = py; point.y = _width - 1U - px; break;
            case 2: point.x = _width - 1U - px; point.y = _height - 1U - py; break;
            case 3: point.x = _height - 1U - py; point.y = px; break;
            default: point.x = px; point.y = py; break;
        }
        point.pressed = true;
        point.timestampMs = now;
        _last = point;
        return true;
    }

private:
    enum class Result { Idle, Pressed, Invalid, Failed };
    static uint16_t readAdc(uint8_t command) {
        SPI.transfer(command);
        const uint16_t high = SPI.transfer(0);
        const uint16_t low = SPI.transfer(0);
        return ((high << 8U) | low) >> 3U & 0xfffU;
    }
    static bool mapAxis(int raw, int first, int last, uint16_t extent, uint16_t& mapped) {
        if (first == last || raw < (first < last ? first : last) ||
            raw > (first > last ? first : last)) return false;
        mapped = static_cast<uint16_t>((raw - first) * (extent - 1) / (last - first));
        return true;
    }
    static bool stable(int first, int second, int third, uint16_t& value) {
        if (first > second) { const int temp = first; first = second; second = temp; }
        if (second > third) { const int temp = second; second = third; third = temp; }
        if (first > second) { const int temp = first; first = second; second = temp; }
        value = second;
        return third - first <= 96;
    }
    Result sample(uint16_t& x, uint16_t& y) const {
        SpiBusOperation lock(20);
        if (!lock.locked() || !SPI.bus() ||
            !SpiBusInitializer::instance().isAcquired(_owner, 0)) return Result::Failed;
        const bool penDown = _irq >= 0 && digitalRead(_irq) == LOW;
        SPI.beginTransaction(SPISettings(1000000, MSBFIRST, SPI_MODE0));
        digitalWrite(_cs, LOW);
        const int z1 = readAdc(0xb1);
        const int z2 = readAdc(0xc1);
        uint16_t xs[3], ys[3];
        for (unsigned i = 0; i < 3; ++i) {
            xs[i] = readAdc(0xd1);
            ys[i] = readAdc(i == 2 ? 0x90 : 0x91);
        }
        digitalWrite(_cs, HIGH);
        SPI.endTransaction();
        // Stuck-high and stuck-low MISO are not releases. A pen/pressure
        // disagreement or noisy sample must not authorize a control tap.
        if (z1 == z2 && (z1 == 0 || z1 == 4095)) return Result::Failed;
        const bool contact = z1 + 4095 - z2 >= 400;
        if (_irq >= 0 && contact != penDown) return Result::Invalid;
        if (!contact) return Result::Idle;
        if (!stable(xs[0], xs[1], xs[2], x) || !stable(ys[0], ys[1], ys[2], y))
            return Result::Invalid;
        return Result::Pressed;
    }
    bool cancel(TouchPoint& point, uint32_t now) {
        _waitForIdle = true;
        if (!_last.pressed) return false;
        _last = {};
        point = {};
        point.timestampMs = now;
        point.cancelled = true;
        return true;
    }
    const void* _owner;
    int8_t _cs = -1, _irq = -1;
    uint16_t _width = 0, _height = 0, _x0 = 0, _x1 = 0, _y0 = 0, _y1 = 0;
    uint8_t _rotation = 0, _failures = 0;
    bool _swap = false, _ready = false, _waitForIdle = true;
    TouchPoint _last{};
};

}  // namespace

std::unique_ptr<ITouchBackend> createXpt2046TouchBackend(const void* owner, String& error) {
    std::unique_ptr<ITouchBackend> touch(new (std::nothrow) Xpt2046TouchBackend(owner));
    if (!touch) error = "SCREEN_TOUCH_ALLOCATION_FAILED";
    return touch;
}

}  // namespace Screen
}  // namespace FastBee
#endif
