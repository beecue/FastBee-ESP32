#pragma once

#include "core/FeatureFlags.h"

#if FASTBEE_ENABLE_ROBOT_CONSOLE
#include <ArduinoJson.h>
#include <cstdint>

class AuthManager;

namespace FastBee::Robot {

enum class Request : uint8_t { Status, Config, Save, Control, Sensors, SaveSensors, Axes, SaveAxes };

// outputActor is a boot-local identity from the existing authentication manager.
// No session cookie, password, or operator identity belongs in a robot draft.
const char* handleRequest(Request action, JsonObjectConst body, JsonDocument& data, uint64_t outputActor);
void pollRobotServices();
void startRobotServices(AuthManager& sessions);
bool shutdownRobotServices();
#if FASTBEE_ENABLE_CHASSIS
struct RobotAuxHardware;
class RobotAuxInterlock;
// Register only from trusted local setup before framework startup. Both
// references must remain valid until reboot. This never enables any output.
bool registerRobotAuxHardware(const RobotAuxHardware& hardware, RobotAuxInterlock& interlock);
#endif

}  // namespace FastBee::Robot
#endif
