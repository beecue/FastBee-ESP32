// Production draft, scheduling, type validation and grant state machines.
// Host-only boundaries replace SDK transport, physical sensors and output ports.
#include "robot/RobotAgent.h"
#include "robot/RobotAux.h"
#include "robot/RobotMotion.h"
#include "robot/RobotSensors.h"
#include "robot/MotionTelemetry.h"
#include "robot/RobotRosCache.h"
#include "RobotRosRuntime.h"
#include "MicroRosTransport.h"
#include "systems/ConfigStorage.h"
#include <Arduino.h>
#include <esp_timer.h>
#include <cmath>
#include <cstring>
#include <cassert>
#if FASTBEE_ENABLE_MICRO_ROS_UDP
#include <WiFi.h>
#endif

using namespace FastBee::Robot;
using Type = MicroRosType;
static uint32_t sensors = 1, cacheGeneration = 1, cacheSequence = 1;
static bool calibrated = true, stale = false, validFrame = true;
static uint32_t acquired, released, auxReleased, commands;
static uint64_t driver;

namespace FastBee::Robot {
uint32_t robotSensorsGeneration() { return sensors; }
static void mark(SenseSample& s) {
    s.valid = true;
    s.fault = SenseFault::None;
    s.sequence = millis();
    s.sampledMs = millis() - (stale ? 1100 : 1);
}
bool readRobotImu(ImuSample& s) {
    mark(s);
    s.calibrated = calibrated;
    s.gyroRadps[2] = -0.25f;
    s.accelMps2[0] = 9.8f;
    return true;
}
bool readRobotScan(LidarScan& s) {
    mark(s);
    s.durationMs = 100;
    s.sampledMs -= 100;
    for (unsigned i = 0; i < 360; ++i) s.rangesM[i] = s.intensities[i] = NAN;
    if (validFrame) {
        s.rangesM[270] = 1.25f;
        s.intensities[270] = 120;
    }
    return true;
}
bool readRobotBattery(BatterySample& s) {
    mark(s);
    s.volts = 11.5f;
    return true;
}
bool readRobotRosCache(const char* id, Type type, MicroRosSample& out, uint64_t& binding) {
    if (std::strcmp(id, "room.temp") || type != Type::Float32) return false;
    binding = cacheGeneration;
    out.sequence = cacheSequence;
    out.sampledMs = millis();
    out.scalar.f32 = 20.5f;
    return true;
}
bool readMotionOdometry(MotionOdomFrame& s) {
    std::strcpy(s.reference.frame, "odom");
    std::strcpy(s.reference.childFrame, "base_link");
    s.pose.valid = true;
    s.pose.xM = 2;
    s.sampledUs = esp_timer_get_time() - 2000;
    s.bindingUs = 1;
    return true;
}
bool robotRosAcquire(uint64_t actor, uint64_t, uint64_t& lease) {
    assert(!driver && robotRosActorCurrent(actor));
    driver = actor;
    lease = ++acquired;
    return true;
}
bool robotRosLeaseOwned(uint64_t actor, uint64_t lease) { return actor == driver && lease == acquired; }
bool robotRosDrive(uint64_t actor, uint64_t lease, uint32_t sequence, uint64_t, float speed, float yaw) {
    assert(robotRosLeaseOwned(actor, lease) && sequence == 1 && speed == 0.25f && yaw == 0);
    ++commands;
    return true;
}
bool robotRosPulse(uint64_t actor, uint64_t lease, uint32_t sequence, uint64_t, RobotRosPulse kind, int32_t v) {
    assert(robotRosLeaseOwned(actor, lease));
    assert((sequence == 2 && kind == RobotRosPulse::Pan && v == 5) ||
           (sequence == 3 && kind == RobotRosPulse::Tilt && v == -5) ||
           (sequence == 4 && kind == RobotRosPulse::Beep && v == 1));
    ++commands;
    return true;
}
void releaseRobotRosMotion(uint64_t actor, uint64_t lease) {
    assert(robotRosLeaseOwned(actor, lease) && !robotRosActorCurrent(actor));
    ++released;
    driver = 0;
}
void releaseRobotRosAux(uint64_t, uint64_t) { ++auxReleased; }
} // namespace FastBee::Robot

struct Authority final : RobotRosAuthority {
    RobotRosPermit edge;
    unsigned proof = 0, cuts = 0;
    bool staleProof = false;
    bool review(const RobotRosConfig& draft, RobotRosApproval& approval) const override {
        approval = {77, 0.5f, 1.0f};
        return draft.domain == 20;
    }
    RobotRosPermit observe(uint32_t) const override {
        auto p = edge;
        p.observedUs = esp_timer_get_time();
        return p;
    }
    bool consume(const MicroRosMapping&, const MicroRosInput&, RobotRosProof& out) override {
        out = {edge.generation, edge.serial, ++proof, uint64_t(esp_timer_get_time()) - (staleProof ? 110000 : 0)};
        return true;
    }
    void inhibit(uint32_t, uint32_t) override { ++cuts; }
    void arm(uint32_t generation, uint32_t serial) {
        const uint64_t now = esp_timer_get_time();
        edge = {77, generation, serial, now, now, now + 500000, true, true, true};
        proof = 0;
    }
} board;

