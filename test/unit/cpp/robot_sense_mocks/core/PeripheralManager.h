#pragma once
#include "core/PeripheralConfig.h"
#include "core/I2CBusManager.h"
#include "core/UartPortLease.h"
#include "core/UartReceiveFault.h"
#include "core/UartReceiveGeneration.h"
#include "core/SensorConfigEpoch.h"
#include <map>

struct HardwareSerial {
    unsigned buffered = 0, reads = 0, writes = 0;
    uint32_t revokeOnRead = 0;
    bool failNextRead = false;
    int available() const { return int(buffered); }
    int read() {
        if (failNextRead) { failNextRead = false; return -1; }
        if (!buffered) return -1;
        --buffered;
        ++reads;
        if (revokeOnRead) FastBee::UartReceiveFault::disarm(1, revokeOnRead);
        return 0x54;
    }
    size_t write(const uint8_t*, size_t length) {
        ++writes;
        return length;
    }
};

struct AnalogReadSample {
    bool sampled = true;
    uint16_t raw = 2048;
    uint32_t sampledAtMs = 0;
    float value = 8, pinVoltage = 2;
    AnalogInputQuality quality = AnalogInputQuality::VALID;
};

struct PeripheralManager {
    static PeripheralManager& getInstance() { static PeripheralManager pm; return pm; }
    bool _mutex = true;
    HardwareSerial serial, otherSerial;
    FastBee::UartReceiveGeneration uartReceiveGenerations;
    std::map<String, uint8_t> uartPortById;
    std::map<String, PeripheralRuntimeState> runtimeStates;
    PeripheralConfig cfg, peer;
    PeripheralRuntimeState& state = runtimeStates["laser"];
    AnalogReadSample adc;
    bool getMutex() { return _mutex; }
    template<class F> void forEachPeripheral(F visit) { visit(cfg); visit(peer); }
    bool getRuntimeStateSnapshot(const String&, PeripheralRuntimeState& out) { out = state; return true; }
    bool getPeripheralSnapshot(const String& id, PeripheralConfig& out) { out = cfg; return id == cfg.id; }
    bool resolveI2cConfig(const PeripheralConfig&, uint8_t& sda, uint8_t& scl, uint32_t& hz, String&) {
        sda = 1; scl = 2; hz = 400000; return true;
    }
    TwoWire* getManagedI2cWire(const String&) { return FastBee::I2CBusManager::instance().wire(this); }
    GPIOState readPinByCStr(const char*) { return GPIOState::STATE_HIGH; }
    bool readAnalogSample(const String&, AnalogReadSample& sample) {
        sample = adc; sample.sampledAtMs = millis(); return true;
    }
    PeripheralConfig* getPeripheral(const String& id) {
        if (cfg.id == id) return &cfg;
        return peer.id == id ? &peer : nullptr;
    }
    PeripheralConfig* getPeripheralCStrLocked(const char* id) { return getPeripheral(id); }
    PeripheralRuntimeState* getRuntimeState(const String&) { return &state; }
    PeripheralRuntimeState* getRuntimeStateCStrLocked(const char*) { return &state; }
    bool isRisingInterruptReadyByCStr(const char* id);
    bool isI2cSensorReady(const String& id);
    HardwareSerial* getUartSerial(const String& id) {
        auto it = uartPortById.find(id);
        if (it == uartPortById.end()) return nullptr;
        return it->second == 1 ? &serial : &otherSerial;
    }
    uint32_t getUartReceiveGeneration(const String& id) {
        const auto port = uartPortById.at(id);
        const auto generation = uartReceiveGenerations.current(port);
        return FastBee::UartReceiveFault::healthy(port, generation) ? generation : 0;
    }
    // Compile the firmware's actual UART branches with this transport.
    bool readData(const String&, uint8_t*, size_t&);
    bool writeData(const String&, const uint8_t*, size_t);
};
