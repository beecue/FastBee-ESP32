#include "robot/RobotRosCache.h"
#include "robot/RobotSerialPort.h"
#include "robot/RobotRosGateway.h"
#include "robot/RobotAgent.h"
#include "core/PeriphExecManager.h"
#include "core/SensorConfigEpoch.h"
#include <esp_timer.h>
#include <cassert>
#include <cstring>

using namespace FastBee;
using namespace FastBee::Robot;
using Type = MicroRosType;
static MicroRosSerial managed;
static void* handle;
bool FastBee::Robot::bindRobotSerial(const MicroRosSerial* d, void* ctx) {
    managed = *d;
    handle = ctx;
    return true;
}

static void cache() {
    MicroRosSample sample;
    uint64_t version = 0;
    auto& entry = PeriphExecManager::getInstance().entry;
    auto read = [&](Type type = Type::Float32) {
        return readRobotRosCache("temp_value", type, sample, version);
    };
    assert(!readRobotRosCache("missing", Type::Float32, sample, version));
    assert(!version && read() && sample.sequence == 52 && sample.sampledMs == 5000 &&
           sample.scalar.f32 == 28.75f && version == 1);
    assert(!read(Type::Int32) && !read(Type::UInt16) && !read(Type::Bool));
    for (const auto text : {"", "nan", "1.0V", "0x22", " 2", "1e+100", "1e-100", "1.5.3"}) {
        entry.value = text;
        assert(!read());
    }
    entry.value = "-2147483648";
    assert(read(Type::Int32) && sample.scalar.i32 == INT32_MIN && !read(Type::UInt16));
    entry.value = "65535";
    assert(read(Type::UInt16) && sample.scalar.u16 == UINT16_MAX && !read(Type::Bool));
    entry.value = "65536";
    assert(!read(Type::UInt16));
    entry.value = "1";
    assert(read(Type::Bool) && sample.scalar.boolean && !read(Type::Twist));
    entry.pendingPublication = true;
    assert(!read());
    entry.pendingPublication = false;
    entry.quality = ObservationQuality::ERROR;
    assert(!read());
    entry.quality = ObservationQuality::GOOD;
    entry.bindingValid = false;
    assert(!read());
    entry.bindingValid = true;
    clockUs = 4999999;
    assert(!read());
    clockUs = 6000000;
    assert(read() && sample.sequence == 52 && sample.sampledMs == 5000);
    entry.maxAgeMs = 999;
    assert(!read());
    entry.maxAgeMs = 0;
    clockUs += 1000;
    assert(!read());
    clockUs = (int64_t(1) << 32) * 1000 + 5000000;
    assert(!read());
    entry.sampledAtMs = clockUs / 1000;
    SensorConfigEpoch::advance();
    assert(!read());
    entry.configVersion = SensorConfigEpoch::current();
    assert(!read());
    version = 0;
    assert(read() && version == 2 && sample.sampledMs == 5000);
}

struct Driver { bool open = true, current = true, closed = true; unsigned bytes = 0; };

static void serial() {
    Driver driver;
    MicroRosSerial d;
    d.kind = MicroRosSerial::Kind::Uart;
    d.controller = 1;
    d.baud = 921600;
    d.exclusive = true;
    d.acquire = [](void* p){ return static_cast<Driver*>(p)->open; };
    d.owned = [](void* p){ return static_cast<Driver*>(p)->current; };
    d.release = [](void* p){ return static_cast<Driver*>(p)->closed; };
    d.write = [](void* p, const uint8_t*, size_t n, uint32_t) {
        static_cast<Driver*>(p)->bytes += n;
        return n;
    };
    d.read = [](void*, uint8_t*, size_t n, uint32_t){ return n; };
    RobotSerialPort console(d, &driver);
    assert(!bindManagedRobotSerial(console));
    d.sharesConsole = d.sharesLogs = false;
    RobotSerialPort port(d, &driver);
    assert(bindManagedRobotSerial(port));
    UartPortLease other;
    assert(other.acquire(1) && !managed.acquire(handle) && other.releaseAfterStop());
    driver.open = false;
    assert(managed.acquire(handle) && !managed.owned(handle) && !other.acquire(1));
    assert(managed.release(handle));
    driver.open = true;
    assert(managed.acquire(handle) && !managed.acquire(handle) && managed.owned(handle));
    uint8_t value = 0;
    assert(!managed.read(handle, &value, 1, 41) && managed.read(handle, &value, 1, 40) == 1);
    assert(managed.write(handle, &value, 1, 10) == 1);
    driver.current = false;
    assert(!managed.owned(handle) && !managed.write(handle, &value, 1, 10) && driver.bytes == 1);
    driver.closed = false;
    assert(!managed.release(handle) && !other.acquire(1) && !managed.acquire(handle));
    driver.closed = true;
    assert(managed.release(handle) && UartPortLease::available(1));
}

