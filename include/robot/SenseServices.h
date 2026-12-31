#pragma once
#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_IMU_ICM42670P
#include "robot/SenseImu.h"
#endif
#if FASTBEE_ENABLE_ROBOT_BATTERY
#include "robot/SenseBattery.h"
#endif
#if FASTBEE_ENABLE_LIDAR_MS200
#include "robot/SenseLidar.h"
#endif
#if FASTBEE_ENABLE_LIDAR_MS200 || (FASTBEE_ENABLE_ROBOT_BATTERY && FASTBEE_ENABLE_I2C_SENSORS)
class String;
#endif
#if FASTBEE_ENABLE_ROBOT_BATTERY && FASTBEE_ENABLE_I2C_SENSORS
struct PeripheralConfig;
#endif

namespace FastBee::Robot {
#if FASTBEE_ENABLE_IMU_ICM42670P
// Shared by preflight and acquisition under the peripheral manager lock.
bool senseImuAddressReserved(uint8_t address);

class SenseI2c final : public SenseImuBus {
public:
    SenseI2c() = default;
    ~SenseI2c() override;
    SenseI2c(const SenseI2c&) = delete;
    SenseI2c& operator=(const SenseI2c&) = delete;
    bool open(const SenseImuConfig& config) override;
    bool read(uint8_t reg, uint8_t* bytes, size_t size) override;
    bool write(uint8_t reg, uint8_t value) override;
    bool interruptReady(bool& high) override;
    uint32_t clockMs() const override;
    bool close() override;

private:
    char int1Id_[32]{};
    uint8_t address_ = 0;
    uint32_t epoch_ = 0;
};
#endif

#if FASTBEE_ENABLE_ROBOT_BATTERY
#if FASTBEE_ENABLE_I2C_SENSORS
// Call under the PM lock. Direct-pin configurations have no parent ID.
bool resolveSenseInaBus(const PeripheralConfig& device, uint8_t& sda, uint8_t& scl,
                        uint32_t& frequency, String& error);
#endif
// Worker context only. INA226 conversion is bounded but may take hundreds of ms.
bool sampleBattery(SenseBattery& battery, const char* id, uint32_t epoch);
inline bool sampleBattery(SenseBattery& battery) {
    return sampleBattery(battery, battery.config().peripheralId, battery.config().epoch);
}
#endif

#if FASTBEE_ENABLE_LIDAR_MS200
// PM checks these before touching the serial driver, under its recursive
// mutex. Only the receiver's synchronous, private staging read is admitted.
bool senseUartBound(uint32_t generation);
bool senseUartReadAllowed(uint32_t generation, const uint8_t* destination);
enum class SenseUartUse { Available, Busy, Conflict };
SenseUartUse senseUartUse(const String& id);

// Borrows a dedicated PM-owned raw UART. Its physical port, pins, and receive
// fault observer stay with PM. The consumer must stop before its parser dies.
class SenseUart {
public:
    SenseUart() = default;
    ~SenseUart() { end(); }
    SenseUart(const SenseUart&) = delete;
    SenseUart& operator=(const SenseUart&) = delete;
    bool begin(SenseLidar& lidar, const char* uartId, uint32_t epoch,
               uint8_t expectedPort, uint32_t expectedGeneration);
    bool poll(uint32_t nowMs);
    bool end();
    bool current() const;

private:
    SenseLidar* lidar_ = nullptr;
    char id_[32]{};
    uint32_t generation_ = 0, epoch_ = 0, lastMs_ = 0;
    uint32_t received_ = 0, sent_ = 0;
    uint8_t port_ = 0;
    bool revoked_ = false;
};
#endif
} // namespace FastBee::Robot
