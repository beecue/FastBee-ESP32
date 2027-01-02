#include "robot/MicroRosClient.h"
#include "robot_ros_client_sdk.h"

using namespace FastBee::Robot;
using mock::api;

namespace {
auto& client = microRosClient();
bool state(const char* expected) { return !std::strcmp(client.status().state, expected); }

MicroRosConfig config() {
    MicroRosConfig c;
    c.domain = 20;
    std::strcpy(c.node, "demo");
    std::strcpy(c.nameSpace, "/demo");
    std::strcpy(c.mappings[0].topic, "data");
    std::strcpy(c.mappings[0].source, "telemetry");
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
    c.count = 1;
    c.mappings[0].type = MicroRosType::Float32;
#else
    std::strcpy(c.host, "192.0.2.25");
    c.port = 65535;
    c.count = 2;
    c.mappings[0].type = MicroRosType::Odometry;
    std::strcpy(c.mappings[1].topic, "event");
    std::strcpy(c.mappings[1].source, "event");
    c.mappings[1].subscribe = true;
    c.mappings[1].type = MicroRosType::Bool;
    c.mappings[1].maxAgeMs = 1025;
#endif
    return c;
}

MicroRosHooks hooks() {
    MicroRosHooks h;
    h.sample = [](void*, const MicroRosMapping&, MicroRosSample& out) {
        out.sequence = 1;
        out.sampledMs = api.ms - 8;
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
        out.scalar.f32 = 1.25f;
#else
        static MicroRosOdometry sample;
        std::strcpy(out.frame, "odom");
        std::strcpy(sample.childFrame, "base");
        sample.orientation.w = 1;
        sample.linearVelocity.x = 0.25;
        sample.poseCov[35] = 0.5;
        out.odometry = &sample;
#endif
        return true;
    };
    h.releaseSample = [](void*, const MicroRosSample&) { api.log += 'R'; };
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
    auto& p = h.serial;
    p.kind = MicroRosSerial::Kind::Uart;
    p.controller = 2;
    p.baud = 921600;
    p.exclusive = true;
    p.sharesConsole = p.sharesLogs = false;
    p.acquire = [](void*) { assert(!api.leased); api.leased = true; api.log += 'A'; return true; };
    p.owned = [](void*) { return api.leased; };
    p.release = [](void*) { assert(api.leased); api.leased = false; api.log += 'L'; return true; };
    p.read = [](void*, uint8_t*, size_t n, uint32_t timeout) {
        assert(api.leased && timeout == 40);
        return api.overflow ? n + 1 : size_t(0);
    };
    p.write = [](void*, const uint8_t*, size_t n, uint32_t timeout) {
        assert(api.leased && timeout == 40);
        return api.shortWrite ? n - 1 : n;
    };
#else
    h.staReady = [](void*) { return true; };
    h.authorized = [](void*, const MicroRosMapping&, uint32_t) { return false; };
    h.input = [](void*, const MicroRosMapping&, const MicroRosInput&) { assert(false); return false; };
    h.revoke = [](void*, uint32_t) { api.log += 'X'; };
#endif
    return h;
}

void start() {
    assert(client.start(config(), hooks()));
    for (unsigned i = 0; i < 8 && !state("running") && !state("backoff"); ++i) client.tick();
}
}

int main() {
    assert(client.start(config(), hooks(), true));
    client.tick();
    assert(state("reachable") && !client.status().generation);
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
    assert(api.log == "APFL");
    auto invalid = config();
    invalid.mappings[0].subscribe = true;
    assert(!client.start(invalid, hooks()) && !std::strcmp(client.status().reason, "telemetry-only"));
    api = {};
    api.overflow = true;
    assert(client.start(config(), hooks(), true));
    client.tick();
    assert(state("unreachable") && api.log == "APFL" && !api.leased);
    api = {};
    api.syncWriteFault = true;
    start();
    assert(state("backoff") && !client.status().generation && api.log == "APIDNSFL" && client.stop());
    for (bool shortWrite : {false, true}) {
        api = {};
        api.synced = false;
        start();
        assert(state("running") && !client.status().synchronized && api.leased);
        api.shortWrite = shortWrite;
        client.tick();
        assert(client.status().tx == (shortWrite ? 0u : 1u));
        assert(state(shortWrite ? "backoff" : "running"));
        assert(client.stop() && api.log == "APIMRDNSFL" && !api.leased);
    }
#else
    assert(api.log == "PF");
    api = {};
    api.nodeReady = false;
    start();
    assert(state("backoff") && api.log == "PISF" && client.stop());
    for (int64_t invalid : {0LL, -1LL, 2147483648000000000LL}) {
        api = {};
        api.epoch = invalid;
        start();
        assert(state("backoff") && api.log == "PIUDWNSF" && client.stop());
    }
    api = {};
    api.ms = UINT32_MAX - 1;
    start();
    assert(state("running") && client.status().synchronized);
    api.ms += 4;
    api.epoch += 500000000000LL;  // Simulated local wall-clock step after Agent sync.
    client.tick();
    assert(client.status().tx == 1 && api.stamp == 99999000000LL);
    assert(client.stop() && api.log == "PIMRXUDWNSF");
    api = {};
    start();
    api.synced = false;
    client.tick();
    assert(state("backoff") && !client.status().tx && api.log == "PIRXUDWNSF" && client.stop());
#endif
    api = {};
    start();
    assert(state("running"));
    api.clean = false;
    assert(!client.stop() && state("blocked"));
    const auto stopped = api.log;
    assert(!client.start(config(), hooks()) && !client.stop() && stopped == api.log);
}
