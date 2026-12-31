// Exercise the real single-axis worker, persisted draft, PID, leases and
// IDF adapters. Pin numbers and timing below belong only to this host fixture.
#include "robot/DriveAxisGuard.h"
#include "robot_motion_service_mocks/IsolatedMotion.h"
#include "robot/DriveMcpwmIdf.h"
#include "robot/DrivePcntIdf.h"
#include "robot/RobotAxes.h"
#include "core/AsyncExecTypes.h"
#include "core/PeripheralManager.h"
#include <esp_heap_caps.h>
#include <cassert>
#include <cstring>

using namespace FastBee;
using namespace FastBee::Robot;
using Kind = RobotAxisKind;
using State = RobotResourceLeases::State;

namespace {
struct Hardware final : RobotAxisAuthority, DrivePinGuard {
    const RobotAxisBoard* owner = nullptr;
    Handle slots[RobotResourceLeases::capacity]{};
    unsigned claims = 0, releases = 0, trips = 0, ruleReads = 0;
    bool cut = true, permit = true, reset = false, emergency = false, checkInhibit = false;
    uint64_t claimTime = 0;

    RobotAxisSafety observe(const RobotAxisBoard& b) const override {
        return {b.approval, testMicros, true, true, true, true, emergency};
    }
    bool claim(const RobotAxisBoard& b) override {
        assert(!owner && !pwm.timer && !counter.opened);
        owner = &b;
        claimTime = testMicros;
        ++claims;
        cut = false;
        return true;
    }
    bool current(const RobotAxisBoard& b) const override { return owner == &b && permit; }
    void trip() override {
        if (checkInhibit) assert(pwm.inhibited);
        checkInhibit = false;
        cut = true; // independent hardware inhibit, does not modify the MCPWM gate
        ++trips;
    }
    bool release(const RobotAxisBoard& b) override {
        assert(owner == &b && (b.kind == Kind::Counter || cut));
        assert(!pwm.timer && !pwm.gateClaimed && !counter.opened);
        for (const auto& slot : slots) assert(!slot.generation);
        ++releases;
        owner = nullptr;
        return true;
    }
    bool physicalResetConfirmed(const RobotAxisBoard&) const override { return reset; }
    RobotAxisRuleRead readPidRule(const RobotAxisBoard& b, RobotAxisRuleTarget& input) override {
        assert(current(b) && b.kind == Kind::Speed && b.ruleEpoch && !cut);
        if (++ruleReads != 1) return RobotAxisRuleRead::Unchanged;
        input.actor = b.permit.actor.identity;
        input.ruleRevision = b.ruleRevision;
        input.ruleEpoch = b.ruleEpoch;
        input.approval = b.approval;
        input.axisRevision = b.revision;
        input.sequence = 1;
        input.issuedUs = testMicros;
        input.unit = MotionRpmUnit;
        input.value = 100;
        return RobotAxisRuleRead::Target;
    }
    bool reserve(const Handle& h, const ResourceClaim& claim) override {
        assert(owner && !slots[h.slot].generation && claim.pinCount == 2);
        assert((h.slot == 4 && h.owner == 2 && claim.pins[0] == 7 && claim.pins[1] == 8) ||
               (h.slot == 1 && h.owner == 1 && claim.pins[0] == 4 && claim.pins[1] == 5));
        slots[h.slot] = h;
        return true;
    }
    bool current(const Handle& h) const override {
        return owner && h.generation && slots[h.slot].generation == h.generation && slots[h.slot].owner == h.owner;
    }
    bool release(const Handle& h, bool clean) override {
        assert(current(h) && RobotResourceLeases::instance().state(h.slot) == State::Cleaning);
        if (h.slot == 4) assert(pwm.inhibited && pwm.gateClaimed);
        if (!clean) return false;
        slots[h.slot] = {};
        return true;
    }
} hardware;

DriveMcpwmBinding binding() {
    DriveMcpwmBinding p;
    p.owner = 2;
    p.group = p.slot = 0;
    p.first = 7;
    p.second = 8;
    p.gatePin = 9;
    std::strcpy(p.gateId, "gate");
    std::strcpy(p.consumerId, "m");
    p.bridge = DriveBridge::Drv8835PhaseEnable;
    p.frequencyHz = 20000;
    return p;
}

DriveAxisGuard guard(hardware, hardware);
DriveMcpwmIdf outputs(guard, binding());
DrivePcntIdf encoder(guard, 1, 1);
void (*onEnable)() = nullptr;
uint64_t approval = 10;

void saveDraft() {
    JsonDocument doc, result;
    assert(!deserializeJson(doc, R"({
        "version":1,"revision":0,
        "motors":[{"id":"m","slot":0,"bridge":"phaseEnable","startPermille":80,"maxPermille":600,
                   "slewPermillePerSec":500,"deadTimeUs":1000,"reversed":false}],
        "encoders":[{"id":"e","slot":1,"mode":"quad4","pulsesPerRev":150,"gearRatio":2,
                     "maxCountsPerSec":5000,"glitchNs":100,"reversed":false}],
        "pids":[{"id":"p","source":"e","output":"m","unit":"rpm","periodMs":10,"maxAgeMs":10,
                 "kp":1,"ki":0,"kd":0,"minimum":-500,"maximum":500,"integralLimit":0}]
    })"));
    assert(!updateRobotAxes(doc.as<JsonObjectConst>(), result.to<JsonObject>()) && result["revision"] == 1);
}

RobotAxisBoard profile(Kind kind) {
    RobotAxisBoard b;
    b.kind = kind;
    std::strcpy(b.id, kind == Kind::Speed ? "p" : kind == Kind::Counter ? "e" : "m");
    b.approval = ++approval;
    b.revision = 1;
    b.peripheralVersion = PeripheralManager::getInstance().getConfigurationReviewVersion();
    b.capacityProfile = FASTBEE_ROBOT_PROFILE;
    b.permit = {{OrdinaryControl::Source::Http, 44}, b.approval, b.approval};
    b.maxSafetyAgeUs = 2000;
    b.outputDeadlineUs = kind == Kind::Speed ? 20000 : 10000; // strictly longer than the 10 ms PID cycle
    b.stoppingTimeUs = 50000;
    b.leaseTimeoutUs = 75000;
    b.commandTimeoutUs = 45000;
    b.motorSlot = 0;
    b.motor = {DriveBridge::Drv8835PhaseEnable, false, 80, 600, 500, 1000, 15000};
    b.outputs = &outputs;
    b.counterSlot = 1;
    b.counter = {DriveCountMode::QuadratureX4, 4, 5, false, 100, 150, 2, 5000, 30000};
    b.counterBackend = &encoder;
    b.countPeriodUs = 10000;
    std::strcpy(b.source, "e");
    std::strcpy(b.output, "m");
    auto& config = b.speed;
    config.commandTimeoutUs = b.commandTimeoutUs;
    config.leaseTimeoutUs = b.leaseTimeoutUs;
    config.maxSampleAgeUs = 10000;
    config.maxPermille = 600;
    config.stallTimeoutUs = 200000;
    config.stallTargetRpm = 50;
    config.movingRpm = 1;
    config.layout.count = 1;
    auto& wheel = config.layout.wheel[0];
    wheel.motorId = 2;
    wheel.feedbackId = 1;
    wheel.countsPerRev = 600;
    wheel.driveSign = wheel.feedbackSign = 1;
    wheel.maxRpm = 500;
    wheel.maxRpmPerSecond = 1000;
    wheel.maxMeasuredRpm = 600;
    config.pid[0] = {1, 2, 3, MotionRpmUnit, 10000, 10000, 1, 0, 0, -500, 500, 0};
    return b;
}

JsonDocument status() {
    JsonDocument doc;
    robotAxesStatus(doc.to<JsonObject>());
    assert(!doc.overflowed());
    return doc;
}

void released(const RobotAxisBoard& b) {
    assert(!robotAxesBusy() && !testTask && !hardware.owner && hardware.claims == hardware.releases);
    assert(!counter.opened && !pwm.timer && !pwm.gateClaimed && !hardware.checkInhibit);
    assert(!robotAxisBindingCurrent(b.revision, b.approval));
    assert(bindRobotAxis(b, guard)); // no reuse of the previous approval
    assert(submitRobotAxisTarget(b, guard, 99, testMicros, 50));
    for (uint8_t i = 0; i < RobotResourceLeases::capacity; ++i)
        assert(RobotResourceLeases::instance().state(i) == State::Free);
}

void clearEmergency(Kind kind) {
    const auto b = profile(kind);
    const auto before = pwm.arms;
    assert(status()["axes"]["estop"] == true && bindRobotAxis(b, guard));
    assert(!resetRobotAxisEmergency(b, guard));
    hardware.reset = true;
    assert(resetRobotAxisEmergency(b, guard));
    hardware.reset = false;
    assert(!robotAxesBusy() && !testTask && pwm.arms == before && bindRobotAxis(b, guard));
}

void interruptWrite() {
    emergencyRobotAxes();
    assert(hardware.cut);
    hardware.checkInhibit = true; // must be high before Session::close trips again
}

enum class Event {
    BeforeGate, AtGate, Running, BoardEmergency, RuleRevoked, LeaseDuringWrite,
    Lease, Command, Disable, DisableDuringWrite, Idle,
    PwmError, CounterError, Revoke, QuarantinePwm, QuarantineCounter
};

void motorSession(const RobotAxisBoard& b, Event event) {
    const auto arms = pwm.arms;
    const auto trips = hardware.trips;
    assert(!bindRobotAxis(b, guard) && testTask && pwm.inhibited && !counter.count);
    assert(robotAxisBindingCurrent(b.revision, b.approval));
    assert(!status()["axes"]["targetAccepted"].as<bool>());
    unsigned lastFrame = 0;
    testOnFrame = [&](unsigned frame) {
        lastFrame = frame;
        assert(frame < 10);
        if (frame == 1 && event != Event::Idle) {
            assert(pwm.inhibited && pwm.arms == arms);
            if (event == Event::RuleRevoked)
                assert(hardware.ruleReads == 1 && status()["axes"]["targetAccepted"] == true);
            else
                assert(!submitRobotAxisTarget(b, guard, 1, testMicros, 100));
            assert(submitRobotAxisTarget(b, guard, 1, testMicros, 100));
        }
        if (frame == 2) {
            assert(pwm.inhibited && pwm.arms == arms);
            if (event == Event::BeforeGate) pwm.afterCompare = interruptWrite;
            if (event == Event::AtGate) onEnable = interruptWrite;
            if (event == Event::BoardEmergency) pwm.afterCompare = [] { hardware.emergency = true; };
            if (event == Event::RuleRevoked) pwm.afterCompare = RuleOutputIdentity::invalidate;
            if (event == Event::DisableDuringWrite)
                pwm.afterCompare = [] { RuntimeFeatureManager::instance().enabled = false; };
            if (event == Event::LeaseDuringWrite) pwm.afterCompare = [] {
                testMicros = hardware.claimTime + hardware.owner->leaseTimeoutUs;
            };
        }
        if (frame == 3) {
            if (event == Event::Idle) {
                assert(pwm.inhibited && pwm.arms == arms);
                pollRobotAxes(false);
                return;
            }
            assert(!pwm.inhibited && pwm.arms == arms + 1);
            switch (event) {
                case Event::Running: pwm.afterCompare = interruptWrite; break;
                case Event::Disable: RuntimeFeatureManager::instance().enabled = false; break;
                case Event::PwmError: pwm.failCompare = true; break;
                case Event::CounterError: counter.failRead = true; break;
                case Event::QuarantinePwm: pwm.failRelease = true; revokeRobotAxes(); break;
                case Event::QuarantineCounter: counter.failDelete = true; revokeRobotAxes(); break;
                case Event::Revoke: revokeRobotAxes(); assert(hardware.cut); break;
                default: break;
            }
        }
        if (event == Event::Lease && (frame == 3 || frame == 6))
            assert(!submitRobotAxisTarget(b, guard, frame, testMicros, 100));
    };
    testTask(nullptr);
    testOnFrame = {};
    assert(!testTask && hardware.trips > trips && hardware.cut && pwm.inhibited);
    const auto doc = status();
    if (event == Event::QuarantinePwm || event == Event::QuarantineCounter) {
        const bool motor = event == Event::QuarantinePwm;
        assert(robotAxesBusy() && hardware.owner && !hardware.releases);
        assert(doc["axes"]["state"] == "quarantined" && doc["axes"]["reason"] == "AXIS_CLEANUP_PENDING");
        assert(RobotResourceLeases::instance().state(motor ? 4 : 1) == State::Quarantined);
        assert(RobotResourceLeases::instance().state(motor ? 1 : 4) == State::Free);
        assert(pwm.gateClaimed == motor && counter.opened == !motor);
        pollRobotAxes(false);
        const auto next = profile(b.kind);
        emergencyRobotAxes();
        hardware.reset = true;
        assert(!resetRobotAxisEmergency(next, guard) && bindRobotAxis(next, guard));
        assert(!hardware.releases && hardware.claims == 1 && robotAxesBusy());
        return;
    }
    if (event == Event::BeforeGate || event == Event::LeaseDuringWrite || event == Event::BoardEmergency ||
        event == Event::DisableDuringWrite || event == Event::RuleRevoked)
        assert(lastFrame == 2 && pwm.arms == arms);
    if (event == Event::AtGate) assert(lastFrame == 2 && pwm.arms == arms + 1);
    if (event == Event::Running) assert(lastFrame == 3 && pwm.arms == arms + 1);
    if (event == Event::Lease || event == Event::Command) {
        assert(lastFrame == (event == Event::Lease ? 7u : 5u));
        assert(doc["axes"]["reason"] == "AXIS_AUTHORIZATION_LOST");
    }
    if (event == Event::CounterError) {
        assert(doc["axes"]["reason"] == "AXIS_COUNTER_FAULT");
        counter.failRead = false;
    }
    if (event == Event::PwmError) assert(doc["axes"]["reason"] == "AXIS_MOTOR_FAULT");
    if (event == Event::Disable || event == Event::DisableDuringWrite) {
        assert(bindRobotAxis(profile(b.kind), guard));
        RuntimeFeatureManager::instance().enabled = true;
        pollRobotAxes(true);
        assert(!testTask && !robotAxesBusy());
    }
    const bool emergency = event == Event::BeforeGate || event == Event::AtGate || event == Event::Running ||
                           event == Event::BoardEmergency;
    assert(doc["axes"]["estop"] == emergency);
    hardware.emergency = false;
    released(b);
    if (emergency) clearEmergency(b.kind);
}

void counterSession() {
    const auto first = profile(Kind::Counter);
    assert(!bindRobotAxis(first, guard) && counter.started && !testTask);
    counter.edge(4, true, true);
    testMicros += first.countPeriodUs;
    pollRobotAxes(true);
    assert(status()["axes"]["count"] == 1);
    counter.afterRead = [] { hardware.permit = false; };
    testMicros += first.countPeriodUs;
    pollRobotAxes(true);
    const auto failed = status();
    assert(failed["axes"]["reason"] == "AXIS_COUNTER_FAULT" && failed["axes"]["count"].isNull());
    hardware.permit = true;
    released(first);
    const auto next = profile(Kind::Counter);
    assert(!bindRobotAxis(next, guard) && !counter.count);
    testMicros += next.countPeriodUs;
    pollRobotAxes(true);
    assert(status()["axes"]["valid"] == true && status()["axes"]["count"] == 0);
    testMicros = hardware.claimTime + next.leaseTimeoutUs;
    pollRobotAxes(true);
    assert(status()["axes"]["reason"] == "AXIS_AUTHORIZATION_LOST");
    released(next);
}

void mismatchedOwner() {
    auto b = profile(Kind::Speed);
    b.speed.layout.wheel[0].motorId = b.speed.pid[0].outputId = 12;
    const auto arms = pwm.arms;
    const auto* reason = bindRobotAxis(b, guard);
    // Same slot and otherwise valid PID, but this output belongs to motor 2.
    assert(reason && !std::strcmp(reason, "AXIS_MOTOR_NOT_READY"));
    assert(!pwm.gateClaimed && pwm.arms == arms && !counter.opened);
    released(b);
}
} // namespace

