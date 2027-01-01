#include "robot/RobotAxisRuntime.h"
#if FASTBEE_ENABLE_PID_CONTROL && !FASTBEE_TEST_MOTION_STARTUP
#include "robot_motion_service_mocks/IsolatedMotion.h"
#endif

#if FASTBEE_ENABLE_DC_MOTOR || FASTBEE_ENABLE_PCNT || FASTBEE_ENABLE_PID_CONTROL
#include "robot/RobotAxes.h"
#include "core/AsyncExecTypes.h"
#include "core/PeripheralManager.h"
#include "core/RuleOutputIdentity.h"
#include "core/RuntimeFeatureManager.h"
#include "systems/ConfigStorage.h"
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <cassert>
#include <cstring>
#include <functional>
#include <string>

#if FASTBEE_ENABLE_DC_MOTOR || FASTBEE_ENABLE_PCNT
#include "core/PeripheralResourcePlanner.h"
namespace FastBee {
RobotResourceLeases::State RobotResourceLeases::state(uint8_t) const { return State::Free; }
#if FASTBEE_TEST_MOTION_STARTUP && FASTBEE_ENABLE_CHASSIS
bool adcPinUnavailable(uint8_t pin) { return PeripheralManager::getInstance().adcPin == pin; }
#endif
}
#endif
#if FASTBEE_ENABLE_CHASSIS
#include "robot/RobotAux.h"
namespace FastBee::Robot {
bool chassisBusy = false, auxBusy = false;
bool robotMotionBusy() { return chassisBusy; }
#if FASTBEE_TEST_REAL_JOG
bool robotMotionAuxCurrent(uint64_t, uint64_t) { return false; }
bool robotMotionAuthorizeAux(uint64_t, uint64_t, uint32_t) { return false; }
#else
bool robotAuxBusy() { return auxBusy; }
#endif
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
const RobotAxisBoard* jogBoard = nullptr;
const RobotAxisAuthority* jogAuthority = nullptr;
uint64_t jogActor = 0, jogGeneration = 0;
bool jogAllowed = false, revokeDuringReview = false;
unsigned jogChecks = 0;
#if !FASTBEE_TEST_REAL_JOG
bool robotAuxOwnsAxis(const RobotAxisBoard& b, const RobotAxisAuthority& a) {
    ++jogChecks;
    return jogAllowed && &b == jogBoard && &a == jogAuthority &&
           b.permit.actor.identity == jogActor && b.permit.generation == jogGeneration;
}
#endif
#endif
}
#endif

using namespace FastBee;
using namespace FastBee::Robot;
using Kind = RobotAxisKind;
static RobotAxisBoard board;
static auto& pm = PeripheralManager::getInstance();

struct Review final : RobotAxisAuthority {
#if FASTBEE_TEST_MOTION_STARTUP
    MotionPower* offered = nullptr;
    MotionPower* watchdog() override { return offered; }
#endif
    bool verified = true, valid = true, held = false, physicalReset = false;
    bool releaseOk = true, claimOk = true, wrongActor = false;
    unsigned claims = 0, releases = 0, trips = 0, operations = 0;
    RobotAxisSafety observe(const RobotAxisBoard& b) const override {
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        if (revokeDuringReview) jogAllowed = false;
#endif
        return {b.approval, testMicros, verified, true, valid, true, false};
    }
    bool claim(const RobotAxisBoard&) override {
        ++claims;
        assert(!held);
        held = claimOk;
        return held;
    }
    bool current(const RobotAxisBoard&) const override { return held && valid; }
    void trip() override { ++trips; }
    bool release(const RobotAxisBoard&) override {
        assert(held);
        ++releases;
        if (releaseOk) held = false;
        return releaseOk;
    }
    bool physicalResetConfirmed(const RobotAxisBoard&) const override { return physicalReset; }
#if FASTBEE_ENABLE_PID_CONTROL
    RobotAxisRuleTarget rule{};
    bool queued = false, stale = false, missingEpoch = false;
    RobotAxisRuleRead readPidRule(const RobotAxisBoard&, RobotAxisRuleTarget& next) override {
        if (!queued) return RobotAxisRuleRead::Unchanged;
        queued = false;
        next = rule;
        next.issuedUs = stale ? 1 : testMicros;
        return RobotAxisRuleRead::Target;
    }
    bool beginPwm(const RobotAxisBoard& b, OrdinaryControlContext& ctx) override {
        ctx.configEpoch = 1;
        ctx.ruleBound = b.ruleEpoch && !missingEpoch;
        ctx.ruleEpoch = ctx.ruleBound ? b.ruleEpoch : 0;
        ctx.request.actor = b.permit.actor;
        if (wrongActor) ++ctx.request.actor.identity;
        ctx.request.operation = ++operations;
        return true;
    }
#endif
} authority;

