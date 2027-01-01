// Synthetic fixtures only. No defined pin, limit or signal is a board recommendation.
#include "robot/RobotMotion.h"
#include "robot/RobotMotionBoard.h"
#if FASTBEE_ENABLE_PCNT && !FASTBEE_TEST_MOTION_STARTUP
#include "robot_motion_service_mocks/IsolatedMotion.h"
#endif
#include "robot/RobotAxes.h"
#include "core/AsyncExecTypes.h"
#include <esp_heap_caps.h>
#include <cassert>
#include <cstring>

using namespace FastBee::Robot;

static JsonDocument status() {
    JsonDocument doc;
    robotMotionStatus(doc.to<JsonObject>());
    return doc;
}

static const char* command(const char* action, uint64_t actor = 77, uint64_t id = 0, uint32_t seq = 0,
                           uint64_t* granted = nullptr, bool forged = false) {
    JsonDocument body, answer;
    body["action"] = action;
    if (forged) body["outputActor"] = 77;
    if (id) {
        body["generation"] = id;
        body["sequence"] = seq;
    }
    if (!std::strcmp(action, "drive")) {
        body["speedMps"] = 0.2;
        body["yawRadps"] = 0;
    }
    const auto* reason = robotMotionCommand(body.as<JsonObjectConst>(), answer.to<JsonObject>(), millis(), actor);
    assert(answer["accepted"].as<bool>() == !reason);
    if (reason) assert(!answer["generation"].as<uint64_t>() && answer["reason"] == reason);
    if (granted) *granted = answer["generation"].as<uint64_t>();
    return reason;
}

#if FASTBEE_ENABLE_PCNT
#include "core/PeripheralManager.h"
#include "core/CheckedAdc.h"
using namespace FastBee;

static auto& pm = PeripheralManager::getInstance();
static bool energized[4]{};
static unsigned writes = 0;
static int failOpen = -1, failRead = -1, failWrite = -1;
static int32_t counts[4]{};
static bool axesMatch = true;
static bool axisBusy = false, auxBusy = false;

// The production group, planner, leases, guard, motion controller, PID, counter
// math and driver state machines run unchanged. Replace the SDK endpoints only.
namespace FastBee {
ControlOutput::~ControlOutput() = default;
bool adcPinUnavailable(uint8_t pin) { return pm.adc == pin; }
namespace Robot {
bool robotAxesBusy() { return axisBusy; }
bool robotAuxBusy() { return auxBusy; }
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
static bool rosGranted = false, batteryOk = true;
bool robotBatteryMotionAllowed() { return batteryOk; }
bool robotRosActorCurrent(uint64_t actor) { return rosGranted && actor == ((uint64_t(1) << 32) | 7); }
#endif
const char* reviewRobotAxes(const RobotMotionBoard&) { return axesMatch ? nullptr : "AXIS_MOTOR_MISMATCH"; }
bool DriveMcpwmIdf::acquire(const DriveMotorConfig& cfg) {
    const auto& p = binding_;
    return cfg.bridge == p.bridge &&
        reservation_.acquire(p.owner, ResourceKind::MCPWM_OPERATOR, p.group, p.slot, p.first, p.second);
}
bool DriveMcpwmIdf::current() const { return reservation_.current(); }
bool DriveMcpwmIdf::disable() {
    assert(current());
    energized[binding_.owner - 10] = false;
    return true;
}
bool DriveMcpwmIdf::write(DriveFrame frame) {
    assert(current() && frame.second);
    const int i = int(binding_.owner) - 10;
    energized[i] = true;
    ++writes;
    return i != failWrite; // possible output before error
}
bool DriveMcpwmIdf::release() {
    if (!reservation_.held()) return true;
    assert(!energized[binding_.owner - 10]);
    quarantined_ = !reservation_.beginRelease() || !reservation_.finishRelease(true);
    return !quarantined_;
}
bool DrivePcntIdf::open(const DrivePcntConfig& c) {
    if (slot_ == failOpen) return false;
    counts[slot_] = 0;
    return reservation_.acquire(owner_, ResourceKind::PCNT_UNIT, slot_, 0, c.pinA, c.pinB);
}
bool DrivePcntIdf::read(uint32_t& raw) {
    assert(reservation_.current());
    raw = uint32_t(counts[slot_]);
    return slot_ != failRead;
}
bool DrivePcntIdf::close() {
    if (!reservation_.held()) return true;
    quarantined_ = !reservation_.beginRelease() || !reservation_.finishRelease(true);
    return !quarantined_;
}
} // namespace Robot
} // namespace FastBee

