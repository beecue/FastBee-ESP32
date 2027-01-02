#pragma once

#include "camera/boards/Jc1060P470C.h"
#include "core/I2CBusManager.h"

namespace FastBee::Camera::Boards {

// JC V3 only. Read the product ID at one documented SID. No GPIO,
// clock setup, sensor mode changes or registration as a stream source.
class JcOv02c10Identity final {
public:
    enum class Result { Match, UnsupportedAddress, Busy, Transfer, Mismatch, Cleanup };

    JcOv02c10Identity() = default;
    JcOv02c10Identity(const JcOv02c10Identity&) = delete;
    JcOv02c10Identity& operator=(const JcOv02c10Identity&) = delete;
    ~JcOv02c10Identity() {
        if (leased_) I2CBusManager::instance().deferRelease(this);
    }

    Result check(uint8_t address, bool retain = false) {
        chipId_ = 0;
        if (leased_) return Result::Cleanup;
        // SID low/high, 7-bit addresses. Reject 8-bit transfer IDs.
        if (address != 0x36 && address != 0x10) return Result::UnsupportedAddress;
        String error;
        auto& bus = I2CBusManager::instance();
        if (!bus.acquire(this, Jc1060P470C::sda, Jc1060P470C::scl, 100000, error,
                         ResourceConsumerRole::Sensor, "board:ov02c10")) return Result::Busy;
        leased_ = true;
        Result result = Result::Busy;
        if (bus.claimAddress(this, address, error)) {
            I2CBusLock lock(50);
            if (lock.locked() && bus.ownsAddress(this, address)) {
                if (TwoWire* wire = bus.wire(this)) result = identify(*wire, address);
            }
        }
        if (result == Result::Match && retain) return result;
        return stop() ? result : Result::Cleanup;
    }

    uint32_t chipId() const { return chipId_; }

    bool stop() {
        if (leased_ && !I2CBusManager::instance().release(this, 50)) return false;
        leased_ = false;
        return true;
    }

private:
    bool leased_ = false;
    uint32_t chipId_ = 0;
    Result identify(TwoWire& wire, uint8_t address) {
        for (uint8_t i = 0; i < 3; ++i) {
            wire.beginTransmission(address);
            const bool sent = wire.write(uint8_t(0x30)) == 1 &&
                              wire.write(uint8_t(0x0A + i)) == 1;
            if (wire.endTransmission(!sent) != 0 || !sent ||
                wire.requestFrom(address, uint8_t(1)) != 1 || wire.available() != 1)
                return Result::Transfer;
            const int value = wire.read();
            if (value < 0 || value > 255) return Result::Transfer;
            chipId_ = (chipId_ << 8) | uint32_t(value);
            if ((i == 0 && value != 0x56) || (i == 1 && value != 0x02))
                return Result::Mismatch;
        }
        // OV02C10 rev 2.01 register defaults and Linux ov02c10.c, respectively.
        // The 16-bit prefix alone is insufficient to authorize mode writes.
        return chipId_ == 0x560203 || chipId_ == 0x560243 ? Result::Match : Result::Mismatch;
    }
};

} // namespace FastBee::Camera::Boards
