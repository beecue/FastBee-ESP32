#include "robot/RobotRosGateway.h"
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
#include <cmath>
#include <cstring>
#include <esp_timer.h>

namespace FastBee::Robot {
namespace {
template<size_t A, size_t B>
bool same(const char (&a)[A], const char (&b)[B]) {
    return std::memchr(a, 0, A) && std::memchr(b, 0, B) && !std::strcmp(a, b);
}

bool matches(const RobotRosRecord& r, const MicroRosInput& msg, const RobotRosApproval& limits) {
    switch (r.type) {
        case MicroRosType::Twist:
            return r.speedMps == msg.speedMps && r.yawRadps == msg.yawRadps &&
                   std::abs(r.speedMps) <= limits.maxSpeedMps && std::abs(r.yawRadps) <= limits.maxYawRadps;
        case MicroRosType::UInt16: return r.scalar.u16 == 1 && msg.scalar.u16 == 1;
        case MicroRosType::Int32: return r.scalar.i32 == msg.scalar.i32;
        default: return false;
    }
}
}  // namespace

bool RobotRosGateway::review(const RobotRosConfig& cfg, RobotRosApproval& out) const {
    out = {};
    if (!limits_.review || !cfg.mappingCount || cfg.mappingCount > RobotRosConfig::capacity ||
        cfg.mappingCount != approved_.mappingCount || cfg.domain != approved_.domain ||
        cfg.port != approved_.port || !same(cfg.transport, approved_.transport) ||
        !same(cfg.node, approved_.node) || !same(cfg.nameSpace, approved_.nameSpace) ||
        !same(cfg.host, approved_.host)) return false;
    bool subscription = false;
    for (uint8_t i = 0; i < cfg.mappingCount; ++i) {
        const auto& a = approved_.mappings[i];
        const auto& b = cfg.mappings[i];
        if (!same(a.topic, b.topic) || !same(a.source, b.source) || !same(a.type, b.type) ||
            !same(a.direction, b.direction) || a.hz != b.hz) return false;
        if (same(a.direction, "sub")) {
            subscription = true;
            if (same(a.type, "Twist") && (!(limits_.maxSpeedMps > 0 && limits_.maxYawRadps > 0) ||
                !std::isfinite(limits_.maxSpeedMps) || !std::isfinite(limits_.maxYawRadps))) return false;
        }
    }
    if (!subscription) return false;
    out = limits_;
    return true;
}

RobotRosPermit RobotRosGateway::observe(uint32_t generation) const {
    auto p = link_.observe(generation);
    if (!generation || p.review != limits_.review || !p.review || p.generation != generation) return {};
    return p;
}

void RobotRosGateway::inhibit(uint32_t generation, uint32_t serial) {
    if (generation && serial) link_.cutoff(generation, serial);
}

bool RobotRosGateway::consume(const MicroRosMapping& m, const MicroRosInput& msg, RobotRosProof& out) {
    out = {};
    RobotRosRecord record;
    if (!m.subscribe || !link_.take(record)) return false;
    const auto& proof = record.proof;
    const auto p = observe(msg.generation);
    const int64_t stamp = esp_timer_get_time();
    if (stamp <= 0 || !p.localApproval || !p.independentStop || !p.isolatedLink ||
        !p.serial || p.serial != proof.serial || proof.generation != p.generation ||
        !proof.sequence || proof.sequence == UINT32_MAX || !p.armedUs ||
        proof.issuedUs <= p.armedUs || p.observedUs < p.armedUs || record.review != p.review) return false;
    const auto now = uint64_t(stamp);
    if (now - p.observedUs >= 50000 || now - proof.issuedUs >= 100000 ||
        p.expiresUs <= now || p.expiresUs - p.armedUs > 30000000 || proof.serial < last_.serial ||
        proof.generation < last_.generation || proof.issuedUs < last_.issuedUs ||
        (proof.serial == last_.serial && (proof.generation != last_.generation ||
                                          proof.sequence <= last_.sequence))) return false;
    last_ = proof; // Spend even when a valid receipt was paired with the wrong message.
    if (m.type != record.type || !same(m.topic, record.topic) || !matches(record, msg, limits_) ||
        approved_.mappingCount > RobotRosConfig::capacity) return false;
    for (uint8_t i = 0; i < approved_.mappingCount; ++i) {
        const auto& a = approved_.mappings[i];
        if (same(a.direction, "sub") && same(a.topic, m.topic) && same(a.source, m.source) &&
            std::memchr(a.type, 0, sizeof(a.type)) && microRosType(a.type) == m.type && a.hz == m.hz) {
            out = proof;
            return true;
        }
    }
    return false;
}
}  // namespace FastBee::Robot
#endif
