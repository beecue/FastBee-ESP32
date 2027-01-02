#pragma once
#include "robot/RobotMotion.h"
#include "core/PeripheralConfig.h"
#include "core/NativeOutputControl.h"

struct PeripheralManager {
    static PeripheralManager& getInstance() {
        static PeripheralManager pm;
        return pm;
    }
    bool available = true;
    bool reciprocal = true;
    bool importing = false;
    uint8_t ordinary = 255;
    uint8_t script = 255;
    uint8_t adc = 255;
    uint64_t version = 22;
    PeripheralConfig gates[4];
    bool getMutex() const { return available; }
    bool configurationImportPending() const { return importing; }
    uint64_t getConfigurationReviewVersion() const { return version; }
    GPIOState readPinByCStr(const char*) { return GPIOState::STATE_UNDEFINED; }
    bool beginOrdinaryControl(FastBee::OrdinaryControl::Source, uint64_t, uint32_t, bool, uint64_t,
                              const String&, uint32_t, const FastBee::UartEventOrigin&,
                              FastBee::OrdinaryControlContext&) { return false; }
    const PeripheralConfig* getPeripheral(const String& id) const {
        for (const auto& gate : gates) if (gate.id == id) return &gate;
        return nullptr;
    }
    bool checkPinConflict(uint8_t pin, const String& except = "") const {
        for (const auto& gate : gates)
            if (gate.enabled && gate.pins[0] == pin && gate.id != except) return true;
        return pin == ordinary || (reciprocal && FastBee::Robot::robotMotionPinClaimed(pin));
    }
    bool managedPinAvailableForAdc(uint8_t pin) const {
        return pin != script && (!reciprocal || !FastBee::Robot::robotMotionPinClaimed(pin));
    }
    bool controlOutputPinIsClaimed(uint8_t) const { return false; }
};
