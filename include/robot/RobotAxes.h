#pragma once

#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_DC_MOTOR || FASTBEE_ENABLE_PCNT || FASTBEE_ENABLE_PID_CONTROL
#include <ArduinoJson.h>

namespace FastBee::Robot {

// Versioned logical bindings only. No pins, authorization, targets or live
// state cross this interface. The caller serializes edits against motion.
const char* robotAxesConfig(JsonObject out);
const char* updateRobotAxes(JsonObjectConst body, JsonObject out);

#if FASTBEE_ENABLE_CHASSIS
const char* preflightRobotAxesDrive(JsonObjectConst drive);
#if FASTBEE_ENABLE_PCNT && (FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY)
struct RobotMotionBoard;
// Additional consistency check after board review, never a motion permit.
const char* reviewRobotAxes(const RobotMotionBoard& board);
#endif
#endif

}  // namespace FastBee::Robot
#endif
