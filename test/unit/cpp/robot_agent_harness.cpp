#include "robot/RobotAgent.h"
#include "robot/MotionTelemetry.h"
#include <cmath>
#include "MicroRosTransport.h"
#include "core/MemoryBudget.h"
#include "core/RuntimeFeatureManager.h"
#include "core/WorkerPoolBudget.h"
#include <Arduino.h>
#include <esp_timer.h>
#include <initializer_list>
#if FASTBEE_ENABLE_MICRO_ROS_UDP
#include <WiFi.h>
#endif

using namespace FastBee::Robot;
namespace Budget = FastBee::MemoryBudget;
namespace Host = AgentHost;
namespace Wire = FastBee::Robot::MicroRosTransport;

#if FASTBEE_ENABLE_MICRO_ROS_ODOMETRY
namespace FastBee::Robot {
enum class OdomMode { Missing, Valid, Duplicate, Rebound, Stale };
static OdomMode mode = OdomMode::Missing;
static uint64_t originalUs;
bool readMotionOdometry(MotionOdomFrame& frame) {
    if (mode == OdomMode::Missing) return false;
    frame.bindingUs = mode == OdomMode::Rebound ? 2 : 1;
    frame.sampledUs = mode == OdomMode::Duplicate ? originalUs :
        uint64_t(esp_timer_get_time()) - (mode == OdomMode::Stale ? 60000 : 12000);
    frame.pose.valid = true;
    frame.pose.xM = 1.25;
    frame.pose.yM = -2;
    frame.pose.yawRad = -1;
    frame.pose.speedMps = -0.25f;
    frame.pose.yawRadps = 0.5f;
    strcpy(frame.reference.frame, "odom");
    strcpy(frame.reference.childFrame, "base_link");
    for (unsigned i = 0; i < 6; ++i) {
        frame.reference.poseVariance[i] = float(i + 1);
        frame.reference.twistVariance[i] = float(i + 10);
    }
    return true;
}
}
#endif