struct Authority final : RobotMotionAuthority {
#if FASTBEE_TEST_MOTION_STARTUP
    MotionPower* offered = nullptr;
    MotionPower* watchdog() override { return offered; }
#endif
    bool verified = true, permission = true, halted = true, session = true;
    bool emergency = false, restore = true, localReset = true, race = false;
    uint8_t reserved = 255;
    unsigned restored = 0;
    bool local = false, visible = false;
    RobotMotionRuleSample rule;
    static constexpr uint64_t sharedId = (uint64_t(1) << 32) | 7;
    RobotMotionSafety observe(const RobotMotionBoard&) const override {
        return {testMicros, 33, verified, permission, true, halted, emergency};
    }
    bool sessionActive(uint64_t actor) const override {
        return session && (actor == 77 || actor == 88 || actor == sharedId);
    }
    bool localActive(const OrdinaryControl::Actor& actor) const override {
        return local && actor.identity == sharedId &&
            (actor.source == OrdinaryControl::Source::Rule ||
             (actor.source == OrdinaryControl::Source::Screen && visible));
    }
    bool readLocalRule(RobotMotionRuleSample& sample) override {
        sample = rule;
        rule = {};
        return sample.stampUs != 0;
    }
#if FASTBEE_ENABLE_SCREEN_UI
    bool screenTarget(const RobotMotionContact& contact, float& speed, float& yaw) const override {
        speed = 0.2f;
        yaw = 0;
        return visible && !strcmp(contact.pageId, "drive") && !strcmp(contact.cardId, "hold");
    }
#endif
    bool dedicated(uint8_t pin) const override { return pin != reserved; }
    bool restoreIdle(uint8_t a, uint8_t b) override {
        assert(robotMotionPinClaimed(a) && robotMotionPinClaimed(b));
        ++restored;
        return restore;
    }
    void trip() override { emergency = true; }
    bool resetConfirmed(uint64_t actor) override {
        if (!localReset || actor != 77) return false;
        emergency = false;
        if (race) assert(!command("estop", 0));
        return true;
    }
} authority;

static RobotMotionBoard board;
static RobotConfig active;
static uint64_t generation = 0;

