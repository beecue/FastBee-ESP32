#pragma once

#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_DC_MOTOR || FASTBEE_ENABLE_PCNT
#include "core/PeripheralResourcePlanner.h"

namespace FastBee::Robot {

// Implement inside the application's serialized resource domain. Reserve the
// entire pair against board restrictions, ordinary outputs, scripts, buses,
// other robot instances and later reconfiguration. No partial success. Check
// the verified binding for this owner, including the external gate for PWM.
// release(false) must quarantine the pins. release(true) must also restore
// the board's approved idle pin configuration before making them available.
class DrivePinGuard {
public:
    using Handle = RobotResourceLeases::Handle;
    virtual bool reserve(const Handle& handle, const ResourceClaim& claim) = 0;
    // Ownership must survive a trip so that disable and release still work.
    virtual bool current(const Handle& handle) const = 0;
    // Checked at the SDK boundary in addition to ownership. Single-axis
    // integrations use DriveAxisGuard to observe asynchronous revocation.
    virtual bool operationAllowed(const Handle& handle) const { return current(handle); }
    virtual bool release(const Handle& handle, bool hardwareReleased) = 0;
    virtual ~DrivePinGuard() = default;
};

// The slot is a logical capacity reservation. IDF allocates hardware handles
// dynamically. Never treat the requested slot as an observed silicon index.
class DriveReservation {
public:
    explicit DriveReservation(DrivePinGuard& pins) : pins_(pins) {}
    DriveReservation(const DriveReservation&) = delete;
    DriveReservation& operator=(const DriveReservation&) = delete;
    bool acquire(uint32_t owner, ResourceKind kind, uint8_t unit, uint8_t index, uint8_t first, uint8_t second);
    bool held() const { return handle_.generation != 0; }
    bool current() const;
    bool operationAllowed() const { return current() && pins_.operationAllowed(handle_); }
    bool beginRelease();
    bool finishRelease(bool clean);
    // Keep the independent inhibit owned through restoration of the signal
    // pins. The slot stays Cleaning until the final gate release succeeds.
    template <typename ReleaseGate>
    bool finishRelease(bool clean, ReleaseGate releaseGate) {
        const bool restored = pins_.release(handle_, clean);
        const bool complete = clean && restored && releaseGate();
        if (!RobotResourceLeases::instance().finishRelease(handle_, complete)) return false;
        handle_ = {};
        return true;
    }

private:
    DrivePinGuard& pins_;
    RobotResourceLeases::Handle handle_{};
};

} // namespace FastBee::Robot
#endif
