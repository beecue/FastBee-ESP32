#pragma once

#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_CHASSIS
#include <ArduinoJson.h>
#include <stdint.h>

namespace FastBee::Robot {

void robotMotionStatus(JsonObject out);
// nowMs is the local millis() at reception. Identity comes only from AuthResult.
const char* robotMotionCommand(JsonObjectConst body, JsonObject out, uint32_t nowMs, uint64_t outputActor);
void pollRobotMotion(bool allowed);
bool robotMotionBusy();
bool robotMotionCleanupPending();
void revokeRobotMotion();
// Auxiliary actions share the driver's sequence but never renew the lease.
bool robotMotionAuthorizeAux(uint64_t actor, uint64_t generation, uint32_t sequence);
bool robotMotionAuxCurrent(uint64_t actor, uint64_t generation);

#if FASTBEE_ENABLE_MICRO_ROS_MOTION
// Private automatic driver. The actor must match a live commissioned ROS
// grant. No reset, jog, override or acquisition from an incoming packet.
bool robotRosAcquire(uint64_t actor, uint64_t armedUs, uint64_t& lease);
bool robotRosDrive(uint64_t actor, uint64_t lease, uint32_t sequence, uint64_t issuedUs,
                   float speedMps, float yawRadps);
bool robotRosMotionCurrent(uint64_t actor, uint64_t lease, uint32_t sequence = 0);
bool robotRosLeaseOwned(uint64_t actor, uint64_t lease);
void releaseRobotRosMotion(uint64_t actor, uint64_t lease);
#endif

// PM checks this in both directions, including script and ADC admission.
// Does not take a lock, allocate memory or enter the motion service.
bool robotMotionPinClaimed(uint8_t pin);

} // namespace FastBee::Robot
#endif