#if FASTBEE_ENABLE_DC_MOTOR
struct Output final : DriveOutputs {
    bool open = false, fail = false;
    unsigned writes = 0;
#if FASTBEE_TEST_REAL_JOG
    std::function<void()> beforeWrite;
#endif
    bool current() const override { return open && authority.valid; }
    bool acquire(const DriveMotorConfig&) override {
        assert(!open && authority.held);
        return open = !fail;
    }
    bool disable() override { return open; }
    bool write(DriveFrame frame) override {
        assert(open && current() && !authority.trips && frame.second <= 600);
#if FASTBEE_TEST_REAL_JOG
        if (beforeWrite) beforeWrite();
#endif
        ++writes;
        return true;
    }
    bool release() override { assert(open); open = false; return true; }
} output;
#endif

#if FASTBEE_ENABLE_PCNT
struct Counter final : DriveCounterBackend {
    uint32_t count = 0;
    bool opened = false, fail = false;
    bool open(const DrivePcntConfig&) override {
        assert(!opened && authority.held);
        return opened = true;
    }
    bool read(uint32_t& raw) override {
        assert(opened);
        raw = count;
        return !fail;
    }
    bool close() override { assert(opened); opened = false; return true; }
} axisCounter;
#endif

static JsonDocument status() {
    JsonDocument doc;
    robotAxesStatus(doc.to<JsonObject>());
    assert(!doc.overflowed() && doc["axes"]["approval"].isNull());
    return doc;
}

static JsonDocument json(const char* text) {
    JsonDocument out;
    assert(!deserializeJson(out, text));
    return out;
}

static void prepare() {
    testFree = 512 * 1024;
    auto doc = json(R"({"version":1,"revision":0})");
    board.approval = 20;
    board.peripheralVersion = pm.version;
    board.capacityProfile = FASTBEE_ROBOT_PROFILE;
    board.permit = {{OrdinaryControl::Source::Http, 44}, 22, 90};
    board.outputDeadlineUs = 20000;
    board.stoppingTimeUs = 50000;
    board.maxSafetyAgeUs = 10000;
    board.leaseTimeoutUs = 2000000;
    board.commandTimeoutUs = 300000;
#if FASTBEE_ENABLE_DC_MOTOR
    board.kind = Kind::Duty;
    std::strcpy(board.id, "m1");
    board.motorSlot = 0;
    board.outputs = &output;
    board.motor = {DriveBridge::Drv8835PhaseEnable, false, 80, 600, 500, 1000, 15000};
    doc["motors"].set(json(R"([{"id":"m1","slot":0,"bridge":"phaseEnable","startPermille":80,
        "maxPermille":600,"slewPermillePerSec":500,"deadTimeUs":1000,"reversed":false}])"));
#endif
#if FASTBEE_ENABLE_PCNT
    board.kind = Kind::Counter;
    std::strcpy(board.id, "e1");
    board.counterSlot = 1;
    board.counterBackend = &axisCounter;
    board.countPeriodUs = 20000;
    board.counter = {DriveCountMode::QuadratureX4, 4, 5, false, 1000, 11, 30, 50000, 50000};
    doc["encoders"].set(json(R"([{"id":"e1","slot":1,"mode":"quad4","pulsesPerRev":11,
        "gearRatio":30,"maxCountsPerSec":50000,"glitchNs":1000,"reversed":false}])"));
