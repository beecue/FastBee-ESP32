#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_ROBOT_BATTERY
#include "robot/SenseBattery.h"
#include <cstring>

namespace FastBee::Robot {
bool SenseBattery::begin(const SenseBatteryConfig& c) {
    if (active_ || !c.peripheralId[0] || !std::memchr(c.peripheralId, 0, sizeof(c.peripheralId)) ||
        !SensorConfigEpoch::matches(c.epoch) || !c.maxAgeMs || c.maxAgeMs > 60000 ||
        (c.source != BatterySource::Adc && c.source != BatterySource::Ina226) ||
        !std::isfinite(c.divider) || c.divider < 1 || (c.source == BatterySource::Ina226 && c.divider != 1) ||
        !std::isfinite(c.gain) || c.gain <= 0 || !std::isfinite(c.offsetV) ||
        !(c.alpha > 0 && c.alpha <= 1) || !std::isfinite(c.maxV) ||
        !(0 < c.minV && c.minV < c.tripV && c.tripV < c.recoverV && c.recoverV <= c.maxV)) return false;
    config_ = c;
    sample_ = BatterySample{};
    sample_.fault = SenseFault::Waiting;
    active_ = latched_ = true;
    return true;
}

bool SenseBattery::fault(SenseFault reason) {
    latched_ = true;
    sample_.motionAllowed = sample_.valid = false;
    sample_.low = true;
    sample_.volts = sample_.instantV = NAN;
    sample_.fault = active_ ? reason : SenseFault::Off;
    return false;
}

BatterySample SenseBattery::snapshot(uint32_t nowMs) {
    if (active_ && !sample_.current(nowMs, config_.maxAgeMs, config_.epoch)) fault(sample_.fault);
    return sample_;
}

bool SenseBattery::update(float input, uint32_t sampledMs, uint32_t nowMs) {
    if (!active_ || !SensorConfigEpoch::matches(config_.epoch)) return fault(SenseFault::Config);
    if (nowMs - sampledMs >= config_.maxAgeMs) return fault(SenseFault::Stale);
    if (!(input > 0) || (config_.source == BatterySource::Ina226 && input > 36)) return fault(SenseFault::Range);
    const float volts = input * config_.divider * config_.gain + config_.offsetV;
    if (!(volts >= config_.minV && volts <= config_.maxV)) return fault(SenseFault::Range);

    if (sample_.sequence) {
        const uint32_t delta = sampledMs - sample_.sampledMs;
        // Re-reading a cached INA226 sample cannot advance the filter, renew
        // the timestamp, or clear a fault. Refuse reordered samples.
        if (!delta && sample_.valid && volts == sample_.instantV) return true;
        if (!delta || delta > INT32_MAX || sample_.sequence == UINT32_MAX) return fault(SenseFault::Order);
        if (delta >= config_.maxAgeMs) fault(SenseFault::Stale);
    }
    sample_.volts = sample_.valid ? sample_.volts + config_.alpha * (volts - sample_.volts) : volts;
    sample_.instantV = volts;
    if (!std::isfinite(sample_.volts)) return fault(SenseFault::Range);
    // Never let averaging conceal a sudden drop. Recovery requires both
    // channels to cross the upper threshold and a separate acknowledgement.
    if (volts <= config_.tripV || sample_.volts <= config_.tripV) {
        sample_.low = latched_ = true;
    } else if (volts >= config_.recoverV && sample_.volts >= config_.recoverV) {
        sample_.low = false;
    }
    sample_.sampledMs = sampledMs;
    ++sample_.sequence;
    sample_.valid = true;
    sample_.fault = SenseFault::None;
    sample_.motionAllowed = !latched_ && !sample_.low;
    return true;
}

bool SenseBattery::acknowledge(uint32_t nowMs) {
    const auto s = snapshot(nowMs);
    if (!s.valid || s.low || s.instantV < config_.recoverV || s.volts < config_.recoverV) return false;
    latched_ = false;
    sample_.motionAllowed = true;
    return true;
}

void SenseBattery::end() {
    active_ = false;
    latched_ = true;
    sample_ = BatterySample{};
    config_ = SenseBatteryConfig{};
}
} // namespace FastBee::Robot
#endif
