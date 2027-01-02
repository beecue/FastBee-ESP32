// Included in the real chassis worker fixture. The mutually exclusive PID
// branch must not be reached by a chassis registration.
#include "PowerFixture.h"
#include "RobotMotionHardware.h"

static MotionChassisHardware chassisInstallation;
static TestGate chassisGate(33);
namespace FastBee::Robot {
const char* loadRobotConfig(RobotConfig& saved) {
    saved = active;
    return nullptr;
}
const char* bindRobotAxis(const RobotAxisBoard&, RobotAxisAuthority&) {
    assert(false);
    return "AXIS_BUSY";
}
void revokeRobotAxes() { assert(false); }
bool robotAuxOwnsAxis(const RobotAxisBoard&, const RobotAxisAuthority&) { return false; }
bool reviewJogAxes(const RobotAxisBoard* const*, uint8_t) { assert(false); return false; }
bool robotAuxCleanupPending() { return false; }
bool emergencyRobotAux() { assert(false); return false; }
bool resetManagedRobotJog(RobotAuxInterlock&) { assert(false); return false; }
struct MotionJogReview;
bool canArmMotionJog(const MotionJogReview&, uint64_t, uint64_t, uint64_t, uint64_t) {
    assert(false);
    return false;
}
const char* bindManagedRobotAux(const RobotAuxHardware&, const RobotConfig&, AuthManager&, RobotAuxInterlock&) {
    assert(false);
    return "AUX_ALREADY_BOUND";
}
}  // namespace FastBee::Robot