static void fixture(uint8_t count) {
    board.capacityProfile = FASTBEE_ROBOT_PROFILE;
    board.configRevision = active.revision = 11;
    board.peripheralVersion = 22;
    board.approval = 33;
    board.outputDeadlineUs = 20000;
    board.stoppingTimeUs = 100000;
    board.stoppingDistanceMm = 50;
    auto& c = board.motion;
    c.commandTimeoutUs = 35000;
    c.leaseTimeoutUs = 300000;
    c.maxSampleAgeUs = 10000;
    c.maxPermille = 800;
    c.stallTimeoutUs = 100000;
    c.stallTargetRpm = 20;
    c.movingRpm = 5;
    c.odometry = true;
    c.layout.count = count;
    c.layout.differential = true;
    c.layout.diameterM = 0.2f;
    c.layout.trackM = 0.4f;
    c.layout.maxSpeedMps = 1;
    c.layout.maxAccelMps2 = 100;
    auto& d = active.drive;
    std::strcpy(d.model, count == 2 ? "diff2" : "diff4");
    d.wheelCount = count;
    d.diameterMm = 200;
    d.trackMm = 400;
    d.maxSpeedMps = 1;
    constexpr uint8_t pins[] = {1, 2, 4, 5, 6, 7, 8, 9, 10, 38, 11, 12, 13, 14, 15, 16, 17, 18, 21, 47};
    for (uint8_t i = 0; i < count; ++i) {
        auto& m = c.layout.wheel[i];
        m.motorId = 10 + i;
        m.feedbackId = 20 + i;
        m.countsPerRev = 600;
        m.driveSign = m.feedbackSign = 1;
        m.maxRpm = 300;
        m.maxRpmPerSecond = 6000;
        m.maxMeasuredRpm = 400;
        m.gearRatio = 2;
        m.left = !(i % 2);
        c.pid[i] = {m.feedbackId, m.motorId, 200, MotionRpmUnit, MotionPeriodUs, 10000, 2, 0, 0, -800, 800, 0};
        auto& w = board.wheels[i];
        w.motor = {DriveBridge::Drv8835PhaseEnable, false, 100, 800, 5000, 500, 15000};
        auto& p = w.pwm;
        p.owner = m.motorId;
        p.group = i / 3;
        p.slot = i % 3;
        p.first = pins[5 * i];
        p.second = pins[5 * i + 1];
        p.gatePin = pins[5 * i + 2];
        p.bridge = w.motor.bridge;
        p.frequencyHz = 10000;
        std::snprintf(p.consumerId, sizeof(p.consumerId), "motor-%u", unsigned(i));
        std::snprintf(p.gateId, sizeof(p.gateId), "gate-%u", unsigned(i));
        std::snprintf(w.encoderId, sizeof(w.encoderId), "sensor-%u", unsigned(i));
        std::strcpy(d.wheels[i].motor, p.consumerId);
        std::strcpy(d.wheels[i].encoder, w.encoderId);
        w.counterSlot = i;
        w.counter = {DriveCountMode::QuadratureX4, pins[5 * i + 3], pins[5 * i + 4],
                     false, 100, 150, 2, 5000, 15000};
        auto& gate = pm.gates[i];
        gate.id = p.gateId;
        gate.enabled = true;
        gate.pinCount = 1;
        gate.pins[0] = p.gatePin;
        gate.type = PeripheralType::GPIO_DIGITAL_OUTPUT;
        gate.params.gpio.initialState = GPIOState::STATE_HIGH;
    }
}

static void start() {
    assert(!bindRobotMotionBoard(board, authority, active));
    assert(robotMotionBusy());
    pollRobotMotion(true);
    pollRobotMotion(true); // never a second worker
    assert(testTask);
}

static void run(const std::function<void(unsigned)>& frame) {
    start();
    testOnFrame = frame;
    testTask(nullptr);
    assert(!testTask);
}

static void idle() {
    for (bool activeOutput : energized) assert(!activeOutput);
}

static void clean() {
    idle();
    for (uint8_t pin = 0; pin < 64; ++pin) assert(!robotMotionPinClaimed(pin));
    for (uint8_t slot = 0; slot < RobotResourceLeases::capacity; ++slot)
        assert(RobotResourceLeases::instance().state(slot) == RobotResourceLeases::State::Free);
}

