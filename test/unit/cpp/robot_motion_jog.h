// Host-only synthetic board. Pin numbers, feedback and timing are test data.
// RobotAux, its managed adapter, startup admission, both config readers,
// RobotAxisRuntime and the speed worker are linked without replacements.
#include "robot/RobotAuxHardware.h"
#include "robot/MotionAdmission.h"
#include "robot/RobotService.h"
#include "robot/RobotBoard.h"
#include <utility>

namespace FastBee::Robot {
// Commissioning already stages its synthetic single-wheel chassis. No
// independent passive counter or production BSP is present in this harness.
void startRobotBoardCounter(bool) {}
void robotBoardStatus(JsonObject out) { out["board"]["registered"] = false; }
// The mutually exclusive group has no registered authority during commissioning.
void pollRobotMotion(bool) {}
void robotMotionStatus(JsonObject out) { out["owner"] = "none"; }
bool robotMotionCleanupPending() { return false; }
const char* robotMotionCommand(JsonObjectConst body, JsonObject, uint32_t, uint64_t) {
    assert(body["action"] == "estop");
    return "MOTION_BOARD_REQUIRED";
}
}  // namespace FastBee::Robot

struct JogBoardSafety final : RobotMotionAuthority {
    bool authorized = true, stopped = true;
    uint64_t sampleUs = 0, tripUs = 0;
    RobotMotionSafety observe(const RobotMotionBoard& b) const override {
        const auto stamp = sampleUs ? sampleUs : uint64_t(esp_timer_get_time());
        return {stamp, b.approval, true, authorized, true, stopped, false};
    }
    bool sessionActive(uint64_t actor) const override { return actor == 77; }
    bool dedicated(uint8_t) const override { return true; }
    bool restoreIdle(uint8_t, uint8_t) override { assert(false); return false; }
    void trip() override {
        // ManagedChassis captures its trip time with the next call to the
        // simulated clock, which advances one microsecond per read.
        tripUs = testMicros + 1;
    }
    bool resetConfirmed(uint64_t) override { return false; }
};

// Only the device boundary is synthetic. There is no test implementation
// connecting the chassis gate to the auxiliary service on the accepted path.
struct JogDevice final : MotionInterlock {
    TestGate monitor{20};
    bool wrongOperation = false, late = false, expired = false, wrongUse = false;
    unsigned pulses = 0;
    bool resetAllowed = true, resetRace = false;
    mutable unsigned resetReads = 0;
    uint64_t resetUs = 0, expectedEnd = 0, sampleUs = 0;
    uint64_t consent = 21;
    std::function<void()> beforeCut;
    MotionGateFeedback read() const override {
        ++testMicros;
        auto v = monitor.read();
        if (sampleUs) v.stampUs = sampleUs;
        v.jogFeedbackValid = !expired;
        v.jogPulse = v.armed && !wrongUse;
        v.jogApproval = consent;
        v.localResetUs = resetUs;
        v.localResetConfirmed = resetAllowed && resetUs;
        if (resetUs && ++resetReads == 1 && resetRace) emergencyRobotAxes();
        return v;
    }
    bool arm(const OrdinaryControl::Permit& permit, uint64_t until) override {
        auto& s = monitor.state;
        assert(permit.actor.source == OrdinaryControl::Source::Http && permit.actor.identity == 77 &&
               permit.operation == consent && permit.generation && until > testMicros);
        assert(s.emergencyReleased && !monitor.trips && until > expectedEnd);
        ++pulses;
        expectedEnd = until;
        s.armed = true;
        s.inhibited = false;
        s.owner = permit;
        if (wrongOperation) ++s.owner.operation;
        s.deadlineUs = until + late;
        return true;
    }
    bool inhibit() override {
        if (beforeCut) beforeCut();
        return monitor.inhibit();
    }
    void trip() override {
        if (beforeCut) beforeCut();
        monitor.trip();
    }
};

// An independent auxiliary registration must never replace the chassis gate.
struct ForeignAux final : RobotAuxInterlock {
    RobotAuxObservation observe(const RobotAuxHardware&, RobotAuxUse) const override { assert(false); return {}; }
    bool arm(RobotAuxUse, uint64_t, uint64_t, uint64_t) override { assert(false); return false; }
    void trip() override { assert(false); }
    bool confirmJogReset() override { assert(false); return false; }
};

