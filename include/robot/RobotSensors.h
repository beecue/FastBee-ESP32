#pragma once

#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_IMU_ICM42670P || FASTBEE_ENABLE_LIDAR_MS200
#include <ArduinoJson.h>
#include <cstdint>

struct PeripheralConfig;

namespace FastBee::Robot {

// Called by the authenticated robot service. A successful save acknowledges
// the persisted selection only. Live samples are reported separately.
const char* robotSensorsConfig(JsonObject out);
const char* updateRobotSensors(JsonObjectConst body, JsonObject out);
void robotSensorsStatus(JsonObject out);
// Setup only, after ConfigStorage initialization and before framework polling.
void preloadRobotSensors();
void pollRobotSensors(bool allowed);
// A stop request is asynchronous. Do not tear down PM while this is true.
bool robotSensorsBusy();

#if FASTBEE_ENABLE_IMU_ICM42670P || FASTBEE_ENABLE_LIDAR_MS200
// A generic bus has no model identity. A reviewed board integration may
// install one immutable, boot-local verifier before the first request/poll.
// Match the actual PM IDs, bus pins, model, address and optional INT1 to the
// verified hardware record. No I/O, retention of references or Web overrides.
using RobotSensorVerifier = bool (*)(const char* model, const PeripheralConfig& bus,
                                     uint8_t address, const PeripheralConfig* int1);
bool installRobotSensorVerifier(RobotSensorVerifier verifier);
#endif

}  // namespace FastBee::Robot
#endif
