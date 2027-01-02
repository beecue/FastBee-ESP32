#pragma once

#include "robot/MicroRosClient.h"

#if FASTBEE_ENABLE_MICRO_ROS
namespace FastBee::Robot::MicroRosTransport {

// One RMW context and at most one operation in flight. Failure paths call close()
// even after a partial initialization. A failed close quarantines the context.
uint32_t now();
uint32_t jitter();
bool probe(const MicroRosConfig&, const MicroRosHooks&, const char* ipv4);
bool connect(const MicroRosConfig&);
bool add(uint8_t index, const MicroRosMapping&, const char* absoluteTopic);
bool synchronize();
bool ping();
bool poll();
bool take(uint8_t index, MicroRosType type, MicroRosInput& out, bool& taken);
bool publish(uint8_t index, const MicroRosMapping&, const MicroRosSample&, uint32_t ageMs);
bool close();

}  // namespace FastBee::Robot::MicroRosTransport
#endif