#endif
#if FASTBEE_ENABLE_PID_CONTROL
    std::strcpy(board.id, "p1");
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    board.kind = Kind::Speed;
    std::strcpy(board.source, "e1");
    std::strcpy(board.output, "m1");
    auto& c = board.speed;
    c.commandTimeoutUs = board.commandTimeoutUs;
    c.leaseTimeoutUs = board.leaseTimeoutUs;
    c.maxSampleAgeUs = 10000;
    c.maxPermille = 600;
    c.stallTimeoutUs = 200000;
    c.stallTargetRpm = 50;
    c.movingRpm = 1;
    c.layout.count = 1;
    auto& w = c.layout.wheel[0];
    w.motorId = 2;
    w.feedbackId = 1;
    w.countsPerRev = 44;
    w.driveSign = w.feedbackSign = 1;
    w.maxRpm = 500;
    w.maxRpmPerSecond = 1000;
    w.maxMeasuredRpm = 600;
    c.pid[0] = {1, 2, 3, MotionRpmUnit, 10000, 10000, 1, 0, 0, -500, 500, 0};
    doc["pids"].set(json(R"([{"id":"p1","source":"e1","output":"m1","unit":"rpm","periodMs":10,
        "maxAgeMs":10,"kp":1,"ki":0,"kd":0,"minimum":-500,"maximum":500,"integralLimit":0}])"));
#else
    board.kind = Kind::AdcPid;
    board.outputDeadlineUs = 150000; // 100 ms sampling period, 300 ms command lifetime
    board.calibratedAdcBits = 12;
    std::strcpy(board.source, "adc1");
    std::strcpy(board.output, "pwm1");
    pm.pwm.id = "pwm1";
    pm.adcState.status = PeripheralStatus::PERIPHERAL_INITIALIZED;
    board.calibratedAdcPin = pm.adc.pins[0];
    board.calibratedPwmPin = pm.pwm.pins[0];
    board.pwmIdleLevel = 0;
#if !FASTBEE_TEST_MOTION_STARTUP
    MotionPwm::protect(board.output, board.calibratedPwmPin);
#endif
    board.adcPid = {1, 2, 3, AxisAdcCounts, 100000, 300000, 1, 0, 0, 0, 500, 0};
    doc["pids"].set(json(R"([{"id":"p1","source":"adc1","output":"pwm1","unit":"adc","periodMs":100,
        "maxAgeMs":300,"kp":1,"ki":0,"kd":0,"minimum":0,"maximum":500,"integralLimit":0}])"));
#endif
#endif
    JsonDocument reply;
    assert(!updateRobotAxes(doc.as<JsonObjectConst>(), reply.to<JsonObject>()));
    board.revision = reply["revision"].as<uint32_t>();
    assert(board.revision == 1);
}

static void admission() {
    pollRobotAxes(true);
    assert(!authority.claims && !robotAxesBusy() && status()["axes"]["state"] == "unbound");
    authority.verified = false;
    assert(bindRobotAxis(board, authority));
    authority.verified = true;
    testLargest = 4096;
    assert(bindRobotAxis(board, authority));
    testLargest = 96 * 1024;
    ++board.revision;
    assert(bindRobotAxis(board, authority));
    --board.revision;
    RuntimeFeatureManager::instance().enabled = false;
    assert(bindRobotAxis(board, authority));
    RuntimeFeatureManager::instance().enabled = true;
    pm.pending = true;
    assert(bindRobotAxis(board, authority));
    pm.pending = false;
#if FASTBEE_ENABLE_CHASSIS
    chassisBusy = true;
    assert(bindRobotAxis(board, authority));
    chassisBusy = false;
    auxBusy = true;
    assert(bindRobotAxis(board, authority));
    auxBusy = false;
#endif
    assert(!authority.claims && !testTask);
    authority.claimOk = false;
    assert(bindRobotAxis(board, authority));
    assert(!robotAxesBusy() && !authority.trips && !authority.releases);
    authority.claimOk = true;
    assert(bindRobotAxis(board, authority)); // no reuse after failed reservation
    ++board.approval;
    emergencyRobotAxes();
    assert(bindRobotAxis(board, authority));
    assert(!resetRobotAxisEmergency(board, authority));
    authority.physicalReset = true;
    assert(resetRobotAxisEmergency(board, authority));
    assert(!robotAxesBusy() && !testTask && bindRobotAxis(board, authority));
}

