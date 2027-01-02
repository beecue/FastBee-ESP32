#include "robot/RobotService.h"
#include "robot/MotionStartup.h"

#if FASTBEE_ENABLE_ROBOT_CONSOLE
#include "robot/RobotBoard.h"
#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_LIDAR_MS200
#include "robot/RobotSensorEvents.h"
#endif
#include "core/RuntimeFeatureManager.h"
#include "robot/RobotAgent.h"
#if FASTBEE_ENABLE_DC_MOTOR || FASTBEE_ENABLE_PCNT || FASTBEE_ENABLE_PID_CONTROL
#include "robot/RobotAxes.h"
#include "robot/RobotAxisRuntime.h"
#endif
#include "robot/RobotMotion.h"
#include "robot/RobotAux.h"
#include "robot/RobotAuxHardware.h"
#include "robot/RobotSensors.h"
#include "systems/ConfigStorage.h"
#include <Arduino.h>
#include <cassert>
#include <cstring>
#include <thread>
class AuthManager {};

// The service and draft/transaction implementation are linked unchanged.
// These endpoints only record which calls crossed the service boundary.
namespace FastBee::Robot {
#if FASTBEE_ENABLE_PCNT
void startRobotBoardCounter(bool) {}
#endif
#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_LIDAR_MS200
void pollRobotSensorEvents() { assert(RuntimeFeatureManager::instance().isUserEnabled("robot")); }
#endif
void robotBoardStatus(JsonObject out) {
    out["board"]["registered"] = false;
    out["board"]["reason"] = "BOARD_UNAVAILABLE";
}
namespace {
constexpr uint64_t actor = 0x123456789abcdef0ULL;
auto& flags = RuntimeFeatureManager::instance();
auto& disk = ConfigStorage::getInstance();
using Load = ConfigStorage::JsonLoad;
}

#if FASTBEE_ENABLE_PID_CONTROL || (FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && FASTBEE_ENABLE_ODOMETRY)
static unsigned motionStarts, motionAttempts, motionStops;
bool startMotionStartup(AuthManager&) { ++motionStarts; return true; }
void pollMotionStartup(bool allowed, bool) {
    assert(!allowed);
    ++motionAttempts;
}
void motionStartupStatus(JsonObject out) { out["motionTestStarts"] = motionStarts; }
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
bool motionJogReviewed() { return false; }
bool motionJogRequested() { return false; }
uint32_t motionJogRevision() { return 0; }
void pollMotionJogReset() { assert(false); }
#endif
void shutdownMotionStartup() { ++motionStops; }
#endif

#if FASTBEE_ENABLE_DC_MOTOR || FASTBEE_ENABLE_PCNT || FASTBEE_ENABLE_PID_CONTROL
static unsigned axisSaves;
static bool axesActive;
static unsigned axisEmergencies;
void pollRobotAxes(bool) {}
void robotAxesStatus(JsonObject) {}
bool robotAxesBusy() { return axesActive; }
void revokeRobotAxes() {}
void emergencyRobotAxes() { ++axisEmergencies; }
const char* robotAxesConfig(JsonObject out) {
    out["revision"] = 17;
    return nullptr;
}
const char* updateRobotAxes(JsonObjectConst body, JsonObject out) {
    ++axisSaves;
    if (body["revision"] != 17) return "AXIS_CONFLICT";
    out["dryRun"] = body["dryRun"] | false;
    return nullptr;
}
#endif

#if FASTBEE_ENABLE_CHASSIS
static bool motionBusy, motionAllowed;
static bool auxBusy, hasJog, jogLocked;
static unsigned auxBinds, invalidations;
struct TestSafety final : RobotAuxInterlock {
    RobotAuxObservation observe(const RobotAuxHardware&, RobotAuxUse) const override { return {}; }
    bool arm(RobotAuxUse, uint64_t, uint64_t, uint64_t) override { return false; }
    void trip() override {}
    bool confirmJogReset() override { return false; }
};
const char* bindManagedRobotAux(const RobotAuxHardware& hw, const RobotConfig& config,
                                AuthManager&, RobotAuxInterlock&) {
    assert(hw.board.revision == config.revision && config.revision == 1);
    ++auxBinds;
    return nullptr;
}
static const char* motionError;
void robotAuxStatus(JsonObject) {}
bool isRobotAuxAction(JsonObjectConst body) { return body["action"] == "jog"; }
const char* robotAuxCommand(JsonObjectConst, JsonObject, uint32_t, uint64_t) { return "AUX_UNAVAILABLE"; }
void pollRobotAux(bool) {}
void revokeRobotAux() { auxBusy = false; }
void invalidateRobotAux() { ++invalidations; revokeRobotAux(); }
bool robotAuxCleanupPending() { return auxBusy; }
bool emergencyRobotAux() {
    revokeRobotAux();
    if (hasJog) jogLocked = true;
    return hasJog;
}
bool robotAuxBusy() { return auxBusy; }
static bool invalidBinding;
static unsigned motionCalls, motionPolls, revokes;
static uint64_t seenActor;
static void (*duringStatus)();

const char* preflightRobotAxesDrive(JsonObjectConst drive) {
    if (!invalidBinding) return nullptr;
    assert(drive["model"] == "diff2" && drive["wheels"].size() == 2);
    return "AXIS_BINDING_INVALID";
}

void robotMotionStatus(JsonObject out) {
    if (duringStatus) duringStatus();
    // Simulate stale permission from a lower layer during deactivation.
    out["canAcquire"] = motionBusy;
}
const char* robotMotionCommand(JsonObjectConst body, JsonObject out, uint32_t now, uint64_t identity) {
    ++motionCalls;
    seenActor = identity;
    assert(now == millis());
    if (motionError) {
        out["accepted"] = false;
        out["reason"] = motionError;
        return motionError;
    }
    if (body["action"] == "acquire") return "NO_BOARD_PERMISSION";
    out["accepted"] = true;
    return nullptr;
}
void pollRobotMotion(bool allowed) { motionAllowed = allowed; ++motionPolls; }
bool robotMotionBusy() { return motionBusy; }
bool robotMotionCleanupPending() { return motionBusy; }
void revokeRobotMotion() { ++revokes; }
#endif

#if FASTBEE_ENABLE_MICRO_ROS
static bool agentBusy, lastProbe;
static unsigned starts, disconnects, agentPolls;
static String lastHost;

void robotAgentStatus(JsonObject out) {
    out["rosEnabled"] = flags.ros;
    out["agent"]["state"] = "stopped";
}
const char* startRobotAgent(const RobotRosConfig& draft, bool probeOnly, JsonObject out) {
    ++starts;
    lastProbe = probeOnly;
    lastHost = draft.host;
    if (!flags.ros) return "ROS_NOT_ADMITTED";
    if (lastHost.empty()) return "STA_OR_ENDPOINT_REQUIRED";
    out["accepted"] = true;
    return nullptr;
}
const char* disconnectRobotAgent(JsonObject out) {
    ++disconnects;
    out["accepted"] = true;
    return nullptr;
}
void pollRobotAgent() { ++agentPolls; }
bool robotAgentBusy() { return agentBusy; }
#endif

#if FASTBEE_ENABLE_ROBOT_BATTERY
static bool sensorsAllowed;
static bool sensorBusy;
static unsigned sensorPreloads;
void preloadRobotSensors() { ++sensorPreloads; }
bool robotSensorsBusy() { return sensorBusy; }
static unsigned sensorPolls, sensorSaves;
void robotSensorsStatus(JsonObject out) { out["sensorReady"] = sensorsAllowed; }
void pollRobotSensors(bool allowed) { sensorsAllowed = allowed; ++sensorPolls; }
const char* robotSensorsConfig(JsonObject out) {
    out["revision"] = 13;
    return nullptr;
}
const char* updateRobotSensors(JsonObjectConst body, JsonObject out) {
    ++sensorSaves;
    if (body["revision"] != 13) return "SENSOR_CONFLICT";
    out["dryRun"] = body["dryRun"] | false;
    return nullptr;
}
#endif

namespace {
JsonDocument request(Request kind, const char* input = nullptr, uint64_t identity = actor,
                     const char* expectedError = nullptr) {
    JsonDocument body, output;
    if (input) assert(!deserializeJson(body, input));
    output["physicalConfirmed"] = true;
    const auto error = handleRequest(kind, body.as<JsonObjectConst>(), output, identity);
    if (expectedError) {
        assert(error && !std::strcmp(error, expectedError));
        assert(output["accepted"] != true);
    } else {
        assert(!error && !output.overflowed());
    }
    assert(output["physicalConfirmed"] != true);
    return output;
}

void acceptedOnly(const JsonDocument& result) {
    assert(result["accepted"] == true && result["observed"].isNull());
    assert(result["physicalConfirmed"].isNull() && result["persisted"].isNull());
}

void readAndRecover() {
    disk.state = Load::Invalid;
    auto status = request(Request::Status);
    assert(status["board"]["registered"] == false && status["board"]["reason"] == "BOARD_UNAVAILABLE");
    assert(status["reason"] == "CONFIG_INVALID" && status["available"] == false);
    assert(status["revision"].isNull() && status["canAcquire"] == false);
    request(Request::Config, nullptr, actor, "CONFIG_INVALID");
    request(Request::Save, R"({"revision":0})", actor, "CONFIG_INVALID");
    disk.state = Load::Unavailable;
    request(Request::Config, nullptr, actor, "STORAGE_UNAVAILABLE");
    disk.state = Load::Missing;
    status = request(Request::Status);
    assert(status["reason"] == "ROBOT_DISABLED" && status["enabled"] == false);
    assert(status["revision"] == 0 && status["feedbackValid"] == false && status["owner"] == "none");
    const auto caps = status["capabilities"].as<JsonObjectConst>();
    assert(caps["drive"] == bool(FASTBEE_ENABLE_DC_MOTOR));
    assert(caps["chassis"] == bool(FASTBEE_ENABLE_CHASSIS));
    assert(caps["maxWheels"] == (FASTBEE_ENABLE_CHASSIS ? (FASTBEE_ROBOT_PROFILE == 1 ? 2 : 4) : 0));
    assert(caps["pcnt"] == bool(FASTBEE_ENABLE_PCNT));
    assert(caps["pid"] == bool(FASTBEE_ENABLE_PID_CONTROL));
    assert(caps["microRos"] == bool(FASTBEE_ENABLE_MICRO_ROS));
    assert(caps["udp"] == bool(FASTBEE_ENABLE_MICRO_ROS_UDP));
    assert(caps["battery"] == bool(FASTBEE_ENABLE_ROBOT_BATTERY));
    const auto reads = disk.reads;
    request(Request::Status);
    assert(disk.reads == reads);
    const auto draft = request(Request::Config);
    assert(draft["revision"] == 0 && draft["drive"].isNull() == !FASTBEE_ENABLE_CHASSIS);
    assert(draft["ros"].isNull() == !FASTBEE_ENABLE_MICRO_ROS);
    assert(disk.reads > reads && !disk.attempts);
    const auto initial = request(Request::Save, R"({"revision":0})");
    assert(initial["changed"] == false && initial["persisted"] == false && !disk.attempts);
    request(Request::Control, "{}", actor, "ACTION_REQUIRED");
    request(Request::Control, R"({"action":1})", actor, "ACTION_REQUIRED");
    request(Request::Control, R"({"action":"drive"})", actor, "ROBOT_NOT_ADMITTED");
}

void checkSensors() {
#if FASTBEE_ENABLE_ROBOT_BATTERY
    assert(request(Request::Sensors)["revision"] == 13);
    request(Request::SaveSensors, R"({"revision":0})", actor, "SENSOR_CONFLICT");
    assert(request(Request::SaveSensors, R"({"revision":13,"dryRun":true})")["dryRun"] == true);
    assert(sensorSaves == 2 && !disk.attempts);
#if FASTBEE_ENABLE_CHASSIS
    motionBusy = true;
    request(Request::SaveSensors, R"({"revision":13})", actor, "MOTION_BUSY");
    assert(sensorSaves == 2);
    motionBusy = false;
#endif
#else
    request(Request::Sensors, nullptr, actor, "SENSORS_NOT_COMPILED");
    request(Request::SaveSensors, "{}", actor, "SENSORS_NOT_COMPILED");
#endif
}

void checkAxes() {
#if FASTBEE_ENABLE_DC_MOTOR || FASTBEE_ENABLE_PCNT || FASTBEE_ENABLE_PID_CONTROL
    assert(request(Request::Axes)["revision"] == 17);
    axesActive = true;
    request(Request::SaveAxes, R"({"revision":17})", actor, "AXES_BUSY");
    assert(!axisSaves);
    axesActive = false;
    request(Request::SaveAxes, R"({"revision":0})", actor, "AXIS_CONFLICT");
    assert(request(Request::SaveAxes, R"({"revision":17,"dryRun":true})")["dryRun"] == true);
    assert(axisSaves == 2 && !disk.attempts);
    assert(request(Request::Axes)["maxAxes"] == (FASTBEE_ROBOT_PROFILE == 1 ? 2 : 4));
#if FASTBEE_ENABLE_CHASSIS
    motionBusy = true;
    request(Request::SaveAxes, R"({"revision":17})", actor, "MOTION_BUSY");
    assert(axisSaves == 2);
    motionBusy = false;
#endif
#else
    request(Request::Axes, nullptr, actor, "AXES_NOT_COMPILED");
    request(Request::SaveAxes, "{}", actor, "AXES_NOT_COMPILED");
#endif
}

void saveAndReadBack() {
#if FASTBEE_ENABLE_CHASSIS || FASTBEE_ENABLE_MICRO_ROS
    auto draft = request(Request::Config);
#if FASTBEE_ENABLE_CHASSIS
    motionBusy = true;
    request(Request::Save, R"({"revision":0})", actor, "MOTION_BUSY");
    assert(request(Request::Status)["canAcquire"] == false);
    motionBusy = false;
    JsonDocument drive;
    assert(!deserializeJson(drive, R"({"model":"diff2","diameterMm":65,"trackMm":150,"maxSpeedMps":0.4,
        "wheels":[{"motor":"ml","encoder":"el","reversed":false},
                  {"motor":"mr","encoder":"er","reversed":true}]})"));
    draft["drive"].set(drive);
#endif
#if FASTBEE_ENABLE_MICRO_ROS
    agentBusy = true;
    request(Request::Save, R"({"revision":0})", actor, "AGENT_BUSY");
    request(Request::SaveAxes, R"({"revision":17})", actor, "AGENT_BUSY");
    request(Request::SaveSensors, R"({"revision":0})", actor, "AGENT_BUSY");
    agentBusy = false;
    draft["ros"]["host"] = "192.0.2.1";
    draft["ros"]["mappings"].as<JsonArray>().add<JsonObject>();
    auto mapping = draft["ros"]["mappings"][0].as<JsonObject>();
    mapping["direction"] = "pub";
    mapping["topic"] = "/uptime";
    mapping["source"] = "uptimeSeconds";
    mapping["type"] = "Float32";
    mapping["hz"] = 1;
#endif
    draft["dryRun"] = true;
    String body;
    serializeJson(draft, body);
#if FASTBEE_ENABLE_CHASSIS
    invalidBinding = true;
    request(Request::Save, body.c_str(), actor, "AXIS_BINDING_INVALID");
    assert(!disk.attempts && !revokes);
    invalidBinding = false;
#endif
    const auto preview = request(Request::Save, body.c_str());
    assert(preview["revision"] == 0 && preview["dryRun"] == true);
    assert(preview["changed"] == false && preview["persisted"] == false);
    assert(!disk.attempts && request(Request::Config)["revision"] == 0);
    draft.remove("dryRun");
    body.clear();
    serializeJson(draft, body);
#if FASTBEE_ENABLE_CHASSIS
    invalidBinding = true;
    request(Request::Save, body.c_str(), actor, "AXIS_BINDING_INVALID");
    assert(!disk.attempts && !revokes);
    invalidBinding = false;
#endif
    disk.failCommit = true;
    request(Request::Save, body.c_str(), actor, "STORAGE_UNAVAILABLE");
    assert(!disk.writes && request(Request::Config)["revision"] == 0);
#if FASTBEE_ENABLE_CHASSIS
    assert(!revokes);
#endif
    disk.failCommit = false;
    const auto saved = request(Request::Save, body.c_str());
    assert(saved["revision"] == 1 && saved["changed"] == true && saved["persisted"] == true);
    assert(saved["observed"].isNull() && disk.writes == 1);
#if FASTBEE_ENABLE_CHASSIS
    assert(invalidations == 1);
    static AuthManager sessions;
    static RobotAuxHardware hardware;
    static TestSafety safety;
    hardware.board.revision = 1;
    assert(registerRobotAuxHardware(hardware, safety));
    assert(!registerRobotAuxHardware(hardware, safety));
    startRobotServices(sessions);
#if FASTBEE_ENABLE_ROBOT_BATTERY
    assert(!flags.selected && sensorPreloads == 0);
#endif
    assert(auxBinds == 1 && !registerRobotAuxHardware(hardware, safety));
#endif
    const auto reads = disk.reads;
    disk.state = Load::Unavailable;
    request(Request::Config, nullptr, actor, "STORAGE_UNAVAILABLE");
    assert(disk.reads > reads);
#if FASTBEE_ENABLE_CHASSIS
    assert(invalidations == 2);
#endif
    disk.state = Load::Ok;
    const auto restored = request(Request::Config);
    assert(restored["revision"] == 1 && restored["dryRun"].isNull());
    request(Request::Save, body.c_str(), actor, "REVISION_CONFLICT");
    auto unchanged = request(Request::Save, R"({"revision":1})");
    assert(unchanged["changed"] == false && unchanged["persisted"] == true && disk.writes == 1);
#if FASTBEE_ENABLE_CHASSIS
    assert(revokes == 1 && restored["drive"]["diameterMm"] == 65);
#endif
    request(Request::Status);
    draft["revision"] = 2;
    disk.primary.clear();
    serializeJson(draft, disk.primary);
    request(Request::Save, R"({"revision":1})", actor, "REVISION_CONFLICT");
    assert(request(Request::Status)["revision"] == 2 && disk.writes == 1);
#else
    request(Request::Save, R"({"revision":0,"drive":{}})", actor, "CHASSIS_UNAVAILABLE");
    request(Request::Save, R"({"revision":0,"ros":{}})", actor, "MICRO_ROS_UNAVAILABLE");
    assert(!disk.attempts);
#endif
}

void checkPolling() {
    flags.selected = true;
    flags.ready = false;
#if FASTBEE_ENABLE_ROBOT_BATTERY && !FASTBEE_ENABLE_CHASSIS && !FASTBEE_ENABLE_PID_CONTROL
    static AuthManager sessions;
    startRobotServices(sessions);
    assert(sensorPreloads == 1);
#endif
    auto status = request(Request::Status);
    assert(status["enabled"] == true && status["available"] == false);
    assert(status["reason"] == "ROBOT_NOT_ADMITTED");
    for (bool allowed : {false, true, false}) {
        flags.ready = allowed;
        pollRobotServices();
#if FASTBEE_ENABLE_CHASSIS
        assert(motionAllowed == allowed);
#endif
#if FASTBEE_ENABLE_ROBOT_BATTERY
        assert(sensorsAllowed == allowed);
#endif
    }
    flags.selected = false;
    flags.ready = true;
    pollRobotServices();
#if FASTBEE_ENABLE_ROBOT_BATTERY
    assert(!sensorsAllowed && sensorPolls == 4);
    assert(sensorPreloads == unsigned(!FASTBEE_ENABLE_CHASSIS && !FASTBEE_ENABLE_PID_CONTROL));
#endif
#if FASTBEE_ENABLE_CHASSIS
    assert(!motionAllowed && motionPolls == 4);
#endif
#if FASTBEE_ENABLE_MICRO_ROS
    assert(agentPolls == 4);
#endif
    flags.selected = true;
}

void controls() {
    request(Request::Control, R"({"action":"drive","outputActor":9})", 0, "CONTROL_NOT_AUTHORIZED");
#if FASTBEE_ENABLE_CHASSIS
    request(Request::Control, R"({"action":"stop"})", 0, "CONTROL_NOT_AUTHORIZED");
    request(Request::Control, R"({"action":"release"})", 0, "CONTROL_NOT_AUTHORIZED");
    assert(!motionCalls);
    request(Request::Control, R"({"action":"acquire"})", actor, "NO_BOARD_PERMISSION");
    assert(seenActor == actor && motionCalls == 1);
    auxBusy = true;
    request(Request::Control, R"({"action":"acquire"})", actor, "AUX_BUSY");
    motionError = "MOTION_STALE_OWNER";
    request(Request::Control, R"({"action":"release"})", actor, motionError);
    assert(auxBusy);
    motionError = "MOTION_BOARD_REQUIRED";
    request(Request::Control, R"({"action":"estop"})", 0, motionError);
    assert(!jogLocked && !auxBusy);
    hasJog = true;
    for (const char* code : {"MOTION_BOARD_REQUIRED", "MOTION_FEEDBACK_REQUIRED"}) {
        auxBusy = true;
        motionError = code;
        auto response = request(Request::Control, R"({"action":"estop"})", 0);
        acceptedOnly(response);
        assert(jogLocked && !auxBusy && response["reason"].isNull());
        jogLocked = false;
    }
    motionError = "MOTION_CLEANUP_PENDING";
    request(Request::Control, R"({"action":"estop"})", 0, motionError);
    assert(jogLocked);
    motionError = nullptr;
    hasJog = jogLocked = false;
    acceptedOnly(request(Request::Control, R"({"action":"drive","sequence":1})"));
    assert(seenActor == actor);
    // An overlapping request cannot enter the draft transaction. A stop must
    // still reach the motion owner even while status owns the request mutex.
    duringStatus = [] {
        std::thread peer([] {
            request(Request::Config, nullptr, actor, "CONFIG_BUSY");
            acceptedOnly(request(Request::Control, R"({"action":"stop"})"));
            assert(seenActor == actor);
            acceptedOnly(request(Request::Control, R"({"action":"estop"})", 0));
            assert(!seenActor);
        });
        peer.join();
    };
    request(Request::Status);
    duringStatus = nullptr;
#else
    request(Request::Control, R"({"action":"drive"})", actor, "CONTROL_NOT_COMPILED");
#endif
#if FASTBEE_ENABLE_MICRO_ROS
    request(Request::Control, R"({"action":"connect"})", 0, "CONTROL_NOT_AUTHORIZED");
    request(Request::Control, R"({"action":"probe","host":"ignored"})", actor, "ACTION_INVALID");
    request(Request::Control, R"({"action":"disconnect"})", 0, "CONTROL_NOT_AUTHORIZED");
    request(Request::Control, R"({"action":"disconnect","generation":1})", actor, "ACTION_INVALID");
    assert(!starts && !disconnects);
    request(Request::Control, R"({"action":"connect"})", actor, "ROS_NOT_ADMITTED");
    flags.ros = true;
    acceptedOnly(request(Request::Control, R"({"action":"probe"})"));
    assert(lastProbe && lastHost == "192.0.2.1");
    auto external = request(Request::Config);
    external["ros"]["host"] = "192.0.2.2";
    external["revision"] = 3;
    disk.primary.clear();
    serializeJson(external, disk.primary);
    acceptedOnly(request(Request::Control, R"({"action":"connect"})"));
    assert(!lastProbe && lastHost == "192.0.2.2");
    assert(request(Request::Status)["agent"]["state"] == "stopped");
    disk.state = Load::Invalid;
    request(Request::Control, R"({"action":"probe"})", actor, "CONFIG_INVALID");
    assert(starts == 3);
#endif
    flags.selected = false;
    disk.state = Load::Unavailable;
    const unsigned reads = disk.reads;
    request(Request::Control, R"({"action":"drive"})", actor, "ROBOT_NOT_ADMITTED");
#if FASTBEE_ENABLE_CHASSIS
    acceptedOnly(request(Request::Control, R"({"action":"release"})"));
    acceptedOnly(request(Request::Control, R"({"action":"estop"})", 0));
#endif
#if FASTBEE_ENABLE_MICRO_ROS
    acceptedOnly(request(Request::Control, R"({"action":"disconnect"})"));
    assert(disconnects == 1);
#endif
    assert(disk.reads == reads);
}
}  // namespace
}  // namespace FastBee::Robot

