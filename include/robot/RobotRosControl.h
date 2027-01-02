#pragma once
#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
#include "robot/MicroRosClient.h"
#include "robot/RobotConfig.h"

namespace FastBee::Robot {

// Only the commissioned, local integration supplies these observations. All
// timestamps use the device monotonic clock, never ROS wall time. No endpoint,
// session number, topic or Web value proves that a publisher is trusted.
struct RobotRosApproval {
    uint32_t review = 0; // immutable boot-local review of endpoint and exact map
    float maxSpeedMps = 0, maxYawRadps = 0;
};

struct RobotRosPermit {
    uint32_t review = 0, generation = 0, serial = 0;
    uint64_t armedUs = 0, observedUs = 0, expiresUs = 0;
    bool localApproval = false, isolatedLink = false, independentStop = false;
};

struct RobotRosProof {
    uint32_t generation = 0, serial = 0, sequence = 0;
    uint64_t issuedUs = 0;
};

class RobotRosAuthority {
public:
    // All methods are bounded, non-blocking and must not take PM, motion or
    // Agent locks. observe() and inhibit() may also run in the motor task.
    virtual bool review(const RobotRosConfig&, RobotRosApproval&) const = 0;
    // Return a fresh physical authorization edge for this new connection only.
    // Recheck commissioning, link ownership, revocation and hardware cutoff.
    virtual RobotRosPermit observe(uint32_t generation) const = 0;
    // Match the EXACT packet and topic to a one-use authenticated gateway
    // record. Plain Twist/Int32/UInt16 alone have no sender time or sequence.
    // Use a single strictly increasing gateway sequence across all commands.
    virtual bool consume(const MicroRosMapping&, const MicroRosInput&, RobotRosProof&) = 0;
    // Idempotent, concurrent, independent dominant cutoff for this grant.
    virtual void inhibit(uint32_t generation, uint32_t serial) = 0;
    virtual ~RobotRosAuthority() = default;
};

// Boot-only and never unbound. The authority must remain alive through shutdown.
bool installRobotRosAuthority(RobotRosAuthority& authority);
bool robotRosActorCurrent(uint64_t identity);
} // namespace FastBee::Robot
#endif
