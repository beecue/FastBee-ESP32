#pragma once
#include "robot/RobotRosControl.h"

#if FASTBEE_ENABLE_MICRO_ROS_MOTION
namespace FastBee::Robot {
// A single-use record from a separately authenticated, single-writer link.
// A ROS publisher, JSON request or simulation never supplies this record.
struct RobotRosRecord {
    RobotRosProof proof;
    uint32_t review = 0;
    char topic[64]{};
    MicroRosType type = MicroRosType::Invalid;
    MicroRosScalar scalar;
    double speedMps = 0, yawRadps = 0;
};

class RobotVerifiedLink {
public:
    // Board integration only. observe/cutoff must be independent of the ROS
    // worker and reentrant from the realtime task. Take consumes the next
    // authenticated record exactly once, including on a packet mismatch.
    virtual RobotRosPermit observe(uint32_t generation) const = 0;
    virtual bool take(RobotRosRecord&) = 0;
    virtual void cutoff(uint32_t generation, uint32_t serial) = 0;
    virtual ~RobotVerifiedLink() = default;
};

class RobotRosGateway final : public RobotRosAuthority {
public:
    RobotRosGateway(const RobotRosConfig& reviewed, RobotRosApproval limits, RobotVerifiedLink& link)
        : approved_(reviewed), limits_(limits), link_(link) {}
    bool review(const RobotRosConfig&, RobotRosApproval&) const override;
    RobotRosPermit observe(uint32_t generation) const override;
    bool consume(const MicroRosMapping&, const MicroRosInput&, RobotRosProof&) override;
    void inhibit(uint32_t generation, uint32_t serial) override;

private:
    const RobotRosConfig approved_;
    const RobotRosApproval limits_;
    RobotVerifiedLink& link_;
    // Only the ROS worker consumes records. No mailbox or command replay.
    RobotRosProof last_{};
};
}  // namespace FastBee::Robot
#endif