#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
static void selectJog() {
    auxBusy = jogAllowed = true;
    jogBoard = &board;
    jogAuthority = &authority;
    jogActor = board.permit.actor.identity;
    jogGeneration = board.permit.generation;
}

static void jogLifecycle(const std::string& action) {
    selectJog();
    auto copy = board;
    Review foreign;
    const auto busy = [](const char* error) { assert(error && !std::strcmp(error, "AXIS_BUSY")); };
    busy(bindRobotAxis(copy, authority));
    busy(bindRobotAxis(board, foreign));
    ++jogActor;
    busy(bindRobotAxis(board, authority));
    --jogActor;
    ++jogGeneration;
    busy(bindRobotAxis(board, authority));
    --jogGeneration;
    const auto checks = jogChecks;
    assert(checks == 4);
    chassisBusy = true;
    busy(bindRobotAxis(board, authority));
    chassisBusy = false;
    board.kind = Kind::Duty;
    busy(bindRobotAxis(board, authority));
    board.kind = Kind::Speed;
    for (auto source : {OrdinaryControl::Source::Rule, OrdinaryControl::Source::Mqtt, OrdinaryControl::Source::Screen}) {
        board.permit.actor.source = source;
        busy(bindRobotAxis(board, authority));
    }
    board.permit.actor.source = OrdinaryControl::Source::Http;
    assert(jogChecks == checks && !authority.claims && !foreign.claims && !testTask);
    revokeDuringReview = true;
    const char* rejected = bindRobotAxis(board, authority);
    assert(rejected && !std::strcmp(rejected, "AXIS_APPROVAL_REQUIRED"));
    assert(jogChecks == checks + 2 && !authority.claims && !testTask);
    revokeDuringReview = false;
    jogAllowed = true;
    assert(!bindRobotAxis(board, authority) && testTask && !output.writes);
    testOnFrame = [&](unsigned frame) {
        assert(frame <= 4);
        if (frame == 1) {
            assert(submitRobotAxisTarget(copy, authority, 1, testMicros, 100));
            assert(submitRobotAxisTarget(board, foreign, 1, testMicros, 100));
            if (action == "jog-revoked") jogAllowed = false;
            if (action == "jog-chassis") chassisBusy = true;
            if (action == "jog-replaced") jogAuthority = &foreign;
            const char* error = submitRobotAxisTarget(board, authority, 1, testMicros, 100);
            if (action == "jog") assert(!error);
            else assert(error && !std::strcmp(error, "AXIS_TARGET_REJECTED") && authority.trips);
        }
        if (frame == 4) {
            assert(action == "jog" && output.writes);
            revokeRobotAxes();
        }
    };
    testTask(nullptr);
    assert((output.writes != 0) == (action == "jog"));
    assert(authority.trips && authority.releases == 1 && !foreign.claims && !robotAxesBusy());
}
#endif

