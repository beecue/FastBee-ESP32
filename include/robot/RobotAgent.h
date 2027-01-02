#pragma once

#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_MICRO_ROS
#include "robot/RobotConfig.h"
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
#include "robot/MicroRosClient.h"
#endif

namespace FastBee::Robot {
const char* startRobotAgent(const RobotRosConfig& draft, bool probeOnly, JsonObject out);
const char* disconnectRobotAgent(JsonObject out);
bool robotAgentBusy();
void robotAgentStatus(JsonObject out);
void pollRobotAgent();
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
// Only the board integration supplies a verified lease. Context must remain
// alive until stopped and unbound. No UART selection from a network request.
bool bindRobotSerial(const MicroRosSerial* lease, void* context);
#endif
}  // namespace FastBee::Robot
#endif
