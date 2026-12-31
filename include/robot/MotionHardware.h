#pragma once

#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_PID_CONTROL || (FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && FASTBEE_ENABLE_ODOMETRY)
#include "robot/MotionPower.h"
#if FASTBEE_ENABLE_PID_CONTROL
#include "robot/RobotAxisRuntime.h"
#endif
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && (FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY)
#include "robot/RobotMotionBoard.h"
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
#include "robot/RobotAuxHardware.h"
#endif
#endif

namespace FastBee::Robot {
struct RobotAuxHardware;

// Register exactly one immutable, boot-lifetime profile before framework
// startup. Registration grants no lease and never arms an output. A missed or
// rejected startup requires a new local review. No Web/ROS registration path.

// Archive references for a measurement under the reviewed commissioning
// scope. The references alone never authenticate or replace the raw record.
struct MotionMeasurementSource {
    char scopeSha256[65]{}, sourceSha256[65]{};
};

// Real, independent measurements after tuning, in raw ADC counts or signed
// shaft RPM. Limits are fixed before the runs. No point is a synthetic zero.
struct MotionResponse {
    uint32_t sourceId = 0, outputId = 0;
    float reference[3]{}, measured[3]{};
    float errorLimit = 0, peakOvershoot = -1, overshootLimit = -1;
    uint32_t settlingUs = 0, settlingLimitUs = 0;
    MotionMeasurementSource trace{};
};

// Signed-off extraction of a physical fault observation. All times are on the
// same independent instrument clock, in the units used by robot_acceptance.py.
// No command argument, MCU timestamp or network acknowledgement can fill it.
struct MotionStopTrial {
    uint64_t lastCommandMs = UINT64_MAX, faultMs = UINT64_MAX;
    uint64_t safeOutputMs = UINT64_MAX, stoppedMs = UINT64_MAX, clearedMs = 0;
    float distanceMm = -1;
    bool independentStop = false, outputSafe = false, physicallyStopped = false;
    // Preserve the row identity and recovery boundary in the S8 extraction.
    // Missing replay evidence is unsafe even if the stop itself was timely.
    char fault[16]{}, scopeSha256[65]{}, sourceSha256[65]{};
    uint64_t beforeMs = UINT64_MAX, afterMs = 0;
    bool replayed = true;
};

struct MotionStopEvidence {
    uint64_t approval = 0;
    uint32_t revision = 0;
    uint8_t factoryMac[6]{};  // eFuse identity, never reported or logged
    char pcbRevision[96]{};
    uint64_t interlockId = 0;
    // Archive references for this exact wiring, load, tuning and test scope.
    // These identify reviewed records. They do not authenticate a file upload.
    char scopeSha256[65]{}, sourceSha256[65]{};
    char feedbackMethod[24]{};
    const MotionStopTrial* trials = nullptr;
    uint8_t trialCount = 0;
};

// Optional auxiliary contacts from the independent safety circuit. Each maps
// to an existing native PM input. No output pin, direction or polarity default.
struct MotionContact {
    char id[41]{};
    uint8_t pin = 0xff;
    int8_t assertedLevel = -1; // physical low (0) or high (1), before PM inversion
};
struct MotionContacts {
    MotionContact emergencyReleased{}, inhibited{};
};

#if FASTBEE_ENABLE_PID_CONTROL
struct MotionTriggerBinding {
    uint32_t intervalSec = 0;
    char button[41]{}, event[41]{};
};

// Use a reviewed Rule permit with its operation and generation. Leave
// actor.identity, ruleEpoch and ruleRevision empty for the live manager.
// ADC profiles supply calibratedAdcBits. For Speed use the same DriveAxisGuard
// as the PWM and PCNT backends. The authority must review the resolved binding.
struct MotionPidHardware {
    const RobotAxisBoard* board = nullptr;
    RobotAxisAuthority* authority = nullptr;
    uint64_t interlockId = 0;
    char ruleId[41]{};
    MotionTriggerBinding trigger[MotionRuleSlots]{};
    MotionStopEvidence stopped{};
    const MotionContacts* contacts = nullptr;
    uint32_t stoppingDistanceMm = 0;
    MotionResponse response{};
};
bool registerRobotPidHardware(const MotionPidHardware& profile, MotionInterlock& safety);
#endif

#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && (FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY)
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
// The installation supplies only the additional, reviewed local facts.
// All tuning, geometry, pin assignments and gate evidence come from the
// registered chassis. No independently editable wheel or interlock profile.
struct MotionJogHardware {
    RobotAuxController controller = RobotAuxController::Unspecified;
    uint32_t axisRevision = 0;
    uint16_t milliRpm = 0, pulseMs = 0, leaseMs = 0;
    RobotAxisAuthority* authority = nullptr;
    struct Wheel {
        char pidId[32]{};
        uint32_t motorId = 0, feedbackId = 0;
        DriveOutputs* outputs = nullptr;
        DriveCounterBackend* counter = nullptr;
    } wheels[MotionMaxWheels];
};
#endif
struct MotionChassisHardware {
    const RobotMotionBoard* board = nullptr;
    RobotMotionAuthority* authority = nullptr;
    uint64_t interlockId = 0;
    MotionStopEvidence stopped{};
    const MotionContacts* contacts = nullptr;
    MotionResponse wheel[MotionMaxWheels]{};
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    // Explicit commissioning boot. Startup builds and binds the managed
    // auxiliary service. A separate auxiliary registration is a conflict.
    const MotionJogHardware* jogOnly = nullptr;
#endif
#if FASTBEE_ENABLE_ODOMETRY
    // Independent validation runs at the final, reviewed geometry. Never
    // reuse the wizard's fitting runs or silently apply its suggestion.
    float diameterM = 0, trackM = 0;
    MotionReference straight[4]{}, turns[4]{};
    double distanceToleranceM = 0, turnToleranceRad = 0;
    MotionMeasurementSource geometryTrace{};
#endif
};
bool registerRobotChassisHardware(const MotionChassisHardware& profile, MotionInterlock& safety);
#endif

}  // namespace FastBee::Robot
#endif
