#pragma once
#include "core/FeatureFlags.h"

#if FASTBEE_ENABLE_MICRO_ROS_ODOMETRY
#include "robot/MotionChassis.h"
#include "robot/RobotConfig.h"
#include <cstring>

namespace FastBee::Robot {
// The origin is the axle midpoint. Only the reviewed board supplies the
// coordinate names and the measured diagonal variances (x,y,z,roll,pitch,yaw).
struct MotionOdomReference {
    char frame[32]{}, childFrame[32]{};
    float poseVariance[6]{}, twistVariance[6]{};
};

struct MotionOdomFrame {
    MotionPose pose;
    MotionOdomReference reference;
    uint64_t sampledUs = 0, bindingUs = 0;
};

// Try-copy one coherent 20 Hz frame. No service lock survives the call.
bool readMotionOdometry(MotionOdomFrame& frame);

inline bool rawMotionMapping(const RobotMappingConfig& item) {
    return item.hz == 1 && !std::strcmp(item.direction, "pub") && !std::strcmp(item.source, "base") &&
           !std::strcmp(item.topic, "/odom_raw") && !std::strcmp(item.type, "Odometry");
}
} // namespace FastBee::Robot
#endif
