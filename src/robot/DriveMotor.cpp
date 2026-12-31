#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_DC_MOTOR
#include "robot/DriveMotor.h"

namespace FastBee::Robot {

bool DriveMotor::valid(const DriveMotorConfig& c) {
    return (c.bridge == DriveBridge::Drv8835PhaseEnable || c.bridge == DriveBridge::Drv8835InIn) &&
        c.startPermille && c.startPermille <= c.maxPermille && c.maxPermille <= 1000 &&
        c.slewPermillePerSec && c.maxIntervalUs && c.maxIntervalUs < INT32_MAX &&
        c.deadTimeUs && c.deadTimeUs < INT32_MAX;
}

bool DriveMotor::begin(const DriveMotorConfig& config, DriveOutputs& outputs) {
    if (state_ != DriveMotorState::Off || !valid(config)) return false;
    if (!outputs.acquire(config)) {
        if (outputs.quarantined()) state_ = DriveMotorState::Quarantined;
        return false;
    }
    config_ = config;
    outputs_ = &outputs;
    state_ = DriveMotorState::Idle;
    if (outputs.current() && inhibit()) return true;
    end();
    return false;
}

bool DriveMotor::ready() const {
    return outputs_ && state_ != DriveMotorState::Fault && state_ != DriveMotorState::Quarantined;
}

bool DriveMotor::inhibit() {
    target_ = 0;
    brake_ = false;
    fraction_ = 0;
    if (!outputs_ || !outputs_->disable()) {
        if (outputs_) state_ = DriveMotorState::Fault;
        return false;
    }
    applied_ = 0;
    if (state_ != DriveMotorState::Fault) state_ = DriveMotorState::Idle;
    return true;
}

bool DriveMotor::fail() {
    state_ = DriveMotorState::Fault;
    inhibit();
    return false;
}

bool DriveMotor::stop() {
    if (!outputs_) return state_ == DriveMotorState::Off;
    return inhibit();
}

bool DriveMotor::end() {
    if (!outputs_) return state_ == DriveMotorState::Off;
    const bool stopped = inhibit();
    // The backend independently enforces inhibition before releasing anything.
    const bool released = outputs_->release();
    outputs_ = nullptr;
    state_ = released ? DriveMotorState::Off : DriveMotorState::Quarantined;
    return stopped && released;
}

bool DriveMotor::setTarget(int16_t signedPermille) {
    if (!ready()) return false;
    if (signedPermille > config_.maxPermille || signedPermille < -int(config_.maxPermille)) return fail();
    if (!signedPermille) return stop();
    target_ = signedPermille;
    brake_ = false;
    return true;
}

bool DriveMotor::requestBrake() {
    if (!ready()) return false;
    target_ = 0;
    brake_ = true;
    return true;
}

DriveFrame DriveMotor::frame(int16_t duty, bool brake) const {
    // https://www.ti.com/lit/ds/symlink/drv8835.pdf tables 3 and 4.
    const bool reverse = (duty < 0) != config_.reversed;
    const uint16_t magnitude = duty < 0 ? -duty : duty;
    if (config_.bridge == DriveBridge::Drv8835PhaseEnable) {
        if (brake) return {0, 0}; // ENABLE low brakes for either PHASE.
        return {uint16_t(reverse ? 1000 : 0), magnitude};
    }
    if (brake) return {1000, 1000};
    // IN/IN uses drive/coast PWM. Both inputs low is coast.
    return reverse ? DriveFrame{0, magnitude} : DriveFrame{magnitude, 0};
}

bool DriveMotor::tick(uint32_t nowUs) {
    if (!ready()) return false;
    if (!outputs_->current()) return fail();
    const uint32_t elapsed = nowUs - lastTick_;
    lastTick_ = nowUs;
    if (state_ != DriveMotorState::Idle && (!elapsed || elapsed > config_.maxIntervalUs)) return fail();
    const int16_t next = target_;
    const bool braking = brake_;
    target_ = 0;
    brake_ = false;
    if (!next && !braking) return state_ == DriveMotorState::Idle || inhibit();

    if (braking) {
        if (state_ == DriveMotorState::Braking) return true;
        if (!inhibit()) return false;
        if (!outputs_->write(frame(0, true)) || !outputs_->current()) return fail();
        state_ = DriveMotorState::Braking;
        return true;
    }

    // Always start from a fresh, inhibited interval, including after stop(),
    // after a brake, or when the target crosses zero in just one cycle.
    if (state_ != DriveMotorState::DeadTime &&
        (state_ != DriveMotorState::Driving || (applied_ < 0) != (next < 0))) {
        if (!inhibit()) return false;
        outputAt_ = outputs_->outputTimeUs(nowUs);
        state_ = DriveMotorState::DeadTime;
        return true;
    }
    const int magnitude = next < 0 ? -next : next;
    int output = magnitude;
    const uint32_t outputElapsed = outputs_->outputTimeUs(nowUs) - outputAt_;
    if (state_ == DriveMotorState::DeadTime) {
        if (outputElapsed > INT32_MAX) return fail();
        if (outputElapsed < config_.deadTimeUs) return true;
        if (output > config_.startPermille) output = config_.startPermille;
    } else {
        if (!outputElapsed || outputElapsed > config_.maxIntervalUs) return fail();
        // Do not spend sampling/lock latency as additional acceleration.
        const uint32_t rampUs = outputElapsed < elapsed ? outputElapsed : elapsed;
        const int previous = applied_ < 0 ? -applied_ : applied_;
        const uint64_t budget = uint64_t(rampUs) * config_.slewPermillePerSec + fraction_;
        const int step = budget >= 1000000000ULL ? 1000 : int(budget / 1000000);
        if (output > previous + step) output = previous + step;
        if (output < previous - step) output = previous - step;
        fraction_ = output == magnitude ? 0 : uint32_t(budget % 1000000);
    }
    const int16_t signedOutput = int16_t(next < 0 ? -output : output);
    // A trip can race the final register/gate write. Inhibit immediately and
    // never acknowledge a stale command as the current applied output.
    if (!outputs_->write(frame(signedOutput, false)) || !outputs_->current()) return fail();
    outputAt_ = outputs_->outputTimeUs(nowUs);
    applied_ = signedOutput;
    state_ = DriveMotorState::Driving;
    return true;
}

} // namespace FastBee::Robot
#endif