// Keep the client state machine intact. Only the transport and ESP APIs are fake.
namespace FastBee::Robot::MicroRosTransport {
unsigned probes = 0, connects = 0, adds = 0, sends = 0, closes = 0;
bool reachable = true, clean = true, opened = false;
uint32_t lastSequence = 0, lastSample = 0, probeDurationMs = 0;
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
bool leased = false;
MicroRosHooks hooks;
#endif

uint32_t now() { return millis(); }
uint32_t jitter() { return 0; }

bool probe(const MicroRosConfig& c, const MicroRosHooks& h, const char* address) {
    assert(!opened && c.count == 1 && c.domain == 6);
    assert(!strcmp(c.node, "fastbee") && !strcmp(c.nameSpace, "/"));
    assert(h.sample && !h.input && !h.authorized);
    assert(!strcmp(c.mappings[0].topic, c.mappings[0].type == MicroRosType::Odometry ? "/odom_raw" : "/uptime"));
#if FASTBEE_ENABLE_MICRO_ROS_UDP
    assert(h.staReady && h.staReady(h.context) && !h.resolve);
    assert(!strcmp(address, "192.0.2.23") && !strcmp(c.host, address) && c.port == 8888);
#else
    assert(!c.host[0] && !c.port && !h.staReady && h.context == &leased);
    hooks = h;
    assert(!leased && hooks.serial.acquire(hooks.context));
    assert(hooks.serial.owned(hooks.context));
#endif
    opened = true;
    ++probes;
    Host::timeMs += probeDurationMs;
    return reachable;
}

bool connect(const MicroRosConfig&) {
    assert(opened && reachable);
    ++connects;
    return true;
}
bool add(uint8_t index, const MicroRosMapping& mapping, const char* absolute) {
    assert(opened && index == 0 && !mapping.subscribe && mapping.hz == 1);
    if (mapping.type == MicroRosType::Odometry) {
        assert(!strcmp(absolute, "/odom_raw") && !strcmp(mapping.source, "base") && mapping.maxAgeMs == 59);
    } else {
        assert(!strcmp(absolute, "/uptime") && !strcmp(mapping.source, "uptimeSeconds"));
        assert(mapping.type == MicroRosType::Float32);
    }
    ++adds;
    return true;
}
bool synchronize() { return opened; }
bool ping() { return opened; }
bool poll() { return opened; }
bool take(uint8_t, MicroRosType, MicroRosInput&, bool&) {
    assert(false && "A trial publisher must never receive commands");
    return false;
}
bool publish(uint8_t index, const MicroRosMapping& mapping, const MicroRosSample& sample, uint32_t ageMs) {
    assert(opened && !index);
    assert(sample.sequence && sample.sequence > lastSequence);
#if FASTBEE_ENABLE_MICRO_ROS_ODOMETRY
    if (mapping.type == MicroRosType::Odometry) {
        assert(mode == OdomMode::Valid && ageMs == 12 && !strcmp(sample.frame, "odom") && sample.odometry);
        const auto& m = *sample.odometry;
        assert(!strcmp(m.childFrame, "base_link") && m.position.x == 1.25 && m.position.y == -2);
        assert(m.linearVelocity.x == -0.25 && m.angularVelocity.z == 0.5);
        assert(std::abs(m.orientation.z - std::sin(-0.5)) < 1e-8);
        assert(std::abs(m.orientation.w - std::cos(-0.5)) < 1e-8);
        assert(m.poseCov[0] == 1 && m.poseCov[35] == 6 && m.twistCov[35] == 15 && !m.poseCov[1]);
    } else
#endif
    {
        assert(mapping.type == MicroRosType::Float32 && !ageMs && sample.sampledMs == millis());
        assert(sample.scalar.f32 == static_cast<float>(esp_timer_get_time() / 1000000.0));
    }
    lastSequence = sample.sequence;
    lastSample = sample.sampledMs;
    ++sends;
    return true;
}
bool close() {
    assert(opened);
    ++closes;
    if (!clean) return false;
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
    assert(leased && hooks.serial.release(hooks.context) && !leased);
#endif
    opened = false;
    return true;
}
}  // namespace FastBee::Robot::MicroRosTransport

