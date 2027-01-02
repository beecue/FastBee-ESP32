#pragma once

#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_DC_MOTOR || FASTBEE_ENABLE_PCNT || FASTBEE_ENABLE_PID_CONTROL
#include "core/NativeOutputControl.h"
#include "robot/DriveMotor.h"
#include "robot/DrivePcnt.h"
#include "robot/MotionPid.h"
#include "robot/MotionRuleTarget.h"
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
#include "robot/MotionControl.h"
#endif
#include <ArduinoJson.h>

namespace FastBee::Robot {
class MotionPower;

enum class RobotAxisKind : uint8_t { None, Counter, Duty, AdcPid, Speed };
constexpr uint16_t AxisAdcCounts = 2;

#if FASTBEE_ENABLE_PID_CONTROL
// A single fresh evaluation from the commissioned local rule. No JSON, remote
// commands, stored targets, raw drive duty or implicit unit conversion here.
struct RobotAxisRuleTarget {
    uint64_t actor = 0, ruleRevision = 0, approval = 0;
    uint64_t sequence = 0, issuedUs = 0;
    uint32_t ruleEpoch = 0, axisRevision = 0;
    uint16_t unit = 0;
    float value = 0;
};
enum class RobotAxisRuleRead : uint8_t { Revoked, Unchanged, Target };
#endif

// Supplied by trusted local commissioning only. One active axis per board.
// This record and all adapter objects are immutable, boot-lifetime bindings.
// The draft is compared against them, never promoted to a physical binding.
struct RobotAxisBoard {
    RobotAxisKind kind = RobotAxisKind::None;
    char id[32]{};                // counter, motor, or PID instance
    char source[32]{};            // PID only
    char output[32]{};            // PID only
    uint8_t capacityProfile = 0;
    uint32_t revision = 0;        // exact /config/robot-axes.json revision
    uint64_t peripheralVersion = 0;
    uint64_t approval = 0;        // single-use, strictly increasing in this boot
    OrdinaryControl::Permit permit{};
    uint32_t leaseTimeoutUs = 0;
    uint32_t commandTimeoutUs = 0;
    uint32_t maxSafetyAgeUs = 0;
    uint32_t outputDeadlineUs = 0;
    uint32_t stoppingTimeUs = 0;
#if FASTBEE_ENABLE_DC_MOTOR
    DriveMotorConfig motor{};
    DriveOutputs* outputs = nullptr;  // approved managed backend with dominant inhibit
    uint8_t motorSlot = 0xff;
#endif
#if FASTBEE_ENABLE_PCNT
    DrivePcntConfig counter{};
    DriveCounterBackend* counterBackend = nullptr;
    uint8_t counterSlot = 0xff;
    uint32_t countPeriodUs = 0;       // standalone counters only
#endif
#if FASTBEE_ENABLE_PID_CONTROL
    MotionPidConfig adcPid{};
#endif
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    MotionConfig speed{};             // one wheel, independent of chassis
#endif
#if FASTBEE_ENABLE_PID_CONTROL
    // Required together for Rule-owned ADC and speed PID. Zero for other owners.
    uint32_t ruleEpoch = 0;
    uint64_t ruleRevision = 0;
    // Bind each approved trigger index to one preset. With any slot enabled
    // the existing rule engine is the only producer, never readPidRule().
    MotionRulePreset rulePresets[MotionRuleSlots]{};
    // Managed ADC profiles must retain the resolution used for calibration.
    uint8_t calibratedAdcBits = 0;
    // ADC PID only. The reviewed installation fixes both native pads and
    // the raw LEDC idle level. The physical cutoff must independently agree.
    uint8_t calibratedAdcPin = 0xff, calibratedPwmPin = 0xff;
    int8_t pwmIdleLevel = -1;
#endif
};

struct RobotAxisSafety {
    uint64_t approval = 0;
    uint64_t stampUs = 0;              // esp_timer clock, independent observation
    bool hardwareVerified = false;
    bool humanAuthorized = false;
    bool interlocksOk = false;
    bool stoppedConfirmed = false;
    bool emergencyLatched = false;
};

// All callbacks must be bounded and non-reentrant. The board adapter owns
// reciprocal exclusion with PM, ordinary producers, chassis and jog, verifies
// actual wiring, supply, load and physical stop limits, and arms an independent
// output watchdog BEFORE any write. A missing adapter grants no access.
class RobotAxisAuthority {
public:
    virtual RobotAxisSafety observe(const RobotAxisBoard&) const = 0;
    // Atomically claim the reviewed IDs/slots and existing permit. On failure
    // roll back this attempt without touching an existing owner's outputs.
    virtual bool claim(const RobotAxisBoard&) = 0;
    virtual bool current(const RobotAxisBoard&) const = 0;
    // Independent, dominant inhibit. Safe during contention and repeated calls.
    virtual void trip() = 0;
    // Return false if retirement, physical inhibition or driver cleanup is uncertain.
    virtual bool release(const RobotAxisBoard&) = 0;
    virtual bool physicalResetConfirmed(const RobotAxisBoard&) const = 0;
#if FASTBEE_ENABLE_PID_CONTROL
    // A supplied watchdog is not an admission credential. PID and speed
    // axes require the exact cutoff retained by reviewed startup.
    virtual MotionPower* watchdog() { return nullptr; }
    // current() must also check that the bound actor and exact reviewed rule
    // are still enabled. Consume at most one latest evaluation, without taking
    // rule locks under PM. Unchanged never refreshes a target's deadline.
    virtual RobotAxisRuleRead readPidRule(const RobotAxisBoard&, RobotAxisRuleTarget&) {
        return RobotAxisRuleRead::Revoked;
    }
    // Only an already approved boundary may issue a fresh PM operation.
    // The runtime always finishes an issued operation, including refusal.
    virtual bool beginPwm(const RobotAxisBoard&, OrdinaryControlContext&) { return false; }
#endif
    virtual ~RobotAxisAuthority() = default;
};

// Explicit local calls, never HTTP endpoints. Even local callers must pass
// startup review for controlled outputs. No targets survive a revoke,
// feature toggle, timeout, failed binding or boot. Target units are reviewed
// raw ADC counts, signed permille or shaft RPM according to the binding.
const char* bindRobotAxis(const RobotAxisBoard& board, RobotAxisAuthority& authority);
const char* submitRobotAxisTarget(const RobotAxisBoard& board, RobotAxisAuthority& authority,
                                  uint64_t sequence, uint64_t issuedUs, float value);
bool robotAxisBindingCurrent(uint32_t revision, uint64_t approval);
bool resetRobotAxisEmergency(const RobotAxisBoard& board, RobotAxisAuthority& authority);
void emergencyRobotAxes();
void revokeRobotAxes();
void pollRobotAxes(bool allowed);
bool robotAxesBusy();
void robotAxesStatus(JsonObject out);

}  // namespace FastBee::Robot
#endif
