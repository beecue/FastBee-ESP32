#pragma once

#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_CHASSIS
#include <ArduinoJson.h>
#include <stdint.h>

namespace FastBee::Robot {

struct RobotAxisBoard;
class RobotAxisAuthority;

// Commissioning data only. Never construct these limits or destinations from
// a Web request, editable JSON, ROS data, GPIO numbers or discovered addresses.
struct RobotAuxAxis {
    int16_t minDeg = 0;
    int16_t centerDeg = 0;
    int16_t maxDeg = 0;
};

enum class RobotAuxVideo : uint8_t { Jpeg, YahboomStream, YahboomV2Stream };

struct RobotAuxBoard {
    uint32_t revision = 0;  // exact reviewed robot configuration
    uint16_t gimbalMs = 0; // zero disables a feature
    RobotAuxAxis pan{};
    RobotAuxAxis tilt{};
    uint16_t beepMs = 0;
    uint16_t jogMilliRpm = 0;
    uint16_t jogPulseMs = 0;
    uint16_t jogLeaseMs = 0;
    uint8_t wheelCount = 0; // same reviewed order as drive.wheels
    uint8_t cameraIp[4]{};
    uint16_t cameraPort = 0;
    bool cameraTls = false;
    char jpegPath[81]{}; // an exact credential-free CORS path
    RobotAuxVideo video = RobotAuxVideo::Jpeg;
};

enum class RobotAuxUse : uint8_t { Gimbal, Beep, Jog, Video };
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
enum class RobotRosPulse : uint8_t { Pan, Tilt, Beep };
bool robotRosPulse(uint64_t actor, uint64_t lease, uint32_t sequence, uint64_t issuedUs,
                   RobotRosPulse channel, int32_t value);
void releaseRobotRosAux(uint64_t actor, uint64_t lease);
#endif

// A local, verified adapter to the existing managed peripheral and motion
// services. All callbacks are bounded, nonblocking and must not re-enter here.
// ready() verifies the board/revision, interlocks, battery and independent
// hardware expiry. Video requires a separately approved viewing endpoint.
// Every actuator callback must recheck the actor, ownership, exclusivity and
// safety at commit. Arm hardware expiry BEFORE output. No queued writes.
class RobotAuxAuthority {
public:
    virtual bool ready(RobotAuxUse use, uint32_t revision) const = 0;
    virtual bool sessionActive(uint64_t actor) const = 0;
    virtual bool gimbal(uint64_t actor, uint64_t generation, int16_t panDeg, int16_t tiltDeg,
                        uint16_t durationMs) = 0;
    virtual bool beep(uint64_t actor, uint64_t generation, uint16_t durationMs) = 0;
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
    // An automatic action is never converted to a manual Web session.
    virtual bool rosPulse(uint64_t, uint64_t, RobotRosPulse, int16_t, uint16_t) { return false; }
#endif
    // Obtain a new manual approval and exclusive managed single-wheel permit
    // while stopped. Never energize on reservation. Reject any concurrent owner.
    virtual bool reserveJog(uint64_t actor, uint64_t generation, uint8_t wheel, uint16_t leaseMs) = 0;
    virtual bool jog(uint64_t actor, uint64_t generation, uint8_t wheel, int16_t signedMilliRpm,
                     uint16_t pulseMs) = 0;
    // Dominant, concurrent, idempotent inhibit for the auxiliary group only.
    // Latch against in-flight commits. finishStop releases resources only
    // after independently confirming safe output, never merely a queued stop.
    virtual void inhibit() = 0;
    virtual bool finishStop() = 0;
    // Local confirmation of a fresh manual reset and independent standstill.
    // Never infer either from inactivity, a web reset or the passage of time.
    virtual bool confirmJogReset(uint64_t emergencyAtUs) = 0;
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    virtual bool ownsAxis(const RobotAxisBoard&, const RobotAxisAuthority&) const { return false; }
    virtual bool axisCurrent() const { return false; }
#endif
    virtual ~RobotAuxAuthority() = default;
};

// Bind once before serving requests. Both objects must outlive this boot.
// No registered authority means no auxiliary outputs, workers or image source.
const char* bindRobotAux(const RobotAuxBoard& board, RobotAuxAuthority& authority);
void robotAuxStatus(JsonObject out);
bool isRobotAuxAction(JsonObjectConst body);
const char* robotAuxCommand(JsonObjectConst body, JsonObject out, uint32_t nowMs, uint64_t outputActor);
void pollRobotAux(bool allowed);
void revokeRobotAux();
// A changed robot draft invalidates its reviewed commissioning profile until reboot.
void invalidateRobotAux();
bool emergencyRobotAux();
bool resetRobotAuxJogEmergency(RobotAuxAuthority& authority);
bool robotAuxBusy();
bool robotAuxCleanupPending();
bool robotAuxOwnsAxis(const RobotAxisBoard& board, const RobotAxisAuthority& owner);

}  // namespace FastBee::Robot
#endif
