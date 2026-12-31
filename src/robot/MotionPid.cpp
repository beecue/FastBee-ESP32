#include "core/FeatureFlags.h"

#if FASTBEE_ENABLE_PID_CONTROL
#include "robot/MotionPid.h"
#include <algorithm>
#include <cmath>

namespace FastBee::Robot
{
bool MotionPid::valid(const MotionPidConfig& c)
{
    return c.sourceId && c.outputId && c.sourceId != c.outputId && c.owner && c.unit &&
           c.periodUs && c.periodUs <= INT32_MAX / 2 && c.maxAgeUs && c.maxAgeUs <= INT32_MAX &&
           std::isfinite(c.kp) && std::isfinite(c.ki) && std::isfinite(c.kd) &&
           std::isfinite(c.minimum) && std::isfinite(c.maximum) && c.minimum < c.maximum &&
           std::isfinite(c.integralLimit) && c.integralLimit >= 0 && (!c.ki || c.integralLimit > 0);
}

bool MotionPid::begin(const MotionPidConfig& config)
{
    if (config_.owner || !valid(config)) return false;
    config_ = config;
    reset();
    return true;
}

void MotionPid::reset()
{
    haveStamp_ = false;
    primed_ = false;
    manual_ = false;
    integral_ = 0;
}

void MotionPid::end()
{
    reset();
    config_ = {};
}

bool MotionPid::accepts(uint32_t nowUs, float target, const MotionPidSample& s) const
{
    return s.valid && s.sourceId == config_.sourceId && s.unit == config_.unit &&
           nowUs - s.stampUs < config_.maxAgeUs && std::isfinite(s.value) && std::isfinite(target);
}

MotionPidResult MotionPid::reject(uint32_t nowUs)
{
    // Require a post-fault observation even after an overdue frame or failed
    // manual transfer. Never advance the watermark from an untrusted stamp.
    if (!haveStamp_ || nowUs - previousStamp_ <= INT32_MAX) previousStamp_ = nowUs;
    haveStamp_ = true;
    primed_ = manual_ = false;
    integral_ = 0;
    return MotionPidResult::Rejected;
}

bool MotionPid::track(uint32_t nowUs, uint64_t owner, float target, const MotionPidSample& s, float manualOutput)
{
    if (!owner || owner != config_.owner) return false;
    const float bias = manualOutput - config_.kp * (target - s.value);
    if (!accepts(nowUs, target, s) || (haveStamp_ && s.stampUs - previousStamp_ > INT32_MAX) ||
        !std::isfinite(bias) || !std::isfinite(manualOutput) ||
        manualOutput < config_.minimum || manualOutput > config_.maximum)
    {
        reject(nowUs);
        return false;
    }
    integral_ = config_.ki ? std::clamp(bias, -config_.integralLimit, config_.integralLimit) : 0;
    manual_ = true;
    previousUs_ = nowUs;
    previousStamp_ = s.stampUs;
    previousValue_ = s.value;
    primed_ = haveStamp_ = true;
    return true;
}

MotionPidResult MotionPid::step(uint32_t nowUs, uint64_t owner, float target, const MotionPidSample& s, float& output)
{
    output = 0;
    if (!owner || owner != config_.owner) return MotionPidResult::Rejected;
    if (!accepts(nowUs, target, s)) return reject(nowUs);

    const uint32_t elapsed = primed_ ? nowUs - previousUs_ : config_.periodUs;
    if (elapsed < config_.periodUs) return MotionPidResult::Waiting;
    if (elapsed >= 2 * config_.periodUs ||
        (haveStamp_ && (s.stampUs == previousStamp_ || s.stampUs - previousStamp_ > INT32_MAX))) return reject(nowUs);

    const float dt = static_cast<float>(elapsed) * 1e-6f;
    const float error = target - s.value;
    // Differentiate the measurement so a target step cannot kick the actuator.
    const float slope = primed_ && !manual_ ? (s.value - previousValue_) / dt : 0;
    const float base = config_.kp * error - config_.kd * slope;
    const float increment = manual_ ? 0 : config_.ki * error * dt;
    const float sum = integral_ + increment;
    if (!std::isfinite(base) || !std::isfinite(sum)) return reject(nowUs);
    const float next = std::clamp(sum, -config_.integralLimit, config_.integralLimit);
    if (!std::isfinite(base + next)) return reject(nowUs);
    // Allow integration up to the output limit and always allow unwinding.
    if (next > integral_ && base + next > config_.maximum)
        integral_ = std::max(integral_, config_.maximum - base);
    else if (next < integral_ && base + next < config_.minimum)
        integral_ = std::min(integral_, config_.minimum - base);
    else
        integral_ = next;

    const float raw = base + integral_;
    if (!std::isfinite(raw)) return reject(nowUs);
    output = std::clamp(raw, config_.minimum, config_.maximum);
    previousUs_ = nowUs;
    previousStamp_ = s.stampUs;
    previousValue_ = s.value;
    primed_ = haveStamp_ = true;
    manual_ = false;
    return MotionPidResult::Output;
}
} // namespace FastBee::Robot
#endif
