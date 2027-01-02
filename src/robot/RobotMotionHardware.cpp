#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && (FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY)
#include "RobotMotionHardware.h"
#include "robot/MotionAdmission.h"
#include "robot/MotionPower.h"
#include "robot/RobotMotion.h"
#include "core/CheckedAdc.h"
#include "core/PeripheralManager.h"
#include <esp_timer.h>
#include <atomic>
#include <cmath>
#include <cstring>

namespace FastBee::Robot {
namespace {
// PM holds the outer transaction lock while these two words change.
std::atomic<uint32_t> occupied[2]{};
} // namespace

bool robotMotionPinClaimed(uint8_t pin) {
    return pin < 64 && (occupied[pin / 32].load() & (1U << (pin % 32)));
}

namespace MotionService {

bool Group::reservePins() {
    auto& pm = PeripheralManager::getInstance();
    uint64_t mask = 0;
    if (occupied[0].load() || occupied[1].load() || !idlePins(pm, board, authority, mask)) return false;
    occupied[0].store(uint32_t(mask));
    occupied[1].store(uint32_t(mask >> 32));
    reserved_ = true;
    // Missing reciprocal PM admission must fail BEFORE any IDF setup or gate claim.
    for (uint8_t pin = 0; pin < 64; ++pin) {
        if (robotMotionPinClaimed(pin) && (!pm.checkPinConflict(pin) || pm.managedPinAvailableForAdc(pin)))
            return false;
    }
    return true;
}

bool Group::pair(const Handle& h, uint8_t& first, uint8_t& second) const {
    if (!reserved_ || !h.generation || h.slot >= RobotResourceLeases::capacity) return false;
    for (uint8_t i = 0; i < board.motion.layout.count; ++i) {
        const auto& w = board.wheels[i];
        if (h.slot == pwmSlot(w.pwm) && h.owner == w.pwm.owner) {
            first = w.pwm.first;
            second = w.pwm.second;
            return true;
        }
        if (h.slot == w.counterSlot && h.owner == board.motion.layout.wheel[i].feedbackId) {
            first = w.counter.pinA;
            second = w.counter.pinB;
            return true;
        }
    }
    return false;
}

bool Group::reserve(const Handle& h, const ResourceClaim& c) {
    uint8_t first, second;
    if (!pair(h, first, second) || leases_[h.slot].generation || c.pinCount != 2 ||
        c.state != ClaimState::ACTIVE || c.pins[0] != first || c.pins[1] != second ||
        !robotMotionPinClaimed(first) || !robotMotionPinClaimed(second) ||
        RobotResourceLeases::slotFor(getCompiledBoardProfile(), c) != h.slot ||
        !RobotResourceLeases::instance().accepts(h)) return false;
    leases_[h.slot] = h;
    return true;
}

bool Group::current(const Handle& h) const {
    uint8_t first, second;
    return pair(h, first, second) && leases_[h.slot].generation == h.generation &&
        leases_[h.slot].owner == h.owner && robotMotionPinClaimed(first) && robotMotionPinClaimed(second);
}

bool Group::release(const Handle& h, bool clean) {
    uint8_t first, second;
    if (!current(h) || !pair(h, first, second) ||
        RobotResourceLeases::instance().state(h.slot) != RobotResourceLeases::State::Cleaning ||
        !clean || !authority.restoreIdle(first, second)) {
        quarantine_ = true;
        return false;
    }
    leases_[h.slot] = {};
    return true;
}

const char* Group::open() {
    if (cutoff_ || reserved_) return "MOTION_BUSY";
    auto* power = reviewedChassisPower(board, authority);
    if (!power || !power->current()) return "MOTION_STARTUP_REQUIRED";
    cutoff_ = power;
    const uint8_t count = board.motion.layout.count;
    for (uint8_t i = 0; i < count; ++i) {
        uint8_t j = i;
        while (j && pwmSlot(board.wheels[order_[j - 1]].pwm) > pwmSlot(board.wheels[i].pwm)) {
            order_[j] = order_[j - 1];
            --j;
        }
        order_[j] = i;
    }
    if (!reservePins()) return "MOTION_RESOURCE_CONFLICT";
    for (uint8_t n = 0; n < count; ++n) {
        const auto i = order_[n];
        const auto& w = board.wheels[i];
        auto& hw = wheels_[i];
        hw.outputs.emplace(*this, w.pwm);
        if (!hw.motor.begin(w.motor, *hw.outputs)) return "MOTION_GATE_FAILED";
    }
    const uint32_t start = esp_timer_get_time();
    for (uint8_t n = 0; n < count; ++n) {
        const auto i = order_[n];
        const auto& w = board.wheels[i];
        auto& hw = wheels_[i];
        hw.counter.emplace(*this, board.motion.layout.wheel[i].feedbackId, w.counterSlot);
        if (!hw.feedback.begin(w.counter, *hw.counter, start)) return "MOTION_PCNT_FAILED";
    }
    // Discard the staggered startup window while inhibited. The first published
    // frame starts on one common boundary, with the same interval on all wheels.
    lastSample = esp_timer_get_time();
    for (uint8_t i = 0; i < count; ++i) {
        DriveSample baseline;
        if (!wheels_[i].feedback.sample(uint32_t(lastSample), baseline) || baseline.delta)
            return "MOTION_BASELINE_FAILED";
    }
    if (!control.begin(board.motion, *this, uint32_t(lastSample))) return "MOTION_START_FAILED";
    return nullptr;
}

bool Group::healthy() const {
    if (!reserved_ || quarantine_ || !cutoff_ || reviewedChassisPower(board, authority) != cutoff_ ||
        PeripheralManager::getInstance().getConfigurationReviewVersion() != board.peripheralVersion) return false;
    const auto& table = RobotResourceLeases::instance();
    for (uint8_t i = 0; i < board.motion.layout.count; ++i) {
        const auto& w = board.wheels[i];
        const auto& hw = wheels_[i];
        if (!hw.outputs || !hw.counter || hw.feedback.faulted() ||
            hw.motor.state() == DriveMotorState::Fault || hw.motor.state() == DriveMotorState::Quarantined ||
            !table.accepts(leases_[w.counterSlot]) || !table.accepts(leases_[pwmSlot(w.pwm)]) ||
            !static_cast<const DriveOutputs&>(*hw.outputs).current()) return false;
    }
    return true;
}

void Group::tick(uint64_t now) {
    if (!cutoff_ || !reserved_) return;
    MotionInputs inputs;
    const auto& lease = control.status().permit;
    const auto safety = authority.observe(board);
    inputs.interlocksOk = cutoff_ && cutoff_->current() &&
        approved(board, safety, esp_timer_get_time()) && safety.interlocksOk &&
        now >= lastSample && now - lastSample < MotionPeriodUs * 2 && healthy();
    inputs.permitCurrent = lease.generation && authority.actorActive(lease.actor);
    inputs.stoppedConfirmed = safety.stoppedConfirmed && safety.stampUs > stoppedAt_;
    bool exceeded = false;
    for (uint8_t i = 0; i < board.motion.layout.count; ++i) {
        DriveSample sample;
        if (wheels_[i].feedback.sample(uint32_t(now), sample)) {
            const auto& wheel = board.motion.layout.wheel[i];
            inputs.wheel[i] = {wheel.feedbackId, sample.stampUs, sample.elapsedUs,
                               sample.delta, sample.valid && sample.directionKnown};
            if (stoppedAt_) {
                // Conservative per-wheel travel, including the first straddling
                // sample. It can trigger a lock, never confirm a physical stop.
                stoppingTravelMm_[i] += std::abs(double(sample.delta)) * 3141.592653589793 *
                    board.motion.layout.diameterM / (double(wheel.countsPerRev) * wheel.gearRatio);
                if (stoppingTravelMm_[i] > board.stoppingDistanceMm) exceeded = true;
            }
        }
    }
    lastSample = now;
    control.tick(uint32_t(esp_timer_get_time()), inputs);
    if (stoppedAt_ && now > stoppedAt_ && now - stoppedAt_ > board.stoppingTimeUs) exceeded = true;
    if (exceeded && !control.status().estop) {
        authority.trip();
        control.emergencyStop();
    }
    if (control.status().stoppedConfirmed) stoppedAt_ = 0;
}

bool Group::write(const OrdinaryControl::Permit& permit, const int16_t* demand, uint8_t count) {
    if (!cutoff_ || !reserved_ || reviewedChassisPower(board, authority) != cutoff_) return false;
    const auto& active = control.status().permit;
    const auto safety = authority.observe(board);
    if (stopRequested() || !demand || count != board.motion.layout.count ||
        !permit.generation || permit.generation != active.generation || permit.operation != active.operation ||
        !OrdinaryControl::sameActor(permit.actor, active.actor) || !authority.actorActive(permit.actor) ||
        !approved(board, safety, esp_timer_get_time()) || !safety.interlocksOk || safety.emergencyLatched ||
        !healthy()) return false;
    const auto now = uint64_t(esp_timer_get_time());
    const auto window = control.outputWindowUs(uint32_t(now));
    if (!window || !cutoff_->arm(permit, now + window)) return false;
    const auto authorized = [&]() {
        if (reviewedChassisPower(board, authority) != cutoff_ || !cutoff_->current()) return false;
        const auto latest = authority.observe(board); // includes the armed hardware receipt
        return approved(board, latest, esp_timer_get_time()) && latest.interlocksOk &&
               !latest.emergencyLatched && authority.actorActive(permit.actor);
    };
    for (uint8_t i = 0; i < count; ++i) {
        if (!authorized() || stopRequested() ||
            uint64_t(esp_timer_get_time()) - lastSample >= board.motion.maxSampleAgeUs ||
            !wheels_[i].motor.setTarget(demand[i]) || !wheels_[i].motor.tick(uint32_t(lastSample))) return false;
    }
    return authorized() && !stopRequested();
}

bool Group::stop() {
    if (!stoppedAt_) {
        stoppedAt_ = esp_timer_get_time();
        for (auto& distance : stoppingTravelMm_) distance = 0;
    }
    bool stopped = cutoff_ ? cutoff_->stop() : !reserved_;
    for (auto& hw : wheels_) if (!hw.motor.stop()) stopped = false;
    if (!stopped) authority.trip();
    return stopped;
}

bool Group::close() {
    if (!cutoff_) return !reserved_;
    // R35 retains a failed sink. Never release any of its drivers underneath it.
    if (!control.end() || !stop()) return false;
    bool clean = true;
    for (uint8_t n = board.motion.layout.count; n; --n) {
        auto& hw = wheels_[order_[n - 1]];
        if (!hw.feedback.end() || (hw.counter && hw.counter->quarantined())) clean = false;
    }
    for (uint8_t n = board.motion.layout.count; n; --n) {
        auto& hw = wheels_[order_[n - 1]];
        if (!hw.motor.end() || (hw.outputs && hw.outputs->quarantined())) clean = false;
    }
    for (const auto& lease : leases_) if (lease.generation) clean = false;
    if (!clean || quarantine_) {
        authority.trip();
        return false; // retain all group pins and owner objects until controlled restart
    }
    if (reserved_) {
        occupied[0].store(0);
        occupied[1].store(0);
        reserved_ = false;
    }
    cutoff_ = nullptr;
    return true;
}

} // namespace MotionService
} // namespace FastBee::Robot
#endif