static void admission() {
    axisBusy = true;
    assert(bindRobotMotionBoard(board, authority, active));
    axisBusy = false;
    auxBusy = true;
    assert(bindRobotMotionBoard(board, authority, active));
    auxBusy = false;
    auto invalid = board;
    invalid.approval = 0;
    assert(bindRobotMotionBoard(invalid, authority, active));
    invalid = board;
    invalid.wheels[0].counter.pinA = invalid.wheels[1].pwm.first;
    assert(bindRobotMotionBoard(invalid, authority, active));
    invalid = board;
    invalid.wheels[0].pwm.first = 19;
    assert(bindRobotMotionBoard(invalid, authority, active));
    invalid = board;
    invalid.wheels[0].counter.mode = DriveCountMode::SingleX1;
    assert(bindRobotMotionBoard(invalid, authority, active));
    invalid = board;
    invalid.wheels[0].counter.pulsesPerRev = 10;
    assert(bindRobotMotionBoard(invalid, authority, active));
    auto changed = active;
    changed.revision++;
    assert(bindRobotMotionBoard(board, authority, changed));
    changed = active;
    changed.drive.wheels[0].reversed = true;
    assert(bindRobotMotionBoard(board, authority, changed));
    axesMatch = false;
    assert(bindRobotMotionBoard(board, authority, active));
    axesMatch = true;
    authority.verified = false;
    assert(bindRobotMotionBoard(board, authority, active));
    authority.verified = true;
    authority.permission = false;
    assert(bindRobotMotionBoard(board, authority, active));
    authority.permission = true;
    assert(!bindRobotMotionBoard(board, authority, active));
    authority.permission = false;
    pollRobotMotion(true);
    assert(!testTask && !robotMotionBusy());
    authority.permission = true;
    assert(!bindRobotMotionBoard(board, authority, active));
    pm.importing = true;
    pollRobotMotion(true);
    assert(!testTask && !robotMotionBusy());
    pm.importing = false;
    assert(!bindRobotMotionBoard(board, authority, active));
    testLargest = 2048;
    pollRobotMotion(true);
    assert(!testTask && !robotMotionBusy());
    testLargest = 96 * 1024;
    assert(!bindRobotMotionBoard(board, authority, active));
    testCreationFails = true;
    pollRobotMotion(true);
    assert(!testTask && !robotMotionBusy());
    clean();
}

static void rollback() {
    const auto fail = [](unsigned) { assert(false); };
    pm.ordinary = 1;
    run(fail);
    pm.ordinary = 255;
    pm.script = 38;
    run(fail);
    pm.script = 255;
    pm.adc = 5;
    run(fail);
    pm.adc = 255;
    authority.reserved = 7;
    run(fail);
    authority.reserved = 255;
    pm.reciprocal = false;
    run(fail);
    pm.reciprocal = true;
    pm.gates[0].params.gpio.invertLogic = true;
    run(fail);
    pm.gates[0].params.gpio.invertLogic = false;
    assert(authority.restored == 0);
    failOpen = 1;
    run(fail);
    assert(authority.restored == 3 && !writes && !robotMotionBusy());
    clean();
    failOpen = -1;
    run([](unsigned) { revokeRobotMotion(); });
    clean();
}

static void acquireAndDrive() {
    assert(status()["canAcquire"] == true);
    auxBusy = true;
    assert(command("acquire", 77));
    auxBusy = false;
    assert(command("acquire", 0));
    assert(command("acquire", 77, 0, 0, nullptr, true));
    assert(!command("acquire", 77, 0, 0, &generation) && generation > UINT32_MAX);
    assert(robotMotionAuxCurrent(77, generation));
    assert(!robotMotionAuthorizeAux(77, generation, 0));
    assert(!robotMotionAuthorizeAux(88, generation, 1));
    assert(!robotMotionAuthorizeAux(77, generation + 1, 1));
    assert(command("acquire", 88));
    assert(command("drive", 88, generation, 1));
    assert(command("drive", 77, generation + 1, 1));
    assert(!command("drive", 77, generation, 1));
    assert(!robotMotionAuthorizeAux(77, generation, 1));
    assert(command("drive", 77, generation, 1));
    assert(command("stop", 88, generation, 2));
    assert(status()["generation"].isNull()); // never disclose another session's grant
}

