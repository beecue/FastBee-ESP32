#pragma once
#include "robot/MotionAdmission.h"

// Standalone worker and SDK tests deliberately do not link MotionStartup.
// Provide the independent test device at that boundary only. All boot,
// direct-bind and withdrawal cases link the real lookup with no replacement.
#if !defined(UNIT_TEST) || FASTBEE_TEST_MOTION_STARTUP
#error "Use only in isolated host tests that do not link MotionStartup"
#endif
#if FASTBEE_ENABLE_PID_CONTROL
#include "robot/RobotAxisRuntime.h"
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && (FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY)
#include "robot/RobotMotionBoard.h"
#endif
#include "TestGate.h"
#include <optional>

namespace FastBee::Robot {
namespace IsolatedMotion {
struct Bench {
    TestGate gate{0};
    std::optional<MotionPower> power;
    MotionPower* get(uint64_t approval, uint32_t age, uint32_t window) {
        if (!approval || !age || !window) return nullptr;
        if (!power || gate.state.approval != approval) {
            gate = TestGate(approval);
            power.emplace(gate, gate.state.id, approval, age, window);
        }
        return &*power;
    }
};
}  // namespace IsolatedMotion

MotionPower* reviewedAxisPower(const RobotAxisBoard& b, RobotAxisAuthority&) {
    static IsolatedMotion::Bench bench;
    return bench.get(b.approval, b.maxSafetyAgeUs, b.outputDeadlineUs);
}
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
MotionJogReview* reviewedJog(const RobotAxisBoard&, const RobotAxisAuthority&) { return nullptr; }
bool confirmMotionJogReset() { return false; }
#endif
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && (FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY)
MotionPower* reviewedChassisPower(const RobotMotionBoard& b, RobotMotionAuthority&) {
    static IsolatedMotion::Bench bench;
    return bench.get(b.approval, b.motion.maxSampleAgeUs, b.outputDeadlineUs);
}
#endif
}  // namespace FastBee::Robot
#endif
