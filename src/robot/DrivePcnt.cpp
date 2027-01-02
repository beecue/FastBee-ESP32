#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_PCNT
#include "robot/DrivePcnt.h"
#include <float.h>

namespace FastBee::Robot {

uint8_t DrivePcnt::multiplier(DriveCountMode mode) {
    switch (mode) {
        case DriveCountMode::SingleX1: return 1;
        case DriveCountMode::SingleX2:
        case DriveCountMode::QuadratureX2: return 2;
        case DriveCountMode::QuadratureX4: return 4;
        default: return 0;
    }
}

bool DrivePcnt::quadrature(DriveCountMode mode) {
    return mode == DriveCountMode::QuadratureX2 || mode == DriveCountMode::QuadratureX4;
}

bool DrivePcnt::valid(const DrivePcntConfig& c) {
    if (!multiplier(c.mode) || c.pinA == 0xff || c.pinA == c.pinB ||
        quadrature(c.mode) != (c.pinB != 0xff) || !c.pulsesPerRev ||
        !isfinite(c.gearRatio) || c.gearRatio <= 0 || !c.maxCountsPerSec ||
        !c.maxIntervalUs || c.maxIntervalUs >= INT32_MAX) return false;
    // S3 APB 80 MHz, 10-bit filter. Reject requests that would silently
    // truncate to zero or overflow the SDK's nanoseconds-to-ticks arithmetic.
    if (c.glitchNs && (c.glitchNs < 13 || c.glitchNs > 12787)) return false;
    // Even an ideal 50% signal must fit its shortest high/low half-cycle.
    if (uint64_t(c.glitchNs) * c.maxCountsPerSec >= uint64_t(multiplier(c.mode)) * 500000000) return false;
    return uint64_t(c.maxCountsPerSec) * c.maxIntervalUs <= uint64_t(INT32_MAX) * 1000000;
}

bool DrivePcnt::begin(const DrivePcntConfig& c, DriveCounterBackend& backend, uint32_t nowUs) {
    if (backend_ || quarantined_ || !valid(c)) return false;
    if (!backend.open(c)) {
        fault_ = quarantined_ = backend.quarantined();
        return false;
    }
    config_ = c;
    backend_ = &backend;
    count_ = 0;
    previous_ = 0;
    lastUs_ = nowUs;
    fault_ = false;
    return true;
}

bool DrivePcnt::sample(uint32_t nowUs, DriveSample& out) {
    out = {};
    if (!backend_ || fault_) return false;
    const uint32_t elapsed = nowUs - lastUs_;
    uint32_t raw = 0;
    // A missing interval cannot be reconstructed safely. Require a new
    // session/baseline before publishing further data for control or odometry.
    fault_ = true;
    if (!elapsed || elapsed > config_.maxIntervalUs || !backend_->read(raw)) return false;
    const uint32_t change = raw - previous_;
    if (change == 0x80000000u) return false; // ambiguous half-range
    int64_t delta = change <= INT32_MAX ? int64_t(change) : int64_t(change) - (1LL << 32);
    const uint64_t limit = (uint64_t(config_.maxCountsPerSec) * elapsed + 999999) / 1000000;
    const bool directional = quadrature(config_.mode);
    if ((!directional && delta < 0) || uint64_t(delta < 0 ? -delta : delta) > limit) return false;
    if (config_.reversed) delta = -delta;
    if ((delta > 0 && count_ > INT64_MAX - delta) || (delta < 0 && count_ < INT64_MIN - delta)) return false;
    const double edges = double(config_.pulsesPerRev) * multiplier(config_.mode) * config_.gearRatio;
    const double rpm = double(delta) * 60000000.0 / (edges * elapsed);
    if (!isfinite(rpm) || rpm > FLT_MAX || rpm < -FLT_MAX) return false;
    count_ += delta;
    previous_ = raw;
    lastUs_ = nowUs;
    out = {true, directional, nowUs, elapsed, count_, int32_t(delta), float(rpm)};
    fault_ = false;
    return true;
}

bool DrivePcnt::end() {
    if (!backend_) return !quarantined_;
    quarantined_ = !backend_->close();
    backend_ = nullptr;
    fault_ = quarantined_;
    return !quarantined_;
}

} // namespace FastBee::Robot
#endif
