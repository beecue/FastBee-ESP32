#include "robot/MicroRosClient.h"
#include "MicroRosTransport.h"
#include "MicroRosValidation.h"
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
#include "../../../scripts/robot-ros/standalone/Telemetry.h"
#endif

#include <cassert>
#include <cmath>
#include <cstring>
#include <initializer_list>

using namespace FastBee::Robot;
using T = MicroRosType;

namespace {
struct Fixture {
    uint32_t ms = 0;
    bool online = true, reachable = true, connect = true, sync = true, ping = true;
    bool published = true, clean = true, authorized = false, available = true, pending = false;
    int failIndex = -1;
    unsigned probes = 0, connects = 0, creates = 0, closes = 0, released = 0, sends = 0;
    unsigned inputs = 0, revokes = 0;
    uint32_t seq = 1, age = 0, generation = 0;
    float scalar = 0.25f;
    double velocity = 0.1;
} f;

MicroRosMapping mapping(const char* topic, const char* source, T type = T::Float32, bool sub = false) {
    MicroRosMapping m;
    strcpy(m.topic, topic);
    strcpy(m.source, source);
    m.type = type;
    m.subscribe = sub;
    return m;
}

MicroRosConfig config() {
    MicroRosConfig c;
#if FASTBEE_ENABLE_MICRO_ROS_UDP
    strcpy(c.host, "192.0.2.20");
    c.port = 8888;
#endif
    strcpy(c.node, "fastbee");
    strcpy(c.nameSpace, "/unit");
    c.count = 1;
    c.mappings[0] = mapping("telemetry", "uptimeSeconds");
    return c;
}

MicroRosHooks hooks() {
    MicroRosHooks h;
    h.staReady = [](void*) { return f.online; };
    h.sample = [](void*, const MicroRosMapping&, MicroRosSample& s) {
        s.sampledMs = f.ms - f.age;
        s.sequence = f.seq;
        s.scalar.f32 = f.scalar;
        return f.available;
    };
    h.releaseSample = [](void*, const MicroRosSample&) { ++f.released; };
    h.authorized = [](void*, const MicroRosMapping&, uint32_t g) { return f.authorized && g == f.generation; };
    h.input = [](void*, const MicroRosMapping&, const MicroRosInput& in) {
        assert(in.generation == f.generation);
        ++f.inputs;
        return true;
    };
    h.revoke = [](void*, uint32_t) { ++f.revokes; f.authorized = false; };
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
    auto& p = h.serial;
    p.kind = MicroRosSerial::Kind::Uart;
    p.controller = 1;
    p.baud = 115200;
    p.exclusive = true;
    p.sharesConsole = p.sharesLogs = false;
    p.acquire = [](void*) { return true; };
    p.owned = [](void*) { return f.online; };
    p.release = [](void*) { return f.clean; };
    p.read = [](void*, uint8_t*, size_t, uint32_t) { return size_t(0); };
    p.write = [](void*, const uint8_t*, size_t n, uint32_t) { return n; };
#endif
    return h;
}

auto& client = microRosClient();
bool state(const char* name) { return strcmp(client.status().state, name) == 0; }

void untilRunning() {
    for (unsigned i = 0; i < 12 && !state("running"); ++i) client.tick();
    assert(state("running") && client.status().generation);
}
}  // namespace