#if FASTBEE_ENABLE_PID_CONTROL
static void engineLifecycle(bool expired) {
    board.permit.actor.source = OrdinaryControl::Source::Rule;
    board.ruleEpoch = RuleOutputIdentity::currentEpoch();
    board.ruleRevision = 7;
    const auto unit = board.kind == Kind::Speed ? MotionRpmUnit : AxisAdcCounts;
    board.rulePresets[0] = {MotionRuleSource::Interval, 0, 100};
    assert(bindRobotAxis(board, authority) && !authority.claims);
    board.rulePresets[0].unit = unit;
    board.rulePresets[2] = {MotionRuleSource::Button, unit, board.kind == Kind::Speed ? 120.0f : 600.0f};
    assert(!bindRobotAxis(board, authority));
    authority.queued = true; // callback must not override a bound engine preset
    const auto submit = [&]() {
        const auto actor = board.permit.actor.identity;
        const auto epoch = board.ruleEpoch;
        const auto button = MotionRuleSource::Button;
        const uint64_t stamp = testMicros;
        assert(!submitAdmittedPidRule(actor, 7, epoch, 2, button, 1));
        assert(!submitAdmittedPidRule(actor + 1, 7, epoch, 2, button, stamp));
        assert(!submitAdmittedPidRule(actor, 8, epoch, 2, button, stamp));
        assert(!submitAdmittedPidRule(actor, 7, epoch + 1, 2, button, stamp));
        assert(!submitAdmittedPidRule(actor, 7, epoch, 0, button, stamp));
        assert(!submitAdmittedPidRule(actor, 7, epoch, 1, button, stamp));
        assert(!submitAdmittedPidRule(actor, 7, epoch, MotionRuleSlots, button, stamp));
        if (expired) {
            RuleOutputIdentity::invalidate();
            assert(!submitAdmittedPidRule(actor, 7, epoch, 2, button, stamp));
            return;
        }
        assert(submitAdmittedPidRule(actor, 7, epoch, 0, MotionRuleSource::Interval, stamp));
        assert(!submitAdmittedPidRule(actor, 7, epoch, 2, button, stamp));
        assert(submitAdmittedPidRule(actor, 7, epoch, 2, button, ++testMicros));
        const auto report = status();
        assert(report["axes"]["targetSource"] == "rule" && report["axes"]["targetAccepted"] == true);
        assert(report["axes"]["targetAgeMs"] == 0 && report["axes"]["actor"].isNull());
    };
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    testOnFrame = [&](unsigned frame) {
        assert(frame <= 4);
        if (frame == 1) submit();
        if (frame == 4) RuleOutputIdentity::invalidate();
    };
    testTask(nullptr);
    assert((output.writes != 0) == !expired);
#else
    testMicros += board.adcPid.periodUs;
    submit();
    pollRobotAxes(true);
    assert(expired ? !pm.attempts : pm.attempts == 1 && pm.duty == 512);
    RuleOutputIdentity::invalidate();
    pollRobotAxes(true);
#endif
    assert(authority.queued && !robotAxesBusy() && authority.trips && authority.releases == 1);
}

static void ruleLifecycle(const std::string& action) {
    if (action == "rule-engine" || action == "rule-engine-stale")
        return engineLifecycle(action == "rule-engine-stale");
    board.permit.actor.source = OrdinaryControl::Source::Rule;
    assert(bindRobotAxis(board, authority) && !authority.claims);
    board.ruleEpoch = RuleOutputIdentity::currentEpoch();
    board.ruleRevision = 5;
    assert(!bindRobotAxis(board, authority));
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    if (action == "rule-jog") selectJog();
#endif
    const char* denied = submitRobotAxisTarget(board, authority, 1, testMicros, 100);
    assert(denied && !std::strcmp(denied, "AXIS_RULE_OWNED"));
    auto& next = authority.rule;
    next.actor = board.permit.actor.identity;
    next.ruleRevision = board.ruleRevision;
    next.ruleEpoch = board.ruleEpoch;
    next.axisRevision = board.revision;
    next.approval = board.approval;
    next.sequence = 1;
    next.unit = board.kind == Kind::Speed ? MotionRpmUnit : AxisAdcCounts;
    next.value = board.kind == Kind::Speed ? 100 : 600;
    authority.queued = true;
    if (action == "rule-unit") next.unit = 0;
    if (action == "rule-owner") ++next.actor;
    if (action == "rule-version") ++next.ruleRevision;
    if (action == "rule-approval") ++next.approval;
    authority.stale = action == "rule-stale";
    authority.missingEpoch = action == "rule-context";
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    testOnFrame = [&](unsigned frame) {
        assert(frame <= 4);
        if (frame == 4) {
            assert(action == "rule" && output.writes && status()["axes"]["targetAccepted"] == true);
            RuleOutputIdentity::invalidate();
        }
    };
    testTask(nullptr);
    assert((output.writes != 0) == (action == "rule"));
#if FASTBEE_ENABLE_CHASSIS
    assert(!jogChecks);
#endif
#else
    testMicros += board.adcPid.periodUs;
    pollRobotAxes(true);
    if (action == "rule" || action == "rule-expiry" || action == "rule-replay") {
        assert(pm.attempts == 1 && pm.duty == 512 && status()["axes"]["targetAccepted"] == true);
        if (action == "rule") {
            ++next.sequence;
            next.value = 300;
            authority.queued = true;
            testMicros += board.adcPid.periodUs;
            pollRobotAxes(true);
            assert(pm.attempts == 2 && pm.duty == 205);
            RuleOutputIdentity::invalidate();
            assert(status()["axes"]["targetAccepted"] == false);
        } else if (action == "rule-replay") {
            authority.queued = true;
        } else {
            testMicros += board.adcPid.periodUs;
            pollRobotAxes(true); // no new rule event, no renewal
            assert(pm.attempts == 2);
            testMicros += board.commandTimeoutUs - board.adcPid.periodUs;
        }
        const unsigned attempts = pm.attempts;
        pollRobotAxes(true);
        assert(pm.attempts == attempts);
    } else {
        assert(pm.attempts == 0);
        if (action == "rule-context") assert(pm.failed == 1);
    }
#endif
    assert(!robotAxesBusy() && authority.trips && authority.releases == 1);
    pollRobotAxes(true);
    assert(authority.claims == 1 && !testTask);
}
#endif

