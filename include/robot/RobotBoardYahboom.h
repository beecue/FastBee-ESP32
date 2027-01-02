#pragma once
#include "robot/RobotBoard.h"
#if FASTBEE_ENABLE_ROBOT_CONSOLE && FASTBEE_ROBOT_PROFILE == 6
#include "robot/RobotAuxYahboom.h"
#include <array>

namespace FastBee::Robot::Yahboom {

// Local BSP review worksheet only. The example topology never reserves pins.
struct FourMotorCandidate {
    using Ref = FourMotorReference;
    // M1..M4: PWM A/B and encoder A/B. Then IMU, battery, lidar, servos,
    // buzzer, console/Agent, camera header, BOOT, KEY, LED.
    static constexpr std::array<uint8_t, 32> reference() {
        std::array<uint8_t, 32> pins{};
        unsigned i = 0;
        for (const auto& m : Ref::motors) {
            pins[i++] = m.pwmA;
            pins[i++] = m.pwmB;
            pins[i++] = m.encoderA;
            pins[i++] = m.encoderB;
        }
        for (uint8_t pin : {Ref::imuSda, Ref::imuScl, Ref::imuInt, Ref::battery,
                            Ref::lidarTx, Ref::lidarRx, Ref::s1, Ref::s2, Ref::activeBuzzer,
                            Ref::consoleTx, Ref::consoleRx, Ref::expansionB, Ref::expansionA,
                            Ref::boot, Ref::key, Ref::led}) pins[i++] = pin;
        return pins;
    }
    std::array<uint8_t, 32> pins = reference();
    uint64_t occupiedPins = 0;
    bool strapsReviewed = false, cameraIsolated = false, consoleIsolated = false;
    uint8_t lidarUart = 0, agentUart = 0, occupiedUarts = 0;
    // Resource counts must include the two servos and the chosen bridge backend.
    uint8_t ledcNeeded = 0, ledcFree = 0, pcntFree = 0;
    uint64_t bridgeReview = 0, calibrationReview = 0, gateReview = 0;
    bool independentCutoff = false, cutoffObserved = false, signalsIdle = false;
    bool localResetFeedback = false, deadlineObserved = false;

    const char* inspect() const {
        uint64_t seen = occupiedPins;
        for (uint8_t pin : pins) {
            if (pin > 48 || (seen & (1ULL << pin))) return "YB_PIN_CONFLICT";
            seen |= 1ULL << pin;
        }
        if (pins != reference()) return "YB_PIN_LAYOUT";
        if (!strapsReviewed || !cameraIsolated) return "YB_WIRING_REQUIRED";
        if (lidarUart < 1 || lidarUart > 2 || (occupiedUarts & (1u << lidarUart)))
            return "YB_UART_CONFLICT";
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
        if (!consoleIsolated || agentUart < 1 || agentUart > 2 || agentUart == lidarUart ||
            (occupiedUarts & (1u << agentUart))) return "YB_UART_CONFLICT";
#else
        if (agentUart) return "YB_UART_CONFLICT";
#endif
        if (!bridgeReview || ledcNeeded < 2 || ledcNeeded > ledcFree || ledcFree > 8 || pcntFree != 4)
            return "YB_DRIVER_RESOURCES";
        if (!calibrationReview) return "YB_CALIBRATION_REQUIRED";
        if (!gateReview || !independentCutoff || !cutoffObserved || !signalsIdle ||
            !localResetFeedback || !deadlineObserved) return "YB_INTERLOCK_REQUIRED";
        return "AUX_YAHBOOM_N4R2_UNVERIFIED";
    }
};

// The caller must fill the actual identity and a read-only observation
// callback. Nothing in this template supplies a driver or an authority.
inline RobotBoardProfile candidateTemplate(const FourMotorCandidate& worksheet) {
    RobotBoardProfile board{};
    board.capacityProfile = 6;
    board.commissioned.kind = RobotBoardKind::YahboomFourMotorN4R2;
    board.commissioned.flashLines = FourMotorReference::flashDataLines;
    board.commissioned.psramLines = FourMotorReference::psramDataLines;
    board.yahboom = &worksheet;
    return board;
}
inline RobotBoardProfile candidateTemplate(FourMotorCandidate&&) = delete;

} // namespace FastBee::Robot::Yahboom
#endif
