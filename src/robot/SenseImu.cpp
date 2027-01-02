#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_IMU_ICM42670P
#include "robot/SenseImu.h"
#include <cmath>
#include <cstring>
#include <new>

namespace FastBee::Robot {
namespace {
// TDK DS-000451 rev 1.0 §§ 9, 14–15. Bank 0, 50 Hz low-noise mode.
// https://invensense.tdk.com/wp-content/uploads/2021/07/DS-000451-ICM-42670-P-v1.0.pdf
constexpr uint8_t Who = 0x75, Icm42670P = 0x67, Power = 0x1f, BothLowNoise = 0x0f;
constexpr uint8_t Gyro = 0x20, Accel = 0x21, Data = 0x0b, Format = 0x35;
constexpr uint8_t IntConfig = 0x06, Source = 0x2b, Ready = 0x39;
constexpr uint8_t Settings[] = {Gyro, Accel, IntConfig, Source};
constexpr float Gravity = 9.80665f, Radians = 0.017453292519943295f;
constexpr uint32_t WarmupMs = 50, PeriodMs = 20;

bool setting(uint16_t range, uint16_t largest, uint8_t& out) {
    for (unsigned i = 0; i != 4; ++i) {
        if (range == (largest >> i)) {
            out = static_cast<uint8_t>((i << 5) | 0x0a);
            return true;
        }
    }
    return false;
}

} // namespace

bool ImuBias::validFor(uint8_t accelG, uint16_t gyroDps) const {
    if (!calibrated) return true;
    for (int i = 0; i < 3; ++i) {
        if (!(std::fabs(accelMps2[i]) < accelG * Gravity) ||
            !(std::fabs(gyroRadps[i]) < gyroDps * Radians)) return false;
    }
    return true;
}

bool SenseImu::invalidate(SenseFault reason) {
    auto& s = samples_[published_];
    s.valid = s.calibrated = false;
    s.fault = reason;
    calibration_.reset();
    return false;
}

bool SenseImu::matches(uint8_t reg, uint8_t expected) {
    uint8_t value = 0;
    return bus_->read(reg, &value, 1) && value == expected;
}

bool SenseImu::checkMode() {
    uint8_t settings[3]{}, format = 0;
    if (!bus_->read(Power, settings, sizeof(settings)) || !bus_->read(Format, &format, 1))
        return invalidate(SenseFault::Bus);
    if (settings[0] == BothLowNoise && settings[1] == gyroSetting_ && settings[2] == accelSetting_ &&
        (format & 0x10)) return true;
    // A confirmed mode change can suppress DRDY indefinitely. A transient
    // NACK alone must not trigger reconfiguration. The owner handles rollback.
    restartRequired_ = true;
    return invalidate(SenseFault::Config);
}

bool SenseImu::begin(const SenseImuConfig& c, SenseImuBus& bus, uint32_t nowMs) {
    if (bus_) return false;
    if (!c.busId[0] || !std::memchr(c.busId, 0, sizeof(c.busId)) ||
        !std::memchr(c.int1Id, 0, sizeof(c.int1Id)) || !SensorConfigEpoch::matches(c.epoch) ||
        (c.address != 0x68 && c.address != 0x69) || c.maxAgeMs <= PeriodMs || c.maxAgeMs > 1000 ||
        !setting(c.gyroDps, 2000, gyroSetting_) || !setting(c.accelG, 16, accelSetting_) ||
        !c.bias.validFor(c.accelG, c.gyroDps)) return invalidate(SenseFault::Config);

    config_ = {c.epoch, c.maxAgeMs, c.gyroDps, c.accelG, c.int1Id[0] != 0, c.bias};
    published_ = 0;
    samples_[0] = samples_[1] = ImuSample{};
    missed_ = maxGap_ = 0;
    if (!bus.open(c)) return invalidate(SenseFault::Busy);
    bus_ = &bus;
    const auto fail = [&](SenseFault fault) {
        if (!end(nowMs)) return false;
        return invalidate(fault);
    };
    uint8_t who = 0, format = 0, power = 0;
    if (!bus.read(Who, &who, 1)) return fail(SenseFault::Bus);
    if (who != Icm42670P) return fail(SenseFault::Identity);
    if (!bus.read(Power, &power, 1) || !bus.read(Format, &format, 1)) return fail(SenseFault::Bus);
    if (power || !(format & 0x10)) return fail(SenseFault::Config);
    const size_t n = c.int1Id[0] ? 4 : 2;
    for (size_t i = 0; i < n; ++i) {
        if (!bus.read(Settings[i], &saved_[i], 1)) return fail(SenseFault::Bus);
    }
    // Preserve INT2 and reserved bits. Route only data-ready to INT1.
    const uint8_t values[] = {gyroSetting_, accelSetting_, static_cast<uint8_t>(saved_[2] | 0x07), 0x08};
    for (size_t i = 0; i < n; ++i) {
        if (!SensorConfigEpoch::matches(c.epoch)) return fail(SenseFault::Config);
        // A failed transfer may have reached the device. Roll back only
        // attempted registers, including the one whose ACK was lost.
        pendingRestore_ = static_cast<uint8_t>(i + 1);
        if (!bus.write(Settings[i], values[i]) || !matches(Settings[i], values[i])) return fail(SenseFault::Bus);
    }
    // A lost ACK may still have started the gyro. No further writes until
    // the minimum 45 ms on-time, including rollback after a failed begin.
    if (!SensorConfigEpoch::matches(c.epoch)) return fail(SenseFault::Config);
    const bool started = bus.write(Power, BothLowNoise);
    started_ = bus.clockMs();
    powered_ = warming_ = true;
    if (!started || !SensorConfigEpoch::matches(c.epoch)) return fail(SenseFault::Bus);
    samples_[0].fault = SenseFault::Waiting;
    return true;
}

uint32_t SenseImu::warmupRemainingMs(uint32_t nowMs) const {
    if (!bus_ || !warming_) return 0;
    const uint32_t callerElapsed = nowMs - started_;
    const uint32_t busElapsed = bus_->clockMs() - started_;
    const uint32_t elapsed = callerElapsed < busElapsed ? callerElapsed : busElapsed;
    return elapsed < WarmupMs ? WarmupMs - elapsed : 0;
}

bool SenseImu::end(uint32_t nowMs) {
    if (!bus_) return true;
    stopping_ = true;
    invalidate(SenseFault::Cleanup);
    if (warmupRemainingMs(nowMs)) return false;
    warming_ = false;
    if (pendingRestore_) {
        if (!matches(Who, Icm42670P)) return false;
        if (powered_ && (!bus_->write(Power, 0) || !matches(Power, 0))) return false;
        powered_ = false;
        while (pendingRestore_) {
            const size_t i = pendingRestore_ - 1;
            if (!bus_->write(Settings[i], saved_[i]) || !matches(Settings[i], saved_[i])) return false;
            --pendingRestore_;
        }
    }
    if (!bus_->close()) return false;
    bus_ = nullptr;
    stopping_ = false;
    restartRequired_ = false;
    invalidate(SenseFault::Off);
    return true;
}

bool SenseImu::calibrate(const ImuCalibration& c) {
    if (!bus_ || stopping_ || restartRequired_ || calibrating() || !SensorConfigEpoch::matches(config_.epoch) ||
        c.frames < 16 || c.frames > 512 ||
        !(c.maxAccelSpan > 0 && c.maxAccelSpan <= c.maxAccelError && c.maxAccelError < Gravity) ||
        !(c.maxGyroSpan > 0 && c.maxGyroSpan <= c.maxGyroError && c.maxGyroError < config_.gyroDps * Radians))
        return false;
    float norm2 = 0;
    for (float v : c.gravityMps2) norm2 += v * v;
    if (!(std::fabs(std::sqrt(norm2) - Gravity) < 0.01f)) return false;
    calibration_.reset(new (std::nothrow) Calibration);
    if (!calibration_) return false;
    calibration_->target = c;
    samples_[published_].calibrated = false;
    return true;
}

bool SenseImu::accumulate(const float (&raw)[6]) {
    auto& stage = *calibration_;
    const auto& target = stage.target;
    for (int i = 0; i < 6; ++i) {
        const float delta = raw[i] - (i < 3 ? target.gravityMps2[i] : 0);
        if (!stage.count) stage.minima[i] = stage.maxima[i] = delta;
        if (delta < stage.minima[i]) stage.minima[i] = delta;
        if (delta > stage.maxima[i]) stage.maxima[i] = delta;
        if (std::fabs(delta) > (i < 3 ? target.maxAccelError : target.maxGyroError) ||
            stage.maxima[i] - stage.minima[i] > (i < 3 ? target.maxAccelSpan : target.maxGyroSpan))
            return invalidate(SenseFault::Calibration);
        stage.sums[i] += delta;
    }
    if (++stage.count == target.frames) {
        ImuBias candidate;
        for (int i = 0; i < 3; ++i) {
            candidate.accelMps2[i] = stage.sums[i] / stage.count;
            candidate.gyroRadps[i] = stage.sums[i + 3] / stage.count;
        }
        candidate.calibrated = true;
        config_.bias = candidate;
        calibration_.reset();
    }
    return true;
}

bool SenseImu::poll(uint32_t nowMs) {
    if (!bus_ || stopping_ || restartRequired_) return false;
    if (!SensorConfigEpoch::matches(config_.epoch)) return invalidate(SenseFault::Config);
    if (warming_) {
        if (warmupRemainingMs(nowMs)) return false;
        if (!matches(Who, Icm42670P)) return invalidate(SenseFault::Bus);
        if (!checkMode()) return false;
        warming_ = false;
    }
    const auto previous = snapshot(nowMs);
    const auto noData = [&] {
        const uint32_t since = previous.sequence ? previous.sampledMs : started_ + WarmupMs;
        if (nowMs - since >= config_.maxAgeMs) checkMode();
        return false;
    };
    if (config_.useInterrupt) {
        bool ready = false;
        if (!bus_->interruptReady(ready)) return invalidate(SenseFault::Bus);
        if (!ready) return noData();
    }
    uint8_t status = 0;
    if (!bus_->read(Ready, &status, 1)) return invalidate(SenseFault::Bus);
    if (!(status & 1)) return noData();
    // Reject power loss / reset, short bursts, and an ODR boundary during
    // the read. Never combine independent per-axis register reads.
    uint8_t bytes[12]{};
    if (!checkMode()) return false;
    if (!bus_->read(Data, bytes, sizeof(bytes)) || !bus_->read(Ready, &status, 1))
        return invalidate(SenseFault::Bus);
    if ((status & 1) || bus_->clockMs() - nowMs >= PeriodMs) return invalidate(SenseFault::Overrun);
    if (!SensorConfigEpoch::matches(config_.epoch)) return invalidate(SenseFault::Config);
    if (previous.sequence == UINT32_MAX) return invalidate(SenseFault::Order);
    const uint32_t gap = previous.sequence ? nowMs - previous.sampledMs : 0;
    if (previous.sequence && (!gap || gap > INT32_MAX)) return invalidate(SenseFault::Order);
    if (gap >= PeriodMs * 2 && calibrating()) return invalidate(SenseFault::Overrun);
    float raw[6];
    for (int i = 0; i != 6; ++i) {
        const int16_t value = static_cast<int16_t>((bytes[2 * i] << 8) | bytes[2 * i + 1]);
        if (value == INT16_MIN || value == INT16_MAX) return invalidate(SenseFault::Range);
        raw[i] = value * (i < 3 ? config_.accelG * Gravity : config_.gyroDps * Radians) / 32768.0f;
    }
    if (calibrating() && !accumulate(raw)) return false;
    if (gap > maxGap_) maxGap_ = gap;
    if (gap >= PeriodMs * 2) {
        const uint32_t lost = gap / PeriodMs - 1;
        missed_ += (UINT32_MAX - missed_ < lost) ? UINT32_MAX - missed_ : lost;
    }
    auto& next = samples_[published_ ^ 1];
    next.calibrated = config_.bias.calibrated && !calibrating();
    for (int i = 0; i < 3; ++i) {
        next.accelMps2[i] = raw[i] - (next.calibrated ? config_.bias.accelMps2[i] : 0);
        next.gyroRadps[i] = raw[i + 3] - (next.calibrated ? config_.bias.gyroRadps[i] : 0);
    }
    next.sequence = previous.sequence + 1;
    next.sampledMs = nowMs;
    next.fault = SenseFault::None;
    next.valid = true;
    published_ ^= 1;
    return true;
}

ImuSample SenseImu::snapshot(uint32_t nowMs) {
    auto& s = samples_[published_];
    if (bus_ && !stopping_) {
        if (!SensorConfigEpoch::matches(config_.epoch)) invalidate(SenseFault::Config);
        else if (s.valid && !s.current(nowMs, config_.maxAgeMs, config_.epoch)) invalidate(s.fault);
        else if (s.fault == SenseFault::Waiting && nowMs - started_ >= WarmupMs + config_.maxAgeMs)
            invalidate(SenseFault::Stale);
    }
    if (s.valid) return s;
    ImuSample empty;
    empty.sequence = s.sequence;
    empty.sampledMs = s.sampledMs;
    empty.fault = s.fault;
    return empty;
}
} // namespace FastBee::Robot
#endif
