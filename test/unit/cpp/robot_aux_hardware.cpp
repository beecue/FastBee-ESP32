// Synthetic profiles only. This harness never opens a network or a peripheral.
#include "robot/RobotAuxHardware.h"
#include "robot/RobotAuxYahboom.h"
#include "robot/RobotAxisRuntime.h"
#include "robot/RobotMotion.h"
#include "core/PeripheralManager.h"
#include "core/BoardProfile.h"
#include "security/AuthManager.h"
#include <WiFi.h>
#include <esp_timer.h>
#include <cassert>
#include <cstring>
#include <string>

using namespace FastBee;
using namespace FastBee::Robot;
static auto& pm = PeripheralManager::getInstance();
static AuthManager sessions;
static RobotConfig config;
static RobotAuxHardware hardware;
static bool driving, otherAxis;
static uint64_t generation;

namespace FastBee {
const BoardProfile& getCompiledBoardProfile() {
    static BoardProfile profile{BoardProfileId::ESP32_S3_GENERIC};
    return profile;
}
namespace Robot {
bool robotMotionBusy() { return driving; }
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
bool robotRosMotionCurrent(uint64_t actor, uint64_t id, uint32_t seq) {
    static uint32_t last = 0;
    if (!driving || actor != 7 || id != 42 || (seq && seq <= last)) return false;
    if (seq) last = seq;
    return true;
}
#endif
bool robotMotionAuxCurrent(uint64_t actor, uint64_t id) { return driving && actor == 7 && id == 42; }
bool robotMotionAuthorizeAux(uint64_t actor, uint64_t id, uint32_t seq) {
    return seq && robotMotionAuxCurrent(actor, id);
}

#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
static const RobotAxisBoard* held = nullptr;
static unsigned pulses = 0;
struct Axis final : RobotAxisAuthority {
    RobotAxisSafety observe(const RobotAxisBoard&) const override { return {}; }
    bool claim(const RobotAxisBoard&) override { return false; }
    bool current(const RobotAxisBoard&) const override { return false; }
    void trip() override {}
    bool release(const RobotAxisBoard&) override { return false; }
    bool physicalResetConfirmed(const RobotAxisBoard&) const override { return false; }
};
static Axis owner;
static struct Outputs final : DriveOutputs {
    bool current() const override { return false; }
    bool acquire(const DriveMotorConfig&) override { return false; }
    bool disable() override { return false; }
    bool write(DriveFrame) override { return false; }
    bool release() override { return false; }
} outputs[2];
static struct Counter final : DriveCounterBackend {
    bool open(const DrivePcntConfig&) override { return false; }
    bool read(uint32_t&) override { return false; }
    bool close() override { return false; }
} counters[2];
const char* bindRobotAxis(const RobotAxisBoard& b, RobotAxisAuthority& authority) {
    assert(!held && !otherAxis && !driving && &authority == &owner);
    assert(b.kind == RobotAxisKind::Speed && b.permit.actor.identity == 7 && b.permit.generation);
    assert(!std::strcmp(b.output, "m1") && !std::strcmp(b.source, "e1"));
    assert(robotAuxOwnsAxis(b, authority));
    Axis stranger;
    auto copy = b;
    assert(!robotAuxOwnsAxis(copy, authority) && !robotAuxOwnsAxis(b, stranger));
    held = &b;
    return nullptr;
}
const char* submitRobotAxisTarget(const RobotAxisBoard& b, RobotAxisAuthority& authority,
                                  uint64_t seq, uint64_t stamp, float value) {
    assert(held == &b && &authority == &owner && robotAuxOwnsAxis(b, authority));
    assert(seq == ++pulses && stamp && value == -2.0f && b.permit.generation == generation);
    return nullptr;
}
bool robotAxisBindingCurrent(uint32_t revision, uint64_t approval) {
    return held && held->revision == revision && held->approval == approval;
}
void revokeRobotAxes() {
    assert(held && !robotAuxOwnsAxis(*held, owner));
    held = nullptr;
}
bool robotAxesBusy() { return held || otherAxis; }
#else
bool robotAxesBusy() { return otherAxis; }
#endif
}  // namespace Robot
}  // namespace FastBee