namespace FastBee::Robot::MicroRosTransport {
unsigned polls = 0, adds = 0, mask = 0;
uint32_t now() { return millis(); }
uint32_t jitter() { return 0; }
bool probe(const MicroRosConfig& config, const MicroRosHooks&, const char*) { return config.count == 8; }
bool connect(const MicroRosConfig&) { return true; }
bool add(uint8_t i, const MicroRosMapping& m, const char* name) {
    assert(i == adds && m.subscribe == (i >= 4) && !std::strcmp(name, m.topic));
    ++adds;
    return true;
}
bool synchronize() { return true; }
bool ping() { return true; }
bool poll() { ++polls; return true; }
bool take(uint8_t i, Type type, MicroRosInput& out, bool& taken) {
    // The very first Twist precedes the physical edge and must be discarded.
    taken = (polls == 1 && i == 4) || polls + 2 == i;
    if (type == Type::Twist) out.speedMps = 0.25;
    if (type == Type::Int32) out.scalar.i32 = i == 5 ? 5 : -5;
    if (type == Type::UInt16) out.scalar.u16 = 1;
    return true;
}
bool publish(uint8_t i, const MicroRosMapping&, const MicroRosSample& s, uint32_t age) {
    assert(i < 4 && s.sequence);
    if (i == 0) assert(s.scalar.f32 == 11.5f && age == 1);
    if (i == 1) assert(!std::strcmp(s.frame, "imu_link") && !s.imu->hasOrientation &&
                       s.imu->angularVelocity.z == -0.25 && s.imu->linearAcceleration.x == 9.8f);
    if (i == 2) assert(s.odometry->position.x == 2 && !std::strcmp(s.frame, "odom") && age == 2);
    if (i == 3) assert(!std::strcmp(s.frame, "laser") && s.scan->count == 360 && age == 101 &&
                       s.scan->angleIncrement < 0 && s.scan->ranges[270] == 1.25f &&
                       std::isinf(s.scan->ranges[0]) && s.scan->intensities[0] == 0);
    mask |= 1u << i;
    return true;
}
bool close() { return true; }
} // namespace FastBee::Robot::MicroRosTransport

static void controlFaults(const RobotRosConfig& draft) {
    RobotRosRuntime runtime;
    assert(!runtime.prepare(draft, false));
    MicroRosHooks hooks;
    RosControl::hooks(hooks);
    RosControl::start(runtime.approval);
    const auto& m = runtime.config.mappings[4];
    MicroRosInput msg;
    msg.speedMps = 0.25;
    for (uint32_t generation = 2; generation <= 6; ++generation) {
        msg.generation = generation;
        RosControl::poll(generation);
        assert(!hooks.authorized(nullptr, m, generation) && !driver);
        ++AgentHost::timeMs;
        board.arm(generation, generation);
        board.edge.isolatedLink = false;
        RosControl::poll(generation);
        assert(!driver);
        board.edge.isolatedLink = true;
        RosControl::poll(generation);
        assert(driver && hooks.authorized(nullptr, m, generation));
        assert(!hooks.authorized(nullptr, m, generation - 1));
        hooks.revoke(nullptr, generation - 1);
        ++AgentHost::timeMs;
        if (generation == 2) {
            board.staleProof = true;
            assert(!hooks.input(nullptr, m, msg));
            board.staleProof = false;
        } else if (generation == 3) {
            assert(hooks.input(nullptr, m, msg));
            board.proof = 0;
            ++AgentHost::timeMs;
            assert(!hooks.input(nullptr, m, msg)); // replay
        } else if (generation == 4) {
            board.edge.expiresUs += 1000; // a renewal cannot extend a grant
        } else if (generation == 5) {
            hooks.denied(nullptr, generation);
        } else {
            RosControl::cancel();
            assert(!robotRosActorCurrent(driver));
            hooks.revoke(nullptr, generation);
        }
        RosControl::poll(generation);
        assert(!driver && !hooks.authorized(nullptr, m, generation));
        hooks.revoke(nullptr, generation);
    }
}

