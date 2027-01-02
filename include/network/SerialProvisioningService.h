#pragma once

#include <Arduino.h>
#include "network/SerialProvisionTypes.h"

class FBNetworkManager;

class SerialProvisioningService {
public:
    bool begin(FBNetworkManager& manager);
    void update();
    void stop();
    bool acceptsRequests() const;
#if FASTBEE_ENABLE_ESP_NOW
    // A pending WiFi trial can still own the port after STA associates.
    bool releasedConsole() const { return !active_ && !trial_; }
#endif
    bool beginWhenStaConnected();
    String lastResultJson() const { return lastResult_; }

private:
    FBNetworkManager* manager_ = nullptr;
    bool active_ = false;
    unsigned long startedMs_ = 0;
    char rx_[513] = {0};
    size_t rxLength_ = 0;
    bool discardFrame_ = false;
    bool terminalConnected_ = false;
    uint32_t trial_ = 0;
    char requestId_[17] = {0};
    String lastResult_;

    bool allowed() const;
    String frame(const char* requestId, const char* state, const char* errorCode = nullptr,
                 bool identity = false, bool ipAddress = false) const;
    void respond(const SerialProvisionPayload& payload, bool accepted, const String& errorCode);
    void respondStatus();
    String mdnsDomain() const;
    void finish(const String& result, bool stop = false);
};
