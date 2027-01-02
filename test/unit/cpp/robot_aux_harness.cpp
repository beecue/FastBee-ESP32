// Synthetic authority and calibration values only. No production pin or external module.
#include "robot/RobotAux.h"
#include "robot/RobotAxisRuntime.h"
#include "robot/RobotMotion.h"
#include <Arduino.h>
#include <cassert>
#include <cstring>
#include <string>

using namespace FastBee::Robot;
static bool driving = false, owner = true, axisBusy = false;
static uint32_t lastSequence = 0;
namespace FastBee::Robot {
bool robotMotionBusy() { return driving; }
bool robotAxesBusy() { return axisBusy; }
bool robotMotionAuxCurrent(uint64_t actor, uint64_t generation) {
    return owner && driving && actor == 7 && generation == 42;
}
bool robotMotionAuthorizeAux(uint64_t actor, uint64_t generation, uint32_t sequence) {
    if (!robotMotionAuxCurrent(actor, generation) || sequence <= lastSequence) return false;
    lastSequence = sequence;
    return true;
}
}  // namespace FastBee::Robot

static struct Hardware final : RobotAuxAuthority {
    bool authorized = true, alive = true, cleanup = true, interrupt = false, video = true;
    bool cancelAdmission = false;
    bool confirmed = false, retrip = false;
    unsigned outputs = 0, reserved = 0, cuts = 0;
    uint16_t lastDuration = 0;
    bool ready(RobotAuxUse kind, uint32_t revision) const override {
        if (cancelAdmission) revokeRobotAux();
        return revision == 1 && authorized && (kind != RobotAuxUse::Video || video);
    }
    bool sessionActive(uint64_t actor) const override { return alive && (actor == 7 || actor == 8); }
    bool gimbal(uint64_t actor, uint64_t id, int16_t pan, int16_t tilt, uint16_t ms) override {
        assert(actor == 7 && id == 42 && pan == -20 && tilt == 10 && ms == 300);
        ++outputs;
        return true;
    }
    bool beep(uint64_t actor, uint64_t id, uint16_t ms) override {
        assert(actor == 7 && id == 42 && ms == 100);
        ++outputs;
        if (interrupt) revokeRobotAux();
        return true;
    }
    bool reserveJog(uint64_t actor, uint64_t id, uint8_t wheel, uint16_t ms) override {
        assert(actor == 7 && id && wheel == 1 && ms == 1500);
        ++reserved;
        return true;
    }
    bool jog(uint64_t actor, uint64_t id, uint8_t wheel, int16_t speed, uint16_t ms) override {
        assert(actor == 7 && id && wheel == 1 && speed == -2000 && ms > 0 && ms <= 160);
        lastDuration = ms;
        ++outputs;
        return true;
    }
    void inhibit() override { ++cuts; }
    bool finishStop() override { return cleanup; }
    bool confirmJogReset(uint64_t emergencyAtUs) override {
        assert(emergencyAtUs && emergencyAtUs <= testMicros);
        if (retrip) emergencyRobotAux();
        return confirmed;
    }
} hw;

static uint64_t lease = 0;
static bool send(const char* name, uint64_t id = 0, uint32_t seq = 0, int value = 1,
                 uint64_t actor = 7, bool extra = false, uint32_t age = 0) {
    JsonDocument body, reply;
    body["action"] = name;
    if (id) {
        body["generation"] = id;
        body["sequence"] = seq;
    }
    if (!std::strcmp(name, "gimbal")) {
        body["panDeg"] = value;
        body["tiltDeg"] = 10;
    }
    if (!std::strcmp(name, "jogAcquire")) body["wheel"] = value;
    if (!std::strcmp(name, "jog")) body["direction"] = value;
    if (extra) body["durationMs"] = 10000;
    assert(isRobotAuxAction(body.as<JsonObjectConst>()));
    const auto* error = robotAuxCommand(body.as<JsonObjectConst>(), reply.to<JsonObject>(), millis() - age, actor);
    assert(reply["accepted"].is<bool>() && reply["accepted"].as<bool>() == !error);
    if (error) {
        assert(reply["generation"].isNull() && reply["reason"] == error);
        return false;
    }
    if (!std::strcmp(name, "jogAcquire")) {
        lease = reply["generation"].as<uint64_t>();
        assert(lease && lease < (1ULL << 53) && reply["leaseMs"] == 1500 && reply["pulseMs"] == 160);
    }
    return true;
}

