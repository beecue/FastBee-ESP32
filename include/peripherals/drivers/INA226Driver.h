#ifndef FASTBEE_INA226_DRIVER_H
#define FASTBEE_INA226_DRIVER_H

#include "core/FeatureFlags.h"
#include "core/interfaces/ISensorDriver.h"
#include "peripherals/drivers/I2CSensorBus.h"

namespace FastBee {

struct INA226Calibration {
    uint16_t registerValue = 0;
    double currentLsb = 0;
    uint16_t configValue = 0;
    uint32_t conversionMs = 0;
};

// Pure validation/calculation, also used by configuration validation and tests.
bool calculateINA226Calibration(double shuntResistance, double maxCurrent,
                                uint16_t conversionTimeUs, uint16_t averaging,
                                INA226Calibration& calibration, const char*& error);

class INA226Driver final : public ISensorDriver {
public:
    const char* getName() const override { return "INA226"; }
    uint8_t getChannelCount() const override { return 3; }
    const char* getChannelName(uint8_t channel) const override;
    const char* getChannelUnit(uint8_t channel) const override;
    bool init(uint8_t pin, const char* params = nullptr) override;
    bool read(SensorReading& reading) override;
#if FASTBEE_ENABLE_ROBOT_BATTERY && FASTBEE_ENABLE_I2C_SENSORS
    bool initManaged(const ManagedIna226Params& params) override;
    uint32_t cooperativeReadBudgetMs() const override { return _calibration.conversionMs + 70; }
    SensorReadStep readStep(SensorReading& reading) override;
#endif
    void deinit() override;
    unsigned long getMinInterval() const override;
    const char* getLastError() const override { return _bus.error(); }

private:
    bool configure(double shuntResistance, double maxCurrent, uint16_t conversionTimeUs, uint16_t averaging);
    bool trigger();
    bool finish(SensorReading& reading);
#if FASTBEE_ENABLE_ROBOT_BATTERY && FASTBEE_ENABLE_I2C_SENSORS
    uint32_t _started = 0;
    bool _converting = false;
#endif
    I2CSensorBus _bus;
    INA226Calibration _calibration;
    double _maxCurrent = 0;
    bool _ready = false;
};

} // namespace FastBee
#endif
