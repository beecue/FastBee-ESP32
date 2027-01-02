#pragma once

#include "core/FeatureFlags.h"
#if FASTBEE_JC_V3_GB
#include <ArduinoJson.h>

class FBNetworkManager;

namespace FastBee::Camera::JcGb {

// Sole task owning the signalling session, UDP sockets and JC encoder.
void maintain(FBNetworkManager& network);
bool shutdown();
bool requestStop(uint64_t session);
void status(JsonDocument& out);
void settingsChanged(bool verified);

}  // namespace FastBee::Camera::JcGb
#endif
