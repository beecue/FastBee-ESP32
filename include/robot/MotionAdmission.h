#pragma once

#include "core/FeatureFlags.h"
#include <stdint.h>

namespace FastBee::Robot {
class MotionPower;
struct RobotAxisBoard;
class RobotAxisAuthority;
struct RobotMotionBoard;
class RobotMotionAuthority;

// Read-only lookup of the exact boot-reviewed objects. Neither a descriptor
// copy, an approval number nor a caller-provided watchdog grants admission.
// These two lookups do not lock registration or perform driver I/O.
#if FASTBEE_ENABLE_PID_CONTROL
MotionPower* reviewedAxisPower(const RobotAxisBoard& board, RobotAxisAuthority& authority);
#endif
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && (FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY)
MotionPower* reviewedChassisPower(const RobotMotionBoard& board, RobotMotionAuthority& authority);
#endif
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
// A jog consumes one already armed auxiliary pulse. The speed worker may
// observe and inhibit it, but may never arm or renew it.
struct MotionJogReview {
    virtual uint16_t jogMilliRpm() const = 0;
    virtual bool canReserve(const RobotAxisBoard&, const RobotAxisAuthority&) const = 0;
    virtual bool observe(const RobotAxisBoard&, const RobotAxisAuthority&, uint64_t issued,
                         uint64_t& deadline) const = 0;
    virtual bool inhibitPulse() = 0;
    virtual void trip() = 0;
    virtual ~MotionJogReview() = default;
};
MotionJogReview* reviewedJog(const RobotAxisBoard&, const RobotAxisAuthority&);
bool reviewJogAxes(const RobotAxisBoard* const* wheels, uint8_t count);
bool canArmMotionJog(const MotionJogReview& review, uint64_t actor, uint64_t generation,
                     uint64_t approval, uint64_t deadlineUs);
bool confirmMotionJogReset();
#endif
}  // namespace FastBee::Robot
