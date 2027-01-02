#include "robot/RobotSerialPort.h"

#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
#include "robot/RobotAgent.h"

namespace FastBee::Robot {
bool bindManagedRobotSerial(RobotSerialPort& port) {
    const auto& d = port.driver_;
    if (d.kind != MicroRosSerial::Kind::Uart || (d.controller != 1 && d.controller != 2) ||
        !d.baud || !d.exclusive || d.sharesLogs || d.sharesConsole ||
        !d.acquire || !d.release || !d.owned || !d.read || !d.write) return false;
    MicroRosSerial wrapped = d;
    wrapped.acquire = [](void* ctx) {
        auto& p = *static_cast<RobotSerialPort*>(ctx);
        if (p.lease_.owned() || !p.lease_.acquire(p.driver_.controller,
                                                ResourceConsumerRole::Peripheral, "robot.ros")) return false;
        // A lease now exists even if pin/driver setup failed. The transport
        // checks owned() before its first byte and unwinds via release().
        p.opened_ = p.driver_.acquire(p.context_);
        return true;
    };
    wrapped.owned = [](void* ctx) { return static_cast<RobotSerialPort*>(ctx)->current(); };
    wrapped.release = [](void* ctx) {
        auto& p = *static_cast<RobotSerialPort*>(ctx);
        p.opened_ = false;
        return p.lease_.owned() && p.driver_.release(p.context_) && p.lease_.releaseAfterStop();
    };
    wrapped.read = [](void* ctx, uint8_t* bytes, size_t length, uint32_t wait) -> size_t {
        auto& p = *static_cast<RobotSerialPort*>(ctx);
        if (!bytes || !length || wait > 40 || !p.current()) return 0;
        const auto n = p.driver_.read(p.context_, bytes, length, wait);
        return p.current() ? n : 0;
    };
    wrapped.write = [](void* ctx, const uint8_t* bytes, size_t length, uint32_t wait) -> size_t {
        auto& p = *static_cast<RobotSerialPort*>(ctx);
        if (!bytes || !length || wait > 40 || !p.current()) return 0;
        const auto n = p.driver_.write(p.context_, bytes, length, wait);
        return p.current() ? n : 0;
    };
    return bindRobotSerial(&wrapped, &port);
}
}  // namespace FastBee::Robot
#endif