namespace {
auto& flags = FastBee::RuntimeFeatureManager::instance();

RobotRosConfig draft() {
    RobotRosConfig c;
#if FASTBEE_ENABLE_MICRO_ROS_UDP
    strcpy(c.host, "192.0.2.23");
#endif
    c.domain = 6;
    c.mappingCount = 1;
    auto& m = c.mappings[0];
    strcpy(m.topic, "/uptime");
    strcpy(m.source, "uptimeSeconds");
    strcpy(m.direction, "pub");
    strcpy(m.type, "Float32");
    m.hz = 1;
    return c;
}

void state(const char* expected, const char* reason = "", unsigned sent = 0) {
    JsonDocument doc;
    robotAgentStatus(doc.to<JsonObject>());
    assert(doc["rosEnabled"].is<bool>() && doc["rosEnabled"] == flags.ros);
    const auto info = doc["agent"].as<JsonObjectConst>();
    assert(info["state"] == expected && info["reason"] == reason);
    assert(info["rx"] == 0u && info["tx"] == sent);
}

void start(const RobotRosConfig& c, bool probe, const char* error = nullptr) {
    JsonDocument doc;
    const unsigned before = Host::created;
    const char* result = startRobotAgent(c, probe, doc.to<JsonObject>());
    if (error) {
        assert(result && !strcmp(error, result) && doc["accepted"].isNull());
        assert(Host::created == before);
    } else {
        assert(!result && doc["accepted"] == true && doc["physicalConfirmed"].isNull());
        assert(Host::pending && Host::created == before + 1 && robotAgentBusy());
        state("starting");
    }
}

void disconnect(const char* error = nullptr) {
    JsonDocument doc;
    const char* result = disconnectRobotAgent(doc.to<JsonObject>());
    if (error) {
        assert(result && !strcmp(result, error) && doc["accepted"].isNull());
    } else {
        assert(!result && doc["accepted"] == true && doc["physicalConfirmed"].isNull());
    }
}

#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
MicroRosSerial serial() {
    MicroRosSerial s;
    s.kind = MicroRosSerial::Kind::Uart;
    s.controller = 1;
    s.baud = 115200;
    s.exclusive = true;
    s.sharesLogs = s.sharesConsole = false;
    s.acquire = [](void* p) { *static_cast<bool*>(p) = true; return true; };
    s.release = [](void* p) { *static_cast<bool*>(p) = false; return true; };
    s.owned = [](void* p) { return *static_cast<bool*>(p); };
    s.read = [](void*, uint8_t*, size_t, uint32_t) { return size_t(0); };
    s.write = [](void*, const uint8_t*, size_t n, uint32_t) { return n; };
    return s;
}

void transportAdmission() {
    start(draft(), false, "SERIAL_LEASE_REQUIRED");
    auto reject = [](auto mutate) {
        auto lease = serial();
        mutate(lease);
        assert(!bindRobotSerial(&lease, &Wire::leased));
    };
    reject([](auto& s) { s.kind = MicroRosSerial::Kind::None; });
    reject([](auto& s) { s.controller = 0; });
    reject([](auto& s) { s.controller = 3; });
    reject([](auto& s) { s.baud = 0; });
    reject([](auto& s) { s.exclusive = false; });
    reject([](auto& s) { s.sharesLogs = true; });
    reject([](auto& s) { s.sharesConsole = true; });
    reject([](auto& s) { s.acquire = nullptr; });
    reject([](auto& s) { s.release = nullptr; });
    reject([](auto& s) { s.owned = nullptr; });
    reject([](auto& s) { s.read = nullptr; });
    reject([](auto& s) { s.write = nullptr; });
    start(draft(), true, "SERIAL_LEASE_REQUIRED");
    const auto lease = serial();
    assert(bindRobotSerial(&lease, &Wire::leased));
    assert(!bindRobotSerial(&lease, &Wire::leased));
}
#else
void transportAdmission() {
    WiFi.online = false;
    start(draft(), false, "STA_OR_ENDPOINT_REQUIRED");
    WiFi.online = true;
    auto c = draft();
    c.host[0] = 0;
    start(c, true, "STA_OR_ENDPOINT_REQUIRED");
    c = draft();
    c.port = 0;
    start(c, false, "STA_OR_ENDPOINT_REQUIRED");
    c = draft();
    for (const char* host : {"agent.local", "0.1.2.3", "127.0.0.1", "224.0.0.1",
                             "192.0.2.255", "192.0.2.023", "192.0.2.256"}) {
        strcpy(c.host, host);
        start(c, true, "UNICAST_IPV4_REQUIRED");
    }
}
#endif

void admission() {
    state("stopped");
    for (bool* flag : {&flags.robot, &flags.ros, &flags.robotReady, &flags.rosReady}) {
        *flag = false;
        start(draft(), false, "ROS_NOT_ADMITTED");
        state("stopped");
        *flag = true;
    }
    transportAdmission();
    auto reject = [](auto mutate) {
        auto c = draft();
        mutate(c);
        start(c, false, "TRIAL_MAPPING_REQUIRED");
    };
    reject([](auto& c) { c.mappingCount = 0; });
    reject([](auto& c) { c.mappingCount = 2; });
    reject([](auto& c) { c.mappings[0].hz = 2; });
    reject([](auto& c) { strcpy(c.mappings[0].direction, "sub"); });
    reject([](auto& c) { strcpy(c.mappings[0].type, "Int32"); });
    reject([](auto& c) { strcpy(c.mappings[0].source, "arbitrary"); });
#if FASTBEE_ROBOT_PROFILE == 5
    Budget::psramLargest = 0;
    Budget::largest = 64 * 1024;
    for (auto* limit : {&Budget::freeBytes, &Budget::largest}) {
#else
    for (auto* limit : {&Budget::freeBytes, &Budget::largest, &Budget::psramLargest}) {
#endif
        --*limit;
        start(draft(), false, "ROS_BUDGET");
        ++*limit;
    }
    Host::canCreate = false;
    start(draft(), false, "TASK_UNAVAILABLE");
    state("stopped", "TASK_UNAVAILABLE");
    assert(!Host::created && !Host::pending && !robotAgentBusy());
    Host::canCreate = true;
}

void cancellationAndBudgets() {
    start(draft(), false);
    start(draft(), true, "AGENT_BUSY");
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
    assert(!bindRobotSerial(nullptr, nullptr));
#endif
    disconnect();
    state("stopping");
    assert(robotAgentBusy());
    Host::dispatch();
    state("stopped");
    assert(!robotAgentBusy());

    start(draft(), true);
    flags.robotReady = false;
    pollRobotAgent();
    state("stopping");
    Host::dispatch();
    state("stopped", "ROS_NOT_ADMITTED");
    flags.robotReady = true;

    start(draft(), false);
    Budget::freeBytes = FastBee::WorkerPoolBudget::POST_WORKER_FREE - 1;
    Host::dispatch();
    state("stopped", "INTERNAL_RAM_LOW");
    Budget::freeBytes = 109 * 1024;

    start(draft(), true);
    Host::timeMs = UINT32_MAX - 100;
    Host::advanceOnRead = 5000;
    Host::dispatch();
    Host::advanceOnRead = 0;
    state("stopped", "PROBE_TIMEOUT");
    assert(!Wire::probes && !robotAgentBusy());
}

void probesOnly() {
#if FASTBEE_ENABLE_MICRO_ROS_UDP
    start(draft(), true);
    WiFi.online = false;
    Host::dispatch();
    state("unreachable", "sta-offline");
    assert(!Wire::probes);
    WiFi.online = true;
#endif
    auto c = draft();
    start(c, true);
    c = {};  // The task must own a snapshot, independent of subsequent edits.
    Host::dispatch();
    state("reachable");
    assert(!robotAgentBusy() && !Wire::opened);
    Wire::reachable = false;
    start(draft(), true);
    Host::dispatch();
    Wire::reachable = true;
    state("unreachable", "agent-unreachable");
    assert(!robotAgentBusy() && Wire::probes == 2 && Wire::closes == 2);
    for (uint32_t duration : {4999u, 5000u}) {
        start(draft(), true);
        Host::timeMs = UINT32_MAX - 100;
        Wire::probeDurationMs = duration;
        Host::dispatch();
        if (duration < 5000) state("reachable");
        else state("stopped", "PROBE_TIMEOUT");
        assert(!robotAgentBusy() && !Wire::opened);
    }
    Wire::probeDurationMs = 0;
    assert(Wire::probes == 4 && Wire::closes == 4);
    assert(!Wire::connects && !Wire::adds && !Wire::sends);
}

void sessions() {
    start(draft(), false);
    Host::dispatch([] {
        if (!Wire::sends) return;
        static const uint32_t first = Wire::lastSample;
        if (Wire::sends == 1) return;
        assert(Wire::lastSample - first >= 1000);
        state("running", "", 2);
        disconnect();
        state("stopping", "", 2);
    });
    state("stopped", "", 2);
    assert(!robotAgentBusy() && !Wire::opened && Wire::sends == 2);
    // Cancelling before dispatch must not resurrect the previous two transmissions.
    const auto beforeCancel = Wire::probes;
    start(draft(), true);
    disconnect();
    state("stopping");
    Host::dispatch();
    state("stopped");
    assert(!robotAgentBusy() && Wire::probes == beforeCancel);
    disconnect();
    state("stopped");

    start(draft(), false);
    Host::dispatch([] {
        if (Wire::sends == 2) return;
        state("running", "", 1);
        flags.ros = false;
        pollRobotAgent();
        state("stopping", "", 1);
    });
    state("stopped", "ROS_NOT_ADMITTED", 1);
    assert(!robotAgentBusy() && !Wire::opened && Wire::sends == 3);
    flags.ros = true;

    start(draft(), false);
    flags.rosReady = false;
    Host::dispatch();
    state("stopped", "ROS_NOT_ADMITTED");
    assert(!robotAgentBusy() && Wire::probes == beforeCancel + 1);
    flags.rosReady = true;

    start(draft(), false);
    Host::dispatch([] { Budget::largest = FastBee::WorkerPoolBudget::POST_WORKER_LARGEST - 1; });
    state("stopped", "INTERNAL_RAM_LOW");
    Budget::largest = (FASTBEE_ROBOT_PROFILE == 5 ? 64 : 36) * 1024;
    assert(!robotAgentBusy() && !Wire::opened && Wire::connects == 2 && Wire::adds == 2);
    assert(Wire::probes == Wire::closes);
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
    assert(!Wire::leased && bindRobotSerial(nullptr, nullptr));
    start(draft(), false, "SERIAL_LEASE_REQUIRED");
    auto lease = serial();
    lease.kind = MicroRosSerial::Kind::UsbCdc;
    lease.baud = 0;
    assert(bindRobotSerial(&lease, &Wire::leased));
#endif
}

#if FASTBEE_ENABLE_MICRO_ROS_ODOMETRY
void odometrySession() {
    auto c = draft();
    auto& item = c.mappings[0];
    strcpy(item.source, "base");
    strcpy(item.type, "Odometry");
    strcpy(item.topic, "/odom");
    start(c, false, "TRIAL_MAPPING_REQUIRED");
    strcpy(item.topic, "/odom_raw");
    start(c, false, "MOTION_ODOMETRY_REQUIRED");
    item.hz = 20;
    start(c, false, "TRIAL_MAPPING_REQUIRED");
    item.hz = 1;
    for (auto fault : {OdomMode::Missing, OdomMode::Duplicate, OdomMode::Rebound, OdomMode::Stale}) {
        mode = OdomMode::Valid;
        originalUs = uint64_t(esp_timer_get_time()) - 12000;
        const auto before = Wire::sends;
        start(c, false);
        mode = fault;
        Host::dispatch([] {
            JsonDocument doc;
            robotAgentStatus(doc.to<JsonObject>());
            const auto agent = doc["agent"].as<JsonObjectConst>();
            if (agent["skipped"] == 1) mode = OdomMode::Valid;
            if (agent["tx"] == 1) {
                assert(agent["synchronized"] == true && agent["skipped"] == 1);
                disconnect();
            }
        });
        assert(Wire::sends == before + 1 && !robotAgentBusy());
    }
}
#endif

void quarantine() {
    Wire::clean = false;
    Wire::probeDurationMs = 5001;  // Failed cleanup has precedence over a late reply.
    start(draft(), true);
    Host::dispatch();
    state("blocked", "cleanup-unconfirmed");
    const auto closes = Wire::closes;
    assert(robotAgentBusy() && Wire::opened);
    disconnect("CLEANUP_UNCONFIRMED");
    start(draft(), false, "AGENT_BUSY");
    assert(Wire::closes == closes && !Host::pending);
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
    assert(Wire::leased && !bindRobotSerial(nullptr, nullptr));
#endif
}
}  // namespace

int main() {
    admission();
    cancellationAndBudgets();
    probesOnly();
    sessions();
#if FASTBEE_ENABLE_MICRO_ROS_ODOMETRY
    odometrySession();
#endif
    quarantine();  // Intentionally permanent. No retries or fresh tasks after failed cleanup.
}
