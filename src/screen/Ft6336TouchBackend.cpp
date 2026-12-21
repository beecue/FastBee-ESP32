#include "screen/ScreenBackend.h"
#include "core/FeatureFlags.h"

#if FASTBEE_ENABLE_SCREEN_UI && defined(ARDUINO_ARCH_ESP32) && FASTBEE_BOARD_OSPTEK_4PRO
#include "core/I2CBusManager.h"
#include <cstring>
#include <new>

namespace FastBee { namespace Screen {
namespace {

// Fixed by the OSPTEK Pro profile. No controller discovery or GT911 reset.
constexpr uint8_t ADDRESS = 0x38;
constexpr uint8_t CHIP_ID_REG = 0xA3, CHIP_ID = 0x64;
constexpr uint8_t TOUCH_STATUS = 0x02;

class Ft6336TouchBackend final : public ITouchBackend {
public:
    ~Ft6336TouchBackend() override { end(); }

    bool begin(const DisplayConfigParams& config, String& error) override {
        end();
        if (!config.matchesOsptekBoard() || strcasecmp(config.touchBackend, "ft6336u") ||
            config.rotation > 3) {
            error = "SCREEN_TOUCH_FT6336_PROFILE_INVALID"; return false;
        }
        auto& bus = I2CBusManager::instance();
        I2CBusLock lock(100);
        if (!lock.locked()) { error = "I2C_ADDRESS_BUSY"; return false; }
        _leased = bus.acquire(this, config.touchSda, config.touchScl, config.i2cFrequency,
                              error, ResourceConsumerRole::Touch);
        if (!_leased) return false;
        if (!bus.claimAddress(this, ADDRESS, error)) { end(); return false; }
        uint8_t id = 0;
        if (!readBytes(CHIP_ID_REG, &id, 1) || id != CHIP_ID) {
            error = "SCREEN_TOUCH_FT6336_ID_INVALID"; end(); return false;
        }
        _rotation = config.rotation;
        _ready = true;
        // A finger held across restart/recovery is not a new press.
        _waitForIdle = true;
        error = "";
        return true;
    }

    void end() override {
        _ready = _failing = _waitForIdle = false;
        _last = {};
        if (_leased && !I2CBusManager::instance().release(this, 100))
            I2CBusManager::instance().deferRelease(this);
        _leased = false;
    }

    bool ready() const override { return _ready; }

    bool poll(TouchPoint& point) override {
        if (!_ready) return false;
        const uint32_t now = millis();
        // Read TD_STATUS and first contact in a single bounded transaction.
        uint8_t data[5];
        if (!readBytes(TOUCH_STATUS, data, sizeof(data)) || data[0] > 2)
            return failedReport(now, point);
        if (!data[0]) {
            _failing = false;
            if (!_last.pressed && !_waitForIdle) return false;
            _waitForIdle = false;
            point = _last;
            point.pressed = false;
            point.timestampMs = now;
            _last = {};
            return true;
        }
        const uint16_t x = ((data[1] & 0x0F) << 8) | data[2];
        const uint16_t y = ((data[3] & 0x0F) << 8) | data[4];
        const uint8_t id = data[3] >> 4;
        const uint8_t event = data[1] >> 6;
        if (x >= 480 || y >= 480 || id == 0x0F || event == 3)
            return failedReport(now, point);
        _failing = false;
        if (_waitForIdle) return false;
        // Never convert contact substitution, a second finger, or a
        // contradictory lift record into a release at stale coordinates.
        if (data[0] != 1 || event == 1 || (_last.pressed && id != _last.contactId))
            return cancelGesture(now, point);
        point = {};
        switch (_rotation) {
            case 1: point.x = y; point.y = 479 - x; break;
            case 2: point.x = 479 - x; point.y = 479 - y; break;
            case 3: point.x = 479 - y; point.y = x; break;
            default: point.x = x; point.y = y; break;
        }
        point.contactId = id;
        point.pressed = true;
        point.timestampMs = now;
        _last = point;
        return true;
    }

private:
    bool cancelGesture(uint32_t now, TouchPoint& point) {
        _waitForIdle = true;
        if (!_last.pressed) return false;
        _last = {};
        point = {};
        point.timestampMs = now;
        point.cancelled = true;
        return true;
    }

    bool failedReport(uint32_t now, TouchPoint& point) {
        if (!_failing) {
            _failureSince = now;
            _failing = true;
        } else if (now - _failureSince >= 2000U) {
            _ready = false;  // ScreenDevice owns recovery and the retry interval.
        }
        return cancelGesture(now, point);
    }

    bool readBytes(uint8_t reg, uint8_t* data, uint8_t count) {
        I2CBusLock lock(50);
        auto& bus = I2CBusManager::instance();
        if (!lock.locked() || !_leased || !bus.ownsAddress(this, ADDRESS)) return false;
        TwoWire* wire = bus.wire(this);
        if (!wire) return false;
        wire->beginTransmission(ADDRESS);
        const bool written = wire->write(reg) == 1;
        if (wire->endTransmission(!written) != 0 || !written ||
            wire->requestFrom(ADDRESS, count) != count || wire->available() != count)
            return false;
        for (uint8_t i = 0; i < count; ++i) {
            const int value = wire->read();
            if (value < 0 || value > 255) return false;
            data[i] = static_cast<uint8_t>(value);
        }
        return wire->available() == 0;
    }

    TouchPoint _last{};
    uint32_t _failureSince = 0;
    uint8_t _rotation = 0;
    bool _leased = false, _ready = false, _waitForIdle = false, _failing = false;
};
}  // namespace

std::unique_ptr<ITouchBackend> createFt6336TouchBackend(String& error) {
    std::unique_ptr<ITouchBackend> backend(new (std::nothrow) Ft6336TouchBackend());
    if (!backend) error = "SCREEN_TOUCH_ALLOCATION_FAILED";
    return backend;
}

} }  // namespace FastBee::Screen
#endif
