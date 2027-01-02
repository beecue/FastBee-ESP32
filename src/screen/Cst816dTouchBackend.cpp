#include "screen/ScreenBackend.h"

#if FASTBEE_ENABLE_SCREEN_UI && FASTBEE_ENABLE_CST816D && defined(ARDUINO_ARCH_ESP32)
#include "core/I2CBusManager.h"
#include <cstring>
#include <new>

namespace FastBee { namespace Screen {
namespace {

constexpr uint8_t ADDRESS = 0x15;
constexpr uint8_t CHIP_ID = 0xA7, CST816D_ID = 0xB6;
constexpr uint8_t FINGER_COUNT = 0x02, DIS_AUTO_SLEEP = 0xFE;

class Cst816dTouchBackend final : public ITouchBackend {
public:
    ~Cst816dTouchBackend() override { end(); }

    bool begin(const DisplayConfigParams& config, String& error) override {
        if (_leased) {
            error = "SCREEN_TOUCH_ACTIVE";
            return false;
        }
        if (strcasecmp(config.touchBackend, "cst816d") || !config.boardWiringValid() ||
            !config.width || !config.height || config.rotation > 3 ||
            config.touchSda < 0 || config.touchScl < 0 || config.touchSda == config.touchScl ||
            config.touchRst < -1 || config.touchInt < -1 ||
            (config.touchRst >= 0 && (config.touchRst == config.touchInt ||
                config.touchRst == config.touchSda || config.touchRst == config.touchScl)) ||
            config.touchInt == config.touchSda || config.touchInt == config.touchScl ||
            (config.i2cFrequency != 100000 && config.i2cFrequency != 400000)) {
            error = "SCREEN_TOUCH_CONFIG_INVALID";
            return false;
        }
        auto& bus = I2CBusManager::instance();
        {
            I2CBusLock lock(100);
            if (!lock.locked()) {
                error = "SCREEN_TOUCH_I2C_LOCK_FAILED";
                return false;
            }
            _leased = bus.acquire(this, config.touchSda, config.touchScl, config.i2cFrequency,
                                  error, ResourceConsumerRole::Touch);
            if (!_leased) return false;
            if (!bus.claimAddress(this, ADDRESS, error)) {
                end();
                return false;
            }
        }
        // Reserve the address before touching GPIO. Never hold I2C across reset.
        _reset = config.touchRst;
        if (config.touchInt >= 0) pinMode(config.touchInt, INPUT);
        if (_reset >= 0) {
            pinMode(_reset, OUTPUT);
            digitalWrite(_reset, LOW);
            delay(20);
            digitalWrite(_reset, HIGH);
            delay(100);
        }
        uint8_t value;
        if (!read(CHIP_ID, &value, 1) || value != CST816D_ID) {
            error = "SCREEN_TOUCH_CST816D_ID_INVALID";
            end();
            return false;
        }
        // Polling cannot wake a sleeping controller. Only change a verified
        // CST816D, and restore its previous choice when releasing the lease.
        if (!read(DIS_AUTO_SLEEP, &value, 1) || value > 1) {
            error = "SCREEN_TOUCH_CST816D_MODE_INVALID";
            end();
            return false;
        }
        _restoreSleep = value == 0;
        if (_restoreSleep && (!writeSleepMode(1) || !read(DIS_AUTO_SLEEP, &value, 1) || value != 1)) {
            error = "SCREEN_TOUCH_CST816D_MODE_FAILED";
            end();
            return false;
        }
        _width = config.width;
        _height = config.height;
        _rotation = config.rotation;
        _waitForIdle = _ready = true;
        error = "";
        return true;
    }

    void end() override {
        _ready = _failing = false;
        _last = {};
        if (!_leased) return;
        if (_restoreSleep) {
            uint8_t id;
            if (read(CHIP_ID, &id, 1) && id == CST816D_ID) writeSleepMode(0);
            _restoreSleep = false;
        }
        if (_reset >= 0) pinMode(_reset, INPUT);
        _reset = -1;
        auto& bus = I2CBusManager::instance();
        if (!bus.release(this, 100)) bus.deferRelease(this);
        _leased = false;
    }

