#pragma once

#include "robot/MotionChassis.h"
#if FASTBEE_ENABLE_CHASSIS || FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
#include <cmath>

namespace FastBee::Robot
{
inline bool validWheelBinding(const MotionLayout& layout, uint8_t index)
{
    const auto& w = layout.wheel[index];
    if (!w.motorId || w.motorId == w.feedbackId || (w.driveSign != 1 && w.driveSign != -1) ||
        !std::isfinite(w.maxRpm) || w.maxRpm <= 0 || !std::isfinite(w.maxRpmPerSecond) ||
        w.maxRpmPerSecond * 0.01f <= 0) return false;
    for (uint8_t i = 0; i < index; ++i)
    {
        const auto& other = layout.wheel[i];
        if (w.motorId == other.motorId || w.feedbackId == other.motorId || other.feedbackId == w.motorId ||
            (w.feedbackId && w.feedbackId == other.feedbackId)) return false;
    }
    return true;
}

inline bool validFeedback(const MotionWheel& w)
{
    return w.feedbackId && w.feedbackId != w.motorId && w.countsPerRev &&
           (w.feedbackSign == 1 || w.feedbackSign == -1) &&
           std::isfinite(w.maxMeasuredRpm) && w.maxMeasuredRpm >= w.maxRpm;
}

// All deltas are captured on a common clock boundary. Repeated, skipped and out-of-order
// frames cannot be folded into a later interval, including across the uint32 clock wrap.
inline bool readMotorRpm(const MotionWheel& w, const MotionSample& s, uint32_t stampUs, uint32_t elapsedUs,
                         float& rpm)
{
    if (!s.valid || !validFeedback(w) || s.feedbackId != w.feedbackId ||
        s.stampUs != stampUs || s.elapsedUs != elapsedUs ||
        elapsedUs < MotionPeriodUs / 2 || elapsedUs >= MotionPeriodUs + MotionPeriodUs / 2) return false;
    const double value = static_cast<double>(s.delta) * w.feedbackSign * 60000000.0 /
                         (static_cast<double>(elapsedUs) * w.countsPerRev);
    if (!std::isfinite(value) || std::abs(value) > w.maxMeasuredRpm) return false;
    rpm = static_cast<float>(value);
    return true;
}
} // namespace FastBee::Robot
#endif