static struct Safety final : RobotAuxInterlock {
    bool verified = true, allowed = true, stale = false, healthy = true;
    bool stopped = true, off = true, refuseArm = false, cancel = false, reset = false;
    uint64_t module = 99, approval = 18, deadline = 0;
    unsigned trips = 0;
    bool streamVerified = false, stuck = false;
    uint8_t station = 50;
    RobotAuxVideo camera = RobotAuxVideo::Jpeg;
    uint32_t cameraAgeUs = 0;
    RobotAuxCameraFirmware firmware{};
    bool corsVerified = false;
    RobotAuxGateFeedback feedback{24, 0, 0, 0, RobotAuxUse::Video, true, false, true, true};
    std::string fault;
    RobotAuxObservation observe(const RobotAuxHardware&, RobotAuxUse) const override {
        RobotAuxObservation s{stale ? 1ULL : testMicros, 10, 1, module, approval, verified, allowed,
                              healthy, off, stopped, feedback, streamVerified, {192, 168, 20, station},
                              camera, testMicros - cameraAgeUs, firmware, corsVerified};
        s.gate.stampUs = testMicros;
        if (fault == "staleOff" && off) s.gate.stampUs -= 5000;
        if (feedback.armed) {
            if (fault == "missing") s.gate.valid = false;
            if (fault == "wrongOwner") ++s.gate.actor;
            if (fault == "wrongChannel") ++s.gate.interlockId;
            if (fault == "wrongGeneration") ++s.gate.generation;
            if (fault == "wrongKind") s.gate.use = RobotAuxUse::Video;
            if (fault == "lateExpiry") ++s.gate.deadlineUs;
            if (fault == "staleArm") s.gate.stampUs -= 100;
            if (fault == "noWatchdog") s.gate.watchdogHealthy = false;
            if (fault == "emergency") s.gate.emergencyReleased = false;
            if (fault == "afterPan" && pm.writes) s.gate.valid = false;
            if (fault == "stillOff") s.inhibited = true;
        }
        return s;
    }
    bool arm(RobotAuxUse kind, uint64_t actor, uint64_t id, uint64_t until) override {
        assert(actor == 7 && id == (kind == RobotAuxUse::Jog ? generation : 42));
        assert(until > testMicros);
        if (refuseArm) return false;
        off = false;
        deadline = until;
        feedback = {24, actor, id, until, kind, true, true, true, true};
        if (cancel) revokeRobotAux();
        return true;
    }
    void trip() override {
        ++trips;
        off = true;
        if (!stuck) feedback.armed = false;
    }
    bool confirmJogReset() override { return reset; }
} safety;

static void setup() {
    testMicros = 2000000;
    hardware.controller = RobotAuxController::ReviewedS3;
    hardware.interlockId = 24;
    hardware.capacityProfile = FASTBEE_ROBOT_PROFILE;
    hardware.peripheralVersion = pm.version;
    hardware.approval = 10;
    hardware.maxSafetyAgeUs = 100000;
    auto& b = hardware.board;
    b.revision = config.revision = 1;
    b.pan = {-30, 0, 40};
    b.tilt = {-10, 5, 25};
    hardware.pan = {"pan", 90, 1};
    hardware.tilt = {"tilt", 90, -1};
    b.gimbalMs = 300;
    b.beepMs = 100;
    hardware.hornOn = 0;
    std::strcpy(hardware.hornId, "horn");
    for (unsigned i = 0; i < 3; ++i) {
        auto& p = pm.peripherals[i];
        p.id = i == 0 ? "pan" : i == 1 ? "tilt" : "horn";
        pm.runtime[i].status = PeripheralStatus::PERIPHERAL_INITIALIZED;
        p.enabled = true;
        p.pinCount = 1;
        p.pins[0] = uint8_t(i + 1);
        if (i == 2) {
            p.type = PeripheralType::GPIO_DIGITAL_OUTPUT;
            p.params.gpio.initialState = GPIOState::STATE_HIGH;
        } else {
            p.type = PeripheralType::PWM_SERVO;
            initializeServoDefaults(p);
            p.params.servo.releaseAfterMove = true;
            p.params.servo.pwmChannel = i;
        }
    }
    b.cameraIp[0] = 192;
    b.cameraIp[1] = 168;
    b.cameraIp[2] = 20;
    b.cameraIp[3] = 50;
    b.cameraPort = 8080;
    hardware.videoModule = 99;
    std::strcpy(b.jpegPath, "/frame.jpg");
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    static RobotAxisBoard axes[2]{};
    hardware.axisAuthority = &owner;
    b.wheelCount = config.drive.wheelCount = 2;
    b.jogLeaseMs = 2000;
    b.jogPulseMs = 160;
    b.jogMilliRpm = 2000;
    std::strcpy(config.drive.model, "diff2");
    for (int i = 0; i < 2; ++i) {
        auto& axis = axes[i];
        axis.outputs = &outputs[i];
        axis.counterBackend = &counters[i];
        axis.motorSlot = axis.counterSlot = i;
        axis.kind = RobotAxisKind::Speed;
        axis.capacityProfile = 2;
        axis.peripheralVersion = pm.version;
        axis.revision = 3;
        axis.commandTimeoutUs = 150000;
        axis.outputDeadlineUs = 120000;
        axis.leaseTimeoutUs = 2000000;
        axis.speed.layout.count = 1;
        axis.speed.layout.wheel[0].driveSign = 1;
        axis.speed.layout.wheel[0].maxRpm = 5;
        std::strcpy(axis.source, i ? "e1" : "e0");
        std::strcpy(axis.output, i ? "m1" : "m0");
        std::strcpy(config.drive.wheels[i].motor, axis.output);
        std::strcpy(config.drive.wheels[i].encoder, axis.source);
        hardware.wheels[i] = &axis;
    }
#endif
}