static void localScenario(const std::string& name) {
    RobotMotionRulePort rule;
    auto current = [](void*, const RobotMotionRuleSample& sample) {
        return sample.revision == 42 && sample.actor == 7;
    };
    auto sample = [&](bool begin, uint64_t revision = 42) {
        authority.rule = {7, revision, uint64_t(esp_timer_get_time()), 1, begin, 0.2f, 0};
        return rule.poll(nullptr, current);
    };
#if FASTBEE_ENABLE_SCREEN_UI
    const bool screen = name.find("touch") == 0;
    ScreenOutputIdentity::publish(1);
    RobotMotionTouchPort touch;
    RobotMotionContact button{1, 7, "drive", "hold", "按住驾驶", "robot.hold"};
    auto press = [&](bool begin) { return touch.pressed(button, esp_timer_get_time(), begin); };
    assert(!press(true));
#endif
    assert(!sample(true));
    assert(!authority.actorActive({OrdinaryControl::Source::Mqtt, Authority::sharedId}));
    run([&](unsigned frame) {
        if (frame == 0) return;
        if (frame == 1) {
            assert(!sample(true)); // board alone cannot authorize an input
            authority.local = true;
            assert(!sample(true, 43) && !sample(false));
            authority.session = false; // entirely local, without a Web session
#if FASTBEE_ENABLE_SCREEN_UI
            if (screen) {
                assert(!press(true)); // no reviewed visible control
                authority.visible = true;
                button.title = "普通按钮";
                assert(!press(true));
                button.title = "按住驾驶";
                button.controlRef = "rule.drive";
                assert(!press(true));
                button.controlRef = "robot.hold";
                button.pageId = "other";
                assert(!press(true));
                button.pageId = "drive";
                assert(!press(false) && press(true));
                assert(!sample(true)); // a rule with an identical numeric ID cannot take the lease
            } else
#endif
            assert(sample(true));
            assert(status()["owner"] == "local" && !writes && status()["targetActive"] == false);
            // Host esp_random returns this deterministic first generation.
            const uint64_t id = (uint64_t(1) << 32) | 0xf1234567U;
            authority.session = true;
            assert(command("drive", Authority::sharedId, id, 1));
            assert(command("stop", Authority::sharedId, id, 2));
            assert(command("release", Authority::sharedId, id, 3));
            assert(!robotMotionAuxCurrent(Authority::sharedId, id));
            assert(!robotMotionAuthorizeAux(Authority::sharedId, id, 4));
            authority.session = false;
        } else if (name == "rule-expired") {
            idle();
            if (frame == 5) {
                assert(!sample(false)); // no live second sample within commandTimeoutUs
                assert(status()["stopPending"] == true);
            } else if (frame == 6) {
                assert(status()["owner"] == "none" && !writes);
                revokeRobotMotion();
            }
        } else if (frame == 2) {
#if FASTBEE_ENABLE_SCREEN_UI
            if (screen) assert(press(false));
            else
#endif
            assert(sample(false));
            assert(status()["targetActive"] == true);
        } else if (frame == 4) {
            assert(writes == active.drive.wheelCount);
            if (name == "rule-epoch") RuleOutputIdentity::invalidate();
            else if (name == "rule-lost") authority.local = false;
#if FASTBEE_ENABLE_SCREEN_UI
            else if (name == "touch-layout") ScreenOutputIdentity::publish(2);
            else if (name == "touch-lost") authority.visible = false;
#endif
            else {
                pm.available = false;
#if FASTBEE_ENABLE_SCREEN_UI
                if (screen) touch.cancel();
                else
#endif
                assert(!rule.poll(nullptr, current)); // absence is not a repeated command
                assert(status()["stopPending"] == true);
                pm.available = true;
            }
        } else if (frame == 5) {
            idle();
            assert(status()["owner"] == "none");
            authority.local = authority.visible = true;
#if FASTBEE_ENABLE_SCREEN_UI
            if (screen) assert(!press(false));
            else
#endif
            assert(!sample(false)); // restored input needs a new edge
            revokeRobotMotion();
        }
    });
    clean();
}

