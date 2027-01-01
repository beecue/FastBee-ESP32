// Included in the real single-axis service fixture.
#include "PowerFixture.h"
#include "core/PeriphExecManager.h"

static MotionPidHardware pidInstallation;
static TestGate pidGate(20);
#if FASTBEE_ENABLE_CHASSIS
namespace FastBee::Robot {
const char* bindRobotMotionBoard(const RobotMotionBoard&, RobotMotionAuthority&, const RobotConfig&) {
    assert(false);
    return "MOTION_BUSY";
}
void revokeRobotMotion() { assert(false); }
#if !FASTBEE_TEST_REAL_JOG
bool robotAuxCleanupPending() { return false; }
bool emergencyRobotAux() { assert(false); return false; }
bool resetManagedRobotJog(RobotAuxInterlock&) { assert(false); return false; }
const char* bindManagedRobotAux(const RobotAuxHardware&, const RobotConfig&, AuthManager&, RobotAuxInterlock&) {
    assert(false);
    return "AUX_ALREADY_BOUND";
}
#endif
}
#endif

static void pidStartup(const std::string& name) {
    AuthManager sessions;
    auto& gate = pidGate;
    auto& h = pidInstallation;
    h.board = &board;
    h.authority = &authority;
    h.interlockId = gate.state.id;
    std::strcpy(h.ruleId, "pid-test");
    testMeasurements(h.stopped, board.approval, board.revision, board.commandTimeoutUs);
    h.stoppingDistanceMm = 10;
    const auto expectBlocked = [&] {
        const char* error = bindRobotAxis(board, authority);
        assert(error && !std::strcmp(error, "AXIS_STARTUP_REQUIRED"));
        MotionPwm other;
        assert(!other.reserve("pwm1", board, authority));
        assert(submitRobotAxisTarget(board, authority, 1, testMicros, 1));
        assert(!robotAxesBusy() && !testTask && !authority.claims && !pm.attempts && !gate.arms);
    };
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    if (name == "boot-jog-denied") {
        selectJog();
        MotionPower own(gate, gate.state.id, board.approval, board.maxSafetyAgeUs, board.outputDeadlineUs);
        authority.offered = &own;
        assert(own.current() && robotAuxOwnsAxis(board, authority));
        assert(!startMotionStartup(sessions));
        assertNoInstallation();
        expectBlocked();
        return;
    }
#endif
    if (name == "boot-direct" || name == "boot-forged") {
        MotionPower own(gate, gate.state.id, board.approval, board.maxSafetyAgeUs, board.outputDeadlineUs);
        if (name == "boot-forged") authority.offered = &own;
        assert(own.current() && own.idleSince(testMicros) && !own.idleSince(testMicros + 1));
        expectBlocked();
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        board.kind = Kind::Duty;
        expectBlocked();
        board.kind = Kind::Speed;
#endif
        emergencyRobotAxes();
        authority.physicalReset = true;
        assert(!resetRobotAxisEmergency(board, authority));
        assert(status()["axes"]["estop"] == true && !gate.arms && !authority.claims);
        return;
    }
    board.permit.actor = {OrdinaryControl::Source::Rule, 0};
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    h.response = {1, 2, {-500, 0, 500}, {-499, 0, 501}, 2, 3, 5, 20000, 30000};
    const uint16_t unit = MotionRpmUnit;
    const float preset = 120;
#else
    board.calibratedAdcBits = name == "boot-adc-resolution" ? 11 : 12;
    if (name == "boot-adc-pin") ++board.calibratedAdcPin;
    if (name == "boot-adc-failed") pm.adcState.status = PeripheralStatus::PERIPHERAL_ERROR;
    if (name == "boot-adc-suspended") pm.adcState.memorySuspended = true;
    if (name == "boot-pwm-pin") ++board.calibratedPwmPin;
    if (name == "boot-pwm-unknown") board.pwmIdleLevel = -1;
    if (name == "boot-pwm-level" || name == "boot-pwm-high") pm.pwm.params.gpio.initialState = GPIOState::STATE_HIGH;
    if (name == "boot-pwm-high") board.pwmIdleLevel = 1;
    if (name == "boot-pwm-early") pm.state.status = PeripheralStatus::PERIPHERAL_INITIALIZED;
    if (name == "boot-pwm-failed" || name == "boot-pwm-rollback-failed") pm.failInit = true;
    if (name == "boot-pwm-attach-failed") pm.failAttach = true;
    if (name == "boot-pwm-rollback-failed" || name == "boot-pwm-detach-failed") pm.failDetach = true;
    if (name == "boot-pwm-attached-estop") pm.onAttach = [] {
        emergencyRobotAxes();
        assert(pidGate.trips && authority.trips && !pm.initialWrites);
    };
    if (name == "boot-pwm-retained") pm._ledcResourceLeases[0].pin = pm.pwm.pins[0];
    pm.beforeDetach = [] { assert(pidGate.trips && authority.trips && authority.held && !authority.releases); };
    if (name == "boot-pwm-commit-estop") pm.beforeCommit = [] { emergencyRobotAxes(); };
    if (name == "boot-pwm-commit-revoke") pm.beforeCommit = [] { authority.verified = false; };
    if (name == "boot-pwm-commit-age") pm.beforeCommit = [] { testMicros += board.adcPid.maxAgeUs; };
    if (name == "boot-pwm-write-denied") pm.writable = false;
    if (name == "boot-pwm-attach-unknown" || name == "boot-pwm-attach-shared") {
        pm.retainedAttach = true;
        pm.tagCurrent = name == "boot-pwm-attach-shared";
    }
    if (name == "boot-pwm-check-revoke") pm.duringCheck = [] { revokeRobotAxes(); };
    if (name == "boot-pwm-check-estop") pm.duringCheck = [] { emergencyRobotAxes(); };
    if (name == "boot-pwm-check-rule") pm.duringCheck = [] { RuleOutputIdentity::invalidate(); };
    if (name == "boot-pwm-race") pm.duringInit = [] { pidGate.trip(); };
    if (name == "boot-pwm-claimed") pm.beforeSetup = [] { pm.state.ordinaryControl.invocationActive = true; };
    if (name == "boot-pwm-cut") pm.beforeSetup = [] { pidGate.trip(); };
    if (name == "boot-pwm-passive") pm.pwm.params.gpio.passive = true;
    if (name == "boot-pwm-revoked") pm.duringInit = [] { emergencyRobotAxes(); };
    if (name == "boot-pwm-safety") pm.duringInit = [] { authority.verified = false; };
    if (name == "boot-pwm-epoch") pm.duringInit = [] { RuleOutputIdentity::invalidate(); };
    if (name == "boot-pwm-idle") pm.duringInit = [] { pidGate.state.idleSignalConfirmed = false; };
    if (name == "boot-pwm-ticker") pm.beforeSetup = [] { pm.actionTickers.active = true; };
    if (name == "boot-pwm-conflict") pm.pinCollision = true;
    if (name == "boot-pwm-switched") pm.beforeSetup = [] { pm.pwm.params.gpio.initialState = GPIOState::STATE_HIGH; };
    h.response = {1, 2, {0, 500, 1000}, {1, 500, 999}, 2, 3, 5, 20000, 30000};
    const uint16_t unit = AxisAdcCounts;
    const float preset = 600;
#endif
    testTrace(h.response.trace, h.stopped, 'c');
    if (name == "boot-record-calibration") h.response.trace.sourceSha256[0] = 0;
    if (name == "boot-record-mixed") h.response.trace.scopeSha256[0] = 'd';
    if (name == "boot-record-reused") std::strcpy(h.response.trace.sourceSha256, stopTrials[0].sourceSha256);
    board.rulePresets[0] = {MotionRuleSource::Interval, unit, preset};
    board.rulePresets[1] = {MotionRuleSource::Button, unit, preset};
    h.trigger[0].intervalSec = 1;
    std::strcpy(h.trigger[1].button, "key1");
    std::strcpy(h.trigger[1].event, "button-test");
    auto& manager = PeriphExecManager::getInstance();
    manager.live.triggers = {{1, 0, 1, "", ""}, {4, 0, 0, "key1", "button-test"}};
    if (name == "boot-unprovisioned") {
        assert(!startMotionStartup(sessions));
        pollMotionStartup(true);
        assertNoInstallation();
        assert(!MotionPwm::protectedOutput("pwm1"));
        assert(!registerRobotPidHardware(h, gate));
        assert(!authority.claims && !gate.arms && !testTask && !pm.attempts);
        return;
    }
    if (name == "boot-no-board") {
        h.board = nullptr;
        assert(!registerRobotPidHardware(h, gate));
        assert(!startMotionStartup(sessions) && !registerRobotPidHardware(h, gate));
        pollMotionStartup(true);
        assert(!authority.claims && !gate.arms && startupStatus()["motionStartup"]["reason"] == "PID_BOARD_REJECTED");
        return;
    }
    if (name == "boot-id") ++h.stopped.factoryMac[5];
    if (name == "boot-unknown-revision") std::strcpy(h.stopped.pcbRevision, "Unverified");
    if (name == "boot-identity-error") motionIdentityReady = false;
    if (name == "boot-missing-record") h.stopped.trials = nullptr;
    if (name == "boot-record-source") h.stopped.sourceSha256[0] = 0;
    if (name == "boot-interlock-swap") ++h.stopped.interlockId;
    if (name == "boot-late") stopTrials[1].stoppedMs = stopTrials[1].faultMs + 51;
    if (name == "boot-not-physical") stopTrials[1].independentStop = false;
    if (name == "boot-record-order") stopTrials[1].safeOutputMs = stopTrials[1].faultMs - 1;
    if (name == "boot-record-expiry") ++stopTrials[1].lastCommandMs;
    if (name == "boot-record-replay") stopTrials[1].replayed = true;
    if (name == "boot-record-recovery") stopTrials[0].afterMs = stopTrials[0].clearedMs;
    if (name == "boot-record-scope") stopTrials[0].scopeSha256[0] = 'c';
    if (name == "boot-record-repeat") std::strcpy(stopTrials[1].sourceSha256, stopTrials[0].sourceSha256);
    if (name == "boot-record-estop") std::strcpy(stopTrials[0].fault, "allocation");
    static MotionContacts contacts{{"release", 6, 1}, {"cutoff", 7, 0}};
    if (name.find("boot-contact-") == 0) {
        h.contacts = &contacts;
        pm.releaseInput.params.gpio.invertLogic = true;
        if (name == "boot-contact-unknown") pm.releaseLevel = GPIOState::STATE_UNDEFINED;
        if (name == "boot-contact-high") pm.cutoffLevel = GPIOState::STATE_HIGH;
        if (name == "boot-contact-output") pm.cutoffInput.type = PeripheralType::GPIO_PWM_OUTPUT;
        if (name == "boot-contact-aliased") contacts.inhibited.pin = 6;
    }
    if (name == "boot-rule") manager.live.triggers[0].intervalSec = 2;
    if (name == "boot-button") manager.live.triggers[1].triggerPeriphId = "key2";
    if (name == "boot-action") manager.live.actions.push_back({board.output});
    if (name == "boot-revision") manager.current = false;
    if (name == "boot-busy") manager.busy = true;
    if (name == "boot-retained") gate.state.idleSignalConfirmed = false;
    if (name == "boot-response") h.response.peakOvershoot = 10;
    if (name == "boot-time") board.outputDeadlineUs = board.kind == Kind::Speed ? 10000 : board.adcPid.periodUs;
    if (name == "boot-inhibit") gate.state.inhibited = false;
    if (name == "boot-stale") gate.stale = true;
    if (name == "boot-occupied") pm.state.ordinaryControl.phase = OrdinaryControl::Phase::Producing;
    assert(registerRobotPidHardware(h, gate));
    if (name == "boot-output-changed") std::strcpy(board.output, "pwm2");
    const auto checkPwmGuard = [&] {
        OrdinaryControlContext ordinary;
        const bool adc = board.kind == Kind::AdcPid;
        assert(MotionPwm::protectedOutput("pwm1") == adc);
        assert(MotionPwm::allows("pwm1", ordinary) == !adc);
        assert(MotionPwm::allowsCommit("pwm1", board.permit) == !adc);
        assert(MotionPwm::allows("pwm2", ordinary));
    };
    checkPwmGuard();
    if (board.kind == Kind::AdcPid) {
        assert(!pm.initHardware(pm.pwm.id) && !pm.initializations);
        assert(MotionPwm::protectedPin(board.calibratedPwmPin) && !MotionPwm::protectedPin(0xff));
#if !FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        assert(!pm.admitPin("ordinary", board.calibratedPwmPin));
        assert(pm.admitPin("ordinary", 0xff));
        auto alias = pm.pwm;
        alias.id = "ordinary";
        // boot-pwm-pin intentionally puts the configured output elsewhere.
        // This alias must target the pin reserved at board registration.
        alias.pins[0] = board.calibratedPwmPin;
        assert(!pm.teardownSignal(alias) && !pm.detachAttempts);
        alias.pins[0] = pm.adc.pins[0];
        assert(pm.teardownSignal(alias) && !pm.detachAttempts);
#endif
        if (name == "boot-pwm-remap") board.calibratedPwmPin = ++pm.pwm.pins[0];
    }
    assert(startMotionStartup(sessions) && !authority.claims && !gate.arms);
    assert(!registerRobotPidHardware(h, gate));
    assert(startupStatus()["motionStartup"]["pending"] == true);
    if (name == "boot-pending") expectBlocked();
    manager.ready = true; // framework initializes the rule graph after registration
    if (name == "boot-stopped") shutdownMotionStartup();
    pollMotionStartup(name != "boot-disabled");
    pollMotionStartup(true);
    const auto receipt = startupStatus();
    const auto status = receipt["motionStartup"];
    assert(status["profile"] == "pid" && status["pending"] == false);
    assert(status["boardRegistered"] == true);
    const bool reject = name != "boot" && name != "boot-actor" && name != "boot-deadline" &&
                        name != "boot-pending" && name != "boot-shutdown" &&
                        name != "boot-epoch" && name != "boot-expiry" && name != "boot-cutoff" &&
                        name != "boot-contact-loss" && name != "boot-pwm-high" &&
                        name != "boot-pwm-estop" && name != "boot-pwm-detach-failed" &&
                        name != "boot-pwm-foreign" && name != "boot-pwm-detach-busy" &&
                        name != "boot-pwm-drift" && name != "boot-pwm-lost" &&
                        name != "boot-pwm-commit-estop" && name != "boot-pwm-commit-revoke" &&
                        name != "boot-pwm-commit-age" && name != "boot-pwm-no-idle" &&
                        name != "boot-pwm-stop-stale" && name != "boot-pwm-replaced";
    if (board.kind == Kind::AdcPid) {
        assert(!pm.initHardware(pm.pwm.id));
        const bool aborted = name == "boot-pwm-claimed" || name == "boot-pwm-cut" ||
            name == "boot-pwm-ticker" || name == "boot-pwm-conflict" || name == "boot-pwm-switched" ||
            name == "boot-pwm-attach-failed" || name == "boot-pwm-retained";
        const bool failedInit = aborted || name == "boot-pwm-failed" || name == "boot-pwm-race" ||
            name == "boot-pwm-revoked" || name == "boot-pwm-safety" || name == "boot-pwm-epoch" ||
            name == "boot-pwm-idle" || name == "boot-pwm-attached-estop" || name == "boot-pwm-rollback-failed" ||
            name == "boot-pwm-write-denied" || name == "boot-pwm-attach-unknown" ||
            name == "boot-pwm-attach-shared" || name == "boot-pwm-check-revoke" ||
            name == "boot-pwm-check-estop" || name == "boot-pwm-check-rule";
        assert(pm.initializations == unsigned(!reject || failedInit));
        assert(pm.attached == unsigned(!aborted && (!reject || failedInit)));
#if !FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        assert(pm.initialWrites == unsigned(pm.attached && pm.writable && !pm.retainedAttach &&
                                            !pm.duringCheck && name != "boot-pwm-attached-estop"));
        if (name == "boot-pwm-idle") {
            // The gate is off, but the independent source never reported idle.
            assert(status["reason"] == "AXIS_CLEANUP_PENDING" && status["reviewAccepted"] == false);
            assert(gate.state.inhibited && !gate.state.idleSignalConfirmed && gate.stops > gate.trips);
            assert(pm.detached == 1 && !authority.releases && MotionPwm::claimed("pwm1") && robotAxesBusy());
            return;
        }
        if (name == "boot-pwm-rollback-failed" || !pm.tagCurrent) {
            assert(status["reason"] == "AXIS_CLEANUP_PENDING" && status["reviewAccepted"] == false);
            assert(robotAxesBusy() && gate.trips && !gate.arms && !pm.attempts && !authority.releases);
            assert(pm.detachChecks == 1 && gate.stops > gate.trips);
            assert(pm.detachAttempts == unsigned(pm.tagCurrent) && !pm.detached && pm._ledcResourceLeases[0].cleanupFailed);
            assert(MotionPwm::claimed("pwm1") && !pm.deinitHardware(pm.pwm.id));
            pollRobotAxes(true);
            assert(pm.detachChecks == 1 && pm.detachAttempts == unsigned(pm.tagCurrent) && authority.held && !pm.attempts);
            checkPwmGuard();
            return;
        }
        if (failedInit) {
            assert(pm.detached == pm.attached && pm.detachAttempts == pm.attached);
            assert(pm._ledcResourceLeases[0].pin == (name == "boot-pwm-retained" ? pm.pwm.pins[0] : 255));
        }