namespace FastBee {
ControlOutput::~ControlOutput() { end(); }
bool ControlOutput::begin(const String& id, const String& consumer, ResourceConsumerRole role) {
    assert(id == "gate" && consumer == "m" && role == ResourceConsumerRole::Peripheral);
    assert(!pwm.gateClaimed && hardware.owner);
    _pin = 9;
    pwm.gateClaimed = pwm.inhibited = true;
    return true;
}
bool ControlOutput::owned() const { return _pin == 9 && pwm.gateClaimed; }
bool ControlOutput::isHigh() const { return owned() && pwm.inhibited; }
bool ControlOutput::high() {
    assert(owned());
    pwm.inhibited = true;
    return true;
}
bool ControlOutput::low() {
    assert(owned() && pwm.started && pwm.inhibited && !hardware.cut);
    ++pwm.arms;
    pwm.inhibited = false;
    if (onEnable) {
        auto event = onEnable;
        onEnable = nullptr;
        event();
    }
    return true;
}
bool ControlOutput::end() {
    if (_pin < 0) return true;
    assert(owned() && pwm.inhibited);
    if (pwm.timer) { assert(pwm.failRelease); return false; }
    pwm.gateClaimed = false;
    _pin = -1;
    return true;
}
} // namespace FastBee

int main(int argc, char** argv) {
    testFree = 512 * 1024;
    saveDraft();
    if (argc > 1) {
        // A quarantined session and its owner must survive until restart.
        static const auto board = profile(Kind::Speed);
        assert(!std::strcmp(argv[1], "pwm-quarantine") || !std::strcmp(argv[1], "pcnt-quarantine"));
        motorSession(board, !std::strcmp(argv[1], "pwm-quarantine") ?
                     Event::QuarantinePwm : Event::QuarantineCounter);
        return 0;
    }
    for (auto event : {Event::BeforeGate, Event::AtGate, Event::Running, Event::BoardEmergency,
                       Event::LeaseDuringWrite, Event::Command, Event::Lease, Event::Disable,
                       Event::DisableDuringWrite, Event::PwmError, Event::Revoke}) {
        motorSession(profile(Kind::Duty), event);
        motorSession(profile(Kind::Duty), Event::Idle); // no replay on re-enable
    }
    mismatchedOwner();
    motorSession(profile(Kind::Speed), Event::CounterError);
    motorSession(profile(Kind::Speed), Event::Lease);
    motorSession(profile(Kind::Speed), Event::Running);
    motorSession(profile(Kind::Speed), Event::Revoke);
    auto rule = profile(Kind::Speed);
    rule.permit.actor = {OrdinaryControl::Source::Rule, RuleOutputIdentity::allocateActor()};
    rule.ruleRevision = 3;
    rule.ruleEpoch = RuleOutputIdentity::currentEpoch();
    motorSession(rule, Event::RuleRevoked);
    counterSession();
}
