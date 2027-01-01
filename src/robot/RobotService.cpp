#include "core/FeatureFlags.h"

#if FASTBEE_ENABLE_ROBOT_CONSOLE
#include "robot/RobotService.h"
#include "robot/RobotBoard.h"
#include "robot/RobotConfig.h"
#include "robot/MotionStartup.h"
#include "core/RuntimeFeatureManager.h"
#include <Arduino.h>
#include <atomic>
#include <cstring>
#include <mutex>
#if FASTBEE_ENABLE_DC_MOTOR || FASTBEE_ENABLE_PCNT || FASTBEE_ENABLE_PID_CONTROL
#include "robot/RobotAxes.h"
#include "robot/RobotAxisRuntime.h"
#endif

#if FASTBEE_ENABLE_CHASSIS
#include "robot/RobotAux.h"
#include "robot/RobotAuxHardware.h"
#include "robot/RobotMotion.h"
#endif
#if FASTBEE_ENABLE_MICRO_ROS
#include "robot/RobotAgent.h"
#endif
#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_IMU_ICM42670P || FASTBEE_ENABLE_LIDAR_MS200
#include "robot/RobotSensors.h"
#endif
#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_LIDAR_MS200
#include "robot/RobotSensorEvents.h"
#endif

namespace FastBee::Robot {
namespace {
std::mutex requestMutex;
std::atomic<bool> shuttingDown{false};
#if FASTBEE_ENABLE_PID_CONTROL || (FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && FASTBEE_ENABLE_ODOMETRY)
std::atomic<bool> motionPending{false};
#endif
#if FASTBEE_ENABLE_CHASSIS
const RobotAuxHardware* hardware = nullptr;
RobotAuxInterlock* interlock = nullptr;
bool startupComplete = false;
uint32_t auxRevision = 0;
const char* auxError = nullptr;
#endif

bool robotAllowed() {
    if (shuttingDown.load()) return false;
    auto& features = RuntimeFeatureManager::instance();
    return features.isUserEnabled("robot") && features.shouldEnable("robot");
}

void describe(JsonObject out, const RobotConfig* config, const char* error) {
    auto caps = out["capabilities"].to<JsonObject>();
    caps["drive"] = bool(FASTBEE_ENABLE_DC_MOTOR);
    caps["chassis"] = bool(FASTBEE_ENABLE_CHASSIS);
    constexpr unsigned maxWheels = (FASTBEE_ROBOT_PROFILE == 1 || FASTBEE_ROBOT_PROFILE == 5) ? 2 : 4;
    caps["maxWheels"] = FASTBEE_ENABLE_CHASSIS ? maxWheels : 0;
    caps["pcnt"] = bool(FASTBEE_ENABLE_PCNT);
    caps["pid"] = bool(FASTBEE_ENABLE_PID_CONTROL);
    caps["imu"] = bool(FASTBEE_ENABLE_IMU_ICM42670P);
    caps["lidar"] = bool(FASTBEE_ENABLE_LIDAR_MS200);
    caps["fullScan"] = bool(FASTBEE_ENABLE_LIDAR_FULL_SCAN);
    caps["maxSectors"] = FASTBEE_ENABLE_LIDAR_MS200 ? (FASTBEE_USE_PSRAM ? 64 : 32) : 0;
    caps["battery"] = bool(FASTBEE_ENABLE_ROBOT_BATTERY);
    caps["odometry"] = bool(FASTBEE_ENABLE_ODOMETRY);
    caps["microRos"] = bool(FASTBEE_ENABLE_MICRO_ROS);
    caps["udp"] = bool(FASTBEE_ENABLE_MICRO_ROS_UDP);
    caps["serial"] = bool(FASTBEE_ENABLE_MICRO_ROS_SERIAL);
    robotBoardStatus(out);
    const bool enabled = RuntimeFeatureManager::instance().isUserEnabled("robot");
    const bool ready = !error && robotAllowed();
    out["enabled"] = enabled;
    out["available"] = ready;
    out["owner"] = "none";
    out["canAcquire"] = false;
    out["feedbackValid"] = false;
    if (config) out["revision"] = config->revision;
    if (error) out["reason"] = error;
    else if (!enabled) out["reason"] = "ROBOT_DISABLED";
    else if (!ready) out["reason"] = "ROBOT_NOT_ADMITTED";
    else if (!config || !config->revision) out["reason"] = "ROBOT_NOT_CONFIGURED";
#if FASTBEE_ENABLE_MICRO_ROS
    robotAgentStatus(out);
#endif
#if FASTBEE_ENABLE_DC_MOTOR || FASTBEE_ENABLE_PCNT || FASTBEE_ENABLE_PID_CONTROL
    robotAxesStatus(out);
#endif
#if FASTBEE_ENABLE_PID_CONTROL || (FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && FASTBEE_ENABLE_ODOMETRY)
    motionStartupStatus(out);
#endif
#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_IMU_ICM42670P || FASTBEE_ENABLE_LIDAR_MS200
    robotSensorsStatus(out);
#endif
#if FASTBEE_ENABLE_CHASSIS
    robotMotionStatus(out);
    robotAuxStatus(out);
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    if (!motionJogReviewed()) out["aux"].as<JsonObject>().remove("jog");
#endif
    if (auxError) out["auxReason"] = auxError;
    if (!ready || robotAuxBusy() || robotAxesBusy()) out["canAcquire"] = false;
#endif
}

bool isAction(JsonObjectConst body, const char* name) {
    auto action = body["action"].as<JsonString>();
    return action.c_str() && action.size() == strlen(name) && !strcmp(action.c_str(), name);
}
}  // namespace

#if FASTBEE_ENABLE_CHASSIS
bool registerRobotAuxHardware(const RobotAuxHardware& profile, RobotAuxInterlock& safety) {
    std::lock_guard<std::mutex> lock(requestMutex);
    if (startupComplete || hardware || shuttingDown.load()) return false;
    hardware = &profile;
    interlock = &safety;
    return true;
}
#endif

void startRobotServices(AuthManager& sessions) {
    std::lock_guard<std::mutex> lock(requestMutex);
    shuttingDown.store(false);
#if FASTBEE_ENABLE_PCNT
    startRobotBoardCounter(robotAllowed());
#endif
#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_IMU_ICM42670P || FASTBEE_ENABLE_LIDAR_MS200
    if (RuntimeFeatureManager::instance().isUserEnabled("robot")) preloadRobotSensors();
#endif
#if FASTBEE_ENABLE_PID_CONTROL || (FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && FASTBEE_ENABLE_ODOMETRY)
    motionPending.store(startMotionStartup(sessions));
#endif
#if FASTBEE_ENABLE_CHASSIS
    if (startupComplete) {
        invalidateRobotAux();
        if (hardware) auxError = "AUX_REVIEW_REQUIRED";
        return;
    }
    startupComplete = true;
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    if (motionJogRequested()) {
        if (hardware) auxError = "MOTION_JOG_AUX_CONFLICT";
        return; // commissioning owns the sole auxiliary slot after review
    }
#endif
    if (!hardware) return;
    RobotConfig reviewed;
    auxError = loadRobotConfig(reviewed);
    if (!auxError && (!reviewed.revision || hardware->board.revision != reviewed.revision))
        auxError = "AUX_REVIEW_REQUIRED";
    if (!auxError) auxError = bindManagedRobotAux(*hardware, reviewed, sessions, *interlock);
    if (!auxError) auxRevision = reviewed.revision;
#else
    (void)sessions;
#endif
}

const char* handleRequest(Request action, JsonObjectConst body, JsonDocument& data, uint64_t actor) {
    JsonObject out = data.to<JsonObject>();
    if (out.isNull()) return "NO_MEMORY";
    const bool control = action == Request::Control;
    if (control && !body["action"].is<const char*>()) return "ACTION_REQUIRED";
    if (control && !actor && !isAction(body, "estop")) return "CONTROL_NOT_AUTHORIZED";
    // Stops must never wait for a flash transaction or a transport worker.
#if FASTBEE_ENABLE_DC_MOTOR || FASTBEE_ENABLE_PCNT || FASTBEE_ENABLE_PID_CONTROL
    if (control && isAction(body, "estop")) {
        emergencyRobotAxes();
#if !FASTBEE_ENABLE_CHASSIS
        out["accepted"] = true;
        return nullptr;
#endif
    }
#endif
#if FASTBEE_ENABLE_CHASSIS
    if (control && isAction(body, "jogStop")) return robotAuxCommand(body, out, millis(), actor);
    if (control && (isAction(body, "estop") || isAction(body, "stop") || isAction(body, "release"))) {
        const bool emergency = isAction(body, "estop");
        const bool jogLocked = emergency && emergencyRobotAux();
        const char* error = robotMotionCommand(body, out, millis(), actor);
        // Calibration owns an independent inhibit while the chassis is unbound.
        // Acknowledge the latched request only, never physical standstill.
        if (jogLocked && error && (!strcmp(error, "MOTION_BOARD_REQUIRED") ||
                                    !strcmp(error, "MOTION_FEEDBACK_REQUIRED"))) {
            out.remove("reason");
            out["accepted"] = true;
            return nullptr;
        }
        if (!error && !emergency) revokeRobotAux();
        return error;
    }
#endif
#if FASTBEE_ENABLE_MICRO_ROS
    if (control && isAction(body, "disconnect")) {
        if (body.size() != 1) return "ACTION_INVALID";
        return disconnectRobotAgent(out);
    }
#endif
    std::unique_lock<std::mutex> lock(requestMutex, std::try_to_lock);
    if (!lock.owns_lock()) return "CONFIG_BUSY";
    if (shuttingDown.load()) return "ROBOT_STOPPING";
#if FASTBEE_ENABLE_MICRO_ROS
    // Keep the connected worker's sensor and drive bindings immutable.
    // Disconnect and emergency stop remain independent of this guard.
    if ((action == Request::SaveAxes || action == Request::SaveSensors) && robotAgentBusy())
        return "AGENT_BUSY";
#endif
#if FASTBEE_ENABLE_DC_MOTOR || FASTBEE_ENABLE_PCNT || FASTBEE_ENABLE_PID_CONTROL
    if ((action == Request::Save || action == Request::SaveSensors || action == Request::SaveAxes ||
         (control && (isAction(body, "acquire") || isAction(body, "jogAcquire")))) && robotAxesBusy())
        return "AXES_BUSY";
#endif
#if FASTBEE_ENABLE_CHASSIS
    if (robotAuxBusy() && (action == Request::Save || action == Request::SaveSensors ||
                           action == Request::SaveAxes || (control && isAction(body, "acquire"))))
        return "AUX_BUSY";
#endif
    if (action == Request::Axes || action == Request::SaveAxes) {
#if FASTBEE_ENABLE_DC_MOTOR || FASTBEE_ENABLE_PCNT || FASTBEE_ENABLE_PID_CONTROL
        if (action == Request::Axes) {
            if (const char* reason = robotAxesConfig(out)) return reason;
            out["maxAxes"] = (FASTBEE_ROBOT_PROFILE == 1 || FASTBEE_ROBOT_PROFILE == 5) ? 2 : 4;
            out["closedLoop"] = bool(FASTBEE_ENABLE_MOTOR_CLOSED_LOOP);
            return nullptr;
        }
#if FASTBEE_ENABLE_CHASSIS
        if (robotMotionBusy()) return "MOTION_BUSY";
#endif
        return updateRobotAxes(body, out);
#else
        return "AXES_NOT_COMPILED";
#endif
    }
    if (action == Request::Sensors || action == Request::SaveSensors) {
#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_IMU_ICM42670P || FASTBEE_ENABLE_LIDAR_MS200
        if (action == Request::Sensors) return robotSensorsConfig(out);
#if FASTBEE_ENABLE_CHASSIS
        if (robotMotionBusy()) return "MOTION_BUSY";
#endif
        return updateRobotSensors(body, out);
#else
        return "SENSORS_NOT_COMPILED";
#endif
    }
    if (control && !robotAllowed()) return "ROBOT_NOT_ADMITTED";
    // Reload only after the first request. A failed read must not become an
    // empty replacement, and a driver callback may never access this cache.
    static RobotConfig active;
    static bool loaded = false;
    if (action == Request::Config || (control && (isAction(body, "connect") || isAction(body, "probe"))))
        loaded = false;
    const char* error = loaded ? nullptr : loadRobotConfig(active);
    loaded = !error;
#if FASTBEE_ENABLE_CHASSIS
    if (auxRevision && ((!error && active.revision != auxRevision) ||
                        (error && strcmp(error, "CONFIG_BUSY")))) {
        invalidateRobotAux();
        auxRevision = 0;
        auxError = "AUX_REVIEW_REQUIRED";
    }
#endif
    if (action == Request::Status) {
        describe(out, loaded ? &active : nullptr, error);
        return nullptr;
    }
    if (error) return error;
    if (action == Request::Save) {
#if FASTBEE_ENABLE_CHASSIS
        if (robotMotionBusy()) return "MOTION_BUSY";
        if (body["drive"]["wheels"].is<JsonArrayConst>()) {
            if (const char* issue = preflightRobotAxesDrive(body["drive"].as<JsonObjectConst>())) return issue;
        }
#endif
#if FASTBEE_ENABLE_MICRO_ROS
        if (robotAgentBusy()) return "AGENT_BUSY";
#endif
        const uint32_t previous = active.revision;
        if (const char* failure = updateRobotConfig(body, active)) {
            loaded = false;
            return failure;
        }
#if FASTBEE_ENABLE_CHASSIS
        if (previous != active.revision) {
            invalidateRobotAux();
            if (auxRevision) auxError = "AUX_REVIEW_REQUIRED";
            auxRevision = 0;
            revokeRobotMotion();
        }
#endif
        out["dryRun"] = body["dryRun"] | false;
        out["revision"] = active.revision;
        out["persisted"] = active.revision != 0 && !(body["dryRun"] | false);
        out["changed"] = previous != active.revision;
        // A subsequent GET reads the file again, even after a successful write.
        loaded = false;
        return nullptr;
    }
    if (action == Request::Config) return writeRobotConfig(active, out) ? nullptr : "NO_MEMORY";
    if (!control) return "CONTROL_NOT_AUTHORIZED";
#if FASTBEE_ENABLE_MICRO_ROS
    if (isAction(body, "connect") || isAction(body, "probe")) {
        if (body.size() != 1) return "ACTION_INVALID";
        return startRobotAgent(active.ros, isAction(body, "probe"), out);
    }
#endif
#if FASTBEE_ENABLE_CHASSIS
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    // Do not consume a one-use hardware approval before startup review.
    // jogStop and estop already bypass this path above.
    if ((isAction(body, "jogAcquire") || isAction(body, "jog")) && !motionJogReviewed())
        return "JOG_NOT_AVAILABLE";
#endif
    if (isRobotAuxAction(body)) return robotAuxCommand(body, out, millis(), actor);
    return robotMotionCommand(body, out, millis(), actor);
#else
    return "CONTROL_NOT_COMPILED";
#endif
}

void pollRobotServices() {
#if FASTBEE_ENABLE_PID_CONTROL || (FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && FASTBEE_ENABLE_ODOMETRY)
    // The rule engine initializes after Web startup. Resolve its boot-local
    // identities only once, before the regular control workers are polled.
    if (motionPending.load()) {
        std::unique_lock<std::mutex> lock(requestMutex, std::try_to_lock);
        if (lock && motionPending.exchange(false)) {
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
            pollMotionStartup(robotAllowed(), hardware != nullptr);
            if (motionJogReviewed()) auxRevision = motionJogRevision();
#else
            pollMotionStartup(robotAllowed());
#endif
        }
    }
#endif
#if FASTBEE_ENABLE_DC_MOTOR || FASTBEE_ENABLE_PCNT || FASTBEE_ENABLE_PID_CONTROL
    pollRobotAxes(robotAllowed());
#endif
#if FASTBEE_ENABLE_MICRO_ROS
    pollRobotAgent();
#endif
#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_IMU_ICM42670P || FASTBEE_ENABLE_LIDAR_MS200
    pollRobotSensors(robotAllowed());
#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_LIDAR_MS200
    if (robotAllowed()) pollRobotSensorEvents();
#endif
#endif
#if FASTBEE_ENABLE_CHASSIS
    pollRobotAux(robotAllowed());
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    if (motionJogReviewed()) {
        std::unique_lock<std::mutex> lock(requestMutex, std::try_to_lock);
        if (lock && auxRevision && !auxError && robotAllowed()) pollMotionJogReset();
    }
#endif
    pollRobotMotion(robotAllowed());
#endif
}

bool shutdownRobotServices() {
    shuttingDown.store(true);
#if FASTBEE_ENABLE_CHASSIS
    invalidateRobotAux();
    revokeRobotMotion();
#endif
#if FASTBEE_ENABLE_DC_MOTOR || FASTBEE_ENABLE_PCNT || FASTBEE_ENABLE_PID_CONTROL
    revokeRobotAxes();
#endif
    // Drain a request that may already have passed admission. Never tear down
    // PM, authentication or networking while a robot worker still owns them.
    std::unique_lock<std::mutex> lock(requestMutex, std::try_to_lock);
    if (!lock) return false;
#if FASTBEE_ENABLE_PID_CONTROL || (FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && FASTBEE_ENABLE_ODOMETRY)
    motionPending.store(false);
    shutdownMotionStartup();
#endif
    bool done = true;
#if FASTBEE_ENABLE_MICRO_ROS
    disconnectRobotAgent(JsonObject{});
    if (robotAgentBusy()) done = false;
#endif
#if FASTBEE_ENABLE_DC_MOTOR || FASTBEE_ENABLE_PCNT || FASTBEE_ENABLE_PID_CONTROL
    pollRobotAxes(false);
    if (robotAxesBusy()) done = false;
#endif
#if FASTBEE_ENABLE_CHASSIS
    pollRobotAux(false);
    if (robotAuxCleanupPending() || robotMotionCleanupPending()) done = false;
#endif
#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_IMU_ICM42670P || FASTBEE_ENABLE_LIDAR_MS200
    pollRobotSensors(false);
    if (robotSensorsBusy()) done = false;
#endif
    return done;
}
}  // namespace FastBee::Robot
#endif