static void lifecycle(const std::string& action) {
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    if (action.find("jog") == 0) return jogLifecycle(action);
#endif
#if FASTBEE_ENABLE_PID_CONTROL
    if (action.find("rule") == 0) return ruleLifecycle(action);
#endif
#if FASTBEE_ENABLE_DC_MOTOR
    if (action == "rollback" || action == "task") {
        output.fail = action == "rollback";
        testCreationFails = action == "task";
        assert(bindRobotAxis(board, authority) && !testTask && !robotAxesBusy());
        assert(authority.claims == 1 && authority.releases == 1 && !output.open && !output.writes);
#if FASTBEE_ENABLE_PCNT
        assert(!axisCounter.opened);
#endif
        return;
    }
#endif
    assert(!bindRobotAxis(board, authority));
    assert(robotAxesBusy() && authority.held && robotAxisBindingCurrent(board.revision, board.approval));
    assert(!robotAxisBindingCurrent(board.revision + 1, board.approval));
    assert(bindRobotAxis(board, authority));
    assert(!status()["axes"]["targetAccepted"].as<bool>());
    auto change = json(R"({"version":1,"revision":1})");
#if FASTBEE_ENABLE_DC_MOTOR
    change["motors"].to<JsonArray>();
#endif
#if FASTBEE_ENABLE_PCNT
    change["encoders"].to<JsonArray>();
#endif
#if FASTBEE_ENABLE_PID_CONTROL
    change["pids"].to<JsonArray>();
#endif
    JsonDocument result;
    const auto old = ConfigStorage::getInstance().primary;
    const char* error = updateRobotAxes(change.as<JsonObjectConst>(), result.to<JsonObject>());
    assert(error && !std::strcmp(error, "AXES_BUSY") && ConfigStorage::getInstance().primary == old);
    authority.releaseOk = action != "quarantine";
#if FASTBEE_ENABLE_DC_MOTOR
    assert(testTask && !output.writes);
    testOnFrame = [&](unsigned frame) {
        if (frame == 1 && action != "idle") {
            assert(!output.writes);
            const auto issue = testMicros;
            assert(!submitRobotAxisTarget(board, authority, 1, issue, 100));
            assert(submitRobotAxisTarget(board, authority, 1, issue, 200));
        }
        if (frame == 4) {
            assert((action == "idle") == (output.writes == 0));
            if (action == "emergency") emergencyRobotAxes();
            else if (action == "version") ++pm.version;
            else if (action == "timeout") return;
            else pollRobotAxes(false);
        }
    };
    testTask(nullptr);
    assert(!output.open && !testTask && authority.trips);
#if FASTBEE_ENABLE_PCNT
    assert(!axisCounter.opened);
#endif
#elif FASTBEE_ENABLE_PCNT
    assert(!testTask && axisCounter.opened);
    assert(submitRobotAxisTarget(board, authority, 1, testMicros, 100));
    axisCounter.count = 10;
    testMicros += board.countPeriodUs;
    pollRobotAxes(true);
    auto report = status();
    assert(report["axes"]["valid"] == true && report["axes"]["count"] == 10);
    assert(report["axes"]["directionKnown"] == true);
    testMicros += board.countPeriodUs;
    if (action == "emergency") emergencyRobotAxes();
    else if (action == "version") ++pm.version;
    else if (action == "timeout") testMicros += board.counter.maxIntervalUs;
    else if (action == "feedback") axisCounter.fail = true;
    else RuntimeFeatureManager::instance().enabled = false;
    pollRobotAxes(true);
    assert(!axisCounter.opened);
#elif FASTBEE_ENABLE_PID_CONTROL
    assert(!testTask && !pm.attempts);
    testMicros += board.adcPid.periodUs;
    pollRobotAxes(true);
    assert(pm.reads == 1 && !pm.attempts && status()["axes"]["adc"] == 100);
    assert(!submitRobotAxisTarget(board, authority, 1, testMicros, 600));
    if (action == "feedback") pm.valid = false;
    if (action == "stale") pm.sampleAge = 301;
    if (action == "repeat") pm.reuse = true;
    if (action == "actor") authority.wrongActor = true;
    if (action == "write") pm.allowOutput = false;
    testMicros += board.adcPid.periodUs;
    pollRobotAxes(true);
    if (action == "feedback" || action == "stale" || action == "repeat") assert(!pm.attempts && !pm.finished);
    else if (action == "actor") assert(!pm.attempts && pm.failed == 1);
    else if (action == "write") assert(pm.attempts == 1 && pm.failed == 1);
    else {
        assert(pm.attempts == 1 && pm.finished == 1 && !pm.failed && pm.duty == 512);
        if (action == "emergency") emergencyRobotAxes();
        else if (action == "version") ++pm.version;
        else if (action == "timeout") {
            testMicros += board.commandTimeoutUs;
            assert(!status()["axes"]["targetAccepted"].as<bool>());
        }
        else authority.valid = false;
        pollRobotAxes(true);
        assert(pm.attempts == 1);
    }
    assert(authority.trips);
    assert(pm.attached == 1 && pm.detached == 1);
#endif
    assert(authority.releases == 1 && !robotAxisBindingCurrent(board.revision, board.approval));
    assert(status()["axes"]["estop"] == (action == "emergency"));
    if (action == "quarantine") {
        assert(robotAxesBusy() && status()["axes"]["state"] == "quarantined");
        pollRobotAxes(true);
        assert(authority.releases == 1 && bindRobotAxis(board, authority));
    } else {
        assert(!robotAxesBusy() && !authority.held);
        pollRobotAxes(true);
        assert(authority.claims == 1 && !testTask);
    }
}
#endif

