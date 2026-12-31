#pragma once

#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_DC_MOTOR
#if !FASTBEE_CUSTOM_FEATURES || !FASTBEE_ENABLE_ROBOT_PREVIEW || !CHIP_IS_ESP32S3
#error "DC motor requires the custom ESP32-S3 robot profile"
#endif
#include <stdint.h>

namespace FastBee::Robot {

// TI DRV8835, SLVSB18H section 7.4.1. MODE is a verified board strap.
enum class DriveBridge : uint8_t { Unknown, Drv8835PhaseEnable, Drv8835InIn };

struct DriveMotorConfig {
    DriveBridge bridge = DriveBridge::Unknown;
    bool reversed = false;
    uint16_t startPermille = 0;
    uint16_t maxPermille = 0;
    uint32_t slewPermillePerSec = 0;
    uint32_t deadTimeUs = 0;
    uint32_t maxIntervalUs = 0;
};

// In physical pin order (IN1/PHASE, IN2/ENABLE). A brake frame is an
// energized stop. Inhibiting the bridge is a separate, dominant operation.
struct DriveFrame {
    uint16_t first = 0;
    uint16_t second = 0;
};

enum class DriveMotorState : uint8_t { Off, Idle, DeadTime, Driving, Braking, Fault, Quarantined };

class DriveOutputs {
public:
    virtual bool current() const = 0;
    // A failed acquire may also fail to roll back. Report retained resources
    // without calling release() on a backend that another caller could own.
    virtual bool quarantined() const { return false; }
    virtual ~DriveOutputs() = default;

private:
    friend class DriveMotor;
    // Synchronous backends can use the tick timestamp. Hardware backends
    // handling pre-sampled frames must read their own monotonic clock here.
    virtual uint32_t outputTimeUs(uint32_t tickUs) const { return tickUs; }
    // Rejection must roll back this attempt only, quarantining uncertain
    // resources. An existing owner must never receive another caller's stop.
    virtual bool acquire(const DriveMotorConfig& config) = 0;
    virtual bool disable() = 0;
    virtual bool write(DriveFrame frame) = 0;
    virtual bool release() = 0;
};

// One serialized motion task. The backend outlives this object. Refresh
// the authorized target before EACH tick, including dead time and braking.
// Missing refresh stops immediately. A fault needs explicit end + begin.
class DriveMotor {
public:
    DriveMotor() = default;
    DriveMotor(const DriveMotor&) = delete;
    DriveMotor& operator=(const DriveMotor&) = delete;
    ~DriveMotor() { end(); }

    static bool valid(const DriveMotorConfig& config);
    bool begin(const DriveMotorConfig& config, DriveOutputs& outputs);
    bool setTarget(int16_t signedPermille);
    bool requestBrake();
    bool tick(uint32_t nowUs);
    bool stop();
    bool end();
    DriveMotorState state() const { return state_; }
    // Last accepted software command, never a measurement of wheel motion.
    int16_t applied() const { return applied_; }

private:
    bool ready() const;
    bool fail();
    bool inhibit();
    DriveFrame frame(int16_t duty, bool brake) const;
    DriveMotorConfig config_{};
    DriveOutputs* outputs_ = nullptr;
    DriveMotorState state_ = DriveMotorState::Off;
    int16_t target_ = 0;
    int16_t applied_ = 0;
    bool brake_ = false;
    uint32_t lastTick_ = 0;
    uint32_t outputAt_ = 0; // last inhibit or drive completion on the output clock
    uint32_t fraction_ = 0;
};

} // namespace FastBee::Robot
#endif
