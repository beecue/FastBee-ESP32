#pragma once

#include "core/FeatureFlags.h"

#if FASTBEE_ENABLE_PID_CONTROL
#if !FASTBEE_CUSTOM_FEATURES || !FASTBEE_ENABLE_ROBOT_PREVIEW || !CHIP_IS_ESP32S3
#error "PID control requires the custom ESP32-S3 robot profile"
#endif
#include <stdint.h>

namespace FastBee::Robot
{
// Nonzero keys resolve to validated local bindings, never raw client identifiers.
constexpr uint16_t MotionRpmUnit = 1;

struct MotionPidConfig
{
    uint32_t sourceId = 0;
    uint32_t outputId = 0;
    uint64_t owner = 0;
    uint16_t unit = 0;
    uint32_t periodUs = 0;
    uint32_t maxAgeUs = 0;
    float kp = 0;
    float ki = 0;
    float kd = 0;
    float minimum = 0;
    float maximum = 0;
    float integralLimit = 0; // absolute integral contribution in output units
};

struct MotionPidSample
{
    uint32_t sourceId = 0;
    uint16_t unit = 0;
    uint32_t stampUs = 0;
    float value = 0;
    bool valid = false;
};

enum class MotionPidResult : uint8_t
{
    Rejected,
    Waiting,
    Output
};

// One caller serializes configuration, scheduling and the external output lease.
// Only Output authorizes use of the returned value. Rejected requires safe output.
class MotionPid
{
public:
    static bool valid(const MotionPidConfig& config);
    bool begin(const MotionPidConfig& config);
    MotionPidResult step(uint32_t nowUs, uint64_t owner, float target, const MotionPidSample& sample, float& output);
    bool track(uint32_t nowUs, uint64_t owner, float target, const MotionPidSample& sample, float manualOutput);
    void reset();
    void end();

private:
    bool accepts(uint32_t nowUs, float target, const MotionPidSample& sample) const;
    MotionPidResult reject(uint32_t nowUs);

    MotionPidConfig config_{};
    uint32_t previousUs_ = 0;
    uint32_t previousStamp_ = 0;
    float previousValue_ = 0;
    float integral_ = 0;
    bool haveStamp_ = false;
    bool primed_ = false;
    bool manual_ = false;
};
} // namespace FastBee::Robot
#endif
