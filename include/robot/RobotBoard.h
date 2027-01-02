#pragma once
#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_ROBOT_CONSOLE
#include "robot/RobotSensors.h"
#include <ArduinoJson.h>
#include <cstdint>
#include <cstring>

namespace FastBee::Robot {
struct MotionPidHardware;
struct MotionChassisHardware;
struct RobotAxisBoard;
class RobotAxisAuthority;
class MotionInterlock;
struct RobotAuxHardware;
class RobotAuxInterlock;
class RobotRosAuthority;
class RobotSerialPort;
namespace Yahboom { struct FourMotorCandidate; }

// Only a trusted, local BSP may supply these references before framework
// startup. No saved registration or binding by capacity, MAC or bus address.
// Never serialize this type. The BSP and all references live until reboot.
enum class RobotBoardKind : uint8_t { Unknown, ReviewedS3, YahboomFourMotorN4R2 };
struct RobotBoardIdentity {
    RobotBoardKind kind = RobotBoardKind::Unknown;
    char pcbRevision[96]{};
    uint8_t flashLines = 0, psramLines = 0;
    uint64_t wiringReview = 0;
};

struct RobotBoardProfile {
    RobotBoardIdentity commissioned{};
    uint8_t capacityProfile = 0, factoryMac[6]{};
    // Obtain the actual board identity and independent wiring review before
    // PM starts. Do not initialize pins, read Web configuration or arm power.
    bool (*observe)(RobotBoardIdentity& result) = nullptr;
#if FASTBEE_ROBOT_PROFILE == 6
    const Yahboom::FourMotorCandidate* yahboom = nullptr;
#endif
#if FASTBEE_ENABLE_PCNT
    const RobotAxisBoard* counter = nullptr;
    RobotAxisAuthority* counterAuthority = nullptr;
#endif
#if FASTBEE_ENABLE_PID_CONTROL
    const MotionPidHardware* pid = nullptr;
#endif
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && (FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY)
    const MotionChassisHardware* chassis = nullptr;
#endif
#if FASTBEE_ENABLE_PID_CONTROL || (FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && FASTBEE_ENABLE_ODOMETRY)
    MotionInterlock* motionSafety = nullptr;
#endif
#if FASTBEE_ENABLE_CHASSIS
    const RobotAuxHardware* aux = nullptr;
    RobotAuxInterlock* auxSafety = nullptr;
#endif
#if FASTBEE_ENABLE_IMU_ICM42670P || FASTBEE_ENABLE_LIDAR_MS200
    RobotSensorVerifier verifySensor = nullptr;
#endif
#if FASTBEE_ENABLE_ROBOT_BATTERY
    RobotBatteryInterlock* battery = nullptr;
#endif
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
    RobotSerialPort* serial = nullptr;
#endif
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
    RobotRosAuthority* ros = nullptr;
#endif
};

// A conflicting second registration poisons startup. The framework must
// abort on false before PM setup, including on a partial registrar failure.
bool stageRobotBoard(const RobotBoardProfile& profile);
#if defined(FASTBEE_LOCAL_ROBOT_BSP) && FASTBEE_LOCAL_ROBOT_BSP
// Explicitly linked BSP only. Return an immutable, boot-long profile, without
// calling a registrar, configuring pins or obtaining any runtime permission.
// A missing implementation fails the link. A null result aborts startup.
const RobotBoardProfile* localRobotBoardProfile();
#endif
bool registerStartupRobotBoard();
#if FASTBEE_ENABLE_PCNT
// Called once by RobotService, after PM admission. Counters own the same
// axis slot as controlled axes and are retired by the normal axis shutdown.
void startRobotBoardCounter(bool allowed);
#endif
void robotBoardStatus(JsonObject out);

// Same identifier conventions as the offline review. A matching eFuse
// identity never authenticates a placeholder revision or the quarantined PCB.
inline bool reviewedRobotRevision(const char (&value)[96]) {
    if (!value[0] || value[95]) return false;
    char lower[96]{};
    for (size_t i = 0; value[i]; ++i) {
        const char c = value[i];
        if (c >= 'A' && c <= 'Z') lower[i] = char(c + ('a' - 'A'));
        else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                 (i && (c == '_' || c == '-' || c == '.'))) lower[i] = c;
        else return false;
    }
    static constexpr const char* placeholders[] = {"unknown", "unverified", "todo", "none", "null", "not_run", "tbd"};
    for (const auto* text : placeholders) if (!std::strcmp(lower, text)) return false;
    return std::strncmp(lower, "yb-eet01", 8) && std::strncmp(lower, "eet01", 5);
}
} // namespace FastBee::Robot
#endif