static void calibrationScenario() {
    JsonDocument request, answer;
    assert(!deserializeJson(request, R"({"action":"estimateGeometry","revision":11,"straight":[[1,1],[-1,-1],[2,2],[-2,-2]],"turns":[[1,1],[-1,-1],[2,2],[-2,-2]]})"));
    const auto preview = [&](uint64_t actor) {
        const auto* error = robotMotionCommand(request.as<JsonObjectConst>(), answer.to<JsonObject>(), millis(), actor);
        assert(answer["accepted"].as<bool>() == !error && answer["generation"].isNull());
        if (error) assert(answer["preview"].isNull() && answer["suggestedTrackMm"].isNull());
        return error;
    };
    run([&](unsigned frame) {
        assert(frame <= 5);
        idle();
        if (frame == 1) assert(preview(77)); // no complete pose yet
        if (frame != 5) return;
#if FASTBEE_ENABLE_MICRO_ROS_ODOMETRY
        MotionOdomFrame missing;
        assert(!readMotionOdometry(missing)); // no reviewed frame / variance data
#endif
        assert(preview(0) && preview(99));
        request["revision"] = 10;
        assert(preview(77));
        request["revision"] = 11;
        assert(!preview(77));
        assert(answer["preview"] == true && answer["revision"] == 11);
        assert(answer["suggestedDiameterMm"] == 200 && answer["suggestedTrackMm"] == 400);
        assert(!writes && status()["canAcquire"] == true);
        assert(!command("acquire", 77, 0, 0, &generation));
        assert(preview(77) && robotMotionAuxCurrent(77, generation));
        assert(!writes);
        revokeRobotMotion();
    });
    clean();
}

#if FASTBEE_TEST_MOTION_STARTUP
#include "robot_motion_startup_chassis.h"
#endif