static JsonDocument status() {
    JsonDocument doc;
    robotAuxStatus(doc.to<JsonObject>());
    return doc;
}
static void advance(uint32_t ms) {
    testMicros += uint64_t(ms) * 1000;
    pollRobotAux(true);
}

int main(int argc, char** argv) {
    assert(argc == 2);
    const std::string which(argv[1]);
    static RobotAuxBoard b;
    assert(status()["aux"].isNull() && !send("beep", 42, 1));
    assert(bindRobotAux(b, hw));
    b.revision = 1;
    b.pan = {-20, 0, 40};
    b.tilt = {-10, 0, 10};
    b.gimbalMs = 300;
    b.beepMs = 100;
    b.wheelCount = 2;
    b.jogLeaseMs = 1500;
    b.jogPulseMs = 160;
    b.jogMilliRpm = 2000;
    b.cameraIp[0] = 192;
    b.cameraIp[1] = 168;
    b.cameraIp[2] = 20;
    b.cameraIp[3] = 30;
    b.cameraPort = 8080;
    for (const char* path : {"//other", "/a/../b", "/x?key", "/#foo", "/x%20", "/user@host"}) {
        std::strcpy(b.jpegPath, path);
        assert(bindRobotAux(b, hw));
    }
    std::strcpy(b.jpegPath, "/image.jpg");
    b.cameraIp[0] = 127;
    assert(bindRobotAux(b, hw));
    b.cameraIp[0] = 192;
    b.beepMs = 251;
    assert(bindRobotAux(b, hw));
    b.beepMs = 100;
    b.pan.minDeg = b.pan.centerDeg;
    assert(bindRobotAux(b, hw));
    b.pan.minDeg = -20;
    b.jogMilliRpm = 5001;
    assert(bindRobotAux(b, hw));
    b.jogMilliRpm = 2000;
    b.jogLeaseMs = 3001;
    assert(bindRobotAux(b, hw));
    b.jogLeaseMs = 1500;
    assert(!bindRobotAux(b, hw));
    assert(bindRobotAux(b, hw));
    assert(status()["aux"].isNull());
    pollRobotAux(true);
    if (which == "binding") {
        auto info = status();
        assert(info["aux"]["video"]["ip"][3] == 30 && info["aux"]["gimbal"]["pan"][0] == -20);
        assert(info["aux"]["jog"]["count"] == 2 && info["aux"]["beepMs"] == 100);
        hw.video = false;
        assert(status()["aux"]["video"].isNull());
        pollRobotAux(false);
        assert(status()["aux"].isNull() && !robotAuxBusy() && !hw.outputs);
        pollRobotAux(true);
        assert(send("jogAcquire") && robotAuxCleanupPending());
        invalidateRobotAux();
        advance(1);
        assert(!robotAuxCleanupPending() && !send("jogAcquire") && status()["aux"].isNull());
    } else if (which == "access") {
        driving = true;
        assert(!send("beep", 42, 1, 1, 0));
        assert(!send("beep", 42, 1, 1, 8));
        assert(!send("beep", 41, 1));
        assert(!send("beep", 42, 1, 1, 7, true));
        assert(!send("beep", 42, 1, 1, 7, false, 180));
        assert(!send("jogAcquire") && !hw.outputs && !hw.reserved);
        assert(send("beep", 42, 1));
        advance(100);
        assert(!send("beep", 42, 2));
        advance(900);
        assert(!send("beep", 42, 1) && send("beep", 42, 2));
    } else if (which == "limits") {
        driving = true;
        testMicros = uint64_t(UINT32_MAX - 100) * 1000;
        assert(!send("gimbal", 42, 1, -21) && !send("gimbal", 42, 1, 41));
        assert(send("gimbal", 42, 1, -20) && hw.outputs == 1);
        assert(!send("beep", 42, 2));
        advance(299);
        assert(robotAuxBusy() && !hw.cuts);
        advance(1);
        assert(!robotAuxBusy() && hw.cuts == 1);
    } else if (which == "jog") {
        assert(!send("jogAcquire", 0, 0, 2));
        assert(send("jogAcquire") && hw.reserved == 1 && !hw.outputs);
        assert(!send("jogAcquire") && !send("jog", lease, 1, -1, 8));
        assert(send("jog", lease, 1, -1) && hw.outputs == 1);
        assert(!send("jogStop", lease, 2, 1, 8) && !hw.cuts);
        assert(send("jogStop", lease, 2) && hw.cuts == 1);
        assert(!send("jog", lease, 3, -1));
        const auto prior = lease;
        advance(1);
        assert(send("jogAcquire") && lease != prior && !send("jogStop", prior, 4));
        assert(send("jog", lease, 1, -1));
        assert(!send("jog", lease, 2, 1) && hw.cuts == 2);
        advance(1);
        assert(send("jogAcquire") && send("jog", lease, 1, -1));
        assert(!send("jog", lease, 1, -1) && hw.cuts == 3);
        advance(1);
        assert(send("jogAcquire") && send("jog", lease, 1, -1));
        assert(!send("jog", lease, 2, -1, 7, false, 180) && hw.cuts == 4);
    } else if (which == "expiry") {
        assert(send("jogAcquire"));
        advance(1490);
        assert(send("jog", lease, 1, -1) && hw.lastDuration == 10);
        advance(10);
        assert(!robotAuxBusy() && !send("jog", lease, 2, -1));
        assert(send("jogAcquire") && send("jog", lease, 1, -1));
        advance(160);
        assert(!robotAuxBusy() && hw.cuts == 2);
    } else if (which == "interlock") {
        axisBusy = true;
        assert(!send("jogAcquire") && status()["aux"]["jog"].isNull());
        axisBusy = false;
        assert(send("jogAcquire"));
        axisBusy = true;
        assert(!send("jog", lease, 1, -1) && hw.cuts == 1 && !hw.outputs);
        advance(1);
        axisBusy = false;
        assert(send("jogAcquire"));
        hw.authorized = false;
        hw.cleanup = false;
        advance(1);
        assert(hw.cuts == 2 && robotAuxBusy() && status()["aux"]["cleanupPending"] == true);
        hw.authorized = true;
        assert(!send("jogAcquire"));
        hw.cleanup = true;
        advance(1);
        assert(!robotAuxBusy() && send("jogAcquire"));
        hw.alive = false;
        advance(1);
        assert(!robotAuxBusy() && hw.cuts == 3);
    } else if (which == "emergency") {
        assert(send("jogAcquire") && send("jog", lease, 1, -1));
        assert(emergencyRobotAux() && hw.cuts == 1);
        assert(robotAuxCleanupPending());
        assert(!resetRobotAuxJogEmergency(hw));
        advance(10);
        assert(!robotAuxCleanupPending());
        assert(robotAuxBusy() && status()["aux"]["jogLocked"] == true && status()["aux"]["jog"].isNull());
        assert(!send("jogAcquire") && !resetRobotAuxJogEmergency(hw));
        hw.confirmed = hw.retrip = true;
        assert(!resetRobotAuxJogEmergency(hw));
        hw.retrip = false;
        Hardware stranger;
        assert(!resetRobotAuxJogEmergency(stranger) && resetRobotAuxJogEmergency(hw));
        assert(!robotAuxBusy() && send("jogAcquire") && hw.outputs == 1);
    } else if (which == "interrupt") {
        hw.cancelAdmission = true;
        assert(!send("jogAcquire") && !hw.reserved && !hw.outputs && !robotAuxBusy());
        hw.cancelAdmission = false;
        driving = hw.interrupt = true;
        assert(!send("beep", 42, 1) && hw.cuts == 1 && robotAuxBusy());
        advance(1);
        assert(!robotAuxBusy());
        assert(send("gimbal", 42, 2, -20));
        owner = false;
        advance(1);
        assert(hw.cuts == 2 && !robotAuxBusy());
    } else assert(false);
}
