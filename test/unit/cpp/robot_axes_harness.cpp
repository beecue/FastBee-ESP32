#include "robot/RobotAxes.h"
#if FASTBEE_ENABLE_DC_MOTOR || FASTBEE_ENABLE_PCNT || FASTBEE_ENABLE_PID_CONTROL
#include "core/PeripheralManager.h"
#include "systems/ConfigStorage.h"
#include "utils/PsramJsonDocument.h"
namespace FastBee::Robot {
static bool axisBound;
bool robotAxesBusy() { return axisBound; }
}
#if FASTBEE_ENABLE_DC_MOTOR || FASTBEE_ENABLE_PCNT
#include "core/PeripheralResourcePlanner.h"
namespace FastBee {
static int occupied = -1;
RobotResourceLeases::State RobotResourceLeases::state(uint8_t slot) const {
    return slot == occupied ? State::Quarantined : State::Free;
}
}
#endif
#if FASTBEE_ENABLE_CHASSIS
#include "robot/RobotMotionBoard.h"
namespace FastBee::Robot {
static bool bound;
bool robotMotionBusy() { return bound; }
}
#endif
#include <cassert>
#include <cstring>
#include <limits>
#include <thread>

using namespace FastBee::Robot;
static auto& disk = ConfigStorage::getInstance();
static JsonDocument response;

static JsonDocument json(const char* raw) {
    JsonDocument result;
    assert(!deserializeJson(result, raw));
    return result;
}

static const char* submit(const JsonDocument& body) {
    return updateRobotAxes(body.as<JsonObjectConst>(), response.to<JsonObject>());
}

static void reject(const JsonDocument& body, const char* code) {
    const auto old = disk.primary;
    const auto attempts = disk.attempts;
    const char* error = submit(body);
    assert(error && !std::strcmp(error, code));
    assert(disk.primary == old && disk.attempts == attempts);
}

static JsonDocument sample() {
    auto doc = json(R"({"version":1,"revision":0})");
#if FASTBEE_ENABLE_DC_MOTOR
    doc["motors"].set(json(R"([{"id":"m1","slot":0,"bridge":"phaseEnable","startPermille":80,"maxPermille":600,
                              "slewPermillePerSec":500,"deadTimeUs":1000,"reversed":false}])"));
#endif
#if FASTBEE_ENABLE_PCNT
    doc["encoders"].set(json(R"([{"id":"e1","slot":0,"mode":"quad4","pulsesPerRev":11,"gearRatio":30,
                                "maxCountsPerSec":50000,"glitchNs":1000,"reversed":false}])"));
#endif
#if FASTBEE_ENABLE_PID_CONTROL
    doc["pids"].set(json(R"([{"id":"p1","source":"adc1","output":"pwm1","unit":"adc","periodMs":100,
                            "maxAgeMs":300,"kp":1,"ki":0,"kd":0,"minimum":0,"maximum":500,"integralLimit":0}])"));
#endif
    assert(!doc.overflowed());
    return doc;
}