    bool ready() const override { return _ready; }

    bool poll(TouchPoint& point) override {
        if (!_ready) return false;
        const uint32_t now = millis();
        if (_last.pressed && now - _last.timestampMs >= 500U) return cancel(now, point);
        uint8_t report[5];
        if (!read(FINGER_COUNT, report, sizeof(report))) return failed(now, point);
        if (report[0] == 0) {
            _failing = false;
            if (!_last.pressed && !_waitForIdle) return false;
            _waitForIdle = false;
            point = _last;
            point.pressed = false;
            point.timestampMs = now;
            _last = {};
            return true;
        }
        const uint16_t x = ((report[1] & 0x0FU) << 8) | report[2];
        const uint16_t y = ((report[3] & 0x0FU) << 8) | report[4];
        const uint8_t event = report[1] >> 6;
        if (report[0] > 2 || event == 3 || x >= _width || y >= _height)
            return failed(now, point);
        _failing = false;
        if (_waitForIdle) return false;
        // A second contact or a conflicting lift cannot complete a tap.
        if (report[0] != 1 || event == 1) return cancel(now, point);
        point = {};
        switch (_rotation) {
            case 1: point.x = y; point.y = _width - 1U - x; break;
            case 2: point.x = _width - 1U - x; point.y = _height - 1U - y; break;
            case 3: point.x = _height - 1U - y; point.y = x; break;
            default: point.x = x; point.y = y; break;
        }
        point.timestampMs = now;
        point.pressed = true;
        _last = point;
        return true;
    }

private:
    bool cancel(uint32_t now, TouchPoint& point) {
        _waitForIdle = true;
        if (!_last.pressed) return false;
        point = {};
        point.cancelled = true;
        point.timestampMs = now;
        _last = {};
        return true;
    }

    bool failed(uint32_t now, TouchPoint& point) {
        if (!_failing) {
            _failing = true;
            _failureSince = now;
        } else if (now - _failureSince >= 2000U) {
            _ready = false;  // ScreenDevice owns the bounded retry interval.
        }
        return cancel(now, point);
    }

    TwoWire* wireLocked() {
        auto& bus = I2CBusManager::instance();
        return _leased && bus.ownsAddress(this, ADDRESS) ? bus.wire(this) : nullptr;
    }

    bool read(uint8_t reg, uint8_t* data, uint8_t count) {
        I2CBusLock lock(50);
        TwoWire* wire = lock.locked() ? wireLocked() : nullptr;
        if (!wire) return false;
        wire->beginTransmission(ADDRESS);
        const bool written = wire->write(reg) == 1;
        if (wire->endTransmission(!written) != 0 || !written ||
            wire->requestFrom(ADDRESS, count) != count || wire->available() != count) return false;
        for (uint8_t i = 0; i < count; ++i) {
            const int value = wire->read();
            if (value < 0 || value > 255) return false;
            data[i] = static_cast<uint8_t>(value);
        }
        return wire->available() == 0;
    }

    bool writeSleepMode(uint8_t value) {
        I2CBusLock lock(50);
        TwoWire* wire = lock.locked() ? wireLocked() : nullptr;
        if (!wire) return false;
        wire->beginTransmission(ADDRESS);
        const bool written = wire->write(DIS_AUTO_SLEEP) == 1 && wire->write(value) == 1;
        return wire->endTransmission() == 0 && written;
    }

    TouchPoint _last{};
    uint32_t _failureSince = 0;
    uint16_t _width = 0, _height = 0;
    int8_t _reset = -1;
    uint8_t _rotation = 0;
    bool _leased = false, _restoreSleep = false, _ready = false;
    bool _waitForIdle = true, _failing = false;
};
}  // namespace

std::unique_ptr<ITouchBackend> createCst816dTouchBackend(String& error) {
    std::unique_ptr<ITouchBackend> backend(new (std::nothrow) Cst816dTouchBackend());
    if (!backend) error = "SCREEN_TOUCH_ALLOCATION_FAILED";
    return backend;
}

} }  // namespace FastBee::Screen
#endif
