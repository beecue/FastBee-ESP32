#pragma once
#include "robot/RobotConfig.h"
#if FASTBEE_ROS_MULTI
#include "robot/RobotRosMappings.h"
#if FASTBEE_ENABLE_MICRO_ROS_SCAN
#include "robot/SenseLidar.h"
#endif
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
#include "robot/RobotRosControl.h"
#endif

namespace FastBee::Robot {
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
namespace RosControl {
const char* review(const RobotRosConfig& draft, MicroRosConfig& config, RobotRosApproval& approval);
void start(const RobotRosApproval& approval);
void poll(uint32_t generation);
void cancel();
void hooks(MicroRosHooks& hooks);
void status(JsonObject agent);
} // namespace RosControl
#endif

// Allocated only while a session is being admitted or running. No unbounded
// queues. Each copy remains valid until the client's synchronous publish ends.
class RobotRosRuntime {
public:
    MicroRosConfig config;
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
    RobotRosApproval approval;
#endif
    const char* prepare(const RobotRosConfig& draft, bool probe);
    bool read(const MicroRosMapping& mapping, MicroRosSample& out);

private:
    struct Cursor {
        uint64_t binding = 0;
        uint32_t sequence = 0;
    };
    Cursor sources_[8]{};
#if FASTBEE_ENABLE_MICRO_ROS_SENSORS
    MicroRosImu imu_;
#endif
#if FASTBEE_ENABLE_MICRO_ROS_SCAN
    LidarScan frame_{};
    MicroRosScan scan_;
#endif
};
static_assert(sizeof(RobotRosRuntime) <= 5120, "Review the single ROS snapshot allocation");
} // namespace FastBee::Robot
#endif
