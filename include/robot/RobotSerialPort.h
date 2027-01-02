#pragma once
#include "core/FeatureFlags.h"

#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
#include "core/UartPortLease.h"
#include "robot/MicroRosClient.h"

namespace FastBee::Robot {
// Boot-local, immutable wiring. The reviewed driver owns GPIO reservation,
// console exclusion and bounded I/O. release() must also handle partial opens.
// The ROS worker is the only caller after binding.
class RobotSerialPort {
public:
    RobotSerialPort(const MicroRosSerial& driver, void* context) : driver_(driver), context_(context) {}
private:
    friend bool bindManagedRobotSerial(RobotSerialPort&);
    const MicroRosSerial driver_;
    void* const context_;
    UartPortLease lease_;
    bool opened_ = false;
    bool current() const {
        return opened_ && lease_.owned() && driver_.owned(context_);
    }
};
bool bindManagedRobotSerial(RobotSerialPort& port);
}  // namespace FastBee::Robot
#endif
