#pragma once

#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_PID_CONTROL || (FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && FASTBEE_ENABLE_ODOMETRY)
#include <ArduinoJson.h>
class AuthManager;

namespace FastBee::Robot {
// RobotService owns these calls under the configuration lock. Seal registration
// before Web startup. Resolve the live PM / rule graph on the first poll only.
bool startMotionStartup(AuthManager& sessions);
void pollMotionStartup(bool allowed, bool auxiliaryRegistered = false);
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
bool motionJogRequested();
uint32_t motionJogRevision();
bool motionJogReviewed();
// Consume a fresh, independently verified local reset after cleanup only.
// This does not grant a new lease or arm any output.
void pollMotionJogReset();
#endif
void motionStartupStatus(JsonObject out);
void shutdownMotionStartup();
}  // namespace FastBee::Robot
#endif