// Only the transport boundary is replaced. The real validator, state machine, scheduling
// and callback gates are compiled and linked. No ROS agent or hardware result is implied.
namespace FastBee::Robot::MicroRosTransport {
uint32_t now() { return f.ms; }
uint32_t jitter() { return 5; }
bool probe(const MicroRosConfig&, const MicroRosHooks&, const char* host) {
    ++f.probes;
#if FASTBEE_ENABLE_MICRO_ROS_UDP
    assert(!strcmp(host, "192.0.2.20"));
#else
    assert(!*host);
#endif
    return f.reachable;
}
bool connect(const MicroRosConfig&) { ++f.connects; return f.connect; }
bool add(uint8_t i, const MicroRosMapping&, const char* topic) {
    if (!i) assert(!strcmp(topic, "/unit/telemetry"));
    ++f.creates;
    return i != f.failIndex;
}
bool synchronize() { return f.sync; }
bool ping() { return f.ping; }
bool poll() { return true; }
bool take(uint8_t, T, MicroRosInput& msg, bool& taken) {
    taken = f.pending;
    f.pending = false;
    msg.speedMps = f.velocity;
    return true;
}
bool publish(uint8_t, const MicroRosMapping&, const MicroRosSample& s, uint32_t age) {
    assert(s.scalar.f32 == f.scalar && age == f.age);
    ++f.sends;
    return f.published;
}
bool close() { ++f.closes; f.pending = false; return f.clean; }
}  // namespace FastBee::Robot::MicroRosTransport

