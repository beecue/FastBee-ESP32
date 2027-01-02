#pragma once
#include "core/FeatureFlags.h"

#if FASTBEE_ENABLE_ESP_NOW
#include <stdint.h>
class FBNetworkManager;
class OTAManager;

namespace FastBee::EspNowService {
// Single owner in the existing framework loop. No UART access during provisioning.
void update(FBNetworkManager* network, OTAManager* ota, bool consoleReleased);
void registerObserver();
void cancel();

struct Snapshot {
    const char* state;
    uint32_t uptimeSeconds;
    uint32_t ageMs;
};
Snapshot snapshot();
} // namespace FastBee::EspNowService
#endif