int main() {
    JsonDocument doc;
    assert(!deserializeJson(doc, R"({"revision":0,"ros":{"transport":"udp","host":"192.0.2.37",
        "node":"bot","namespace":"/","port":8888,"domain":20,"mappings":[
        {"direction":"pub","topic":"/battery","type":"Float32","source":"battery","hz":10},
        {"direction":"pub","topic":"/imu","type":"Imu","source":"imu","hz":20},
        {"direction":"pub","topic":"/odom_raw","type":"Odometry","source":"base","hz":20},
        {"direction":"pub","topic":"/scan","type":"LaserScan","source":"scan","hz":10},
        {"direction":"sub","topic":"/cmd_vel","type":"Twist","source":"cmd_vel","hz":20},
        {"direction":"sub","topic":"/servo_s1","type":"Int32","source":"servo_s1","hz":10},
        {"direction":"sub","topic":"/servo_s2","type":"Int32","source":"servo_s2","hz":10},
        {"direction":"sub","topic":"/beep","type":"UInt16","source":"beep","hz":1}]}})"));
    RobotConfig active;
    auto& disk = ConfigStorage::getInstance();
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
    doc["ros"]["transport"] = "serial";
    doc["ros"]["host"] = "";
    assert(!std::strcmp(updateRobotConfig(doc.as<JsonVariantConst>(), active), "serial-scan-unverified"));
    assert(!disk.writes);
    doc["ros"]["mappings"].as<JsonArray>().remove(3);
    assert(!updateRobotConfig(doc.as<JsonVariantConst>(), active) && active.ros.mappingCount == 7);
#else
    doc["dryRun"] = true;
    assert(!updateRobotConfig(doc.as<JsonVariantConst>(), active) && !disk.writes);
    doc.remove("dryRun");
    assert(!updateRobotConfig(doc.as<JsonVariantConst>(), active) && disk.writes == 1);
    RobotConfig reloaded;
    assert(!loadRobotConfig(reloaded) && reloaded.ros.mappingCount == 8 && reloaded.revision == 1);
    assert(!std::strcmp(reloaded.ros.mappings[7].source, "beep"));
    doc["revision"] = 1;
    auto reject = [&](unsigned i, const char* key, auto value) {
        auto bad = doc;
        bad["ros"]["mappings"][i][key] = value;
        assert(updateRobotConfig(bad.as<JsonVariantConst>(), active) && disk.writes == 1 && active.revision == 1);
    };
    reject(0, "topic", "/tf");
    reject(1, "topic", "/battery");
    reject(3, "hz", 11);
    reject(4, "topic", "/unknown");
    reject(4, "approved", true);
    reject(5, "source", "servo_s2");
    reject(6, "type", "UInt16");
    reject(7, "direction", "pub");
    RobotRosRuntime source;
    auto cache = active.ros;
    cache.mappingCount = 1;
    std::strcpy(cache.mappings[0].source, "cache.room.temp");
    std::strcpy(cache.mappings[0].topic, "/room");
    assert(!source.prepare(cache, false));
    MicroRosSample sample;
    const auto& key = source.config.mappings[0];
    assert(!source.read(key, sample)); // initial sample is never replayed
    ++cacheSequence;
    assert(source.read(key, sample) && sample.scalar.f32 == 20.5f);
    ++cacheGeneration;
    ++cacheSequence;
    assert(!source.read(key, sample));
    auto& draft = active.ros;
    JsonDocument reply;
    assert(!std::strcmp(startRobotAgent(draft, false, reply.to<JsonObject>()), "ROS_CONTROL_REVIEW_REQUIRED"));
    assert(!startRobotAgent(draft, true, reply.to<JsonObject>()));
    AgentHost::dispatch();
    assert(!MicroRosTransport::adds && !driver);
    assert(installRobotRosAuthority(board) && !installRobotRosAuthority(board));
    auto unavailable = [&]() {
        assert(!std::strcmp(startRobotAgent(draft, false, reply.to<JsonObject>()), "ROS_BINDING_UNAVAILABLE"));
        assert(!robotAgentBusy());
    };
    calibrated = false;
    unavailable();
    calibrated = true;
    stale = true;
    unavailable();
    stale = false;
    validFrame = false;
    unavailable();
    validFrame = true;
    assert(!startRobotAgent(draft, false, reply.to<JsonObject>()));
    AgentHost::dispatch([] {
        JsonDocument report;
        robotAgentStatus(report.to<JsonObject>());
        auto agent = report["agent"];
        assert(agent["busy"] == true && agent["multiMapping"] == true);
        if (agent["state"] == "running" && !board.edge.serial) {
            assert(agent["controlArmed"] == false);
            board.arm(agent["generation"].as<uint32_t>(), 1);
        }
        if (MicroRosTransport::polls == 7) WiFi.online = false;
        if (agent["state"] == "backoff") {
            assert(agent["rejected"] == 1 && agent["rx"] == 5 && agent["controlArmed"] == false);
            assert(!disconnectRobotAgent(JsonObject{}));
        }
    });
    assert(MicroRosTransport::adds == 8 && MicroRosTransport::mask == 15 && commands == 4);
    assert(!driver && acquired == 1 && released == 1 && auxReleased == 1 && board.cuts == 1);
    controlFaults(draft);
    assert(acquired == 6 && released == 6 && auxReleased == 6 && board.cuts == 6 && commands == 5);
#endif
}
