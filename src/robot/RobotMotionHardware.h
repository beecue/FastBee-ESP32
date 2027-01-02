#pragma once

#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && (FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY)
#include "RobotMotionReview.h"
#include <optional>

namespace FastBee::Robot::MotionService {

// The service serializes all driver calls with the PM recursive mutex.
// stopRequested is also readable during a group write without taking that mutex.
bool stopRequested();

class Group final : public DrivePinGuard, public MotionSink {
public:
    Group(const RobotMotionBoard& b, RobotMotionAuthority& a) : board(b), authority(a) {}
    const char* open();
    bool close();
    bool healthy() const;
    void tick(uint64_t nowUs);
    bool write(const OrdinaryControl::Permit&, const int16_t*, uint8_t count) override;
    bool stop() override;

    const RobotMotionBoard& board;
    RobotMotionAuthority& authority;
    MotionControl control;
    uint64_t lastSample = 0;

private:
    // Only shutdown may use this pointer after startup admission is lost.
    MotionPower* cutoff_ = nullptr;
    struct Wheel {
        std::optional<DriveMcpwmIdf> outputs;
        std::optional<DrivePcntIdf> counter;
        DriveMotor motor;
        DrivePcnt feedback;
    } wheels_[MotionMaxWheels];
    Handle leases_[RobotResourceLeases::capacity]{};
    uint8_t order_[MotionMaxWheels]{};
    bool reserved_ = false;
    bool quarantine_ = false;
    uint64_t stoppedAt_ = 0;
    double stoppingTravelMm_[MotionMaxWheels]{};
    bool reserve(const Handle& handle, const ResourceClaim& claim) override;
    bool current(const Handle& handle) const override;
    bool release(const Handle& handle, bool hardwareReleased) override;
    bool pair(const Handle& handle, uint8_t& first, uint8_t& second) const;
    bool reservePins();
};

} // namespace FastBee::Robot::MotionService
#endif
