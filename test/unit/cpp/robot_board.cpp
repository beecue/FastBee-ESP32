// Synthetic registration only. No compiled-profile wiring or real driver.
#include "robot/RobotBoard.h"
#include "robot/MotionHardware.h"
#include "robot/RobotService.h"
#include "robot/RobotSerialPort.h"
#include "robot/RobotRosControl.h"
#include "core/BoardProfile.h"
#include "TestGate.h"
#include <esp_mac.h>
#include <esp_flash.h>
#include <esp_psram.h>
#include <cassert>
#include <string>

using namespace FastBee;
using namespace FastBee::Robot;

namespace {
unsigned registered = 0;
unsigned counters = 0;
bool packOk = true, duplicateSensor = false;
RobotBoardIdentity observed;
#if FASTBEE_LOCAL_ROBOT_BSP
const RobotBoardProfile* supplied = nullptr;
unsigned assembled = 0;
bool recursive = false;
#endif
struct Counter final : DriveCounterBackend {
    bool open(const DrivePcntConfig&) override { assert(false); return false; }
    bool read(uint32_t&) override { assert(false); return false; }
    bool close() override { assert(false); return false; }
} source;
struct Local final : RobotBatteryInterlock, RobotAuxInterlock, RobotMotionAuthority, RobotAxisAuthority,
                     RobotRosAuthority {
    bool approved(uint32_t, const SenseBatteryConfig&) const override { return false; }
    uint64_t localResetUs() const override { return 0; }
    RobotAuxObservation observe(const RobotAuxHardware&, RobotAuxUse) const override { return {}; }
    bool arm(RobotAuxUse, uint64_t, uint64_t, uint64_t) override { assert(false); return false; }
    bool confirmJogReset() override { return false; }
    RobotMotionSafety observe(const RobotMotionBoard&) const override { return {}; }
    bool sessionActive(uint64_t) const override { return false; }
    bool dedicated(uint8_t) const override { return false; }
    bool restoreIdle(uint8_t, uint8_t) override { return false; }
    void trip() override { assert(false); }
    bool resetConfirmed(uint64_t) override { return false; }
    RobotAxisSafety observe(const RobotAxisBoard&) const override { return {}; }
    bool claim(const RobotAxisBoard&) override { assert(false); return false; }
    bool current(const RobotAxisBoard&) const override { return false; }
    bool release(const RobotAxisBoard&) override { return false; }
    bool physicalResetConfirmed(const RobotAxisBoard&) const override { return false; }
    bool review(const RobotRosConfig&, RobotRosApproval&) const override { return false; }
    RobotRosPermit observe(uint32_t) const override { return {}; }
    bool consume(const MicroRosMapping&, const MicroRosInput&, RobotRosProof&) override { return false; }
    void inhibit(uint32_t, uint32_t) override { assert(false); }
} local;
}

namespace FastBee {
const BoardProfile& getCompiledBoardProfile() {
    static const BoardProfile s3{BoardProfileId::ESP32_S3_GENERIC};
    return s3;
}
namespace Robot {
#if FASTBEE_LOCAL_ROBOT_BSP
const RobotBoardProfile* localRobotBoardProfile() {
    ++assembled;
    if (recursive) assert(!registerStartupRobotBoard());
    return supplied;
}
#endif
const char* bindRobotAxis(const RobotAxisBoard& b, RobotAxisAuthority&) {
    assert(b.kind == RobotAxisKind::Counter);
    ++counters;
    return nullptr;
}
bool registerRobotChassisHardware(const MotionChassisHardware&, MotionInterlock&) { registered |= 1; return true; }
bool registerRobotPidHardware(const MotionPidHardware&, MotionInterlock&) { registered |= 2; return true; }
bool registerRobotAuxHardware(const RobotAuxHardware&, RobotAuxInterlock&) { registered |= 4; return true; }
bool installRobotSensorVerifier(RobotSensorVerifier) { registered |= 8; return !duplicateSensor; }
bool installRobotBatteryInterlock(RobotBatteryInterlock&) { registered |= 16; return true; }
bool installRobotRosAuthority(RobotRosAuthority&) { registered |= 32; return true; }
bool bindManagedRobotSerial(RobotSerialPort&) { registered |= 64; return true; }
bool robotBatteryMotionAllowed() { return packOk; }
} // namespace Robot
} // namespace FastBee