struct Link final : RobotVerifiedLink {
    RobotRosPermit permit{};
    RobotRosRecord record{};
    bool ready = true;
    unsigned stops = 0;
    RobotRosPermit observe(uint32_t) const override { return permit; }
    bool take(RobotRosRecord& out) override {
        if (!ready) return false;
        out = record;
        ready = false;
        return true;
    }
    void cutoff(uint32_t gen, uint32_t serial) override {
        if (gen == permit.generation && serial == permit.serial) {
            ++stops;
            permit.independentStop = false;
        }
    }
};

static void gateway() {
    Link link;
    RobotRosConfig cfg;
    cfg.mappingCount = 1;
    auto& item = cfg.mappings[0];
    strcpy(item.source, "cmd_vel");
    strcpy(item.topic, "/cmd_vel");
    strcpy(item.direction, "sub");
    strcpy(item.type, "Twist");
    item.hz = 10;
    RobotRosGateway gate(cfg, {9, 0.5f, 1.0f}, link);
    RobotRosApproval approved;
    assert(gate.review(cfg, approved) && approved.review == 9);
    ++cfg.domain;
    assert(!gate.review(cfg, approved) && !approved.review);
    --cfg.domain;
    ++item.hz;
    assert(!gate.review(cfg, approved));
    --item.hz;
    MicroRosMapping m;
    m.hz = item.hz;
    m.subscribe = true;
    m.type = Type::Twist;
    strcpy(m.topic, item.topic);
    strcpy(m.source, item.source);
    link.permit = {9, 8, 7, 10100, 11500, 99000, true, true, true};
    clockUs = 12000;
    auto& record = link.record;
    record.review = 9;
    record.proof = {8, 7, 1, 11100};
    strcpy(record.topic, item.topic);
    record.type = Type::Twist;
    MicroRosInput msg;
    msg.generation = 8;
    msg.speedMps = record.speedMps = 0.4;
    RobotRosProof proof;
    assert(gate.consume(m, msg, proof) && proof.sequence == 1);
    assert(!gate.consume(m, msg, proof) && !proof.sequence);
    link.ready = true;
    assert(!gate.consume(m, msg, proof));
    auto next = [&] { ++record.proof.sequence; ++record.proof.issuedUs; link.ready = true; };
    next();
    msg.speedMps = -0.4;
    assert(!gate.consume(m, msg, proof));
    msg.speedMps = 0.4;
    link.ready = true;
    assert(!gate.consume(m, msg, proof)); // mismatch spent the record
    next();
    strcpy(record.topic, "/other");
    assert(!gate.consume(m, msg, proof));
    strcpy(record.topic, item.topic);
    next();
    msg.speedMps = record.speedMps = 0.7;
    assert(!gate.consume(m, msg, proof));
    msg.speedMps = record.speedMps = 0;
    gate.inhibit(8, 6);
    next();
    assert(gate.consume(m, msg, proof) && !link.stops);
    next();
    clockUs = 61500;
    assert(!gate.consume(m, msg, proof));
    clockUs = 62000;
    link.permit.observedUs = clockUs;
    gate.inhibit(8, 7);
    next();
    assert(!gate.consume(m, msg, proof) && link.stops == 1);
}

int main() { cache(); serial(); gateway(); }