int main() {
    using namespace FastBee::Robot;
    readAndRecover();
    checkSensors();
    checkAxes();
    saveAndReadBack();
#if FASTBEE_ENABLE_PID_CONTROL && !FASTBEE_ENABLE_CHASSIS
    AuthManager sessions;
    startRobotServices(sessions);
    assert(request(Request::Status)["motionTestStarts"] == 1 && !motionAttempts);
#endif
    checkPolling();
#if FASTBEE_ENABLE_PID_CONTROL || (FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && FASTBEE_ENABLE_ODOMETRY)
    assert(motionStarts == 1 && motionAttempts == 1);
#endif
    controls();
#if FASTBEE_ENABLE_ROBOT_BATTERY
    sensorBusy = true;
    assert(!shutdownRobotServices());
    sensorBusy = false;
#endif
#if FASTBEE_ENABLE_CHASSIS
    motionBusy = true;
    assert(!shutdownRobotServices());
    motionBusy = false;
#endif
#if FASTBEE_ENABLE_MICRO_ROS
    agentBusy = true;
    assert(!shutdownRobotServices());
    agentBusy = false;
#endif
    assert(shutdownRobotServices());
#if FASTBEE_ENABLE_PID_CONTROL || (FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && FASTBEE_ENABLE_ODOMETRY)
    assert(motionStops);
#endif
    request(Request::Control, R"({"action":"acquire"})", actor, "ROBOT_STOPPING");
    assert(shutdownRobotServices());
}
#else
int main() { return 0; }
#endif