static void invalidInputs() {
    auto bad = sample();
    axisBound = true;
    reject(bad, "AXES_BUSY");
    axisBound = false;
    bad["version"] = 2;
    reject(bad, "AXES_INVALID");
    bad = sample();
    bad["approval"] = true;
    reject(bad, "AXES_INVALID");
    bad = sample();
    bad["revision"] = 1;
    reject(bad, "REVISION_CONFLICT");
    bad = sample();
    bad["dryRun"] = "true";
    reject(bad, "AXES_INVALID");
    bad = sample();
#if FASTBEE_ENABLE_DC_MOTOR
    bad["motors"][0]["bridge"] = "modbus";
    reject(bad, "AXIS_MOTOR_INVALID");
    bad = sample();
    bad["motors"][0]["startPermille"] = 800;
    reject(bad, "AXIS_MOTOR_INVALID");
    bad = sample();
    bad["motors"][0]["pin"] = 4;
    reject(bad, "AXIS_MOTOR_INVALID");
    FastBee::occupied = 4;
    reject(sample(), "AXIS_SLOT_BUSY");
    FastBee::occupied = -1;
#else
    bad["motors"].to<JsonArray>();
    reject(bad, "DC_MOTOR_NOT_COMPILED");
#endif
#if FASTBEE_ENABLE_PCNT
    bad = sample();
    bad["encoders"][0]["mode"] = "gpio";
    reject(bad, "AXIS_ENCODER_INVALID");
    bad = sample();
    bad["encoders"][0]["gearRatio"] = std::numeric_limits<double>::quiet_NaN();
    reject(bad, "AXIS_ENCODER_INVALID");
    bad = sample();
    bad["encoders"][0]["glitchNs"] = 12;
    reject(bad, "AXIS_ENCODER_INVALID");
    bad["encoders"][0]["glitchNs"] = 12787;
    bad["encoders"][0]["maxCountsPerSec"] = 1000000;
    reject(bad, "AXIS_ENCODER_INVALID");
    FastBee::occupied = 0;
    reject(sample(), "AXIS_SLOT_BUSY");
    FastBee::occupied = -1;
#else
    bad = sample();
    bad["encoders"].to<JsonArray>();
    reject(bad, "PCNT_NOT_COMPILED");
#endif
#if FASTBEE_ENABLE_PID_CONTROL
    bad = sample();
    bad["pids"][0]["periodMs"] = 99;
    reject(bad, "AXIS_PID_INVALID");
    bad = sample();
    bad["pids"][0]["ki"] = 1;
    reject(bad, "AXIS_PID_INVALID");
    bad["pids"][0]["integralLimit"] = 5;
    bad["pids"][0]["source"] = "pwm1";
    reject(bad, "AXIS_PID_INVALID");
    bad["pids"][0]["source"] = "missing";
    reject(bad, "AXIS_ADC_REQUIRED");
    auto& pm = PeripheralManager::getInstance();
    pm.pwm.type = PeripheralType::PWM_SERVO;
    reject(sample(), "AXIS_PWM_REQUIRED");
    pm.pwm.type = PeripheralType::GPIO_PWM_OUTPUT;
    bad = sample();
    bad["pids"].as<JsonArray>().add(sample()["pids"][0]);
    bad["pids"][1]["id"] = "p2";
    reject(bad, "AXIS_OUTPUT_CONFLICT");
#if !FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    bad = sample();
    bad["pids"][0]["unit"] = "rpm";
    reject(bad, "CLOSED_LOOP_NOT_COMPILED");
#endif
#else
    bad = sample();
    bad["pids"].to<JsonArray>();
    reject(bad, "PID_NOT_COMPILED");
#endif
#if FASTBEE_ENABLE_DC_MOTOR
    const auto* group = "motors";
#elif FASTBEE_ENABLE_PCNT
    const auto* group = "encoders";
#else
    const auto* group = "pids";
#endif
    for (auto id : {"", "..", "bad/name", "01234567890123456789012345678901"}) {
        bad = sample();
        bad[group][0]["id"] = id;
        reject(bad, "AXIS_ID_INVALID");
    }
    bad = sample();
    bad[group].as<JsonArray>().add(sample()[group][0]);
    reject(bad, "AXIS_ID_CONFLICT");
#if FASTBEE_ENABLE_DC_MOTOR || FASTBEE_ENABLE_PCNT
    bad[group][1]["id"] = "another";
    reject(bad, "AXIS_SLOT_CONFLICT");
    bad[group][1]["slot"] = 4;
    reject(bad, "AXIS_SLOT_INVALID");
#endif
    bad = sample();
    auto rows = bad[group].as<JsonArray>();
    while (rows.size() < (FASTBEE_ROBOT_PROFILE == 1 ? 3 : 5)) rows.add<JsonObject>();
    reject(bad, "AXIS_CAPACITY");
    bad[group][0]["id"] = std::string(2049, 'x');
    reject(bad, "CONFIG_TOO_LARGE");
}

