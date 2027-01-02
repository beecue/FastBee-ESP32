#pragma once
#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_BLE
#include <Arduino.h>
#include <ArduinoJson.h>
#include "core/FeatureOwnerLifetime.h"

class FBNetworkManager;
class BLEProvisioner {
public:
    explicit BLEProvisioner(FBNetworkManager* netMgr);
    ~BLEProvisioner();
    BLEProvisioner(const BLEProvisioner&) = delete;
    BLEProvisioner& operator=(const BLEProvisioner&) = delete;
    bool begin(bool manual, uint32_t& code);
    void update();
    void stop();
    static bool validWindow(uint32_t cycle);
    static bool claimCommit(uint32_t cycle);
    static void committed(uint32_t cycle, bool saved);
    bool shutdown();
    void fillStatusJson(JsonObject& data) const;
private:
    FastBee::FeatureOwnerLifetime owner_{FastBee::ObservedFeatureOwner::Ble};
    FBNetworkManager* network;
    uint32_t trial = 0;
    bool apply(char* packet, size_t count);
};
#endif