namespace {
void validation() {
    auto c = config();
    assert(!microRosValidate(c));
    assert(microRosType("Float32") == T::Float32 && microRosType("float") == T::Invalid);
    c.domain = 102;
    assert(microRosValidate(c));
    c.domain = 101;
    assert(!microRosValidate(c));
    c.count = 9;
    assert(microRosValidate(c));
    c.count = 2;
    c.mappings[1] = mapping("/unit/telemetry", "other");
    assert(microRosValidate(c));
    c.mappings[1] = mapping("other", "other");
    c.mappings[1].hz = 10;
    assert(microRosValidate(c));
    c.mappings[1].hz = 9;
    assert(!microRosValidate(c));
    for (auto bad : {"", "/a/", "//b", "1abc", "x//y", "../c", "abc/~"}) {
        strcpy(c.mappings[0].topic, bad);
        assert(microRosValidate(c));
    }
    c = config();
    memset(c.node, 'x', sizeof(c.node));
    assert(microRosValidate(c));
    c = config();
    memset(c.mappings[0].topic, 'x', sizeof(c.mappings[0].topic));
    assert(microRosValidate(c));
#if FASTBEE_ENABLE_MICRO_ROS_UDP
    c = config();
    for (auto bad : {"", "127.0.0.1", "0.0.0.0", "224.0.0.1", "10.00.2.2", "10.2.3.256", "x:y", "a..b"}) {
        strcpy(c.host, bad);
        assert(microRosValidate(c));
    }
    strcpy(c.host, "agent.test");
    auto h = hooks();
    assert(!client.start(c, h));
    h.resolve = [](void*, const char*, char (&out)[16]) { strcpy(out, "192.0.2.20"); return true; };
    assert(client.start(c, h, true));
    client.tick();
    assert(state("reachable") && client.stop());
#else
    c = config();
    auto h = hooks();
    h.serial.sharesLogs = true;
    assert(!client.start(c, h));
    h.serial.sharesLogs = false;
    h.serial.controller = 0;
    assert(!client.start(c, h));
    h.serial.kind = MicroRosSerial::Kind::UsbCdc;
    h.serial.sharesConsole = true;
    assert(!client.start(c, h));
    h.serial.sharesConsole = false;
    assert(client.start(c, h));
    client.tick();
    f.online = false;
    client.tick();
    assert(state("backoff") && client.stop());
#endif
}

void lifecycle() {
    f = {};
    const auto c = config();
    auto h = hooks();
    h.sample = nullptr;
    assert(!client.start(c, h));
    assert(client.start(c, h, true));
    client.tick();
    assert(state("reachable") && !f.creates && !f.connects && f.closes == 1);
    f.reachable = false;
    assert(client.start(c, h, true));
    client.tick();
    assert(state("unreachable") && f.closes == 2);
    f = {};
    f.ms = UINT32_MAX - 100;
    f.reachable = false;
    assert(client.start(c, hooks()));
    assert(!client.start(c, hooks()));
    client.tick();
    assert(state("backoff") && f.probes == 1 && f.closes == 1);
    f.ms += 504;
    client.tick();
    assert(f.probes == 1);
    f.ms++;
    f.reachable = true;
    f.connect = false;
    client.tick();
    client.tick();
    assert(f.probes == 2 && f.closes == 2 && state("backoff"));
    f.connect = true;
    f.ms += 1005;
    untilRunning();
    client.tick();
    assert(f.sends == 1 && client.status().tx == 1);
    client.tick();
    assert(f.sends == 1 && f.released == 1);
    for (int i = 0; i < 4; ++i) {
        f.ms += 1000;
        if (i == 1) { f.seq++; f.age = 1001; }
        if (i == 2) { f.age = 0; f.scalar = NAN; }
        if (i == 3) f.available = false;
        client.tick();  // heartbeat
        client.tick();
    }
    assert(client.status().skipped == 4 && f.sends == 1 && f.released == 4);
    f.available = true;
    f.scalar = 2;
    f.published = false;
    f.ms += 1000;
    client.tick();
    client.tick();
    assert(state("backoff") && !client.status().generation && f.revokes == 1);
    f.ms += 505;
    f.published = true;
    untilRunning();
    f.ms += 1000;
    client.tick();
    client.tick();
    assert(f.sends == 2);  // do not re-send an ambiguous result
    assert(client.stop() && client.stop() && state("stopped"));
    for (unsigned i = 0; i < 100; ++i) {
        assert(client.start(c, hooks()));
        untilRunning();
        assert(client.stop());
    }
}

void commands() {
    f = {};
    auto c = config();
    c.count = 2;
    auto& m = c.mappings[1];
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
    m = mapping("cmd_vel", "chassis", T::Twist, true);
    assert(microRosValidate(c));
    m.maxAgeMs = 100;
    m.maxSpeedMps = 1;
    m.maxYawRadps = 2;
#else
    m = mapping("reported", "input", T::Bool, true);
#endif
    auto h = hooks();
    h.authorized = nullptr;
    assert(!client.start(c, h));
    for (int i = 0; i < 2; ++i) {
        f.failIndex = i;
        assert(client.start(c, hooks()));
        for (int j = 0; j < 4; ++j) client.tick();
        assert(state("backoff") && !client.status().generation && client.stop());
    }
    f = {};
    assert(client.start(c, hooks()));
    untilRunning();
    f.pending = true;
    client.tick();
    assert(!f.inputs && client.status().rejected == 1);
    f.generation = client.status().generation;
    f.authorized = true;
    f.pending = true;
    client.tick();
    assert(f.inputs == 1);
    f.pending = true;
    client.tick();
    assert(f.inputs == 1);
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
    f.velocity = 0;
    f.pending = true;
    client.tick();
    assert(f.inputs == 2);  // stop is not rate-limited
    for (double value : {5.0, double(NAN)}) {
        f.ms += 1000;
        client.tick();
        f.velocity = value;
        f.pending = true;
        client.tick();
        assert(f.inputs == 2);
    }
#endif
    f.ping = false;
    f.pending = true;
    f.ms += 1000;
    client.tick();
    assert(!f.authorized && !f.pending && f.revokes == 1 && state("backoff"));
    f.ms += 505;
    f.ping = true;
    untilRunning();
    assert(f.generation != client.status().generation);
    assert(client.stop());
}

#if FASTBEE_ENABLE_MICRO_ROS_SCAN
void frames() {
    auto c = config();
    c.count = 8;
    c.mappings[1] = mapping("scan", "lidar", T::LaserScan);
    c.mappings[2] = mapping("imu", "imu", T::Imu);
    c.mappings[3] = mapping("odom_raw", "base", T::Odometry);
    c.mappings[4] = mapping("cmd_vel", "chassis", T::Twist, true);
    c.mappings[4].maxSpeedMps = 1;
    c.mappings[4].maxYawRadps = 2;
    c.mappings[4].maxAgeMs = 100;
    c.mappings[5] = mapping("beep", "beep", T::UInt16, true);
    c.mappings[6] = mapping("servo_s1", "s1", T::Int32, true);
    c.mappings[7] = mapping("servo_s2", "s2", T::Int32, true);
    c.mappings[1].hz = 10;
    c.mappings[2].hz = c.mappings[3].hz = 20;
    assert(!microRosValidate(c));
    c.mappings[1].hz = 11;
    assert(microRosValidate(c));
    c.mappings[1].hz = 10;
    f = {};
    f.sync = false;
    assert(client.start(c, hooks()));
    for (int i = 0; i < 11; ++i) client.tick();
    assert(state("backoff") && !client.status().generation && client.stop());

    MicroRosSample s;
    strcpy(s.frame, "laser");
    float ranges[360];
    for (auto& x : ranges) x = 1.0f;
    MicroRosScan scan{0, 0.01745f, 0.0002f, 0.1f, 0.05f, 8.0f, ranges, nullptr, 360};
    s.scan = &scan;
    assert(MicroRosValidation::validSample(T::LaserScan, s));
    ranges[359] = INFINITY;
    assert(MicroRosValidation::validSample(T::LaserScan, s));
    ranges[359] = 0;
    assert(!MicroRosValidation::validSample(T::LaserScan, s));
    ranges[359] = 2;
    scan.count = 361;
    assert(!MicroRosValidation::validSample(T::LaserScan, s));
    MicroRosImu imu;
    s.imu = &imu;
    assert(MicroRosValidation::validSample(T::Imu, s));
    imu.hasOrientation = true;
    assert(!MicroRosValidation::validSample(T::Imu, s));
    imu.orientation.w = 1;
    assert(MicroRosValidation::validSample(T::Imu, s));
    MicroRosOdometry odom;
    s.odometry = &odom;
    strcpy(odom.childFrame, "base_link");
    assert(!MicroRosValidation::validSample(T::Odometry, s));
    odom.orientation.w = 1;
    assert(MicroRosValidation::validSample(T::Odometry, s));
}
#endif
}  // namespace