#endif
        if (failedInit) {
            assert(status["reason"] == "AXIS_PWM_INIT_DENIED" && status["reviewAccepted"] == false);
            assert(authority.claims == 1 && authority.releases == 1 && gate.trips && gate.state.inhibited);
            assert(!gate.arms && !pm.attempts && !robotAxesBusy() && !MotionPwm::claimed("pwm1"));
            checkPwmGuard();
            return;
        }
    }
    if (reject) {
        assert(status["reason"].is<const char*>() && !authority.claims && !gate.arms);
        assert(status["reviewAccepted"] == false);
        if (name == "boot-time") assert(status["reason"] == "PID_WATCHDOG_WINDOW");
        if (name == "boot-output-changed") assert(status["reason"] == "PID_BOARD_REJECTED");
        if (name == "boot-inhibit" || name == "boot-stale" || name == "boot-retained") {
            assert(status["calibrationReviewed"] == true && status["interlockObserved"] == false);
            assert(status["reason"] == "PID_INHIBIT_REQUIRED");
        }
        if (name == "boot-missing-record" || name == "boot-response" || name.find("boot-record-") == 0)
            assert(status["calibrationReviewed"] == false && status["interlockObserved"] == false);
        if (name == "boot-missing-record" || name == "boot-inhibit") expectBlocked();
        assert(!MotionPwm::claimed("pwm1"));
        checkPwmGuard();
        return;
    }
    assert(status["reviewAccepted"] == true && authority.claims == 1 && !gate.arms);
    assert(status["calibrationReviewed"] == true && status["interlockObserved"] == true);
    assert(!board.permit.actor.identity && !board.ruleEpoch && !board.ruleRevision);
    gate.wrongGrant = name == "boot-actor";
    gate.lateDeadline = name == "boot-deadline";
    const auto submit = [&]() {
        const auto epoch = RuleOutputIdentity::currentEpoch();
        assert(!submitAdmittedPidRule(77, 8, epoch, 0, MotionRuleSource::Interval, ++testMicros));
        assert(submitAdmittedPidRule(77, 9, epoch, 1, MotionRuleSource::Button, ++testMicros));
        if (name == "boot-epoch") RuleOutputIdentity::invalidate();
        if (name == "boot-contact-loss") pm.releaseLevel = GPIOState::STATE_HIGH;
    };
    const bool valid = !gate.wrongGrant && !gate.lateDeadline && name != "boot-epoch" &&
                       name != "boot-contact-loss" && !pm.beforeCommit;
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    testOnFrame = [&](unsigned frame) {
        assert(frame <= 4);
        if (frame == 1) submit();
        if (frame == 4) {
            if (name == "boot-shutdown") shutdownMotionStartup();
            else RuleOutputIdentity::invalidate();
        }
    };
    testTask(nullptr);
    assert((output.writes != 0) == valid);