static void scenario(const std::string& name) {
    fixture(name == "four" || name == "boot-four" ? 4 : 2);
#if FASTBEE_TEST_MOTION_STARTUP
    if (name.find("boot") == 0) return chassisStartup(name);
#endif
    if (name == "calibration") return calibrationScenario();
#if FASTBEE_ENABLE_MICRO_ROS_ODOMETRY
    auto& ref = board.odomReference;
    std::strcpy(ref.frame, "odom");
    std::strcpy(ref.childFrame, "base_link");
    for (unsigned i = 0; i < 6; ++i) ref.twistVariance[i] = ref.poseVariance[i] = float(i + 1);
#endif
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
    if (name.find("ros-") == 0) {
        const auto actor = Authority::sharedId;
        run([&](unsigned frame) {
            if (frame == 1) {
                const auto now = esp_timer_get_time();
                assert(!robotRosAcquire(actor, now, generation));
                rosGranted = true;
                batteryOk = false;
                assert(status()["canAcquire"] == false && !robotRosAcquire(actor, now, generation));
                batteryOk = true;
                assert(robotRosAcquire(actor, now, generation));
                assert(status()["owner"] == "ros" && !writes && !status()["targetActive"].as<bool>());
                assert(!robotMotionAuxCurrent(actor, generation));
                assert(command("drive", actor, generation, 1) && command("release", actor, generation, 1));
                assert(robotRosLeaseOwned(actor, generation) && !robotRosLeaseOwned(actor, generation + 1));
                assert(robotRosMotionCurrent(actor, generation, 1));
                assert(!robotRosMotionCurrent(actor, generation, 1));
                assert(!robotRosDrive(actor, generation, 2, now - 110000, 0.2f, 0));
                assert(!robotRosDrive(actor, generation, 2, now, 0.95f, 1));
                batteryOk = false;
                assert(!robotRosMotionCurrent(actor, generation, 2));
                assert(!robotRosDrive(actor, generation, 2, now, 0.2f, 0));
                batteryOk = true;
            } else if (frame == 2) {
                assert(robotRosDrive(actor, generation, 2, esp_timer_get_time(), 0.2f, 0));
                assert(!robotRosDrive(actor, generation, 2, esp_timer_get_time(), 0.2f, 0));
            } else if (frame == 4) {
                assert(writes == active.drive.wheelCount);
                if (name == "ros-lost") rosGranted = false;
                else if (name == "ros-release") {
                    pm.available = false;
                    releaseRobotRosMotion(actor, generation);
                    assert(!robotRosLeaseOwned(actor, generation));
                    pm.available = true;
                } else {
                    assert(robotRosDrive(actor, generation, 3, esp_timer_get_time(), 0, 0));
                    assert(status()["targetActive"] == false);
                    releaseRobotRosMotion(actor, generation);
                }
            } else if (frame == 5) {
                idle();
                assert(status()["owner"] == "none" && !robotRosLeaseOwned(actor, generation));
                rosGranted = true;
                assert(!robotRosDrive(actor, generation, 5, esp_timer_get_time(), 0.2f, 0));
                revokeRobotMotion();
            }
        });
        clean();
        return;
    }
#endif
    if (name.find("rule") == 0 || name.find("touch") == 0) return localScenario(name);
    if (name == "distance") board.stoppingDistanceMm = 1;
    if (name == "stopping") board.stoppingTimeUs = 25000;
    if (name == "admission") return admission();
    if (name == "rollback") return rollback();
    run([&](unsigned frame) {
        if (frame == 0) {
            assert(pm.checkPinConflict(1) && pm.checkPinConflict(38) && !pm.managedPinAvailableForAdc(5));
            assert(!robotMotionPinClaimed(4)); // external gate belongs to ControlOutput
            assert(command("acquire") && status()["feedbackValid"] == false);
        } else if (frame == 1) {
            acquireAndDrive();
        } else if (frame == 2) {
            idle(); // independently enforced dead time on every motor
            if (name == "quarantine") {
                failWrite = 1;
                authority.restore = false;
            }
        } else if (frame == 3) {
            assert(writes == active.drive.wheelCount && status()["targetActive"] == true);
            if (name == "session") authority.session = false;
            else if (name == "revision") ++pm.version;
            else if (name == "approval") authority.permission = false;
            else if (name == "feedback") failRead = 1;
            else if (name == "signals") {
                // The command at frame 1 expires after 35 ms, before the
                // first five-frame pose. Send a fresh owner command while
                // the gate is still armed. The deadline case never renews.
                assert(!command("drive", 77, generation, 2));
                counts[0] = counts[1] = 1;
            }
            else if (name == "contention") pm.available = false;
            else if (name == "emergency") {
                assert(!command("estop", 0) && authority.emergency);
                assert(command("reset"));
            } else if (name == "deadline") {
                assert(robotMotionAuthorizeAux(77, generation, 2));
                assert(!robotMotionAuthorizeAux(77, generation, 2));
                assert(command("drive", 77, generation, 2));
            } else {
                pm.available = false;
                assert(!command("stop", 77, generation, 2)); // independent of PM
                pm.available = true;
                assert(!robotMotionAuxCurrent(77, generation));
                assert(command("drive", 77, generation, 3));
                authority.halted = false;
                if (name == "distance") counts[1] = 3;
            }
        } else if (name == "signals") {
            if (frame == 4) {
                const auto data = status();
                assert(data["speedMps"].as<float>() > 0 && data["yawRadps"] == 0);
                assert(data["wheelRpm"].size() == 2 && data["wheelRpm"][0].as<float>() > 0);
            } else if (frame == 5) {
                const auto data = status();
                assert(data["targetActive"] == true && data["appliedSequence"] == 2);
                assert(data["odometry"]["xM"].as<double>() > 0 && data["distanceM"].as<double>() > 0);
                assert(data["odometry"]["signedDistanceM"].as<double>() > 0 && data["odometry"]["turnRad"] == 0);
#if FASTBEE_ENABLE_MICRO_ROS_ODOMETRY
                MotionOdomFrame snapshot;
                assert(readMotionOdometry(snapshot));
                assert(snapshot.bindingUs && snapshot.bindingUs < snapshot.sampledUs && snapshot.sampledUs <= testMicros);
                assert(data["odometry"]["stampUs"] == uint32_t(snapshot.sampledUs));
                assert(data["odometry"]["xM"] == snapshot.pose.xM && snapshot.pose.speedMps > 0);
                assert(snapshot.reference.twistVariance[5] == 6);
#endif
                revokeRobotMotion();
#if FASTBEE_ENABLE_MICRO_ROS_ODOMETRY
                assert(!readMotionOdometry(snapshot));
#endif
            }
        } else if (name == "stopping" || name == "distance") {
            idle();
            if (frame == (name == "distance" ? 4U : 7U)) {
                assert(authority.emergency && status()["estop"] == true);
                assert(command("acquire"));
                revokeRobotMotion();
            }
        } else if (name == "deadline") {
            if (frame == 6) {
                idle();
                // This fixture still reports an armed device at the command
                // deadline. Loss of the physical receipt dominates timeout.
                assert(status()["motionReason"] == "MOTION_INTERLOCK");
                assert(status()["canAcquire"] == false && status()["owner"] == "none");
                revokeRobotMotion();
            }
        } else if (name == "session") {
            idle();
            assert(status()["owner"] == "none");
            authority.session = true;
            assert(command("drive", 77, generation, 2));
            revokeRobotMotion();
        } else if (name == "emergency") {
            idle();
            if (frame == 4) {
                assert(status()["estop"] == true && command("acquire"));
                authority.race = true;
                assert(command("reset") && authority.emergency);
                authority.race = false;
            } else if (frame == 6) {
                assert(!command("reset") && !authority.emergency);
                assert(status()["owner"] == "none" && command("drive", 77, generation, 2));
                revokeRobotMotion();
            }
        } else if (frame == 4) {
            idle();
            assert(status()["stoppedConfirmed"] == false && command("drive", 77, generation, 3));
            assert(!command("release", 77, generation, 4));
            assert(!robotMotionAuthorizeAux(77, generation, 5));
            authority.halted = true;
        } else if (frame == 6) {
            idle();
            const uint64_t old = generation;
            assert(!command("acquire", 88, 0, 0, &generation) && generation > old);
            assert(command("release", 77, old, 5));
            assert(!command("release", 88, generation, 1));
            pollRobotMotion(false);
        }
    });
    if (name == "contention" || name == "quarantine") {
        if (name == "quarantine") {
            assert(writes == 2);
            idle(); // partial group write stopped every output
        }
        assert(robotMotionBusy() && authority.emergency && robotMotionPinClaimed(1));
        assert(status()["motionReason"] == "MOTION_CLEANUP_PENDING");
        assert(bindRobotMotionBoard(board, authority, active));
        return;
    }
    clean();
    if (name == "feedback" || name == "revision" || name == "approval" || name == "deadline" ||
        name == "distance" || name == "stopping") {
        assert(authority.emergency && status()["feedbackValid"] == false && status()["speedMps"].isNull());
        assert(command("drive", 77, generation, 2));
        return;
    }
    assert(!robotMotionBusy());
    if (name == "lifecycle") {
        const uint64_t old = generation;
        run([&](unsigned frame) {
            if (frame == 1) {
                assert(!command("acquire", 77, 0, 0, &generation) && generation > old);
                assert(command("drive", 77, old, 9));
                revokeRobotMotion();
            }
        });
        clean();
    }
}
#endif

int main(int argc, char** argv) {
    assert(argc == 2);
    if (!std::strcmp(argv[1], "unavailable")) {
        assert(!robotMotionAuxCurrent(77, 1) && !robotMotionAuthorizeAux(77, 1, 1));
        pollRobotMotion(true);
        assert(!testTask && !robotMotionBusy());
        assert(status()["feedbackValid"] == false && status()["canAcquire"] == false);
        assert(status()["speedMps"].isNull() && command("acquire") && command("estop", 0));
        assert(command("drive", 77, 1, 1));
        return 0;
    }
#if FASTBEE_ENABLE_PCNT
    scenario(argv[1]);
#else
    assert(false);
#endif
}
