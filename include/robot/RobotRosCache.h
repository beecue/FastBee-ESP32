#pragma once
#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_MICRO_ROS
#include "robot/RobotConfig.h"
#if FASTBEE_ROS_MULTI && FASTBEE_ENABLE_MICRO_ROS_SCALAR
#include "robot/MicroRosClient.h"

namespace FastBee::Robot {
// id is the exact cache key following "cache.". No driver or rule execution.
bool readRobotRosCache(const char* id, MicroRosType type, MicroRosSample& sample, uint64_t& binding);
}
#endif
#endif
