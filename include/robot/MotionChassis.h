#pragma once

#include "core/FeatureFlags.h"

#if FASTBEE_ENABLE_CHASSIS || FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
#if !FASTBEE_CUSTOM_FEATURES || !FASTBEE_ENABLE_ROBOT_PREVIEW || !CHIP_IS_ESP32S3 || !FASTBEE_ENABLE_DC_MOTOR
#error "Motion requires the custom ESP32-S3 robot profile and managed motor outputs"
#endif
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP && (!FASTBEE_ENABLE_PID_CONTROL || !FASTBEE_ENABLE_PCNT)
#error "Closed-loop motion requires PID and PCNT"
#endif
#if FASTBEE_ENABLE_ODOMETRY && (!FASTBEE_ENABLE_CHASSIS || !FASTBEE_ENABLE_PCNT)
#error "Wheel odometry requires chassis and PCNT"
#endif
#include <stdint.h>

namespace FastBee::Robot
{
constexpr uint8_t MotionMaxWheels = 4;
constexpr uint32_t MotionPeriodUs = 10000;

// The binding layer resolves stable IDs to unique, revision-checked local keys.
// RPM here and in the PID is motor shaft RPM, positive for vehicle forward.
struct MotionWheel
{
    uint32_t motorId = 0;
    uint32_t feedbackId = 0;
    uint32_t countsPerRev = 0; // effective PCNT edges per motor revolution
    int8_t driveSign = 0;      // physical output sign for forward (+1 or -1)
    int8_t feedbackSign = 0;   // raw counter sign for forward (+1 or -1)
    float maxRpm = 0;
    float maxRpmPerSecond = 0;
    float maxMeasuredRpm = 0;
#if FASTBEE_ENABLE_CHASSIS
    float gearRatio = 0; // motor turns per wheel revolution
    bool left = false;
#endif
};

struct MotionLayout
{
    uint8_t count = 0;
    MotionWheel wheel[MotionMaxWheels]{};
#if FASTBEE_ENABLE_CHASSIS
    bool differential = false;
    float diameterM = 0;
    float trackM = 0;
    float maxSpeedMps = 0;
    float maxAccelMps2 = 0;
#endif
};

struct MotionSample
{
    uint32_t feedbackId = 0;
    uint32_t stampUs = 0;
    uint32_t elapsedUs = 0;
    int64_t delta = 0;
    bool valid = false; // DriveSample.valid && DriveSample.directionKnown on a verified quadrature binding
};

#if FASTBEE_ENABLE_CHASSIS
class MotionChassis
{
public:
    static bool valid(const MotionLayout& layout);
    static bool split(const MotionLayout& layout, float speedMps, float yawRadps, float (&rpm)[MotionMaxWheels]);
    static bool twist(const MotionLayout& layout, const float (&rpm)[MotionMaxWheels], float& speedMps, float& yawRadps);
    static float rpmPerMps(const MotionLayout& layout, uint8_t index);
};

#if FASTBEE_ENABLE_ODOMETRY
struct MotionPose
{
    double xM = 0;
    double yM = 0;
    double yawRad = 0;
    double distanceM = 0;       // total path of the axle midpoint, including reverse travel
    double signedDistanceM = 0; // signed arc length for a straight-line calibration run
    double turnRad = 0;         // unwrapped, including complete turns
    float speedMps = 0;
    float yawRadps = 0;
    uint32_t stampUs = 0;
    bool valid = false;
};

// Signed differences over one measured run. Use metres for straight runs and
// radians for turns, never the normalized heading or the commanded velocity.
struct MotionReference
{
    double measured = 0;
    double reference = 0;
};

// Offline arithmetic only. Does not change an active layout or grant motion.
// Repeat with independent measurements after applying the reviewed candidate.
struct MotionCalibration
{
    float suggestedDiameterM = 0;
    float suggestedTrackM = 0;
    double worstDistanceErrorM = 0;
    double worstTurnErrorRad = 0;

    static bool estimate(const MotionLayout& layout, const MotionReference* straight, uint8_t straightCount,
                         const MotionReference* turns, uint8_t turnCount, MotionCalibration& result);
    bool within(double distanceToleranceM, double turnToleranceRad) const;
};

// One coherent counter frame per control cycle, one published pose per five frames.
// A gap invalidates the trajectory until an explicit reset at a known origin.
class MotionOdometry
{
public:
    void reset();
    void invalidate();
    bool update(const MotionLayout& layout, const MotionSample (&samples)[MotionMaxWheels], uint32_t nowUs);
    const MotionPose& pose() const { return published_; }

private:
    MotionLayout layout_{};
    MotionPose current_{};
    MotionPose published_{};
    double distanceM_ = 0;
    double turnRad_ = 0;
    uint32_t elapsedUs_ = 0;
    uint8_t frames_ = 0;
    bool gap_ = false;
};
#endif
#endif
} // namespace FastBee::Robot
#endif
