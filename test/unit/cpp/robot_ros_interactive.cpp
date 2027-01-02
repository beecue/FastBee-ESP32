// Keep the existing fake board, hex parser and independent DDS decoder.
#define main robotRosBatchMain
#include "robot_ros_link.cpp"
#undef main

#include <iostream>
#include <cstdio>
#include <cstdlib>

static RobotRosConfig reviewedConfig(const char* vehicle) {
    RobotRosConfig cfg;
    const auto domain = std::getenv("ROS_DOMAIN_ID");
    assert(domain && std::strlen(domain) == 2 && domain[0] >= '7' && domain[0] <= '9' &&
           domain[1] >= '0' && domain[1] <= '9' && std::strcmp(domain, "70"));
    cfg.domain = (domain[0] - '0') * 10 + (domain[1] - '0');
    if (*vehicle) {
        assert(!std::strcmp(vehicle, "rb1") || !std::strcmp(vehicle, "rb2"));
        std::snprintf(cfg.nameSpace, sizeof(cfg.nameSpace), "/qualification/%s", vehicle);
    }
    const char* topics[] = {"/cmd_vel", "/servo_s1", "/servo_s2", "/beep"};
    const char* types[] = {"Twist", "Int32", "Int32", "UInt16"};
    cfg.mappingCount = 4;
    for (int i = 0; i < 4; ++i) {
        auto& item = cfg.mappings[i];
        const int len = std::snprintf(item.topic, sizeof(item.topic), "%s%s",
                                      *vehicle ? cfg.nameSpace : "", topics[i]);
        assert(len > 0 && size_t(len) < sizeof(item.topic));
        std::strcpy(item.source, topics[i] + 1);
        std::strcpy(item.direction, "sub");
        std::strcpy(item.type, types[i]);
        item.hz = i == 3 ? 1 : 10;
    }
    return cfg;
}

static bool consume(RobotRosGateway& gateway, const RobotRosConfig& cfg, const Bytes& bytes) {
    if (bytes.size() != 17 || !bytes[0] || bytes[0] > cfg.mappingCount) return false;
    const auto& route = cfg.mappings[bytes[0] - 1];
    MicroRosMapping mapping;
    mapping.subscribe = true;
    mapping.type = microRosType(route.type);
    mapping.hz = route.hz;
    std::strcpy(mapping.topic, route.topic);
    std::strcpy(mapping.source, route.source);
    const double x = observed(bytes.data() + 1), y = observed(bytes.data() + 9);
    MicroRosInput msg;
    msg.generation = 3;
    if (bytes[0] == 1) {
        msg.speedMps = x;
        msg.yawRadps = y;
    } else {
        if (y != 0 || (bytes[9] & 0x80)) return false;
        if (bytes[0] == 4) {
            if (x != 1) return false;
            msg.scalar.u16 = 1;
        } else {
            const bool pan = bytes[0] == 2;
            if (!(x >= (pan ? -85 : -60) && x <= (pan ? 85 : 20)) || int32_t(x) != x) return false;
            msg.scalar.i32 = int32_t(x);
        }
    }
    RobotRosProof proof;
    return gateway.consume(mapping, msg, proof) && proof.serial == 7 && proof.generation == 3;
}

int main(int argc, char** argv) {
    if (argc > 2 || (argc == 2 && std::strcmp(argv[1], "rb1") && std::strcmp(argv[1], "rb2")))
        return 1;
    clockUs = 1050000;
    Channel board;
    RobotRosInbox inbox(board);
    const auto cfg = reviewedConfig(argc == 2 ? argv[1] : "");
    RobotRosGateway gateway(cfg, {9, 0.5f, 1.0f}, inbox);
    RobotRosApproval limits;
    if (!gateway.review(cfg, limits)) return 2;

    // A single process keeps the real inbox and replay cursors across requests.
    // R comes from the supervisor. C comes only from a separate ROS subscriber.
    char line[2 + RobotRosLink::Capacity * 2 + 1]{};
    for (;;) {
        size_t size = 0;
        bool valid = true;
        char c;
        while (std::cin.get(c) && c != '\n') {
            if (!c || size == sizeof(line) - 1) valid = false;
            else line[size++] = c;
        }
        if (!std::cin) {
            gateway.inhibit(3, 7);
            return 3;  // unexpected EOF cannot count as a completed cleanup
        }
        line[size] = 0;
        if (valid && !std::strcmp(line, "X")) {
            gateway.inhibit(3, 7);
            RobotRosRecord pending;
            const bool empty = !inbox.take(pending) && !pending.proof.serial;
            const bool stopped = board.cuts && !gateway.observe(3).serial && empty;
            std::cout << (stopped ? "OK" : "DENY") << std::endl;
            assert(stopped);
            return stopped ? 0 : 4;
        }
        bool ok = false;
        if (valid && !std::strcmp(line, "V")) {
            const auto p = gateway.observe(3);
            ok = p.serial == 7 && p.review == 9 && p.generation == 3 && p.isolatedLink &&
                 p.localApproval && p.independentStop && p.armedUs == 1000000 && p.expiresUs == 2000000;
        } else if (valid && !std::strcmp(line, "D")) {
            clockUs += 100000; // deterministic delayed delivery with refreshed interlock sample
            board.permit.observedUs = clockUs;
            ok = true;
        } else if (valid && size > 2 && line[1] == ' ') {
            const auto bytes = unhex(line + 2);
            if (line[0] == 'R' && bytes.size() > RobotRosLink::Header &&
                bytes[4] && bytes[4] <= cfg.mappingCount) {
                const auto& route = cfg.mappings[bytes[4] - 1];
                const auto length = bytes.size() - RobotRosLink::Header;
                ok = length == std::strlen(route.topic) &&
                     !std::memcmp(bytes.data() + RobotRosLink::Header, route.topic, length) &&
                     inbox.reserveVerified(bytes.data(), bytes.size());
            }
            if (line[0] == 'C') ok = consume(gateway, cfg, bytes);
        }
        if (!ok) gateway.inhibit(3, 7);
        std::cout << (ok ? "OK" : "DENY") << std::endl;
    }
}
