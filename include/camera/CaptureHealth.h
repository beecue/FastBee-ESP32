#pragma once

#include <cstdint>

namespace FastBee::Camera {

// One instance per camera, independent of the optional person detector.
// The capture owner supplies a new generation for every attempt. A retry
// preserves the fault latch; a deliberate transition to standby clears it.
class CaptureHealth {
public:
    enum class Event { None, InitFailed, CaptureError, Recovered };

    uint64_t begin(uint32_t now, uint32_t timeoutMs, uint16_t recoveryFrames) {
        if (!timeoutMs || !recoveryFrames || active_ || generation_ == UINT64_MAX) return 0;
        ++generation_;
        active_ = true;
        initialized_ = false;
        last_ = now;
        timeout_ = timeoutMs;
        required_ = recoveryFrames;
        good_ = 0;
        return generation_;
    }

    bool initialized(uint64_t generation, uint32_t now) {
        if (!current(generation) || initialized_ || now - last_ >= timeout_) return false;
        initialized_ = true;
        last_ = now;
        return true;
    }

    Event fail(uint64_t generation) {
        if (!current(generation)) return Event::None;
        active_ = false;
        if (fault_) return Event::None;
        fault_ = true;
        return initialized_ ? Event::CaptureError : Event::InitFailed;
    }

    Event tick(uint32_t now) {
        return active_ && now - last_ >= timeout_ ? fail(generation_) : Event::None;
    }

    Event missed(uint64_t generation, uint32_t now) {
        if (!current(generation)) return Event::None;
        // A short gap is not a new fault, but breaks a recovery sequence.
        good_ = 0;
        return tick(now);
    }

    Event frame(uint64_t generation, uint32_t now) {
        if (!current(generation) || !initialized_) return Event::None;
        if (now - last_ >= timeout_) return fail(generation);
        last_ = now;
        if (!fault_ || ++good_ < required_) return Event::None;
        fault_ = false;
        return Event::Recovered;
    }

    // A failed reservation after capture startup is not a healthy standby.
    void abandonAttempt() { active_ = false; }
    void standby() { active_ = fault_ = false; }
    bool current(uint64_t generation) const { return active_ && generation == generation_; }
    bool faulted() const { return fault_; }

private:
    uint64_t generation_ = 0;
    uint32_t last_ = 0, timeout_ = 0;
    uint16_t required_ = 0, good_ = 0;
    bool active_ = false, initialized_ = false, fault_ = false;
};

}  // namespace FastBee::Camera