#if FASTBEE_ROBOT_PROFILE == 6
#include "robot_board_candidates.h"
#else
static void cutoff() {
    TestGate gate(7);
    MotionPower power(gate, 42, 7, 20000, 15000);
    const OrdinaryControl::Permit permit{{OrdinaryControl::Source::Http, 12}, 9, 3};
    assert(power.arm(permit, testMicros + 10000) && power.armed());
    packOk = false;
    assert(!power.current() && !power.armed());
    assert(!power.arm(permit, testMicros + 10000) && gate.arms == 1 && gate.trips == 1);
    assert(power.stop() && gate.state.inhibited);
    packOk = true;
    assert(!power.armed() && !power.current()); // no automatic resume, independent latch remains
}

int main(int argc, char** argv) {
    assert(argc == 2);
    const std::string mode(argv[1]);
    if (mode == "battery") { cutoff(); return 0; }
    static TestGate gate(7);
    static RobotBoardProfile profile;
    auto& id = profile.commissioned;
    id.kind = RobotBoardKind::ReviewedS3;
    std::strcpy(id.pcbRevision, "test-s3-revision");
    id.flashLines = 4;
    id.psramLines = 8;
    id.wiringReview = 19;
    observed = id;
    profile.capacityProfile = FASTBEE_ROBOT_PROFILE;
    std::memcpy(profile.factoryMac, motionTestMac, 6);
    profile.observe = [](RobotBoardIdentity& value) { value = observed; return true; };
    profile.verifySensor = [](const char*, const PeripheralConfig&, uint8_t, const PeripheralConfig*) {
        return false;
    };
    profile.battery = &local;
    profile.ros = &local;
    static RobotSerialPort serial(MicroRosSerial{}, nullptr);
    profile.serial = &serial;
    static RobotMotionBoard chassis;
    static MotionChassisHardware group;
    chassis.capacityProfile = profile.capacityProfile;
    chassis.configRevision = 3;
    chassis.peripheralVersion = 5;
    group.board = &chassis;
    group.authority = &local;
    group.interlockId = 42;
    std::strcpy(group.stopped.pcbRevision, id.pcbRevision);
    std::memcpy(group.stopped.factoryMac, motionTestMac, 6);
    profile.chassis = &group;
    profile.motionSafety = &gate;
    static RobotAuxHardware aux;
    aux.controller = RobotAuxController::ReviewedS3;
    aux.capacityProfile = profile.capacityProfile;
    aux.peripheralVersion = chassis.peripheralVersion;
    aux.board.revision = chassis.configRevision;
    profile.aux = &aux;
    profile.auxSafety = &local;
    static MotionPidHardware pid;
    static RobotAxisBoard axis;
    axis.kind = RobotAxisKind::AdcPid;
    axis.capacityProfile = profile.capacityProfile;
    pid.board = &axis;
    pid.interlockId = 42;
    pid.authority = &local;
    pid.stopped = group.stopped;
    static MotionJogHardware jog;
    if (mode == "pid" || mode == "conflict") profile.pid = &pid;
    const bool passive = mode == "counter" || mode == "counter-off";
    if (mode == "pid" || mode == "sensors" || passive) {
        profile.chassis = nullptr;
        profile.aux = nullptr;
        profile.auxSafety = nullptr;
        profile.ros = nullptr;
        if (mode != "pid") profile.motionSafety = nullptr;
    }
    if (passive || mode == "counter-conflict") {
        axis.kind = RobotAxisKind::Counter;
        axis.counterBackend = &source;
        profile.counter = &axis;
        profile.counterAuthority = &local;
    }
    if (mode == "jog") group.jogOnly = &jog;
    if (mode == "capacity") boardFlash = 4u << 20;
    if (mode == "ram") boardRam = 2u << 20;
    if (mode == "missing") profile.motionSafety = nullptr;
    if (mode == "unreadable") motionIdentityReady = false;
    if (mode == "identity") ++profile.factoryMac[5];
    if (mode == "revision") std::strcpy(observed.pcbRevision, "other");
    if (mode == "placeholder") std::strcpy(id.pcbRevision, "Unverified");
    if (mode == "quarantine") id.kind = RobotBoardKind::YahboomFourMotorN4R2;
    if (mode == "relabel") std::strcpy(id.pcbRevision, "YB-EET01-V2.0");
    if (mode == "interlock") ++group.stopped.factoryMac[5];
    if (mode == "aux") ++aux.peripheralVersion;
    if (mode == "terminals") ++observed.wiringReview;
    if (mode == "width") observed.psramLines = 4;
    if (mode == "partial") duplicateSensor = true;
#if FASTBEE_LOCAL_ROBOT_BSP
    supplied = mode == "null" ? nullptr : &profile;
    recursive = mode == "recursive";
    if (mode == "preloaded") assert(stageRobotBoard(profile));
#else
    if (mode != "none") assert(stageRobotBoard(profile));
    if (mode == "duplicate") assert(!stageRobotBoard(profile));
#endif
    const bool ready = mode == "full" || mode == "pid" || mode == "sensors" || passive;
    assert(registerStartupRobotBoard() == (ready || mode == "none"));
    assert(!stageRobotBoard(profile) && !registerStartupRobotBoard() && gate.arms == 0);
    assert(!counters);
    startRobotBoardCounter(mode != "counter-off");
    startRobotBoardCounter(true);
    assert(counters == unsigned(mode == "counter"));
    JsonDocument doc;
    robotBoardStatus(doc.to<JsonObject>());
    auto board = doc["board"];
    assert(board["registered"] == ready && board["profile"] == FASTBEE_ROBOT_PROFILE);
    assert(board["reason"].isNull() == ready);
    assert(board["yahboom"]["verified"] == false && board["yahboom"]["capacityMatch"] == false);
    assert(board["yahboom"]["pins"]["m2"][3] == 48 && board["yahboom"]["pins"]["imu"][0] == 40);
    std::string json;
    serializeJson(doc, json);
    assert(json.find("factoryMac") == std::string::npos && json.find("test-s3-revision") == std::string::npos);
    const unsigned expected = mode == "full" ? 125 : mode == "pid" ? 90 :
                              (mode == "sensors" || passive) ? 88 : mode == "partial" ? 13 : 0;
    assert(registered == expected);
#if FASTBEE_LOCAL_ROBOT_BSP
    assert(assembled == unsigned(mode != "preloaded"));
    if (mode == "null") assert(board["reason"] == "BOARD_UNVERIFIED");
    if (mode == "recursive" || mode == "preloaded") assert(board["reason"] == "BOARD_CONFLICT");
    if (mode == "full") {
        assert(profile.motionSafety == &gate && !gate.arms && gate.state.inhibited);
        MotionPower power(*profile.motionSafety, group.interlockId, 7, 20000, 15000);
        const OrdinaryControl::Permit permit{{OrdinaryControl::Source::Http, 42}, 36, 1};
        assert(power.arm(permit, testMicros + 10000) && power.current());
        assert(power.stop() && !gate.state.armed && gate.state.inhibited);
        assert(power.arm(permit, testMicros + 10000));
        packOk = false;
        assert(!power.arm(permit, testMicros + 10000));
        assert(!power.current() && !gate.state.armed && gate.state.inhibited);
        packOk = true;
        assert(!power.current() && gate.arms == 2 && gate.trips == 1);
    }
#endif
}
#endif
