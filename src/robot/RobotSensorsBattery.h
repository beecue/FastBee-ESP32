#pragma once

#include "robot/SenseServices.h"
#if FASTBEE_ENABLE_ROBOT_BATTERY && FASTBEE_ENABLE_I2C_SENSORS
#include "core/AsyncExecTypes.h"
#include "core/PeripheralManager.h"
#include "core/RuntimeFeatureManager.h"
#include "core/SensorConfigSupport.h"
#include "core/SensorDriverCache.h"
#include <cstring>

namespace FastBee::Robot::Sensors {

// One immutable PM binding per activation. No JSON document, serialized
// parameter copy, second driver or unguarded PM pointer survives a tick.
class InaInput {
public:
    const char* begin(const SenseBatteryConfig& config) {
        id_ = config.peripheralId;
        if (!id_.length() || id_ != config.peripheralId) return "NO_MEMORY";
        String error;
        auto& params = conversion_.params;
        {
            auto& pm = PeripheralManager::getInstance();
            RecursiveMutexGuard lock(pm.getMutex(), 0);
            if (!lock.isLocked()) return "PERIPHERAL_BUSY";
            const auto* device = pm.getPeripheral(id_);
            if (!device || !SensorConfigEpoch::matches(config.epoch) || device->id != id_ ||
                !device->enabled || device->type != PeripheralType::SENSOR_GENERIC ||
                std::strncmp(device->params.sensor.driver, "INA226", sizeof(device->params.sensor.driver)) ||
                device->params.sensor.mode ||
                !resolveSenseInaBus(*device, params.sda, params.scl, params.frequency, error))
                return "BATTERY_INA226_MISMATCH";
            const auto& sensor = device->params.sensor;
            params.address = sensor.address;
            params.shuntResistance = sensor.shuntResistance;
            params.maxCurrent = sensor.maxCurrent;
            params.conversionTimeUs = sensor.conversionTimeUs;
            params.averaging = sensor.averaging;
            intervalMs_ = sensorSampleIntervalMs(*device);
        }
        // The same epoch was validated in preflight. Recheck it before every
        // step, including resume after a conversion or failed bus transaction.
        if (!SensorConfigEpoch::matches(config.epoch)) return "PERIPHERAL_CHANGED";
        return nullptr;
    }

    // true requests one more step on the next sensor tick. Pending is not a
    // fresh sample. SenseBattery retains the original timestamp and stale gate.
    bool step(SenseBattery& battery, bool sampleDue) {
        auto& cache = SensorDriverCache::instance();
        if (cancelling_) return !close();
        const auto epoch = battery.config().epoch;
        if (!available(epoch)) {
            // A completed conversion can still own a driver and its address.
            // Revoke between sampling deadlines as well as during a scan.
            battery.fault(SenseFault::Busy);
            return !close();
        }
        if (!sampleDue) return true;
        SensorSampleMetadata metadata;
        uint32_t timestamp = 0;
        float value = NAN;
        String error, unit;
        if (!cache.readChannel(id_, "INA226", conversion_.params.sda, nullptr, "voltage", value, unit, error,
                intervalMs_, &timestamp, epoch, nullptr, &metadata, &conversion_)) {
            if (conversion_.pending()) return true;
            battery.fault(SenseFault::Bus);
            return conversion_.inFlight() && !close();
        }
        if (!available(epoch)) {
            battery.fault(SenseFault::Busy);
            return !close();
        }
        if (unit != "V" || metadata.quality != SensorSampleQuality::Good) {
            battery.fault(SenseFault::Bus);
        } else {
            battery.update(value, timestamp, millis());
        }
        return false;
    }

    bool close() {
        cancelling_ = !SensorDriverCache::instance().cancel(conversion_);
        return !cancelling_;
    }

private:
    bool available(uint32_t epoch) const {
        if (!RuntimeFeatureManager::instance().shouldEnable("i2cSensors")) return false;
        auto& pm = PeripheralManager::getInstance();
        RecursiveMutexGuard lock(pm.getMutex(), 0);
        return lock.isLocked() && SensorConfigEpoch::matches(epoch) && pm.isI2cSensorReady(id_);
    }

    String id_;
    SensorDriverCache::Conversion conversion_;
    uint32_t intervalMs_ = 0;
    bool cancelling_ = false;
};

}  // namespace FastBee::Robot::Sensors
#endif