static void chassisStartup(const std::string& name) {
    auto& h = chassisInstallation;
    h.board = &board;
    h.authority = &authority;
    h.interlockId = 42;
    testMeasurements(h.stopped, board.approval, board.configRevision, board.motion.commandTimeoutUs);
    h.diameterM = board.motion.layout.diameterM;
    h.trackM = board.motion.layout.trackM;
    h.distanceToleranceM = 0.02;
    h.turnToleranceRad = 0.03;
    testTrace(h.geometryTrace, h.stopped, 'd');
    for (unsigned i = 0; i < 4; ++i) {
        const double sign = i % 2 ? -1 : 1;
        h.straight[i] = {sign * 1.01, sign};
        h.turns[i] = {sign * 3.12, sign * 3.14};
        h.wheel[i] = {20 + i, 10 + i, {-300, 0, 300}, {-299, 0, 301}, 2, 3, 5, 20000, 30000};
        testTrace(h.wheel[i].trace, h.stopped, 'c');
    }
    if (name == "boot-stop") stopTrials[1].distanceMm = 51;
    if (name == "boot-stop-missing") --h.stopped.trialCount;
    if (name == "boot-wheel") h.wheel[1].sourceId = 20;
    if (name == "boot-wheel-source") h.wheel[1].trace.scopeSha256[0] = 'd';
    if (name == "boot-geometry-source") std::strcpy(h.geometryTrace.sourceSha256, h.stopped.sourceSha256);
    if (name == "boot-diameter") h.diameterM += 0.1f;
    if (name == "boot-turn") h.turns[3].reference = 3.14;
    if (name == "boot-distance") h.straight[2].measured = 1.03;
    if (name == "boot-revision") ++active.revision;
    AuthManager auth;
    auto& gate = chassisGate;
    if (name == "boot") {
        MotionPower cutoff(gate, gate.state.id, board.approval, board.motion.maxSampleAgeUs, board.outputDeadlineUs);
        auto& v = gate.state;
        assert(!cutoff.resetEdge());
        // The fixture clock advances on every esp_timer_get_time() read.
        // A reset receipt must return the original edge, never poll time.
        const uint64_t edge = testMicros;
        v.localResetUs = edge;
        assert(!cutoff.resetEdge());
        v.localResetConfirmed = true;
        assert(cutoff.resetEdge() == edge);
        assert(testMicros > edge);
        v.idleSignalConfirmed = false;
        assert(!cutoff.resetEdge());
        v.idleSignalConfirmed = true;
        v.localResetUs = testMicros + 1; // newer than the independent gate sample
        assert(!cutoff.resetEdge());
        v.localResetUs = testMicros - board.motion.maxSampleAgeUs;
        assert(!cutoff.resetEdge());
        v.localResetUs = 0;
        v.localResetConfirmed = false;
    }
    const auto expectBlocked = [&] {
        const char* error = bindRobotMotionBoard(board, authority, active);
        assert(error && !std::strcmp(error, "MOTION_STARTUP_REQUIRED"));
        MotionService::Group direct(board, authority);
        error = direct.open();
        assert(error && !std::strcmp(error, "MOTION_STARTUP_REQUIRED"));
        assert(!direct.healthy() && direct.close());
        assert(!robotMotionBusy() && !gate.arms && !testTask && !writes);
        clean();
    };
    if (name == "boot-direct" || name == "boot-forged") {
        MotionPower own(gate, gate.state.id, board.approval, board.motion.maxSampleAgeUs, board.outputDeadlineUs);
        if (name == "boot-forged") authority.offered = &own;
        assert(own.current());
        expectBlocked();
        return;
    }
    if (name == "boot-unprovisioned") {
        assert(!startMotionStartup(auth));
        pollMotionStartup(true);
        assertNoInstallation();
        assert(!registerRobotChassisHardware(h, gate));
        assert(!robotMotionBusy() && !gate.arms && !testTask);
        return;
    }
    assert(registerRobotChassisHardware(h, gate));
    if (name == "boot-duplicate") {
        assert(!registerRobotChassisHardware(h, gate));
        assert(!startMotionStartup(auth));
        pollMotionStartup(true);
        const auto receipt = startupStatus();
        assert(receipt["motionStartup"]["reason"] == "MOTION_BOARD_CONFLICT");
        assert(receipt["motionStartup"]["boardRegistered"] == false);
        assert(!robotMotionBusy() && !gate.arms && !testTask);
        return;
    }
    assert(startMotionStartup(auth) && !testTask && !gate.arms && !writes);
    if (name == "boot-pending") expectBlocked();
    assert(!registerRobotChassisHardware(h, gate));
    pollMotionStartup(true);
    pollMotionStartup(true);
    const auto receipt = startupStatus();
    const auto review = receipt["motionStartup"];
    assert(review["profile"] == "chassis" && review["pending"] == false);
    assert(review["boardRegistered"] == true);
    if (name == "boot-stop" || name == "boot-stop-missing" || name == "boot-wheel" || name == "boot-diameter" ||
        name == "boot-wheel-source" || name == "boot-geometry-source" ||
        name == "boot-turn" || name == "boot-distance" || name == "boot-revision") {
        assert(review["reason"].is<const char*>() && !robotMotionBusy() && !gate.arms);
        assert(review["reviewAccepted"] == false && review["interlockObserved"] == false);
        assert(review["calibrationReviewed"] == (name == "boot-revision"));
        expectBlocked();
        return;
    }
    assert(review["reviewAccepted"] == true && robotMotionBusy() && !testTask && !gate.arms);
    assert(review["calibrationReviewed"] == true && review["interlockObserved"] == true);
    gate.wrongGrant = name == "boot-wrong-grant";
    pollRobotMotion(true);
    assert(testTask);
    testOnFrame = [&](unsigned frame) {
        assert(frame <= 4);
        if (frame == 1) {
            assert(!gate.arms && !writes && command("acquire", 88));
            acquireAndDrive();
        } else if (frame == 2 && gate.wrongGrant) {
            assert(gate.arms && gate.trips && !writes);
            revokeRobotMotion();
        } else if (frame == 3) {
            assert(writes == active.drive.wheelCount && gate.arms >= 2 && gate.state.armed);
            assert(gate.state.owner.actor.identity == 77 && gate.state.owner.generation == generation);
            if (name == "boot-expired") gate.state.watchdogHealthy = false;
            else if (name == "boot-session") auth.active = false;
            else {
                gate.stuck = name == "boot-cutoff";
                if (name == "boot-shutdown") shutdownMotionStartup();
                else revokeRobotMotion();
                assert(gate.trips);
            }
        } else if (frame == 4) {
            assert(writes == active.drive.wheelCount && gate.state.inhibited);
            revokeRobotMotion();
        }
    };
    testTask(nullptr);
    if (gate.stuck) {
        assert(robotMotionCleanupPending() && gate.trips);
        return;
    }
    assert(!robotMotionCleanupPending() && gate.stops && gate.state.inhibited);
    clean();
    shutdownMotionStartup();
    assert(!startMotionStartup(auth));
    pollMotionStartup(true);
    assert(!testTask && !robotMotionCleanupPending());
}
