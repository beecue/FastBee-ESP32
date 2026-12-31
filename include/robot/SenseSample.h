#pragma once
#include "core/FeatureFlags.h"

#if FASTBEE_ENABLE_IMU_ICM42670P || FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_LIDAR_MS200
#include "core/ChipConfig.h"
#include "core/SensorConfigEpoch.h"

#if !CHIP_HAS_EXPLICIT_TARGET || !CHIP_IS_ESP32S3 || !FASTBEE_CUSTOM_FEATURES || FASTBEE_BOARD_OSPTEK_4PRO
#error "Robot sensing requires an explicit generic ESP32-S3 custom build"
#endif

namespace FastBee::Robot {
// One task owns the service and copies snapshots under its caller's lock.
// sampledMs is local monotonic time. Validity is always recomputed on read.
enum class SenseFault : uint8_t {
    Off, Waiting, None, Config, Busy, Identity, Bus, Stale, Range, Order,
    Calibration, Frame, Crc, NoPoints, Overrun, Cleanup, Memory
};

struct SenseSample {
    uint32_t sampledMs = 0, sequence = 0;
    SenseFault fault = SenseFault::Off;
    bool valid = false;

    bool current(uint32_t nowMs, uint32_t maxAgeMs, uint32_t epoch) {
        if (!SensorConfigEpoch::matches(epoch)) fault = SenseFault::Config;
        else if (valid && nowMs - sampledMs >= maxAgeMs) fault = SenseFault::Stale;
        valid = valid && fault == SenseFault::None;
        return valid;
    }
};
} // namespace FastBee::Robot
#endif
