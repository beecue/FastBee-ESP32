#include "robot/RobotRosLink.h"
#include <cassert>
#include <cstring>
#include <vector>

using namespace FastBee::Robot;
using Bytes = std::vector<uint8_t>;

struct Channel final : RobotRosChannel {
    RobotRosPermit permit{9, 3, 7, 1000000, 1049900, 2000000, true, true, true};
    Bytes bytes;
    unsigned cuts = 0, reads = 0;
    bool change = false, drop = false;

    RobotRosPermit sample() const override { return permit; }
    size_t readVerified(uint8_t* out, size_t capacity) override {
        ++reads;
        if (change) ++permit.serial;
        if (drop) permit.isolatedLink = false;
        const auto length = bytes.size();
        if (length && length <= capacity) std::memcpy(out, bytes.data(), length);
        bytes.clear();
        return length;
    }
    void cutoff(uint32_t generation, uint32_t serial) override {
        if (generation == permit.generation && serial == permit.serial) ++cuts;
        // Intentionally retain the old sample. The software fence must hold.
    }
};

static Bytes unhex(const char* s) {
    const auto length = std::strlen(s);
    if (length > RobotRosLink::Capacity * 2 || length % 2) return {};
    Bytes bytes;
    for (size_t i = 0; i < length; ++i) {
        if (!(i % 2)) bytes.push_back(0);
        const auto c = s[i];
        int n = -1;
        if (c >= '0' && c <= '9') n = c - '0';
        if (c >= 'a' && c <= 'f') n = c - 'a' + 10;
        if (c >= 'A' && c <= 'F') n = c - 'A' + 10;
        if (n < 0) return {};
        bytes.back() = uint8_t(bytes.back() * 16 + n);
    }
    return bytes;
}

