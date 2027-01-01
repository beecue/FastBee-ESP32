#pragma once

#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_IMU_ICM42670P || FASTBEE_ENABLE_LIDAR_MS200
#include <ArduinoJson.h>
#include <cstdint>
#include "robot/SenseBattery.h"
#include "robot/SenseImu.h"
#include "robot/SenseLidar.h"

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

// Fixed-size copies only. No PM or driver lock, I/O or allocation. Recheck
// generation around a set of reads. A failed read must never be published.
uint32_t robotSensorsGeneration();
#if FASTBEE_ENABLE_IMU_ICM42670P
bool readRobotImu(ImuSample& out);
#endif
#if FASTBEE_ENABLE_ROBOT_BATTERY
bool readRobotBattery(BatterySample& out);
bool robotBatteryMotionAllowed();

// Boot-local, independently reviewed interlock. No remote reset. The board
// compares the complete pack calibration and revision to its physical record
// and returns the last independent, authorized reset on the esp_timer clock.
class RobotBatteryInterlock {
public:
    virtual bool approved(uint32_t revision, const SenseBatteryConfig& pack) const = 0;
    virtual uint64_t localResetUs() const = 0;
    virtual ~RobotBatteryInterlock() = default;
};
bool installRobotBatteryInterlock(RobotBatteryInterlock& interlock);
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
bool readRobotLidar(LidarSample& out);
#if FASTBEE_ENABLE_LIDAR_FULL_SCAN
// Caller owns the buffer (about 3 KiB). Do not put it on a task stack.
bool readRobotScan(LidarScan& out);
#endif
#endif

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
