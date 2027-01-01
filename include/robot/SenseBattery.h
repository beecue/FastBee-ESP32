#pragma once
#include "robot/SenseSample.h"

#if FASTBEE_ENABLE_ROBOT_BATTERY
#include <cmath>

namespace FastBee::Robot {
enum class BatterySource : uint8_t { Unset, Adc, Ina226 };

struct SenseBatteryConfig {
    char peripheralId[32]{};
    uint32_t epoch = 0, maxAgeMs = 0;
    BatterySource source = BatterySource::Unset;
    // Pack V = source V * divider * gain + offsetV. No assumed pack chemistry.
    float divider = 0, gain = 0, offsetV = 0;
    float minV = 0, tripV = 0, recoverV = 0, maxV = 0;
    float alpha = 0; // EMA. 1 means unfiltered.
};

struct BatterySample : SenseSample {
    float volts = NAN, instantV = NAN;
    bool low = true, motionAllowed = false;
};

class SenseBattery {
public:
    bool begin(const SenseBatteryConfig& config);
    bool update(float sourceVolts, uint32_t sampledMs, uint32_t nowMs);
    BatterySample snapshot(uint32_t nowMs);
    bool fault(SenseFault reason);
    // Must be called only after an authorized manual reset. Never starts motion.
    bool acknowledge(uint32_t nowMs);
    void inhibit() { latched_ = true; sample_.motionAllowed = false; }
    void end();
    const SenseBatteryConfig& config() const { return config_; }

private:
    SenseBatteryConfig config_{};
    BatterySample sample_{};
    bool active_ = false;
    bool latched_ = true;
};
} // namespace FastBee::Robot
#endif