static void persistence() {
    assert(!robotAxesConfig(response.to<JsonObject>()) && response["revision"] == 0 && response["version"] == 1);
    const auto original = sample();
    auto& pm = PeripheralManager::getInstance();
    pm.ready = false;
    reject(original, "PERIPHERAL_BUSY");
    pm.ready = true;
    pm.pending = true;
    reject(original, "PERIPHERAL_CHANGED");
    pm.pending = false;
#if FASTBEE_ENABLE_CHASSIS
    bound = true;
    reject(original, "MOTION_BUSY");
    bound = false;
#endif
    {
        std::lock_guard<std::recursive_mutex> lock(ConfigStorage::transactionMutex());
        std::thread other([&] { reject(original, "CONFIG_BUSY"); });
        other.join();
    }
    auto draft = original;
    draft["dryRun"] = true;
    assert(!submit(draft) && response["revision"] == 0 && disk.attempts == 0 && disk.primary.empty());
    FastBee::failAllocation = true;
    reject(original, "NO_MEMORY");
    FastBee::failAllocation = false;
    disk.failCommit = true;
    assert(!std::strcmp(submit(original), "STORAGE_UNAVAILABLE") && disk.primary.empty());
    disk.failCommit = false;
    assert(!submit(original) && response["revision"] == 1 && response["dryRun"].isNull());
    const auto first = disk.primary;
    const auto attempts = disk.attempts;
    reject(original, "REVISION_CONFLICT");
    assert(!robotAxesConfig(response.to<JsonObject>()));
    const auto repeat = response;
    assert(!submit(repeat) && disk.attempts == attempts);
    assert(!submit(json(R"({"version":1,"revision":1})")) && disk.attempts == attempts);
    disk.primary = "{";
    reject(original, "AXES_INVALID");
    disk.primary = R"({"version":2,"revision":1,"other":true})";
    reject(original, "AXES_INVALID");
    disk.unavailable = true;
    reject(original, "STORAGE_UNAVAILABLE");
    disk.unavailable = false;
    disk.primary = first;
    auto empty = json(R"({"version":1,"revision":1})");
#if FASTBEE_ENABLE_DC_MOTOR
    empty["motors"].to<JsonArray>();
#endif
#if FASTBEE_ENABLE_PCNT
    empty["encoders"].to<JsonArray>();
#endif
#if FASTBEE_ENABLE_PID_CONTROL
    empty["pids"].to<JsonArray>();
#endif
    auto max = repeat;
    max["revision"] = UINT32_MAX;
    disk.primary.clear();
    serializeJson(max, disk.primary);
    empty["revision"] = UINT32_MAX;
    reject(empty, "REVISION_EXHAUSTED");
    disk.primary = first;
    empty["revision"] = 1;
    disk.loseReadback = true;
    assert(!std::strcmp(submit(empty), "AXES_READBACK_FAILED"));
    disk.unavailable = disk.loseReadback = false;
    assert(!robotAxesConfig(response.to<JsonObject>()) && response["revision"] == 2);
    reject(empty, "REVISION_CONFLICT");
}

