#include "robot/RobotSensorEvents.h"
#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_LIDAR_MS200
#include "core/PeriphExecManager.h"

namespace FastBee::Robot {
namespace {
void deliver(PeriphExecManager& rules, uint8_t source, uint32_t& delivered) {
    UartEventOrigin origin;
    if (!captureRobotSensorEvent(source, origin) || origin.receiveGeneration == delivered) return;
    const char* event = robotSensorEventName(source);
    const String name(event);
    if (name.length() != std::strlen(event)) return;
    // Only an edge, never a command value. Inherit provenance through the
    // normal queue. Do not replay after a failed or ambiguous dispatch.
    delivered = origin.receiveGeneration;
    rules.dispatchEventMatchedRules(name, "", origin);
}
} // namespace

void pollRobotSensorEvents() {
    auto& rules = PeriphExecManager::getInstance();
    if (!rules.isInitialized()) return;
#if FASTBEE_ENABLE_ROBOT_BATTERY
    static uint32_t battery = 0;
    deliver(rules, BatteryLowSource, battery);
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
    static uint32_t lidar = 0;
    deliver(rules, LidarNearSource, lidar);
#endif
}
} // namespace FastBee::Robot
#endif
