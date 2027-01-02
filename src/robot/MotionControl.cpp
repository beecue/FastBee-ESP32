#include "core/FeatureFlags.h"

#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_CHASSIS
#include "robot/MotionControl.h"
#include "MotionFeedback.h"
#include <algorithm>

namespace FastBee::Robot
{
namespace
{
bool needsFeedback(const MotionConfig& config)
{
#if FASTBEE_ENABLE_ODOMETRY
    if (config.odometry) return true;
#endif
    return config.closedLoop;
}

} // namespace

bool MotionControl::valid(const MotionConfig& c)
{
    const MotionLayout& l = c.layout;
    if (!l.count || l.count > MotionMaxWheels || c.maxPermille <= 0 || c.maxPermille > 1000 ||
        !c.commandTimeoutUs || c.commandTimeoutUs > c.leaseTimeoutUs || c.leaseTimeoutUs > INT32_MAX ||
        (needsFeedback(c) && (!c.maxSampleAgeUs || c.maxSampleAgeUs > MotionPeriodUs))) return false;
#if FASTBEE_ROBOT_PROFILE == 1 || FASTBEE_ROBOT_PROFILE == 5
    if (l.count > 2) return false;
#endif
#if FASTBEE_ENABLE_CHASSIS
    if (l.differential && !MotionChassis::valid(l)) return false;
    if (!l.differential && !c.closedLoop) return false;
#else
    if (!c.closedLoop) return false;
#endif
#if FASTBEE_ENABLE_ODOMETRY
    if (c.odometry && !l.differential) return false;
#endif
#if !FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    if (c.closedLoop) return false;
#endif
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY
    if (needsFeedback(c) && (c.stallTimeoutUs < MotionPeriodUs || c.stallTimeoutUs > INT32_MAX ||
                             !std::isfinite(c.stallTargetRpm) || !std::isfinite(c.movingRpm) ||
                             c.movingRpm <= 0 || c.movingRpm >= c.stallTargetRpm)) return false;
#endif
    for (uint8_t i = 0; i < l.count; ++i)
    {
        const auto& w = l.wheel[i];
        if (!validWheelBinding(l, i)) return false;
        if (needsFeedback(c) ? !validFeedback(w) : w.feedbackId != 0) return false;
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY
        if (needsFeedback(c) && c.stallTargetRpm > w.maxRpm) return false;
#endif
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        if (c.closedLoop)
        {
            const auto& p = c.pid[i];
            if (!MotionPid::valid(p) || p.unit != MotionRpmUnit || p.sourceId != w.feedbackId ||
                p.outputId != w.motorId || p.periodUs != MotionPeriodUs || p.maxAgeUs != c.maxSampleAgeUs ||
                p.minimum >= 0 || p.minimum < -c.maxPermille || p.maximum <= 0 || p.maximum > c.maxPermille ||
                p.kp < 0 || p.ki < 0 || p.kd < 0 || (!p.kp && !p.ki)) return false;
        }
#endif
    }
    return true;
}

bool MotionControl::begin(const MotionConfig& config, MotionSink& sink, uint32_t nowUs)
{
    if (sink_ || !valid(config)) return false;
    config_ = config;
    sink_ = &sink;
    haveFrame_ = ready_ = false;
    lastTickUs_ = nowUs;
    nextUs_ = nowUs + MotionPeriodUs;
    state_.timing = {};
    state_.feedbackValid = false;
#if FASTBEE_ENABLE_ODOMETRY
    odometry_.reset();
#endif
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    if (config_.closedLoop)
    {
        for (uint8_t i = 0; i < config_.layout.count; ++i)
        {
            if (!pid_[i].begin(config_.pid[i]))
            {
                end();
                return false;
            }
        }
    }
#endif
    // Retain a failing sink for explicit stop/cleanup. Never replace it with a new binding.
    return halt(MotionFault::None, true, false);
}

bool MotionControl::end()
{
    if (!sink_) return true;
    if (!halt(MotionFault::None, true, false)) return false;
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    for (auto& pid : pid_) pid.end();
#endif
#if FASTBEE_ENABLE_ODOMETRY
    odometry_.invalidate();
#endif
    sink_ = nullptr;
    state_.feedbackValid = false;
    config_ = MotionConfig{};
    // The generation watermark and fault locks survive teardown and configuration changes.
    return true;
}

bool MotionControl::halt(MotionFault reason, bool release, bool lock, uint8_t wheel)
{
    if (!state_.locked || reason == MotionFault::Emergency)
    {
        state_.fault = reason;
        state_.faultWheel = wheel;
    }
    if (reason == MotionFault::Emergency) state_.estop = true;
    state_.locked |= lock;
    ready_ = false;
    state_.stoppedConfirmed = false;
    state_.targetActive = false;
    state_.appliedSequence = 0;
    for (uint8_t i = 0; i < MotionMaxWheels; ++i)
    {
        state_.targetRpm[i] = state_.limitedRpm[i] = 0;
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        pid_[i].reset();
#endif
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY
        stalledUs_[i] = 0;
#endif
    }
    if (release) state_.permit = {};
    const bool accepted = sink_ && sink_->stop();
    state_.outputUnknown = !accepted;
    if (!accepted)
    {
        state_.locked = true;
        if (!state_.estop) state_.fault = MotionFault::Output;
        state_.faultWheel = MotionMaxWheels;
        state_.permit = {};
    }
    return accepted;
}

bool MotionControl::emergencyStop()
{
    emergency_.exchange(false);
    return halt(MotionFault::Emergency, true, true);
}

bool MotionControl::processEmergency()
{
    if (!emergency_.exchange(false)) return false;
    halt(MotionFault::Emergency, true, true);
    return true;
}

bool MotionControl::reset()
{
    if (processEmergency() || !sink_ || !ready_ || !state_.locked || state_.permit.generation ||
        !state_.stoppedConfirmed || state_.outputUnknown) return false;
    state_.locked = state_.estop = false;
    state_.fault = MotionFault::None;
    state_.faultWheel = MotionMaxWheels;
    return true;
}

#if FASTBEE_ENABLE_ODOMETRY
bool MotionControl::resetOdometry()
{
    if (processEmergency() || !config_.odometry || !ready_ || state_.permit.generation ||
        !state_.stoppedConfirmed || state_.outputUnknown) return false;
    odometry_.reset();
    return true;
}
#endif

bool MotionControl::matches(const Permit& permit) const
{
    return sink_ && permit.generation && state_.permit.generation == permit.generation &&
           state_.permit.operation == permit.operation && OrdinaryControl::sameActor(state_.permit.actor, permit.actor);
}

bool MotionControl::fresh(uint32_t nowUs) const
{
    return ready_ && nowUs - lastTickUs_ < MotionPeriodUs &&
           (!needsFeedback(config_) || (state_.feedbackValid && nowUs - state_.sampleUs < config_.maxSampleAgeUs));
}

bool MotionControl::acquire(const Permit& permit, uint32_t nowUs, uint32_t commandTimeoutUs)
{
    if (processEmergency() || !sink_ || !fresh(nowUs) || !state_.stoppedConfirmed || state_.locked ||
        state_.permit.generation || permit.operation <= operationThrough_ || !permit.actor.identity ||
        !OrdinaryControl::validSource(permit.actor.source) || permit.generation <= grantedThrough_ ||
        commandTimeoutUs > config_.commandTimeoutUs) return false;
    state_.permit = permit;
    grantedThrough_ = permit.generation;
    operationThrough_ = permit.operation;
    state_.sequence = state_.appliedSequence = 0;
    state_.fault = MotionFault::None;
    commandTimeoutUs_ = commandTimeoutUs ? commandTimeoutUs : config_.commandTimeoutUs;
    acquiredUs_ = issuedUs_ = nowUs;
    return true;
}

bool MotionControl::retireForTakeover(const OrdinaryControl::Request& review)
{
    using namespace OrdinaryControl;
    if (processEmergency() || !state_.permit.generation || !review.overrideConfirmed) return false;
    Lease active{};
    active.actor = state_.permit.actor;
    active.operation = state_.permit.operation;
    active.generation = state_.permit.generation;
    active.retiredThrough = operationThrough_;
    active.phase = Phase::Producing;
    // The ordinary policy checks identity, review generation, operation and source priority.
    // The motion task enforces the independent lease deadline. Retirement grants no new permit.
    if (inspect(active, review, 0, false) != Decision::RetireForOverride) return false;
    return halt(MotionFault::None, true, false);
}

bool MotionControl::revoke(const Permit& permit)
{
    if (processEmergency() || !matches(permit)) return false;
    return halt(MotionFault::None, true, false);
}

bool MotionControl::stop(const Permit& permit, uint64_t sequence)
{
    if (processEmergency() || !matches(permit) || sequence <= state_.sequence) return false;
    state_.sequence = sequence;
    if (!halt(MotionFault::None, false, false)) return false;
    state_.appliedSequence = sequence;
    return true;
}

bool MotionControl::checkDeadlines(uint32_t nowUs)
{
    if (!state_.permit.generation) return true;
    if (nowUs - acquiredUs_ >= config_.leaseTimeoutUs)
        halt(MotionFault::LeaseExpired, true, false);
    else if (state_.targetActive && nowUs - issuedUs_ >= commandTimeoutUs_)
        halt(MotionFault::CommandExpired, true, false);
    else
        return true;
    return false;
}

bool MotionControl::submit(const Permit& permit, uint64_t sequence, uint32_t issuedUs, uint32_t nowUs,
                           const float* rpm, uint8_t count)
{
#if FASTBEE_ENABLE_CHASSIS
    if (config_.layout.differential) return false; // no single-wheel bypass while owned by a chassis
#endif
    return acceptRpm(permit, sequence, issuedUs, nowUs, rpm, count);
}

#if FASTBEE_ENABLE_CHASSIS
bool MotionControl::drive(const Permit& permit, uint64_t sequence, uint32_t issuedUs, uint32_t nowUs,
                          float speedMps, float yawRadps)
{
    if (!config_.layout.differential) return false;
    float rpm[MotionMaxWheels]{};
    const auto& layout = config_.layout;
    const bool ok = MotionChassis::split(layout, speedMps, yawRadps, rpm);
    return acceptRpm(permit, sequence, issuedUs, nowUs, ok ? rpm : nullptr, layout.count);
}
#endif

bool MotionControl::acceptRpm(const Permit& permit, uint64_t sequence, uint32_t issuedUs, uint32_t nowUs,
                              const float* rpm, uint8_t count)
{
    if (processEmergency() || !matches(permit) || !checkDeadlines(nowUs) || sequence <= state_.sequence) return false;
    if (!fresh(nowUs) || nowUs - issuedUs >= commandTimeoutUs_ ||
        nowUs - issuedUs > nowUs - issuedUs_) return false;
    const auto reject = [this]()
    {
        halt(MotionFault::InvalidTarget, true, true);
        return false;
    };
    if (!rpm || count != config_.layout.count) return reject();
    bool moving = false;
    for (uint8_t i = 0; i < count; ++i)
    {
        if (!std::isfinite(rpm[i]) || std::abs(rpm[i]) > config_.layout.wheel[i].maxRpm) return reject();
        moving |= rpm[i] != 0;
    }
    if (!moving) return stop(permit, sequence);
    if (!state_.targetActive && (!state_.stoppedConfirmed || nowUs - issuedUs > nowUs - lastTickUs_)) return false;
    std::copy_n(rpm, count, state_.targetRpm);
    issuedUs_ = issuedUs;
    state_.sequence = sequence;
    state_.targetActive = true;
    return true;
}

bool MotionControl::readFeedback(uint32_t nowUs, const MotionInputs& inputs, uint8_t& failedWheel)
{
    state_.feedbackValid = false;
    if (!needsFeedback(config_)) return true;
    const auto& l = config_.layout;
    const uint32_t stamp = inputs.wheel[0].stampUs;
    const uint32_t elapsed = inputs.wheel[0].elapsedUs;
    if (nowUs - stamp >= config_.maxSampleAgeUs || (haveFrame_ && stamp - state_.sampleUs != elapsed)) return false;
    float measured[MotionMaxWheels]{};
    for (uint8_t i = 0; i < l.count; ++i)
    {
        if (!readMotorRpm(l.wheel[i], inputs.wheel[i], stamp, elapsed, measured[i]))
        {
            failedWheel = i;
            return false;
        }
    }
#if FASTBEE_ENABLE_CHASSIS
    if (l.differential && !MotionChassis::twist(l, measured, state_.speedMps, state_.yawRadps)) return false;
#endif
    std::copy_n(measured, l.count, state_.measuredRpm);
    state_.feedbackValid = haveFrame_ = true;
    state_.sampleUs = stamp;
#if FASTBEE_ENABLE_ODOMETRY
    // Loss of an odometry origin does not turn valid RPM feedback into a fictitious zero.
    if (config_.odometry) odometry_.update(l, inputs.wheel, nowUs);
#endif
    return true;
}

bool MotionControl::tick(uint32_t nowUs, const MotionInputs& inputs)
{
    if (!sink_) return false;
    const uint32_t slot = nextUs_;
    const uint32_t interval = nowUs - lastTickUs_;
    const bool timely = interval >= MotionPeriodUs / 2 && interval < MotionPeriodUs + MotionPeriodUs / 2 &&
                        nowUs - slot + MotionPeriodUs / 2 < MotionPeriodUs;
    lastTickUs_ = nowUs;
    nextUs_ = (timely ? slot : nowUs) + MotionPeriodUs; // skip missed slots, never replay them
    bool stoppedNow = processEmergency();
    auto& timing = state_.timing;
    if (timing.cycles < UINT32_MAX)
    {
        const uint32_t deviation = std::min(nowUs - slot, slot - nowUs);
        ++timing.cycles;
        if (deviation > 1000) ++timing.outsideOneMs;
        if (!timely) ++timing.rejectedIntervals;
        timing.maxIntervalUs = std::max(timing.maxIntervalUs, interval);
        timing.maxDeviationUs = std::max(timing.maxDeviationUs, deviation);
    }
    if (!state_.locked)
    {
        if (!inputs.interlocksOk || !timely)
        {
            halt(timely ? MotionFault::Interlock : MotionFault::Timing, true, true);
            stoppedNow = true;
        }
        else if (state_.permit.generation && !inputs.permitCurrent)
        {
            halt(MotionFault::PermitLost, true, false);
            stoppedNow = true;
        }
        else if (!checkDeadlines(nowUs))
            stoppedNow = true;
    }

    uint8_t failedWheel = MotionMaxWheels;
    if (!timely || !readFeedback(nowUs, inputs, failedWheel))
    {
        state_.feedbackValid = haveFrame_ = ready_ = false;
        state_.stoppedConfirmed = false;
#if FASTBEE_ENABLE_ODOMETRY
        if (config_.odometry) odometry_.invalidate();
#endif
        if (!state_.locked)
        {
            if (!stoppedNow)
                halt(MotionFault::Feedback, true, true, failedWheel);
            else
            {
                // Revocation/timeout already stopped the group. Latch the simultaneous
                // feedback loss without dispatching a second stop in the same cycle.
                state_.fault = MotionFault::Feedback;
                state_.faultWheel = failedWheel;
                state_.locked = true;
            }
        }
        return false;
    }
    ready_ = inputs.interlocksOk && !stoppedNow && !state_.outputUnknown;
    state_.stoppedConfirmed = ready_ && inputs.stoppedConfirmed;
    if (state_.feedbackValid)
    {
        for (uint8_t i = 0; i < config_.layout.count; ++i)
            if (inputs.wheel[i].delta) state_.stoppedConfirmed = false;
    }
    if (!ready_ || state_.locked || processEmergency()) return false;
    if (!state_.targetActive) return true;
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY
    // Evaluate the just-completed physical interval before computing the next group output.
    // Use the previous target even if another command has already replaced it in the mailbox.
    if (state_.feedbackValid)
    {
        for (uint8_t i = 0; i < config_.layout.count; ++i)
        {
            const float previous = state_.limitedRpm[i];
            const float measured = state_.measuredRpm[i];
            const bool moving = std::abs(measured) >= config_.movingRpm;
            if (moving && previous != 0 && (measured < 0) != (previous < 0))
            {
                halt(MotionFault::Reversed, true, true, i);
                return false;
            }
            if (std::abs(previous) >= config_.stallTargetRpm && !moving)
            {
                stalledUs_[i] += inputs.wheel[i].elapsedUs;
                if (stalledUs_[i] >= config_.stallTimeoutUs)
                {
                    halt(MotionFault::Stall, true, true, i);
                    return false;
                }
            }
            else
                stalledUs_[i] = 0;
        }
    }
#endif
    return apply(slot);
}

bool MotionControl::apply(uint32_t scheduledUs)
{
#if !FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    (void)scheduledUs;
#endif
    const auto& l = config_.layout;
    double fraction = 1;
    for (uint8_t i = 0; i < l.count; ++i)
    {
        float acceleration = l.wheel[i].maxRpmPerSecond;
#if FASTBEE_ENABLE_CHASSIS
        if (l.differential)
            acceleration = std::min(acceleration, MotionChassis::rpmPerMps(l, i) * l.maxAccelMps2);
#endif
        const double step = acceleration * (MotionPeriodUs * 1e-6);
        const double change = std::abs(static_cast<double>(state_.targetRpm[i]) - state_.limitedRpm[i]);
        if (change > step) fraction = std::min(fraction, step / change);
    }

    int16_t demand[MotionMaxWheels]{};
    for (uint8_t i = 0; i < l.count; ++i)
    {
        const float previous = state_.limitedRpm[i];
        const double delta = static_cast<double>(state_.targetRpm[i]) - previous;
        float next = static_cast<float>(previous + fraction * delta);
        float duty = 0;
        // Pass through zero for a reversal and let the managed driver enforce its dead time.
        if (previous != 0 && (previous < 0) != (next < 0)) next = 0;
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY
        const float measured = state_.measuredRpm[i];
        if (state_.feedbackValid && std::abs(measured) >= config_.movingRpm && (measured < 0) != (next < 0))
            next = 0;
#endif
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        if (config_.closedLoop)
        {
            if (next == 0)
                pid_[i].reset();
            else
            {
                const auto& binding = config_.pid[i];
                // Real sample age and actual count interval were checked in readFeedback.
                // Integrate the PID on the fixed schedule, not arrival jitter.
                MotionPidSample sample{binding.sourceId, MotionRpmUnit, scheduledUs, measured, true};
                if (pid_[i].step(scheduledUs, binding.owner, next, sample, duty) != MotionPidResult::Output)
                {
                    halt(MotionFault::Feedback, true, true, i);
                    return false;
                }
                if ((duty < 0) != (next < 0)) duty = 0; // never infer a reverse-braking strategy
            }
        }
        else
#endif
        {
            duty = (next / l.wheel[i].maxRpm) * config_.maxPermille;
        }
        state_.limitedRpm[i] = next;
        demand[i] = static_cast<int16_t>(std::lround(duty) * l.wheel[i].driveSign);
    }
    if (processEmergency()) return false;
    state_.stoppedConfirmed = false;
    const bool written = sink_->write(state_.permit, demand, l.count);
    if (processEmergency()) return false;
    if (!written)
    {
        halt(MotionFault::Output, true, true);
        return false;
    }
    state_.appliedSequence = state_.sequence;
    return true;
}
} // namespace FastBee::Robot
#endif