static void jogStartup(const std::string& name) {
    JsonDocument axes;
    assert(!robotAxesConfig(axes.to<JsonObject>()));
    for (const char* key : {"motors", "encoders", "pids"}) {
        auto rows = axes[key].as<JsonArray>();
        auto row = rows.add<JsonObject>();
        assert(row.set(rows[0].as<JsonObjectConst>()));
        if (!std::strcmp(key, "motors")) {
            row["id"] = "m2";
            row["slot"] = 1;
        } else if (!std::strcmp(key, "encoders")) {
            row["id"] = "e2";
            row["slot"] = 2;
        } else {
            row["id"] = "p2";
            row["source"] = "e2";
            row["output"] = "m2";
        }
    }
    JsonDocument reply;
    assert(!updateRobotAxes(axes.as<JsonObjectConst>(), reply.to<JsonObject>()));
    board.revision = reply["revision"].as<uint32_t>();
    assert(board.revision == 2);
    ConfigStorage::getInstance().chassis = R"({"revision":7,"drive":{"model":"diff2","diameterMm":200,
        "trackMm":400,"maxSpeedMps":1,"wheels":[{"motor":"m1","encoder":"e1","reversed":false},
        {"motor":"m2","encoder":"e2","reversed":false}]}})";
    RobotConfig saved;
    assert(!loadRobotConfig(saved) && saved.revision == 7);

    board.commandTimeoutUs = board.speed.commandTimeoutUs = 120000;
    board.outputDeadlineUs = 80000;
    board.speed.layout.wheel[0].gearRatio = board.counter.gearRatio;
    board.speed.layout.wheel[0].left = true;
    Output otherOutput;
    Counter otherCounter;
    auto other = board;
    std::strcpy(other.id, "p2");
    std::strcpy(other.output, "m2");
    std::strcpy(other.source, "e2");
    other.outputs = &otherOutput;
    other.counterBackend = &otherCounter;
    other.motorSlot = 1;
    other.counterSlot = 2;
    other.counter.pinA = 10;
    other.counter.pinB = 38;
    auto& right = other.speed.layout.wheel[0];
    right.left = false;
    right.motorId = other.speed.pid[0].outputId = 12;
    right.feedbackId = other.speed.pid[0].sourceId = 11;
    other.speed.pid[0].owner = 13;

    RobotMotionBoard group;
    group.capacityProfile = board.capacityProfile;
    group.approval = board.approval;
    group.peripheralVersion = board.peripheralVersion;
    group.configRevision = saved.revision;
    group.stoppingTimeUs = board.stoppingTimeUs;
    group.stoppingDistanceMm = 10;
    group.outputDeadlineUs = board.outputDeadlineUs;
    group.motion = board.speed;
    auto& layout = group.motion.layout;
    layout.differential = true;
    layout.count = 2;
    layout.diameterM = 0.2f;
    layout.trackM = 0.4f;
    layout.maxSpeedMps = 1;
    layout.maxAccelMps2 = 1;
    MotionJogHardware jog;
    jog.controller = RobotAuxController::ReviewedS3;
    jog.axisRevision = board.revision;
    jog.milliRpm = 5000;
    jog.leaseMs = 2000;
    jog.pulseMs = 150;
    jog.authority = &authority;
    JogBoardSafety safety;
    JogDevice relay;
    auto& guard = relay.monitor;
    MotionChassisHardware h;
    h.board = &group;
    h.authority = &safety;
    h.interlockId = 42;
    h.jogOnly = &jog;
    testMeasurements(h.stopped, group.approval, group.configRevision, group.motion.commandTimeoutUs);
    for (unsigned i = 0; i < 2; ++i) {
        const auto& a = i ? other : board;
        auto& port = jog.wheels[i];
        std::strcpy(port.pidId, a.id);
        port.feedbackId = a.speed.layout.wheel[0].feedbackId;
        port.motorId = a.speed.layout.wheel[0].motorId;
        port.outputs = a.outputs;
        port.counter = a.counterBackend;
        auto& w = group.wheels[i];
        w.motor = a.motor;
        w.counter = a.counter;
        w.counterSlot = a.counterSlot;
        std::strcpy(w.encoderId, a.source);
        auto& p = w.pwm;
        p.group = 0;
        p.slot = a.motorSlot;
        p.first = i ? 7 : 1;
        p.second = i ? 8 : 2;
        p.gatePin = i ? 9 : 6;
        p.bridge = a.motor.bridge;
        p.frequencyHz = 10000;
        std::strcpy(p.consumerId, a.output);
        std::strcpy(p.gateId, i ? "gate2" : "gate1");
        auto& gate = pm.gates[i];
        gate.enabled = true;
        gate.id = p.gateId;
        gate.type = PeripheralType::GPIO_DIGITAL_OUTPUT;
        gate.pinCount = 1;
        gate.pins[0] = p.gatePin;
        gate.params.gpio.initialState = GPIOState::STATE_HIGH;
        gate.params.gpio.passive = gate.params.gpio.invertLogic = false;
        layout.wheel[i] = a.speed.layout.wheel[0];
        group.motion.pid[i] = a.speed.pid[0];
        p.owner = layout.wheel[i].motorId;
        h.wheel[i] = {layout.wheel[i].feedbackId, p.owner, {-500, 0, 500}, {-499, 0, 501}, 2, 3, 5, 20000, 30000};
        testTrace(h.wheel[i].trace, h.stopped, i ? 'c' : 'd');
    }
    if (name == "pid") group.motion.pid[1].kp += 1;
    if (name == "swapped") jog.wheels[1].feedbackId = jog.wheels[0].feedbackId;
    if (name == "shared") jog.wheels[1].outputs = jog.wheels[0].outputs;
    if (name == "missing-record") h.wheel[1] = {};
    if (name == "wrong-gate") ++guard.state.id;
    if (name == "aux-feedback") relay.expired = true;
    if (name == "missing-aux") jog.authority = nullptr;
    if (name == "gate-output") pm.gates[0].params.gpio.initialState = GPIOState::STATE_LOW;
    if (name == "wrong-revision") ++jog.axisRevision;
    if (name == "acceleration") layout.maxAccelMps2 = 0.1f;
    if (name == "stopped") safety.stopped = false;
    if (name == "low-memory") testLargest = 4096;
    if (name == "reordered") std::swap(jog.wheels[0], jog.wheels[1]);
    if (name == "controller") jog.controller = RobotAuxController::YahboomMicroRosN4R2;
    if (name == "lease") ++jog.leaseMs;
    if (name == "unapproved") relay.consent = 0;
    ForeignAux foreign;
    RobotAuxHardware separate;
    AuthManager auth;
    assert(registerRobotChassisHardware(h, relay));
    if (name == "wrong-aux") assert(registerRobotAuxHardware(separate, foreign));
    startRobotServices(auth);
    assert(motionJogRequested() && !motionJogReviewed() && !registerRobotAuxHardware(separate, foreign));
    pollRobotServices();
    JsonDocument receipt;
    assert(!handleRequest(Request::Status, {}, receipt, 77));
    const auto result = receipt["motionStartup"].as<JsonObjectConst>();
    const bool rejected = name == "pid" || name == "swapped" || name == "shared" || name == "wrong-gate" ||
        name == "missing-record" || name == "missing-aux" || name == "wrong-aux" || name == "stopped" ||
        name == "gate-output" || name == "wrong-revision" || name == "reordered" || name == "aux-feedback" ||
        name == "controller" || name == "low-memory" || name == "lease";
    assert(result["profile"] == "jog" && result["reviewAccepted"] == !rejected);
    assert(result["interlockObserved"] == !rejected);
    assert(receipt["aux"]["jog"].is<JsonObjectConst>() == (!rejected && name != "unapproved"));
    assert(motionJogReviewed() == !rejected && !testTask && !authority.claims);
    assert(!reviewedChassisPower(group, safety) && !reviewedAxisPower(board, authority));
    if (name == "direct") {
        auto forged = board;
        forged.approval = 21;
        forged.permit = {{OrdinaryControl::Source::Http, 77}, 21, 1};
        assert(bindRobotAxis(forged, authority) && bindRobotAxis(board, authority));
        assert(!authority.claims && !testTask && !guard.arms && !relay.pulses);
        return;
    }
    const bool second = name == "right";
    if (name == "pin-busy") pm.claimed = group.wheels[0].pwm.first;
    if (name == "adc-busy") pm.adcPin = group.wheels[0].counter.pinB;
    // Mutating the caller's input after startup cannot change the retained
    // hardware, motor calibration or the managed service's selected wheel.
    if (name == "replaced") {
        jog.wheels[0].outputs = other.outputs;
        group.motion.pid[0].kp = 0;
    }
    auto request = json(R"({"action":"jogAcquire","wheel":0})");
    request["wheel"] = int(second);
    auto send = [&] {
        return handleRequest(Request::Control, request.as<JsonObjectConst>(), reply, 77);
    };
    const auto error = send();
    if (rejected || name == "pin-busy" || name == "adc-busy" || name == "unapproved") {
        assert(error && !authority.claims && !testTask && !guard.arms && !relay.pulses);
        if (rejected) {
            assert(!std::strcmp(error, "JOG_NOT_AVAILABLE") && !guard.trips);
            // Even a caller skipping RobotService cannot bind a speed loop.
            assert(robotAuxCommand(request.as<JsonObjectConst>(), reply.to<JsonObject>(), millis(), 77));
            assert(!authority.claims && !testTask && !guard.arms && !relay.pulses);
        }
        return;
    }
    assert(!error && testTask && !relay.pulses && authority.claims == 1 && !guard.state.armed);
    assert(output.open == !second && otherOutput.open == second);
    assert(!handleRequest(Request::Status, {}, receipt, 77));
    assert(receipt["aux"]["jog"]["reserved"] == true && receipt["canAcquire"] == false);
    const auto generation = reply["generation"].as<uint64_t>();
    assert(generation);
    relay.wrongOperation = name == "wrong-operation";
    relay.late = name == "late";
    relay.wrongUse = name == "wrong-use";
    const bool denied = relay.wrongOperation || relay.late || relay.wrongUse;
    request = json(R"({"action":"jog","direction":1,"sequence":1})");
    request["generation"] = generation;
    if (second) request["direction"] = -1;
    auto& selected = second ? otherOutput : output;
    const auto& idle = second ? output : otherOutput;
    if (name == "early-pulse") {
        assert(send() && !relay.pulses && !guard.state.armed);
        testOnFrame = [](unsigned frame) { assert(frame == 0); };
        testTask(nullptr);
        assert(!selected.writes && !idle.writes && !robotAxesBusy() && !relay.pulses);
        return;
    }
    const bool delayedFeedback = name == "stop-feedback" || name == "emergency-feedback";
    const bool emergency = name == "emergency" || name == "emergency-feedback" ||
        name == "physical-reset" || name.find("reset-") == 0;
    unsigned lastWrites = 0;
    unsigned writeFrame = 0, authorizedWrites = 0;
    bool cutObserved = false;
    if (name == "expire") {
        // vTaskDelayUntil calls testOnFrame before advancing the clock. A
        // valid write and a timed-out readback can share the final tick.
        // Check each write at the output, then freeze the count at first cut.
        selected.beforeWrite = [&] {
            assert(!cutObserved && relay.pulses == 1 && guard.state.armed && !guard.state.inhibited);
            assert(guard.state.deadlineUs == relay.expectedEnd && testMicros < relay.expectedEnd);
            assert(testFrames > writeFrame && selected.writes == authorizedWrites);
            writeFrame = testFrames;
            ++authorizedWrites;
        };
        relay.beforeCut = [&] {
            if (!relay.pulses || cutObserved) return;
            assert(testMicros >= relay.expectedEnd && selected.writes == authorizedWrites);
            lastWrites = authorizedWrites;
            cutObserved = true;
        };
    }
    testOnFrame = [&](unsigned frame) {
        assert(frame <= 10 && !idle.writes && !guard.arms);
        if (frame == 1) {
            assert(!selected.writes && (send() != nullptr) == denied);
            assert(relay.pulses == 1);
        }
        if (frame == 3 && name == "renew") {
            request["sequence"] = 2;
            assert(!send() && relay.pulses == 2);
        }
        if (frame == 4) {
            assert(!denied && selected.writes && guard.state.armed);
            if (name == "withdraw") shutdownMotionStartup();
            else if (name == "session") auth.active = false;
            else if (name == "physical") safety.authorized = false;
            else if (name == "invalidated") invalidateRobotAux();
            else if (name == "stale") guard.stale = true;
            else if (name == "aux-expired") relay.expired = true;
            else if (name == "lost-consent") ++relay.consent;
            else if (emergency) {
                request = json(R"({"action":"estop"})");
                assert(!send() && reply["accepted"] == true && guard.trips);
            } else if (name == "stop" || name == "stop-feedback") {
                request["action"] = "jogStop";
                request["sequence"] = 2;
                request.remove("direction");
                assert(!send());
            } else if (name != "expire") revokeRobotAxes();
            if (name == "stop" || name == "withdraw" || name == "left" || name == "right")
                assert(guard.trips && guard.state.inhibited);
        }
        if (name == "expire") assert(selected.writes == authorizedWrites);
        else lastWrites = selected.writes;
    };
    testTask(nullptr);
    assert(relay.pulses == (name == "renew" ? 2U : 1U));
    assert(!guard.arms && guard.trips && guard.state.inhibited && !idle.writes);
    assert((selected.writes != 0) == !denied && selected.writes == lastWrites);
    if (name == "expire") assert(cutObserved && writeFrame && testMicros >= relay.expectedEnd);
    if (name == "stale") {
        assert(robotAxesBusy() && !authority.releases);
        return;
    }
    assert(!testTask && !robotAxesBusy() && authority.releases == 1);
    if (delayedFeedback) {
        // The worker can trip again after the HTTP stop. Freeze one device
        // at a time just inside the age window, including the final trip tick.
        const auto trip = safety.tripUs;
        assert(trip > 1 && testMicros >= trip && robotAuxCleanupPending());
        auto pending = [&] {
            pollRobotServices();
            assert(robotAuxCleanupPending() && safety.tripUs == trip);
            assert(testMicros - (trip - 1) < group.motion.maxSampleAgeUs);
            assert(!testTask && !guard.state.armed && guard.state.inhibited &&
                   relay.pulses == 1 && selected.writes == lastWrites && !idle.writes);
        };
        safety.sampleUs = trip - 1;
        pending();
        safety.sampleUs = trip;
        pending();
        safety.sampleUs = 0;
        relay.sampleUs = trip - 1;
        pending();
        relay.sampleUs = trip;
        pending();
        relay.sampleUs = 0;
        safety.stopped = false;
        pending();
        safety.stopped = true;
        safety.sampleUs = trip + 1;
    }
    pollRobotServices();
    if (name == "expire") {
        assert(!robotAuxCleanupPending() && selected.writes == lastWrites && !idle.writes);
        selected.beforeWrite = {};
        relay.beforeCut = {};
    }
    if (delayedFeedback)
        assert(!robotAuxCleanupPending() && !guard.state.armed && relay.pulses == 1 &&
               selected.writes == lastWrites && !idle.writes);
    if (name == "aux-expired") {
        assert(robotAuxCleanupPending());
        relay.expired = false;
        pollRobotServices();
        assert(!robotAuxCleanupPending() && !guard.state.armed && selected.writes == lastWrites);
    }
    assert(robotAuxBusy() == emergency);
    if (!emergency) return;
    assert(status()["axes"]["estop"] == true && !relay.resetReads);
    if (name == "emergency" || name == "emergency-feedback") return;
    guard.state.emergencyReleased = true;
    safety.stopped = name != "reset-moving";
    relay.resetUs = name == "reset-stale" ? 1 : ++testMicros;
    relay.resetRace = name == "reset-race";
    relay.resetAllowed = name != "reset-rejected";
    pollRobotServices();
    pollRobotServices();
    const bool reset = name == "physical-reset";
    assert(robotAuxBusy() == !reset && status()["axes"]["estop"] == !reset);
    assert(relay.resetReads);
    request = json(R"({"action":"jogAcquire","wheel":0})");
    assert(send()); // no new one-use approval, even after a verified local reset
    assert(!testTask && !guard.arms && !guard.state.armed && relay.pulses == 1 &&
           authority.claims == 1 && selected.writes == lastWrites);
}
