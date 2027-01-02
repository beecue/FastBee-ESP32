#pragma once

#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_PID_CONTROL || (FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && FASTBEE_ENABLE_ODOMETRY)
#include "core/OrdinaryControlPolicy.h"
#if FASTBEE_ENABLE_ROBOT_BATTERY
#include "robot/RobotSensors.h"
#endif
#include <esp_timer.h>

namespace FastBee::Robot {

// Independent physical cutoff feedback. A cached request, PM acknowledgement or
// the MCU's output latch is never a receipt. All timestamps use esp_timer units.
struct MotionGateFeedback {
    uint64_t id = 0, approval = 0, stampUs = 0, deadlineUs = 0;
    OrdinaryControl::Permit owner{};
    bool valid = false, watchdogHealthy = false, emergencyReleased = false;
    bool armed = false, inhibited = false;
    // The source behind the cutoff must be physically idle before opening.
    // This also excludes a stale LEDC level left by an earlier producer.
    bool idleSignalConfirmed = false;
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && (FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY)
    uint64_t localResetUs = 0;
    bool localResetConfirmed = false;
#endif
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    // Independent readback from the commissioned device, never the last
    // request. A manual consent is single-use. A local reset has its own
    // physical edge and acknowledgement, independent of consent.
    uint64_t jogApproval = 0;
    bool jogFeedbackValid = false, jogPulse = false;
#endif
};

// Supplied only by the reviewed hardware implementation. Every call is bounded.
// The external watchdog must expire without MCU help. A trip dominates a racing
// arm and remains latched until a separate, physically confirmed local reset.
class MotionInterlock {
public:
    virtual MotionGateFeedback read() const = 0;
    virtual bool arm(const OrdinaryControl::Permit& owner, uint64_t deadlineUs) = 0;
    virtual bool inhibit() = 0;
    virtual void trip() = 0;
    virtual ~MotionInterlock() = default;
};

// Serialized by the axis/group owner. Only trip may run concurrently. Status
// reads never renew a watchdog. Command and lease expiry bound Tout. Sensors
// are checked at the write, independently of the next watchdog refresh.
class MotionPower {
public:
    using Permit = OrdinaryControl::Permit;

    MotionPower(MotionInterlock& device, uint64_t id, uint64_t approval, uint32_t ageUs, uint32_t budgetUs)
        : device_(device), id_(id), approval_(approval), age_(ageUs), budget_(budgetUs) {}

    bool current() const {
        const auto s = device_.read();
        const auto now = clockUs();
        if (!matches(s, now) || !s.watchdogHealthy || !s.emergencyReleased) return false;
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        if (s.jogPulse) return false; // Commissioning requires confirmsPulse().
#endif
        if (!deadline_) return off(s) && s.idleSignalConfirmed;
#if FASTBEE_ENABLE_ROBOT_BATTERY
        if (!robotBatteryMotionAllowed()) return false;
#endif
        return s.armed && !s.inhibited && same(s.owner, owner_) && s.stampUs >= armedAt_ &&
               s.deadlineUs == deadline_ && now < deadline_;
    }

    bool armed() const { return deadline_ && current(); }

#if FASTBEE_ENABLE_PID_CONTROL
    bool idleSince(uint64_t earliest) const {
        const auto s = device_.read();
        return !deadline_ && matches(s, clockUs()) && s.stampUs >= earliest && off(s) &&
               s.idleSignalConfirmed && s.watchdogHealthy && s.emergencyReleased;
    }
#endif

#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && (FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY)
    // Both chassis and single-wheel reset require this same fresh off-state
    // receipt from the independent gate, in addition to their own latches.
    uint64_t resetEdge() const {
        const auto s = device_.read();
        const auto now = clockUs();
        if (deadline_ || !matches(s, now) || !off(s) || !s.idleSignalConfirmed || !s.watchdogHealthy ||
            !s.emergencyReleased || !s.localResetConfirmed || !s.localResetUs ||
            s.localResetUs > s.stampUs || now - s.localResetUs >= age_) return 0;
        return s.localResetUs;
    }
#endif

#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    // Check the independent, already armed physical channel against a
    // separately observed auxiliary pulse. Never synthesize an operation
    // from a Web request or extend a deadline on the motor clock.
    bool confirmsPulse(const Permit& permit, uint64_t issued, uint64_t until) const {
#if FASTBEE_ENABLE_ROBOT_BATTERY
        if (!robotBatteryMotionAllowed()) return false;
#endif
        const auto s = device_.read();
        const auto now = clockUs();
        return !deadline_ && matches(s, now) && s.watchdogHealthy && s.emergencyReleased &&
               s.jogFeedbackValid && s.jogPulse && s.jogApproval == permit.operation &&
               s.stampUs >= issued && s.armed && !s.inhibited && same(s.owner, permit) && s.deadlineUs == until &&
               now < until && until - now <= budget_;
    }
#endif

    bool arm(const Permit& p, uint64_t until) {
#if FASTBEE_ENABLE_ROBOT_BATTERY
        if (!robotBatteryMotionAllowed()) return fail();
#endif
        if (!OrdinaryControl::validSource(p.actor.source) || !p.actor.identity || !p.operation ||
            !p.generation || (deadline_ && !same(owner_, p)) || !current()) return fail();
        const auto now = clockUs();
        if (until <= now || (deadline_ && now >= deadline_) || !budget_ || now > UINT64_MAX - budget_)
            return fail();
        armedAt_ = now;
        deadline_ = until - now < budget_ ? until : now + budget_;
        owner_ = p;
        return (device_.arm(p, deadline_) && current()) || fail();
    }

    bool stop(bool confirmIdleSignal = false) {
        // The PID session has already tripped and attempted to unroute the
        // pad. A cached contact sample from that transition cannot certify
        // the source is idle. Do not wait for a new sample under the PM lock.
        const auto prior = confirmIdleSignal ? device_.read().stampUs : 0;
        const auto before = clockUs();
        if (!device_.inhibit()) return fail();
        const auto s = device_.read();
        if (!matches(s, clockUs()) || s.stampUs < before || !off(s) ||
            (confirmIdleSignal && (s.stampUs <= prior || !s.idleSignalConfirmed))) return fail();
        deadline_ = armedAt_ = 0;
        owner_ = {};
        return true;
    }

    void trip() { device_.trip(); }

private:
    MotionInterlock& device_;
    const uint64_t id_, approval_;
    const uint32_t age_, budget_;
    Permit owner_{};
    uint64_t armedAt_ = 0, deadline_ = 0;

    static uint64_t clockUs() { return uint64_t(esp_timer_get_time()); }
    static bool same(const Permit& a, const Permit& b) {
        return a.operation == b.operation && a.generation == b.generation &&
               OrdinaryControl::sameActor(a.actor, b.actor);
    }
    static bool off(const MotionGateFeedback& s) {
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        if (s.jogPulse) return false;
#endif
        return s.inhibited && !s.armed && !s.deadlineUs && !s.owner.generation && !s.owner.operation &&
               !s.owner.actor.identity && s.owner.actor.source == OrdinaryControl::Source::None;
    }
    bool matches(const MotionGateFeedback& s, uint64_t now) const {
        return s.valid && id_ && s.id == id_ && approval_ && s.approval == approval_ &&
               s.stampUs && s.stampUs <= now && now - s.stampUs < age_;
    }
    bool fail() {
        trip();
        return false;
    }
};
}  // namespace FastBee::Robot
#endif
