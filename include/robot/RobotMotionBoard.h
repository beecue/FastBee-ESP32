#pragma once

#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && (FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY)
#include "robot/DriveMcpwmIdf.h"
#include "robot/DrivePcntIdf.h"
#include "robot/MotionControl.h"
#include "robot/MotionTelemetry.h"
#include "robot/RobotConfig.h"
#include "robot/RobotMotionLocal.h"
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
#include "robot/RobotRosControl.h"
#endif
#include "core/RuleOutputIdentity.h"
#if FASTBEE_ENABLE_SCREEN_UI
#include "core/ScreenOutputIdentity.h"
#endif

namespace FastBee::Robot {
class MotionPower;

// Immutable, local commissioning data. Never deserialize this from the Web,
// an import, MCP, ROS or the editable robot draft. No default wiring.
struct RobotMotionWheel {
    DriveMcpwmBinding pwm{}; // consumerId is the stable motor instance ID
    DriveMotorConfig motor{};
    char encoderId[32]{};
    uint8_t counterSlot = BOARD_PIN_NONE;
    DrivePcntConfig counter{};
};

struct RobotMotionBoard {
    uint8_t capacityProfile = 0;
    uint32_t configRevision = 0;      // exact reviewed robot draft
    uint64_t peripheralVersion = 0;   // boot-local PM review version
    uint64_t approval = 0;            // trusted local hardware + load + human approval epoch
    uint32_t outputDeadlineUs = 0;    // approved Tout, including watchdog / independent inhibit
    uint32_t stoppingTimeUs = 0;      // approved Tstop
    uint32_t stoppingDistanceMm = 0;  // approved Dstop
    MotionConfig motion{};            // includes Tcmd, geometry, directions and measured limits
    RobotMotionWheel wheels[MotionMaxWheels]{};
#if FASTBEE_ENABLE_MICRO_ROS_ODOMETRY
    MotionOdomReference odomReference{}; // an empty reference disables export only
#endif
};

struct RobotMotionSafety {
    uint64_t stampUs = 0;  // esp_timer clock, actual observation
    uint64_t approval = 0;
    bool hardwareVerified = false;
    bool humanAuthorized = false;
    bool interlocksOk = false;
    bool stoppedConfirmed = false; // independent physical observation
    bool emergencyLatched = false;
};

// Only the verified board integration may supply these operations. All are
// bounded, nonblocking and allocation-free. No callback re-enters this service.
class RobotMotionAuthority {
public:
    // Only the adapter retained by reviewed startup can supply the cutoff.
    // A caller-provided receipt alone cannot authorize a direct binding.
    virtual MotionPower* watchdog() { return nullptr; }
    // Recheck the exact approved hardware, IDs, configuration, independent
    // watchdog, power and all required sensors. A lost review fails closed.
    virtual RobotMotionSafety observe(const RobotMotionBoard& board) const = 0;
    virtual bool sessionActive(uint64_t outputActor) const = 0;
    // Optional, local-only bindings. Revalidate the approved source, its live
    // human authorization and physical input at each cycle and hardware write.
    // Rule identities pack epoch:outputActor. Screen identities pack revision:ordinal.
    virtual bool localActive(const OrdinaryControl::Actor&) const { return false; }
    // Consume one fresh evaluation of a dedicated physical rule. Never derive
    // an edge from runOnce, a remote event, an action value or a queued command.
    virtual bool readLocalRule(RobotMotionRuleSample&) { return false; }
#if FASTBEE_ENABLE_SCREEN_UI
    // Require the exact reviewed, visible hold-to-drive control, human
    // confirmation and approved physical display. Never resolve from text alone.
    virtual bool screenTarget(const RobotMotionContact&, float&, float&) const { return false; }
#endif
    bool actorActive(const OrdinaryControl::Actor& actor) const {
        using OrdinaryControl::Source;
        if (actor.source == Source::Http) return actor.identity && sessionActive(actor.identity);
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
        if (actor.source == Source::Ros) return robotRosActorCurrent(actor.identity);
#endif
        if (actor.source == Source::Rule)
            return uint32_t(actor.identity) && RuleOutputIdentity::matches(uint32_t(actor.identity >> 32)) &&
                   localActive(actor);
#if FASTBEE_ENABLE_SCREEN_UI
        if (actor.source == Source::Screen)
            return ScreenOutputIdentity::matches(actor.identity) && localActive(actor);
#endif
        return false;
    }
    // Check board-specific mux and non-PM consumers (including network buses).
    // The approved pins must remain excluded from these users while reserved.
    virtual bool dedicated(uint8_t pin) const = 0;
    virtual bool restoreIdle(uint8_t first, uint8_t second) = 0;
    // Independent dominant stop, safe even while PM is unavailable. Must
    // latch across reboot and race safely with local reset. Never enable power.
    virtual void trip() = 0;
    virtual bool resetConfirmed(uint64_t outputActor) = 0;
    virtual ~RobotMotionAuthority() = default;
};

// The board and authority must outlive the firmware session. Call only from
// trusted local integration, under the same configuration guard as RobotService.
// Revoke and finish cleanup before replacing an approved configuration.
const char* bindRobotMotionBoard(const RobotMotionBoard& board, RobotMotionAuthority& authority,
                                 const RobotConfig& active);

} // namespace FastBee::Robot
#endif
