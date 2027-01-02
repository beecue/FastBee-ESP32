#pragma once

#include "core/FeatureFlags.h"

#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_CHASSIS
#include "core/OrdinaryControlPolicy.h"
#include "robot/MotionChassis.h"
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
#include "robot/MotionPid.h"
#endif
#include <atomic>

namespace FastBee::Robot
{
struct MotionConfig
{
    MotionLayout layout{};
    uint32_t commandTimeoutUs = 0;
    uint32_t leaseTimeoutUs = 0;
    uint32_t maxSampleAgeUs = 0;
    bool closedLoop = true; // open-loop requires explicit opt-in and calibrated RPM at the duty limit
    int16_t maxPermille = 0;
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    MotionPidConfig pid[MotionMaxWheels]{};
#endif
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY
    // Feedback safety also applies to monitored open-loop groups without PID.
    uint32_t stallTimeoutUs = 0;
    float stallTargetRpm = 0;
    float movingRpm = 0;
#endif
#if FASTBEE_ENABLE_ODOMETRY
    bool odometry = false;
#endif
};

struct MotionInputs
{
    bool interlocksOk = false; // includes external sensor freshness, driver health, power and board admission
    bool permitCurrent = false;
    bool stoppedConfirmed = false; // independent observation, never inferred from a driver acknowledgement
    MotionSample wheel[MotionMaxWheels]{};
};

class MotionSink
{
public:
    virtual ~MotionSink() = default;
    // Bounded group write under the owner's resource lock. Recheck all bindings and the permit before output.
    virtual bool write(const OrdinaryControl::Permit& permit, const int16_t* signedPermille, uint8_t count) = 0;
    // Independent of the ordinary queue. Attempt every channel, even after a partial write or revoked lease.
    virtual bool stop() = 0;
};

enum class MotionFault : uint8_t
{
    None,
    Emergency,
    Interlock,
    Timing,
    Feedback,
    Reversed,
    Stall,
    InvalidTarget,
    Output,
    PermitLost,
    CommandExpired,
    LeaseExpired
};

// Entry to tick(), after the service's sampling work. These counters do not
// measure task wake-up, electrical inhibit delay or mechanical stopping time.
struct MotionTiming
{
    uint32_t cycles = 0;
    uint32_t outsideOneMs = 0;
    uint32_t rejectedIntervals = 0;
    uint32_t maxIntervalUs = 0;
    uint32_t maxDeviationUs = 0;
};

struct MotionStatus
{
    OrdinaryControl::Permit permit{};
    MotionTiming timing{};
    MotionFault fault = MotionFault::None;
    uint8_t faultWheel = MotionMaxWheels; // zero-based index, or group-wide / unknown
    bool locked = false;
    bool estop = false;
    bool stoppedConfirmed = false;
    bool outputUnknown = false; // sink could not acknowledge safe output, independent of stoppedConfirmed
    bool feedbackValid = false;
    bool targetActive = false;
    uint64_t sequence = 0;        // accepted command within this permit
    uint64_t appliedSequence = 0; // last sink acknowledgement, not physical confirmation
    uint32_t sampleUs = 0;
    float targetRpm[MotionMaxWheels]{};
    float limitedRpm[MotionMaxWheels]{};
    float measuredRpm[MotionMaxWheels]{};
#if FASTBEE_ENABLE_CHASSIS
    float speedMps = 0;
    float yawRadps = 0;
#endif
};

// Persistent per group. Only requestEmergency may race the serialized service.
// Call tick at each 10 ms boundary (first at begin time + 10 ms), including while idle/locked.
// Use the same boot-local uint32 microsecond clock for all inputs, with intervals below half its range.
class MotionControl
{
public:
    using Permit = OrdinaryControl::Permit;
    static bool valid(const MotionConfig& config);
    bool begin(const MotionConfig& config, MotionSink& sink, uint32_t nowUs);
    bool end();
    // Both operation and generation are strictly increasing within this boot.
    bool acquire(const Permit& permit, uint32_t nowUs, uint32_t commandTimeoutUs = 0);
    bool submit(const Permit& permit, uint64_t sequence, uint32_t issuedUs, uint32_t nowUs, const float* rpm,
                uint8_t count);
#if FASTBEE_ENABLE_CHASSIS
    bool drive(const Permit& permit, uint64_t sequence, uint32_t issuedUs, uint32_t nowUs, float speedMps,
               float yawRadps);
#endif
    bool tick(uint32_t nowUs, const MotionInputs& inputs);
    bool stop(const Permit& permit, uint64_t sequence);
    bool revoke(const Permit& permit);
    bool retireForTakeover(const OrdinaryControl::Request& review);
    void requestEmergency() { emergency_.store(true); }
    bool emergencyStop();
    bool reset();
    const MotionStatus& status() const { return state_; }
    // A read cannot refresh a grant or extend a pending motion command.
    bool permitLive(uint32_t nowUs) const {
        return ready_ && state_.permit.generation && !emergency_.load() &&
            nowUs - acquiredUs_ < config_.leaseTimeoutUs &&
            (!state_.targetActive || nowUs - issuedUs_ < commandTimeoutUs_);
    }
    uint32_t outputWindowUs(uint32_t nowUs) const {
        if (!state_.targetActive || !permitLive(nowUs)) return 0;
        const auto lease = config_.leaseTimeoutUs - (nowUs - acquiredUs_);
        const auto command = commandTimeoutUs_ - (nowUs - issuedUs_);
        return lease < command ? lease : command;
    }
#if FASTBEE_ENABLE_ODOMETRY
    const MotionPose& pose() const { return odometry_.pose(); }
    bool resetOdometry();
#endif

private:
    bool matches(const Permit& permit) const;
    bool acceptRpm(const Permit& permit, uint64_t sequence, uint32_t issuedUs, uint32_t nowUs, const float* rpm,
                   uint8_t count);
    bool halt(MotionFault reason, bool release, bool lock, uint8_t wheel = MotionMaxWheels);
    bool checkDeadlines(uint32_t nowUs);
    bool fresh(uint32_t nowUs) const;
    bool readFeedback(uint32_t nowUs, const MotionInputs& inputs, uint8_t& failedWheel);
    bool apply(uint32_t scheduledUs);
    bool processEmergency();

    MotionConfig config_{};
    MotionStatus state_{};
    MotionSink* sink_ = nullptr;
    std::atomic<bool> emergency_{false};
    uint64_t grantedThrough_ = 0;
    uint64_t operationThrough_ = 0;
    uint32_t acquiredUs_ = 0;
    uint32_t issuedUs_ = 0;
    uint32_t commandTimeoutUs_ = 0;
    uint32_t lastTickUs_ = 0;
    uint32_t nextUs_ = 0;
    bool ready_ = false;
    bool haveFrame_ = false;
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    MotionPid pid_[MotionMaxWheels]{};
#endif
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY
    uint32_t stalledUs_[MotionMaxWheels]{};
#endif
#if FASTBEE_ENABLE_ODOMETRY
    MotionOdometry odometry_{};
#endif
};
} // namespace FastBee::Robot
#endif