// Independent !Bdd values observed by the Jazzy test subscriber. Never decode
// these from the authenticated record, even when a packet should match.
static double observed(const uint8_t* p) {
    uint64_t bits = 0;
    for (int i = 0; i < 8; ++i) bits = bits * 256 + p[i];
    double value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

static bool exchange(char** arguments, bool live) {
    Channel channel;
    RobotRosInbox link(channel);
    RobotRosConfig cfg;
    cfg.mappingCount = 4;
    const char* topics[] = {"/cmd_vel", "/servo_s1", "/servo_s2", "/beep"};
    const char* types[] = {"Twist", "Int32", "Int32", "UInt16"};
    for (int i = 0; i < 4; ++i) {
        auto& item = cfg.mappings[i];
        std::strcpy(item.topic, topics[i]);
        std::strcpy(item.source, topics[i] + 1);
        std::strcpy(item.direction, "sub");
        std::strcpy(item.type, types[i]);
        item.hz = i == 3 ? 1 : 10;
    }
    RobotRosGateway gateway(cfg, {9, 0.5f, 1.0f}, link);
    RobotRosApproval limits;
    if (!gateway.review(cfg, limits)) return false;
    constexpr double expected[] = {0.125, 15, -10, 1};
    for (int i = 0; i < 4; ++i) {
        auto bytes = unhex(*arguments++);
        if (!link.reserveVerified(bytes.data(), bytes.size())) return false;
        bytes.clear();
        auto x = expected[i], y = i ? 0.0 : -0.25;
        if (live) {
            const auto msg = unhex(*arguments++);
            if (msg.size() != 17 || msg[0] != i + 1) return false;
            const auto first = observed(msg.data() + 1), second = observed(msg.data() + 9);
            if (i && (first != expected[i] || second != 0)) return false;
            x = first;
            y = second;
        }
        MicroRosMapping mapping;
        std::strcpy(mapping.topic, topics[i]);
        std::strcpy(mapping.source, topics[i] + 1);
        mapping.hz = cfg.mappings[i].hz;
        mapping.subscribe = true;
        mapping.type = microRosType(types[i]);
        MicroRosInput msg;
        msg.generation = 3;
        if (!i) {
            msg.speedMps = x;
            msg.yawRadps = y;
        } else if (i == 3) msg.scalar.u16 = uint16_t(x);
        else msg.scalar.i32 = int32_t(x);
        RobotRosProof proof;
        if (!gateway.consume(mapping, msg, proof) || x != expected[i] ||
            y != (i ? 0 : -0.25) || proof.serial != 7 || proof.generation != 3) return false;
    }
    return !channel.reads && !channel.cuts;
}

static void safety() {
    Channel channel;
    RobotRosLink link(channel);
    RobotRosRecord out;
    assert(link.observe(3).serial == 7 && !link.observe(2).serial);
    channel.permit.isolatedLink = false;
    assert(!link.observe(3).serial);
    channel.permit.isolatedLink = true;
    assert(!link.observe(3).serial && !link.take(out));
    ++channel.permit.serial;
    assert(link.observe(3).serial == 8);
    link.cutoff(3, 7);
    assert(link.observe(3).serial == 8);
    link.cutoff(3, 8);
    assert(!link.observe(3).serial && channel.cuts == 1);
    for (int n = 0; n < 7; ++n) {
        Channel invalid;
        RobotRosLink candidate(invalid);
        auto& p = invalid.permit;
        if (n == 0) p.localApproval = false;
        if (n == 1) p.independentStop = false;
        if (n == 2) p.observedUs = clockUs - 50000;
        if (n == 3) p.observedUs = clockUs + 1;
        if (n == 4) p.expiresUs = clockUs;
        if (n == 5) p.expiresUs = p.armedUs + 30000001;
        if (n == 6) p.armedUs = 0;
        assert(!candidate.take(out) && !invalid.reads);
        invalid.permit = Channel{}.permit;
        assert(!candidate.observe(3).serial);
    }
    // Valid /beep proof. Verify session changes and invalidation during a pop.
    Bytes beep = unhex("464252310405000000000009000000030000000700000001"
                       "00000000000f695000000000000f42403ff0000000000000"
                       "00000000000000002f62656570");
    Channel guard;
    RobotRosInbox inbox(guard);
    assert(inbox.reserveVerified(beep.data(), beep.size()));
    assert(!inbox.reserveVerified(beep.data(), beep.size())); // no overwrite
    assert(inbox.take(out) && out.proof.serial == 7);
    assert(!inbox.take(out) && !out.proof.serial);
    assert(!inbox.reserveVerified(beep.data(), beep.size())); // spent
    assert(!inbox.observe(3).serial);
    Channel fresh;
    RobotRosInbox held(fresh);
    assert(held.reserveVerified(beep.data(), beep.size()));
    held.cutoff(3, 7);
    assert(!held.take(out) && !out.proof.serial);
    fresh.permit.serial = 8;
    beep[19] = 8;
    assert(held.reserveVerified(beep.data(), beep.size()));
    fresh.permit.isolatedLink = false;
    assert(!held.take(out));
    fresh.permit.isolatedLink = true;
    assert(!held.reserveVerified(beep.data(), beep.size()));
    beep[19] = 7;
    Channel scoped;
    RobotRosLink namespaced(scoped);
    scoped.bytes = beep;
    scoped.bytes.insert(scoped.bytes.begin() + RobotRosLink::Header, 58, 'a');
    scoped.bytes[RobotRosLink::Header] = '/';
    scoped.bytes[5] = 63;
    assert(namespaced.take(out) && std::strlen(out.topic) == 63);
    for (int n = 0; n < 5; ++n) {
        Channel changing;
        RobotRosLink candidate(changing);
        changing.bytes = beep;
        if (n == 0) {
            assert(candidate.take(out) && out.scalar.u16 == 1);
            changing.bytes = beep;
        }
        if (n == 1) changing.change = true;
        if (n == 2) changing.drop = true;
        if (n == 3) changing.bytes.resize(RobotRosLink::Capacity + 1);
        if (n == 4) changing.bytes.clear();
        assert(!candidate.take(out) && !out.proof.serial && changing.bytes.empty());
        if (n == 1) assert(candidate.observe(3).serial == 8);
        else assert(changing.cuts == 1 && !candidate.observe(3).serial);
    }
}

int main(int argc, char** argv) {
    clockUs = 1050000;
    if (argc == 1) {
        safety();
        return 0;
    }
    if (argc == 5) return exchange(argv + 1, false) ? 0 : 1;
    if (argc == 10 && !std::strcmp(argv[1], "--live")) return exchange(argv + 2, true) ? 0 : 1;
    return 2;
}