static bool bindProfile() { return !bindManagedRobotAux(hardware, config, sessions, safety); }
static JsonDocument status() {
    JsonDocument d;
    robotAuxStatus(d.to<JsonObject>());
    return d;
}
static bool send(const std::string& name, uint32_t seq = 1, int tiltDeg = 25) {
    JsonDocument body, reply;
    body["action"] = name;
    if (name == "jogAcquire") body["wheel"] = 1;
    else {
        body["generation"] = name == "jog" || name == "jogStop" ? generation : 42;
        body["sequence"] = seq;
    }
    if (name == "jog") body["direction"] = -1;
    if (name == "gimbal") {
        body["panDeg"] = -30;
        body["tiltDeg"] = tiltDeg;
    }
    const auto* error = robotAuxCommand(body.as<JsonObjectConst>(), reply.to<JsonObject>(), millis(), 7);
    assert(reply["accepted"].as<bool>() == !error);
    if (!error && name == "jogAcquire") generation = reply["generation"].as<uint64_t>();
    return !error;
}
static void advance(uint32_t ms) {
    testMicros += uint64_t(ms) * 1000;
    pollRobotAux(true);
}

int main(int argc, char** argv) {
    assert(argc == 2);
    setup();
    const std::string which = argv[1];
    if (which == "wiredCamera") {
        using Ref = Yahboom::FourMotorReference;
        static_assert(Ref::cameraSignal(35) && Ref::cameraSignal(36));
        static_assert(Ref::conflictsWithWiring(Ref::activeBuzzer) && Ref::conflictsWithWiring(36));
        static_assert(Ref::conflictsWithWiring(Ref::motors[3].encoderA));
        assert(!std::strcmp(Ref::photographedPcb, "YB-EET01-V2.0"));
        assert(!std::strcmp(Ref::cameraHeader[2], "IO36") && !std::strcmp(Ref::cameraHeader[3], "IO35"));
        assert(!std::strcmp(Yahboom::CameraReference::setupHeader[2], "TX") &&
               !std::strcmp(Yahboom::CameraReference::setupHeader[3], "RX"));
        for (int i = 0; i < 6; ++i) assert(Ref::upperRow[i] == Ref::lowerRow[5-i]);
        // A synthetic managed link. No pin direction inherited from a photo.
        std::strcpy(hardware.cameraUartId, "camera");
        assert(!bindProfile()); // unsupported still-image profile
        const uint8_t peer[] = {192, 168, 20, 50};
        Yahboom::setReviewedStream(hardware.board, peer);
        hardware.cameraFirmware = {71, {2, 0, 1}};
        assert(!bindProfile()); // missing instance
        auto& link = pm.peripherals[3];
        link.id = "camera";
        link.enabled = true;
        link.type = PeripheralType::UART;
        link.pinCount = 2;
        initializeUartDefaults(link);
        link.pins[0] = 10;
        for (uint8_t other : {1, 2, 3, 10, 255}) {
            link.pins[1] = other;
            assert(!bindProfile()); // both servos, horn, duplicate and unused
        }
        link.pins[1] = 11;
        assert(bindProfile());
        pollRobotAux(true);
        safety.camera = RobotAuxVideo::YahboomStream;
        safety.streamVerified = true;
        safety.firmware = {71, {2, 0, 1}};
        safety.corsVerified = true;
        auto visible = [] { return status()["aux"]["video"]["path"] == "/stream"; };
        pm.uart.status = PeripheralStatus::PERIPHERAL_RUNNING;
        pm.uart.state.comm.isConnected = false;
        assert(!visible() && status()["aux"]["beepMs"] == 100);
        pm.uart.state.comm.isConnected = true;
        assert(visible());
        ++safety.firmware.version[2];
        assert(!visible() && status()["aux"]["beepMs"] == 100);
        --safety.firmware.version[2];
        assert(visible());
        pm.uart.memorySuspended = true;
        assert(!visible() && !status()["aux"]["gimbal"].isNull());
        pm.uart.memorySuspended = false;
        pm.uart.memoryCleanupPending = true;
        assert(!visible());
        pm.uart.memoryCleanupPending = false;
        link.pins[0] = 3;
        assert(!visible() && status()["aux"]["beepMs"].isNull() && !pm.writes && !safety.trips);
        return 0;
    }
    if (which == "ptz") {
        using Ref = Yahboom::FourMotorReference;
        static_assert(Ref::s1Command.centerDeg == 0 && Ref::s2Command.centerDeg == 0);
        static_assert(Ref::s2BootDeg == -60 && Ref::s2BootDeg != Ref::s2Command.centerDeg);
        static_assert(Ref::s2Command.maxDeg == 20 && Ref::pulseUs(20) == 1722);
        static_assert(Ref::pulseUs(91) == 0 && Ref::pulseUs(-91) == 0);
        // Synthetic narrow installation on an admitted S3, never the N4R2.
        hardware.pan.port = RobotAuxServoPort::YahboomS1;
        assert(!bindProfile());
        hardware.tilt.port = RobotAuxServoPort::YahboomS1;
        assert(!bindProfile());
        hardware.pan.port = RobotAuxServoPort::YahboomS2;
        assert(!bindProfile());
        hardware.pan.port = RobotAuxServoPort::YahboomS1;
        hardware.tilt.port = RobotAuxServoPort::YahboomS2;
        auto& range = hardware.board.tilt;
        auto& servo = pm.peripherals[1].params.servo;
        hardware.tilt.sign = 1;
        range = {-75, 0, 21};
        assert(!bindProfile());
        range = {-75, Ref::s2BootDeg, 5};
        assert(!bindProfile());
        range = {-75, 0, 5};
        servo.inverted = true;
        assert(!bindProfile());
        servo.inverted = false;
        servo.maxPulse = 3000;
        assert(!bindProfile());
        servo.maxPulse = 2500;
        servo.frequency = 60;
        assert(!bindProfile());
        servo.frequency = 50;
        assert(bindProfile() && !pm.writes);
        pollRobotAux(true);
        driving = true;
        assert(!send("gimbal", 1, 6) && !send("gimbal", 2, -76) && !pm.writes && safety.off);
        assert(send("gimbal", 3, 0) && pm.writes == 2 && pm.positions[1] == 90);
        advance(301);
        // Expiry retires the PM operation. The same-tick gate sample cannot
        // acknowledge the trip, even when the snapshot already reports off.
        assert(safety.off && safety.trips == 1 && pm.retired == 1);
        assert(robotAuxBusy() && robotAuxCleanupPending() && !send("gimbal", 4, 0));
        advance(1);
        assert(!robotAuxBusy() && !robotAuxCleanupPending() && safety.off);
        assert(pm.writes == 2 && pm.retired == 1 && safety.trips == 1);
        return 0;
    }
    if (which == "yahboom" || which == "cameraV2") {
        using Ref = Yahboom::FourMotorReference;
        static_assert(Ref::flashMiB == 4 && Ref::psramMiB == 2 && Ref::motors[1].encoderB == 48);
        static_assert(Ref::matchesMemory(4u << 20, 2u << 20, 4, 4));
        static_assert(!Ref::matchesMemory(4u << 20, 0, 4, 0));
        static_assert(!Ref::matchesMemory(4u << 20, 2u << 20, 4, 8));
        static_assert(!Ref::matchesMemory(4u << 20, 8u << 20, 4, 8));
        static_assert(Ref::activeBuzzer == 46 && Ref::buzzerHigh == 1 && Ref::s1 == 8 && Ref::s2 == 21);
        hardware.controller = RobotAuxController::YahboomMicroRosN4R2;
        const auto* error = bindManagedRobotAux(hardware, config, sessions, safety);
        assert(error && !std::strcmp(error, "AUX_YAHBOOM_N4R2_UNVERIFIED") && !pm.writes);
        hardware.controller = RobotAuxController::Unspecified;
        assert(!bindProfile());
        hardware.controller = RobotAuxController::ReviewedS3;
        auto& b = hardware.board;
        b.beepMs = b.gimbalMs = b.wheelCount = 0;
        hardware.interlockId = 0; // camera has no actuator
        uint8_t peer[4] = {192, 168, 20, 50};
        constexpr char record[] = "sta_ip:192.168.20.50\r\n";
        for (const char* bad : {"ap_ip:192.168.20.50", "sta_ip:10.0.0.1\r\nOK", "sta_ip:10..5.1",
                               "sta_ip:192.168.1.256", "sta_ip:012.3.4.5", "sta_ip:127.0.0.1",
                               "sta_ip:10.0.0.1:81", "sta_ip:10.0.0.1/", "sta_ip:10.0.0.1.1"}) {
            assert(!Yahboom::readStaIp(bad, std::strlen(bad), peer));
            assert(!peer[0] && !peer[1] && !peer[2] && !peer[3]);
        }
        assert(!Yahboom::readStaIp(record, sizeof(record), peer)); // includes NUL
        assert(Yahboom::readStaIp(record, sizeof(record) - 1, peer) && peer[3] == 50);
        Yahboom::setReviewedStream(b, peer);
        assert(b.cameraPort == 81 && !b.cameraTls && !std::strcmp(b.jpegPath, "/stream"));
        assert(!bindProfile()); // no independent image identity or version
        auto& approved = hardware.cameraFirmware;
        approved.imageId = 73;
        assert(!bindProfile());
        // Separate module guide (11372) and original car guide (11342).
        // Neither serial example proves which firmware image is installed.
        constexpr char reply[] = "YAHBOOM VerSion:1.8.3\r\n";
        constexpr char carReply[] = "YAHBOOM VerSion:2.0.5\r\n";
        auto& version = approved.version;
        assert(Yahboom::readCameraVersion(carReply, sizeof(carReply) - 1, version));
        assert(version[0] == 2 && version[1] == 0 && version[2] == 5);
        for (const char* bad : {"YAHBOOM VerSion:0.0.0", "YAHBOOM VerSion:01.8.3",
                               "YAHBOOM VerSion:1.8.256", "YAHBOOM VerSion:1.8",
                               "YAHBOOM VerSion:1.8.3.1", "YAHBOOM VerSion:1..3",
                               "YAHBOOM VerSion:1.8.3\nOK", "YAHBOOM VerSion:1.8.3-rc1",
                               "YAHBOOM VerSion:1.8.3\r\nsta_ip:10.0.0.1", "wifi_ver:1.8.3",
                               "YAHBOOM Board Ver:AI_V1.5.1\r\n", "microROS_Robot_V2.1.0"}) {
            assert(Yahboom::readCameraVersion(reply, sizeof(reply) - 1, version));
            assert(!Yahboom::readCameraVersion(bad, std::strlen(bad), version));
            assert(!version[0] && !version[1] && !version[2]);
        }
        assert(!Yahboom::readCameraVersion(nullptr, 22, version));
        assert(!Yahboom::readCameraVersion(reply, sizeof(reply), version)); // includes trailing NUL
        constexpr char maximum[] = "YAHBOOM VerSion:255.255.255\r\n";
        assert(Yahboom::readCameraVersion(maximum, sizeof(maximum) - 1, version));
        assert(version[0] == 255 && version[1] == 255 && version[2] == 255);
        assert(Yahboom::readCameraVersion(reply, sizeof(reply) - 1, version));
        assert(version[0] == 1 && version[1] == 8 && version[2] == 3);
        approved.imageId = 0;
        assert(!bindProfile()); // matching the manual's example grants nothing
        approved.imageId = 73;
        b.cameraPort = Yahboom::CameraReference::proxyUdpPort;
        assert(!bindProfile());
        b.cameraPort = Yahboom::CameraReference::orientationTcpPort;
        assert(!bindProfile());
        b.cameraPort = 81;
        b.cameraTls = true;
        assert(!bindProfile());
        b.cameraTls = false;
        b.jpegPath[7] = 'x';
        assert(!bindProfile());
        b.jpegPath[7] = 0;
        b.video = static_cast<RobotAuxVideo>(255);
        assert(!bindProfile());
        if (which == "cameraV2") {
            approved = {};
            Yahboom::setReviewedV2Stream(b, peer);
        } else {
            Yahboom::setReviewedStream(b, peer);
            safety.firmware = {73, {1, 8, 3}};
            safety.corsVerified = true;
        }
        assert(bindProfile());
        pollRobotAux(true);
        safety.camera = b.video;
        assert(status()["aux"]["video"].isNull());
        safety.streamVerified = true;
        safety.camera = which == "cameraV2" ? RobotAuxVideo::YahboomStream : RobotAuxVideo::YahboomV2Stream;
        assert(status()["aux"]["video"].isNull());
        safety.camera = b.video;
        safety.cameraAgeUs = hardware.maxSafetyAgeUs;
        assert(status()["aux"]["video"].isNull());
        safety.cameraAgeUs = 0;
        if (which == "yahboom") {
            safety.corsVerified = false;
            assert(status()["aux"]["video"].isNull());
            safety.corsVerified = true;
            safety.firmware.imageId = 0;
            assert(status()["aux"]["video"].isNull());
            safety.firmware.imageId = 74; // same reported version, different image
            assert(status()["aux"]["video"].isNull());
            approved.imageId = 74; // mutating both sides cannot change the original approval
            assert(status()["aux"]["video"].isNull());
            approved.imageId = safety.firmware.imageId = 73;
            assert(Yahboom::readCameraVersion(carReply, sizeof(carReply) - 1, safety.firmware.version));
            assert(status()["aux"]["video"].isNull()); // documented value, wrong for this approval
            assert(!Yahboom::readCameraVersion(nullptr, 0, safety.firmware.version));
            assert(status()["aux"]["video"].isNull());
            assert(Yahboom::readCameraVersion(reply, sizeof(reply) - 1, safety.firmware.version));
            for (auto& part : safety.firmware.version) {
                ++part;
                assert(status()["aux"]["video"].isNull());
                --part;
            }
            // A new module, address or profile still needs a new review,
            // even if the current observation echoes the changed values.
            b.video = safety.camera = RobotAuxVideo::YahboomV2Stream;
            assert(status()["aux"]["video"].isNull());
            b.video = safety.camera = RobotAuxVideo::YahboomStream;
            b.cameraIp[3] = ++safety.station;
            assert(status()["aux"]["video"].isNull());
            b.cameraIp[3] = --safety.station;
            hardware.videoModule = ++safety.module;
            assert(status()["aux"]["video"].isNull());
            hardware.videoModule = --safety.module;
            b.cameraPort = 82;
            assert(status()["aux"]["video"].isNull());
            b.cameraPort = 81;
        }
        auto info = status();
        assert(info["aux"]["video"].size() == 5); // no local firmware or approval identifiers
        assert(info["aux"]["video"]["format"] == "mjpeg" && info["aux"]["video"]["port"] == 81);
        assert(info["aux"]["video"]["ip"][3] == 50 && info["aux"]["video"]["path"] == "/stream");
        ++safety.station;
        assert(status()["aux"]["video"].isNull());
        --safety.station;
        ++safety.module;
        assert(status()["aux"]["video"].isNull() && !pm.writes && !safety.trips);
        return 0;
    }
    if (which == "review") {
        hardware.interlockId = 0;
        assert(!bindProfile());
        hardware.interlockId = 24;
        ++config.revision;
        assert(!bindProfile());
        --config.revision;
        hardware.capacityProfile = 1;
        assert(!bindProfile());
        hardware.capacityProfile = 2;
        pm.peripherals[1].params.servo.releaseAfterMove = false;
        assert(!bindProfile());
        pm.peripherals[1].params.servo.releaseAfterMove = true;
        pm.peripherals[1].params.servo.pwmChannel = 0;
        assert(!bindProfile());
        pm.peripherals[1].params.servo.pwmChannel = 1;
        hardware.pan.centerDeg = 1;
        assert(!bindProfile());
        hardware.pan.centerDeg = 90;
        hardware.hornOn = 1;
        assert(!bindProfile());
        hardware.hornOn = 0;
        pm.peripherals[2].params.gpio.passive = true;
        assert(!bindProfile());
        pm.peripherals[2].params.gpio.passive = false;
        hardware.videoModule = 0;
        assert(!bindProfile());
        hardware.videoModule = 99;
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        config.drive.wheels[1].reversed = true;
        assert(!bindProfile());
        config.drive.wheels[1].reversed = false;
#else
        hardware.board.wheelCount = 2;
        assert(!bindProfile());
        hardware.board.wheelCount = 0;
#endif
        assert(!pm.writes && bindProfile() && !bindProfile());
        return 0;
    }
    assert(bindProfile());
    pollRobotAux(true);
    driving = true;
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
    if (which == "ros") {
        sessions.active = false;
        assert(!send("gimbal"));
        using Channel = RobotRosPulse;
        auto pulse = [](Channel channel, int32_t angle, uint32_t sequence) {
            return robotRosPulse(7, 42, sequence, testMicros, channel, angle);
        };
        assert(!pulse(Channel::Tilt, -11, 1) && !pulse(Channel::Beep, 2000, 2) && !pm.writes);
        assert(pulse(Channel::Pan, 10, 3) && pm.writes == 1 && pm.positions[0] == 100);
        assert(!pm.runtime[1].state.servo.signalAttached && !pulse(Channel::Tilt, 0, 4));
        releaseRobotRosAux(7, 41);
        assert(!safety.off);
        releaseRobotRosAux(7, 42);
        assert(safety.off);
        advance(1);
        assert(!robotAuxBusy() && !pulse(Channel::Pan, 0, 3));
        assert(pulse(Channel::Tilt, -5, 4) && pm.writes == 2 && pm.positions[1] == 100);
        assert(!pm.runtime[0].state.servo.signalAttached);
        advance(301);
        advance(1);
        assert(pulse(Channel::Beep, 1, 5) && pm.horn == GPIOState::STATE_LOW);
        driving = false;
        advance(1);
        advance(1);
        assert(safety.off && !robotAuxBusy() && pm.horn == GPIOState::STATE_HIGH);
        driving = true;
        assert(!pulse(Channel::Beep, 1, 6) && pm.writes == 4);
        safety.refuseArm = true;
        assert(!pulse(Channel::Tilt, 0, 7) && pm.writes == 4);
        return 0;
    }
#endif
    if (which == "runtime") {
        unsigned seq = 0;
        auto denied = [&](int i) {
            assert(status()["aux"][i == 2 ? "beepMs" : "gimbal"].isNull());
            assert(!send(i == 2 ? "beep" : "gimbal", ++seq));
            assert(!pm.next && !pm.writes && !safety.deadline && !safety.trips && safety.off);
        };
        for (int i = 0; i < 3; ++i) {
            auto& runtime = pm.runtime[i];
            pm.missing = i;
            denied(i);
            pm.missing = -1;
            for (auto status : {PeripheralStatus::PERIPHERAL_DISABLED, PeripheralStatus::PERIPHERAL_ENABLED,
                                PeripheralStatus::PERIPHERAL_ERROR}) {
                runtime.status = status;
                denied(i);
            }
            runtime.status = PeripheralStatus::PERIPHERAL_RUNNING;
            runtime.memorySuspended = true;
            denied(i);
            runtime.memorySuspended = false;
            runtime.memoryCleanupPending = true;
            denied(i);
            runtime.memoryCleanupPending = false;
            if (i < 2) {
                runtime.state.servo.signalAttached = true;
                denied(i);
                runtime.state.servo.signalAttached = false;
            }
        }
        pm.horn = GPIOState::STATE_LOW;
        denied(2);
        pm.horn = GPIOState::STATE_HIGH;
        // A signal appearing at PM admission must still prevent arming.
        pm.attachOnBegin = 1;
        assert(!send("gimbal", ++seq) && pm.next == 1 && !safety.deadline && !pm.writes);
        advance(1);
        assert(robotAuxCleanupPending() && safety.off && pm.retired == 1);
        pm.attachOnBegin = -1;
        pm.runtime[1].state.servo.signalAttached = false;
        advance(1);
        assert(!robotAuxBusy() && send("beep", ++seq));
        advance(10);
        assert(!safety.off && pm.writes == 1 && pm.horn == GPIOState::STATE_LOW);
        advance(100);
        advance(1);
        assert(!robotAuxBusy() && safety.off && pm.horn == GPIOState::STATE_HIGH && pm.writes == 2);
    } else if (which == "detach") {
        pm.deferDetach = 1;
        assert(send("gimbal") && pm.writes == 2);
        advance(10);
        assert(!safety.off && pm.runtime[0].state.servo.signalAttached &&
               pm.runtime[1].state.servo.signalAttached);
        advance(300);
        advance(1);
        assert(pm.state[1].phase == OrdinaryControl::Phase::Idle && safety.off);
        assert(robotAuxCleanupPending() && !send("gimbal", 2) && !send("beep", 3));
        assert(pm.retired == 1 && pm.next == 1 && pm.writes == 2 && safety.trips == 1);
        pm.runtime[1].state.servo.signalAttached = false;
        pm.runtime[1].memoryCleanupPending = true;
        advance(1);
        assert(robotAuxBusy() && pm.retired == 1);
        pm.runtime[1].memoryCleanupPending = false;
        advance(1);
        assert(!robotAuxBusy() && pm.writes == 2 && pm.next == 1);
        pm.deferDetach = -1;
        assert(send("gimbal", 4) && pm.writes == 4);
        pm.runtime[0].status = PeripheralStatus::PERIPHERAL_ERROR;
        advance(1);
        assert(safety.off && safety.trips == 2 && pm.retired == 2);
        advance(1);
        assert(robotAuxBusy() && !send("gimbal", 5));
        pm.runtime[0].status = PeripheralStatus::PERIPHERAL_INITIALIZED;
        advance(1);
        assert(!robotAuxBusy() && pm.retired == 2 && pm.writes == 4);
        assert(send("gimbal", 6) && pm.writes == 6);
        safety.stopped = false;
        advance(301);
        assert(robotAuxBusy() && pm.retired == 3 && safety.off);
        // A later attachment must not be masked by the earlier PM retirement.
        pm.runtime[0].state.servo.signalAttached = true;
        safety.stopped = true;
        advance(1);
        assert(robotAuxBusy() && !send("gimbal", 7) && pm.retired == 3);
        pm.runtime[0].state.servo.signalAttached = false;
        advance(1);
        assert(!robotAuxBusy() && pm.writes == 6 && pm.retired == 3 && safety.trips == 3);
    } else if (which == "receipt") {
        uint32_t sequence = 0;
        for (auto reason : {"missing", "wrongOwner", "wrongGeneration", "wrongKind", "wrongChannel",
                            "lateExpiry", "noWatchdog", "emergency", "staleArm", "stillOff"}) {
            safety.fault = reason;
            assert(!send("gimbal", ++sequence) && !pm.writes && safety.off);
            assert(safety.trips == sequence && robotAuxCleanupPending());
            advance(1);
            assert(!robotAuxCleanupPending());
        }
        safety.feedback.watchdogHealthy = false;
        assert(!send("beep", ++sequence) && !pm.writes && safety.off);
        safety.feedback.watchdogHealthy = true;
        safety.fault = "afterPan";
        assert(!send("gimbal", ++sequence) && pm.writes == 1 && safety.off);
        assert(pm.positions[0] == 60 && pm.positions[1] == -1);
        advance(1);
        assert(!robotAuxCleanupPending());
    } else if (which == "lostGate") {
        assert(send("beep") && pm.writes == 1);
        safety.stuck = true;
        safety.fault = "emergency";
        advance(2);
        assert(safety.trips == 1 && pm.writes == 2 && robotAuxCleanupPending());
        safety.feedback.armed = false;
        safety.fault = "staleOff";
        advance(1);
        assert(robotAuxCleanupPending());
        safety.feedback.armed = true;
        advance(500);
        assert(robotAuxCleanupPending() && !send("gimbal", 2));
        safety.feedback.armed = false;
        safety.feedback.valid = false;
        advance(1);
        assert(robotAuxCleanupPending());
        safety.feedback.valid = true;
        advance(1);
        assert(!robotAuxCleanupPending() && !robotAuxBusy());
    } else if (which == "gimbal") {
        assert(send("gimbal") && pm.writes == 2 && pm.positions[0] == 60 && pm.positions[1] == 70);
        assert(safety.deadline > testMicros && safety.deadline <= testMicros + 300000);
        advance(299);
        assert(robotAuxCleanupPending() && !safety.trips);
        pm.unlocked = false;
        advance(1);
        assert(safety.trips == 1 && robotAuxBusy() && !pm.retired);
        pm.unlocked = true;
        safety.stopped = false;
        advance(1);
        assert(pm.retired == 1 && robotAuxBusy());
        safety.stopped = true;
        advance(1);
        assert(!robotAuxBusy() && pm.retired == 1);
    } else if (which == "partial") {
        pm.rejectTilt = true;
        assert(!send("gimbal") && pm.writes == 2 && safety.trips == 1 && safety.off);
        pm.cleanup = false;
        advance(1);
        assert(robotAuxCleanupPending() && pm.retired == 1);
        assert(!send("beep", 2));
        advance(300);
        assert(pm.writes == 2 && pm.retired == 1 && robotAuxBusy());
    } else if (which == "beep" || which == "mute") {
        assert(send("beep") && pm.horn == GPIOState::STATE_LOW && pm.writes == 1);
        assert(safety.deadline > testMicros && safety.deadline <= testMicros + 100000);
        pm.failSilent = which == "mute";
        sessions.active = false;
        advance(5);
        assert(safety.off && safety.trips == 1 && pm.writes == 2 && pm.retired == 1);
        assert(pm.failSilent == (pm.horn == GPIOState::STATE_LOW));
        assert(robotAuxBusy() && robotAuxCleanupPending());
        // A newer snapshot with pre-trip feedback cannot confirm shutdown.
        safety.fault = "staleOff";
        advance(1);
        assert(robotAuxBusy() && robotAuxCleanupPending());
        safety.fault.clear();
        advance(1);
        assert(pm.failSilent == robotAuxBusy() && pm.failSilent == robotAuxCleanupPending());
        advance(1000);
        assert(!send("beep", 2) && pm.writes == 2 && pm.retired == 1 && safety.trips == 1);
        assert(pm.failSilent == robotAuxBusy() && pm.failSilent == (pm.horn == GPIOState::STATE_LOW));
    } else if (which == "guard") {
        safety.stale = true;
        assert(!send("beep"));
        safety.stale = false;
        safety.healthy = false;
        assert(!send("gimbal"));
        safety.healthy = true;
        pm.importing = true;
        assert(!send("beep"));
        pm.importing = false;
        ++pm.version;
        assert(!send("gimbal"));
        --pm.version;
        pm.state[1].phase = OrdinaryControl::Phase::Held;
        assert(!send("gimbal") && !pm.writes);
        advance(1);
        assert(!pm.retired);
    } else if (which == "trip") {
        safety.cancel = true;
        assert(!send("gimbal") && !pm.writes && safety.trips == 1);
        advance(1);
        assert(!robotAuxBusy() && pm.retired == 1);
        safety.cancel = false;
        safety.refuseArm = true;
        assert(!send("beep", 2) && !pm.writes);
        advance(1);
        assert(pm.retired == 2);
    } else if (which == "video") {
        auto visible = [] { return status()["aux"]["video"]["path"] == "/frame.jpg"; };
        assert(visible() && !pm.writes);
        ++safety.module;
        assert(!visible());
        --safety.module;
        WiFi.online = false;
        assert(!visible());
        WiFi.online = true;
        WiFi.host.octets[2] = 30;
        assert(!visible());
        WiFi.host.octets[2] = 20;
        WiFi.gateway.octets[3] = 50;
        assert(!visible());
        WiFi.gateway.octets[3] = 1;
        WiFi.mask.octets[2] = 129;
        assert(!visible());
        WiFi.mask.octets[2] = 255;
        assert(visible());
        safety.allowed = false;
        assert(!visible() && !pm.writes);
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
    } else if (which == "jogGate") {
        driving = false;
        assert(send("jogAcquire") && held);
        safety.fault = "lateExpiry";
        assert(!send("jog") && !held && !pulses && safety.trips == 1);
        advance(2);
        assert(!robotAuxBusy() && !send("jogAcquire"));
    } else if (which == "axis") {
        assert(!send("jogAcquire"));
        driving = false;
        otherAxis = true;
        assert(!send("jogAcquire"));
        otherAxis = false;
        assert(send("jogAcquire") && held && !pulses && generation);
        assert(status()["aux"]["jog"]["reserved"] == true);
        assert(send("jog") && pulses == 1);
        assert(safety.deadline > testMicros && safety.deadline <= testMicros + 120000);
        advance(70);
        assert(send("jog", 2) && pulses == 2);
        assert(send("jogStop", 3) && !held && safety.trips == 1);
        advance(1);
        assert(!robotAuxBusy() && !send("jogAcquire"));
        ++safety.approval;
        assert(send("jogAcquire") && held && pulses == 2);
        assert(emergencyRobotAux() && !held);
        advance(1);
        assert(!resetManagedRobotJog(safety));
        safety.reset = true;
        safety.feedback.localResetUs = testMicros - 10000;
        assert(!resetManagedRobotJog(safety)); // a previous physical reset cannot clear this event
        safety.feedback.localResetUs = testMicros + 10000;
        assert(!resetManagedRobotJog(safety));
        safety.feedback.localResetUs = testMicros;
        assert(resetManagedRobotJog(safety));
        assert(emergencyRobotAux() && !resetManagedRobotJog(safety)); // idle emergency
        advance(1);
        safety.feedback.localResetUs = testMicros;
        advance(101);
        assert(!resetManagedRobotJog(safety)); // stale edge in a fresh observation
        safety.feedback.localResetUs = testMicros;
        assert(resetManagedRobotJog(safety));
        ++safety.approval;
        assert(send("jogAcquire") && held);
        ++safety.approval;
        assert(!send("jog") && !held && pulses == 2);
        advance(1);
        assert(!robotAuxBusy());
#endif
    } else assert(false);
}
