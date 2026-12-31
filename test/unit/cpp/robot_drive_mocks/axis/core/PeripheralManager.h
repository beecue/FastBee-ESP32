#pragma once

// Share PeripheralConfig with the real resource planner in this executable.
#include "core/NativeOutputControl.h"
#include "core/PeripheralConfig.h"
#include <cassert>

struct AnalogReadSample {
    bool sampled = false;
    uint16_t raw = 0;
    uint64_t sampledAtMs = 0;
    AnalogInputQuality quality{};
};

struct PeripheralManager {
    static PeripheralManager& getInstance() { static PeripheralManager pm; return pm; }
    bool getMutex() const { return true; }
    bool initHardware(const String&) { assert(false); return false; }
    bool deinitHardware(const String&) { assert(false); return false; }
    bool configurationImportPending() const { return false; }
    uint64_t getConfigurationReviewVersion() const { return 22; }
    const PeripheralConfig* getPeripheral(const String&) const { return nullptr; }
    const PeripheralRuntimeState* getRuntimeState(const String&) const { assert(false); return nullptr; }
    bool readAnalogSampleByCStr(const char*, AnalogReadSample&) { assert(false); return false; }
    bool submitOrdinaryScalar(const String&, FastBee::ScalarOutputCommand, uint32_t,
                              const FastBee::OrdinaryControlContext&, FastBee::OrdinaryControlResult&) {
        assert(false);
        return false;
    }
    void finishOrdinaryControl(const FastBee::OrdinaryControlContext&, bool) { assert(false); }
};