#if FASTBEE_TEST_MOTION_STARTUP
#include "robot_motion_startup_pid.h"
#endif
#if FASTBEE_TEST_REAL_JOG
#include "robot_motion_jog.h"
#endif

int main(int argc, char** argv) {
#if FASTBEE_ENABLE_DC_MOTOR || FASTBEE_ENABLE_PCNT || FASTBEE_ENABLE_PID_CONTROL
    assert(argc == 2);
    prepare();
#if FASTBEE_TEST_REAL_JOG
    jogStartup(argv[1]);
    return 0;
#endif
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_DC_MOTOR && !FASTBEE_ENABLE_PID_CONTROL
    if (!std::strcmp(argv[1], "chassis-duty-denied")) {
        auxBusy = true;
        assert(bindRobotAxis(board, authority));
        auxBusy = false;
        const auto* error = bindRobotAxis(board, authority);
        assert(error && !std::strcmp(error, "AXIS_STARTUP_REQUIRED"));
        assert(!authority.claims && !output.writes && !testTask);
        return 0;
    }
#endif
#if FASTBEE_TEST_MOTION_STARTUP
    if (!std::strncmp(argv[1], "boot", 4)) {
        pidStartup(argv[1]);
        return 0;
    }
#endif
    if (!std::strcmp(argv[1], "admission")) admission();
    else lifecycle(argv[1]);
#else
    (void)argc;
    (void)argv;
#endif
}
