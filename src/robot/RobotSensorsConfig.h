#pragma once

#include "robot/RobotSensors.h"
#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_IMU_ICM42670P || FASTBEE_ENABLE_LIDAR_MS200
#include "robot/SenseBattery.h"
#include "robot/SenseImu.h"
#include "robot/SenseLidar.h"

namespace FastBee::Robot::Sensors {

#if FASTBEE_ENABLE_IMU_ICM42670P
#if !FASTBEE_USE_PSRAM && FASTBEE_ENABLE_ROBOT_BATTERY && FASTBEE_ENABLE_I2C_SENSORS
// Persisted fields only. The verified epoch belongs to the enclosing
// selection. Retain the exact SI offsets, never a saved "valid sample".
struct ImuSelection {
    char busId[32]{}, int1Id[32]{};
    uint32_t maxAgeMs = 0;
    uint16_t gyroDps = 0;
    uint8_t address = 0, accelG = 0;
    ImuBias bias{};
};
static_assert(sizeof(ImuSelection) == 72 + sizeof(ImuBias));
#else
using ImuSelection = SenseImuConfig;
#endif
#endif

struct Selection {
    uint32_t revision = 0;
    uint32_t epoch = 0;
#if FASTBEE_ENABLE_ROBOT_BATTERY
    SenseBatteryConfig battery;
#endif
#if FASTBEE_ENABLE_IMU_ICM42670P
    ImuSelection imu;
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
    char uartId[32]{};
    SenseLidarConfig lidar;
    uint32_t receiveGeneration = 0;
    uint8_t port = 0;
    uint8_t sectorIndex = 0;
    uint16_t tripMm = 0; // absent: no sector condition
#endif
    bool empty() const;
};

constexpr uint32_t FreeFloor = 25600;
constexpr uint32_t BlockFloor = FASTBEE_USE_PSRAM ? 12000 : 10000;
constexpr uint32_t RecoveryScratch = FASTBEE_USE_PSRAM ? 4096 : 1536;

const char* load(Selection& result, uint32_t& startupScratch, bool stream = false,
                 uint32_t streamLimit = RecoveryScratch);
const char* preflight(Selection& selection);
bool fits(const Selection& selection, bool includeTask);
bool needsReadback();
void invalidateSelection(bool needsReadback);
void confirmReadback(const Selection& saved, const uint32_t* loadPeak = nullptr);
bool sameSelection(const Selection& a, const Selection& b);

}  // namespace FastBee::Robot::Sensors
#endif
