#pragma once
#include <ArduinoJson.h>
#include "core/PeripheralConfig.h"
#include "core/I2CBusManager.h"
#include "core/SensorConfigEpoch.h"
#include "core/UartPortLease.h"
#include "core/UartReceiveFault.h"
#include <cstring>
#include <functional>

struct AnalogReadSample {
    bool sampled = true;
    uint16_t raw = 2048;
    uint32_t sampledAtMs = 0;
    float value = 8, pinVoltage = 2;
    AnalogInputQuality quality = AnalogInputQuality::VALID;
};

struct PeripheralManager {
    static PeripheralManager& getInstance() { static PeripheralManager pm; return pm; }
    bool available = true, suspended = false, parentSuspended = false;
    bool& _mutex = available;
    PeripheralRuntimeState sourceState{}, parentState{};
    PeripheralConfig devices[5];
    uint32_t generation = 7, received = 0;
    AnalogReadSample adc;
    unsigned samples = 0;
    std::function<void(uint8_t*, size_t&)> receive;
    bool getMutex() const { return available; }
    PeripheralConfig* getPeripheral(const String& id) {
        for (auto& c : devices) if (id == c.id) return &c;
        return nullptr;
    }
    PeripheralConfig* getPeripheralCStrLocked(const char* id) {
        for (auto& c : devices) if (c.id == id) return &c;
        return nullptr;
    }
    PeripheralRuntimeState* getRuntimeState(const String& id) {
        auto& state = id == devices[1].id ? parentState : sourceState;
        getRuntimeStateSnapshot(id, state);
        return &state;
    }
    PeripheralRuntimeState* getRuntimeStateCStrLocked(const char* id) {
        const auto* c = getPeripheralCStrLocked(id);
        return c ? getRuntimeState(c->id) : nullptr;
    }
    bool isRisingInterruptReadyByCStr(const char* id);
    bool isI2cSensorReady(const String& id);
    template <typename F> void forEachPeripheral(F visit) const {
        for (const auto& c : devices) visit(c);
    }
    bool getPeripheralSnapshot(const String& id, PeripheralConfig& out, uint32_t* epoch = nullptr) {
        for (const auto& c : devices) {
            if (id != c.id) continue;
            if (epoch) *epoch = FastBee::SensorConfigEpoch::current();
            out = c;
            return true;
        }
        return false;
    }
    bool getRuntimeStateSnapshot(const String& id, PeripheralRuntimeState& out) {
        out.status = PeripheralStatus::PERIPHERAL_INITIALIZED;
        out.memorySuspended = suspended || (id == devices[1].id && parentSuspended);
        if (id == "irq") out.state.gpio.interruptAttached = true;
        if (id == "laser") {
            out.state.comm.isConnected = true;
            out.state.comm.port = 1;
            out.state.comm.bytesReceived = received;
        }
        return true;
    }
    bool resolveI2cConfig(const PeripheralConfig& device, uint8_t& sda, uint8_t& scl, uint32_t& hz, String&) {
        if (device.type == PeripheralType::SENSOR_GENERIC && device.params.sensor.busPeripheralId[0] &&
            !getPeripheralCStrLocked(device.params.sensor.busPeripheralId)) return false;
        sda = 1; scl = 2; hz = 400000; return true;
    }
    TwoWire* getManagedI2cWire(const String&) { return FastBee::I2CBusManager::instance().wire(this); }
    GPIOState readPinByCStr(const char*) { return GPIOState::STATE_HIGH; }
    bool readAnalogSample(const String&, AnalogReadSample& out) {
        ++samples;
        out = adc;
        out.sampledAtMs = millis();
        return true;
    }
    uint32_t getUartReceiveGeneration(const String&) { return generation; }
    bool readData(const String&, uint8_t* buffer, size_t& count) {
        if (receive) receive(buffer, count);
        else count = 0;
        received += static_cast<uint32_t>(count);
        return true;
    }
};