#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
void standaloneTelemetry() {
    namespace S = FastBee::Robot::Standalone;
    assert(S::matches(4u << 20, 0, 0));
    assert(S::matches(4u << 20, 2u << 20, 2u << 20));
    assert(!S::matches(8u << 20, 2u << 20, 2u << 20));
    assert(!S::matches(4u << 20, 0, 2u << 20));
    assert(!S::matches(4u << 20, 4u << 20, 4u << 20));
    assert(S::memoryReady(S::ramFloor, S::blockFloor));
    assert(!S::memoryReady(S::ramFloor - 1, S::blockFloor));
    assert(!S::memoryReady(S::ramFloor, S::blockFloor - 1));
    auto c = S::config();
    assert(!microRosValidate(c) && c.domain == 20 && c.count == 2);
    S::Telemetry source;
    MicroRosSample sample;
    assert(source.sample(c.mappings[0], sample, 1250000, 43210));
    assert(sample.scalar.f32 == 1.25f && sample.sampledMs == 1250 && sample.sequence == 1);
    assert(source.sample(c.mappings[1], sample, 1250500, 43210));
    assert(sample.scalar.i32 == 43210 && sample.sequence == 1);
    assert(!source.sample(c.mappings[1], sample, 0, 0));
    source.sequence[0] = UINT32_MAX;
    assert(source.sample(c.mappings[0], sample, (int64_t(UINT32_MAX) + 2) * 1000, 43210));
    assert(sample.sequence == 1 && sample.sampledMs == 1);
    c.mappings[0].subscribe = true;
    assert(!source.sample(c.mappings[0], sample, 0, 43210));
}
#endif

int main() {
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
    standaloneTelemetry();
#endif
    validation();
    lifecycle();
    commands();
#if FASTBEE_ENABLE_MICRO_ROS_SCAN
    frames();
#endif
    f = {};
    assert(client.start(config(), hooks()));
    untilRunning();
    f.clean = false;
    assert(!client.stop() && state("blocked"));
    assert(!client.stop() && f.closes == 1 && !client.start(config(), hooks()));
    client.tick();
    assert(f.closes == 1 && f.revokes == 1);
}
