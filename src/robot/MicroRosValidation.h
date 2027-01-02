#pragma once

#include "robot/MicroRosClient.h"

#if FASTBEE_ENABLE_MICRO_ROS
namespace FastBee::Robot::MicroRosValidation {

bool ipv4(const char* host);
bool topic(const MicroRosConfig& config, uint8_t index, char (&absolute)[112]);
bool validSample(MicroRosType type, const MicroRosSample& sample);
bool stamped(MicroRosType type);
// Drafts have no actuator limits. The client always requires the trusted limits.
const char* mappings(const MicroRosConfig& config, bool draft);
const char* endpoint(const MicroRosConfig& config);
#if FASTBEE_ROBOT_PROFILE == 6 && FASTBEE_ENABLE_MICRO_ROS_SERIAL
bool serialFits(const MicroRosConfig& config, uint32_t baud);
#endif

}  // namespace FastBee::Robot::MicroRosValidation
#endif
