#pragma once
#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_LIDAR_MS200
#include "core/UartEventOrigin.h"
#include <cstring>

namespace FastBee::Robot {
constexpr uint8_t BatteryLowSource = 1, LidarNearSource = 2;
inline const char* robotSensorEventName(uint8_t source) {
#if FASTBEE_ENABLE_ROBOT_BATTERY
    if (source == BatteryLowSource) return "robot:batteryLow";
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
    if (source == LidarNearSource) return "robot:lidarNear";
#endif
    return nullptr;
}

// Capture one continuous alarm. A subsequent good reading, invalidation,
// lost bus or stale sample also retires its delayed rule actions.
bool robotSensorEventCurrent(const UartEventOrigin& origin);
bool captureRobotSensorEvent(uint8_t source, UartEventOrigin& out);
void pollRobotSensorEvents();
} // namespace FastBee::Robot
#endif