#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
static void closedLoop() {
    disk.primary.clear();
    auto draft = sample();
    auto p = draft["pids"][0].as<JsonObject>();
    p["unit"] = "rpm";
    p["periodMs"] = 10;
    p["maxAgeMs"] = 30;
    p["minimum"] = -500;
    p["source"] = "e1";
    p["output"] = "m1";
    reject(draft, "AXIS_PID_INVALID");
    draft["revision"] = 1;
    serializeJson(draft, disk.primary);
    const auto incompatible = disk.primary;
    assert(!std::strcmp(robotAxesConfig(response.to<JsonObject>()), "AXIS_PID_INVALID"));
    reject(draft, "AXIS_PID_INVALID");
    assert(disk.primary == incompatible);
    disk.primary.clear();
    draft["revision"] = 0;
    p["maxAgeMs"] = 10;
    draft["encoders"][0]["mode"] = "single2";
    reject(draft, "AXIS_FEEDBACK_REQUIRED");
    draft["encoders"][0]["mode"] = "quad4";
    draft["motors"][0]["id"] = "e1";
    reject(draft, "AXIS_ID_CONFLICT");
    draft["motors"][0]["id"] = "m1";
    assert(!submit(draft));
    const auto remove = json(R"({"version":1,"revision":1,"encoders":[]})");
    reject(remove, "AXIS_FEEDBACK_REQUIRED");
#if FASTBEE_ENABLE_CHASSIS
    auto drive = json(R"({"model":"diff2","diameterMm":65,"trackMm":190,"maxSpeedMps":0.1,
        "wheels":[{"motor":"m1","encoder":"e1","reversed":false},{"motor":"m2","encoder":"e2","reversed":false}]})");
    assert(!std::strcmp(preflightRobotAxesDrive(drive.as<JsonObjectConst>()), "AXIS_MOTOR_REQUIRED"));
    draft["revision"] = 1;
    for (auto group : {"motors", "encoders"}) {
        draft[group].as<JsonArray>().add(sample()[group][0]);
        draft[group][1]["id"] = !std::strcmp(group, "motors") ? "m2" : "e2";
        draft[group][1]["slot"] = 1;
    }
    assert(!submit(draft));
    assert(!preflightRobotAxesDrive(drive.as<JsonObjectConst>()));
    JsonDocument chassis;
    chassis["revision"] = 1;
    chassis["drive"].set(drive);
    serializeJson(chassis, disk.chassis);
    draft["revision"] = 2;
    draft["encoders"].remove(1);
    reject(draft, "AXIS_FEEDBACK_REQUIRED");
    drive["wheels"][0]["encoder"] = "e2";
    assert(!std::strcmp(preflightRobotAxesDrive(drive.as<JsonObjectConst>()), "AXIS_FEEDBACK_CONFLICT"));
    // A data-only board record can exercise matching. No motion authority
    // is installed and the board cannot be bound by this harness.
    RobotMotionBoard board;
    board.motion.layout.count = 1;
    auto& w = board.wheels[0];
    std::strcpy(w.pwm.consumerId, "m1");
    std::strcpy(w.encoderId, "e1");
    w.pwm.group = w.pwm.slot = w.counterSlot = 0;
    w.motor = {DriveBridge::Drv8835PhaseEnable, false, 80, 600, 500, 1000, 10000};
    w.counter = {DriveCountMode::QuadratureX4, 4, 5, false, 1000, 11, 30, 50000, 10000};
    board.motion.pid[0] = {1, 2, 3, MotionRpmUnit, 10000, 10000, 1, 0, 0, -500, 500, 0};
    assert(!reviewRobotAxes(board));
    w.motor.maxPermille = 900;
    assert(!std::strcmp(reviewRobotAxes(board), "AXIS_MOTOR_MISMATCH"));
    w.motor.maxPermille = 600;
    w.counter.reversed = true;
    assert(!std::strcmp(reviewRobotAxes(board), "AXIS_ENCODER_MISMATCH"));
    w.counter.reversed = false;
    board.motion.pid[0].kp = 2;
    assert(!std::strcmp(reviewRobotAxes(board), "AXIS_PID_MISMATCH"));
#endif
}
#endif
#endif

int main() {
#if FASTBEE_ENABLE_DC_MOTOR || FASTBEE_ENABLE_PCNT || FASTBEE_ENABLE_PID_CONTROL
    invalidInputs();
    persistence();
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    closedLoop();
#endif
#endif
}
