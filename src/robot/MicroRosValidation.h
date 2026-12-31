#pragma once

#include "robot/MicroRosClient.h"

#if FASTBEE_ENABLE_MICRO_ROS
namespace FastBee::Robot::MicroRosValidation {

bool ipv4(const char* host);
bool topic(const MicroRosConfig& config, uint8_t index, char (&absolute)[112]);
bool validSample(MicroRosType type, const MicroRosSample& sample);
bool stamped(MicroRosType type);

}  // namespace FastBee::Robot::MicroRosValidation
#endif