#else
    OrdinaryControlContext other;
    assert(!MotionPwm::allows("pwm1", other) && MotionPwm::allows("pwm2", other));
    assert(!pm.deinitHardware(pm.pwm.id) && !pm.detached && pm.initialWrites == 1);
    assert(pm.idleDuty == (name == "boot-pwm-high" ? 1023U : 0U));
    testMicros += board.adcPid.periodUs;
    submit();
    pollRobotAxes(true);
    assert((pm.attempts != 0) == valid && pm.operations == pm.finished);
    if (pm.beforeCommit) assert(pm.failed == 1 && !pm.attempts && gate.trips);
    if (valid) {
        assert(pm.duty == 512 && gate.state.armed && gate.state.owner.actor.identity == 77);
        assert(gate.state.deadlineUs <= testMicros + board.outputDeadlineUs);
        if (name == "boot-expiry") testMicros = gate.state.deadlineUs;
        else {
            gate.stuck = name == "boot-cutoff";
            auto& lease = pm._ledcResourceLeases[0];
            if (name == "boot-pwm-foreign") std::strcpy(lease.id, "other");
            if (name == "boot-pwm-lost") lease.pin = 255;
            if (name == "boot-pwm-drift") ++lease.requestedFrequency;
            if (name == "boot-pwm-detach-busy") pm.ready = false;
            if (name == "boot-pwm-no-idle") gate.state.idleSignalConfirmed = false;
            if (name == "boot-pwm-stop-stale") gate.stale = true;
            if (name == "boot-pwm-replaced") pm.tagCurrent = false;
            if (name == "boot-shutdown") shutdownMotionStartup();
            else if (name == "boot-pwm-estop") emergencyRobotAxes();
            else revokeRobotAxes();
            assert(gate.trips && authority.trips && authority.held && !authority.releases);
            if (!pm.ready) {
                pollRobotAxes(true);
                assert(robotAxesBusy() && !pm.detached && pm.attempts == 1 && !authority.releases);
                pm.ready = true;
            }
        }
        pollRobotAxes(true);
        assert(pm.attempts == 1);
        const bool unconfirmed = gate.stuck || gate.stale || !gate.state.idleSignalConfirmed;
        if (unconfirmed || !pm.tagCurrent || pm.failDetach || name == "boot-pwm-foreign" ||
            name == "boot-pwm-lost" || name == "boot-pwm-drift") {
            assert(robotAxesBusy() && !authority.releases && gate.trips && gate.stops > gate.trips);
            assert(pm.detached == unsigned(unconfirmed) && pm.detachAttempts == unsigned(unconfirmed || pm.failDetach));
            if (!pm.tagCurrent) assert(pm.detachChecks == 1 && !pm.detachAttempts);
            assert(MotionPwm::claimed("pwm1") && !pm.deinitHardware(pm.pwm.id));
            assert(::status()["axes"]["state"] == "quarantined");
            pollRobotAxes(true);
            assert(pm.attempts == 1 && pm.detachAttempts == unsigned(unconfirmed || pm.failDetach));
            assert(!MotionPwm::allows("pwm1", other));
            return;
        }
    }
    assert(!MotionPwm::claimed("pwm1"));
    assert(pm.detached == 1 && pm.detachAttempts == 1 && pm._ledcResourceLeases[0].pin == 255);
    assert(pm.state.status == PeripheralStatus::PERIPHERAL_DISABLED && !pm.deinitHardware(pm.pwm.id));
    assert(pm.initialWrites == 1 && ::status()["axes"]["estop"] ==
           (name == "boot-pwm-estop" || name == "boot-pwm-commit-estop"));
#endif
    if (name == "boot-contact-loss") assert(!gate.arms);
    assert(!robotAxesBusy() && gate.trips && gate.state.inhibited && authority.releases == 1);
    checkPwmGuard();
    assert(!startMotionStartup(sessions) && !registerRobotPidHardware(h, gate));
    pollMotionStartup(true);
    assert(authority.claims == 1);
}
