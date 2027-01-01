#if defined(FASTBEE_ENABLE_MICRO_ROS_MOTION) && FASTBEE_ENABLE_MICRO_ROS_MOTION
#include "RobotRosRuntime.h"
#include "robot/RobotAux.h"
#include "robot/RobotMotion.h"
#include <esp_timer.h>
#include <atomic>
#include <cmath>
#include <cstring>

namespace FastBee::Robot {
namespace {
constexpr uint64_t FreshUs = 50000;
constexpr uint64_t MaxPermitUs = 30000000;
constexpr uint64_t MaxCommandUs = 100000;
std::atomic<RobotRosAuthority*> authority{nullptr};

// The Agent task is the only writer of the connection and command cursors.
// A grant serial is never reused, including after a reconnect. Motor and PM
// readers double-check it around each observation and never wait for XRCE.
struct Gate {
    std::atomic<bool> cancelled{true};
    std::atomic<bool> acquired{false};
    std::atomic<uint32_t> review{0}, generation{0}, serial{0};
    std::atomic<uint32_t> armLo{0}, armHi{0}, ttl{0};
    std::atomic<const char*> reason{""};
} gate;

struct Session {
    uint64_t connectedUs = 0, actor = 0, lease = 0;
    uint64_t lastCommandUs = 0;
    uint32_t sequence = 0;
    bool spent = false;
} session;
uint32_t lastGrant = 0;

uint64_t clockUs() {
    const auto stamp = esp_timer_get_time();
    return stamp > 0 ? uint64_t(stamp) : 0;
}

bool safe(const RobotRosPermit& p, uint32_t generation, uint64_t now) {
    return p.serial && p.generation == generation && p.review && p.review == gate.review.load() &&
           p.localApproval && p.isolatedLink && p.independentStop && p.armedUs &&
           p.observedUs >= p.armedUs && now >= p.observedUs && now - p.observedUs < FreshUs &&
           now < p.expiresUs && p.expiresUs - p.armedUs <= MaxPermitUs;
}

void inhibit(uint32_t generation, uint32_t serial) {
    if (serial && gate.generation.load() == generation && gate.serial.compare_exchange_strong(serial, 0))
        authority.load()->inhibit(generation, serial);
}

// Worker only. The emergency path can already have inhibited the same grant.
void retire(const char* reason) {
    gate.acquired.store(false);
    inhibit(gate.generation.load(), gate.serial.load());
    if (session.lease) {
        releaseRobotRosMotion(session.actor, session.lease);
        releaseRobotRosAux(session.actor, session.lease);
        session.lease = 0;
    }
    session.spent = true;
    gate.reason.store(reason);
}

bool authorized(void*, const MicroRosMapping& mapping, uint32_t generation) {
    return mapping.subscribe && generation && generation == gate.generation.load() &&
           session.lease && robotRosActorCurrent(session.actor);
}

bool command(const MicroRosMapping& m, const MicroRosInput& msg) {
    if (!authorized(nullptr, m, msg.generation)) return false;
    RobotRosProof proof;
    if (!authority.load()->consume(m, msg, proof)) return false;
    const auto now = clockUs();
    if (proof.generation != msg.generation || proof.serial != uint32_t(session.actor) ||
        proof.sequence <= session.sequence || proof.sequence == UINT32_MAX ||
        proof.issuedUs < session.lastCommandUs || (!session.sequence && proof.issuedUs == session.lastCommandUs) ||
        now - proof.issuedUs >= MaxCommandUs ||
        !robotRosActorCurrent(session.actor)) return false;
    session.sequence = proof.sequence;
    session.lastCommandUs = proof.issuedUs;
    if (m.type == MicroRosType::Twist && !std::strcmp(m.source, "cmd_vel")) {
        if (!(std::abs(msg.speedMps) <= m.maxSpeedMps && std::abs(msg.yawRadps) <= m.maxYawRadps))
            return false;
        return robotRosDrive(session.actor, session.lease, proof.sequence, proof.issuedUs,
                             float(msg.speedMps), float(msg.yawRadps));
    }
#if FASTBEE_ENABLE_MICRO_ROS_SCALAR
    if (m.type == MicroRosType::UInt16 && !std::strcmp(m.source, "beep") && msg.scalar.u16 == 1)
        return robotRosPulse(session.actor, session.lease, proof.sequence, proof.issuedUs, RobotRosPulse::Beep, 1);
    if (m.type == MicroRosType::Int32) {
        const bool pan = !std::strcmp(m.source, "servo_s1");
        if (!pan && std::strcmp(m.source, "servo_s2")) return false;
        return robotRosPulse(session.actor, session.lease, proof.sequence, proof.issuedUs,
                             pan ? RobotRosPulse::Pan : RobotRosPulse::Tilt, msg.scalar.i32);
    }
#endif
    return false;
}

void denied(void*, uint32_t generation) {
    if (generation && generation == gate.generation.load() && session.lease) retire("ROS_COMMAND_REJECTED");
}

bool input(void*, const MicroRosMapping& m, const MicroRosInput& msg) {
    if (command(m, msg)) return true;
    denied(nullptr, msg.generation);
    return false;
}

void revoke(void*, uint32_t generation) {
    if (!generation || generation != gate.generation.load()) return;
    retire("ROS_CONTROL_REARM_REQUIRED");
    gate.generation.store(0);
}
} // namespace

bool installRobotRosAuthority(RobotRosAuthority& trusted) {
    RobotRosAuthority* empty = nullptr;
    return authority.compare_exchange_strong(empty, &trusted);
}

bool robotRosActorCurrent(uint64_t actor) {
    const uint32_t generation = uint32_t(actor >> 32), serial = uint32_t(actor);
    if (!generation || !serial || gate.cancelled.load() || gate.serial.load() != serial ||
        gate.generation.load() != generation) return false;
    const auto p = authority.load()->observe(generation);
    const uint64_t armed = (uint64_t(gate.armHi.load()) << 32) | gate.armLo.load();
    if (!safe(p, generation, clockUs()) || p.serial != serial || p.armedUs != armed ||
        p.expiresUs - p.armedUs != gate.ttl.load()) {
        inhibit(generation, serial);
        return false;
    }
    return !gate.cancelled.load() && gate.serial.load() == serial;
}

namespace RosControl {
const char* review(const RobotRosConfig& draft, MicroRosConfig& config, RobotRosApproval& approval) {
    bool requested = false;
    for (uint8_t i = 0; i < config.count; ++i) requested |= config.mappings[i].subscribe;
    if (!requested) return nullptr;
    auto* trusted = authority.load();
    if (!trusted || !trusted->review(draft, approval) || !approval.review)
        return "ROS_CONTROL_REVIEW_REQUIRED";
    for (uint8_t i = 0; i < config.count; ++i) {
        auto& m = config.mappings[i];
        if (m.type != MicroRosType::Twist) continue;
        m.maxSpeedMps = approval.maxSpeedMps;
        m.maxYawRadps = approval.maxYawRadps;
    }
    return nullptr; // microRosValidate enforces finite positive physical limits.
}

void start(const RobotRosApproval& approval) {
    session = {};
    gate.acquired.store(false);
    gate.review.store(approval.review);
    gate.generation.store(0);
    gate.cancelled.store(!approval.review);
    gate.reason.store(approval.review ? "ROS_LOCAL_APPROVAL_REQUIRED" : "");
}

void poll(uint32_t generation) {
    if (!generation || gate.cancelled.load() || !gate.review.load()) return;
    if (generation != gate.generation.load()) {
        if (session.lease) retire("ROS_CONTROL_REARM_REQUIRED");
        session = {};
        session.connectedUs = clockUs();
        gate.generation.store(generation);
        gate.reason.store("ROS_LOCAL_APPROVAL_REQUIRED");
        return;
    }
    if (session.spent) return;
    if (session.lease) {
        if (!robotRosActorCurrent(session.actor) || !robotRosLeaseOwned(session.actor, session.lease))
            retire("ROS_CONTROL_REARM_REQUIRED");
        return;
    }
    const auto permit = authority.load()->observe(generation);
    const auto now = clockUs();
    if (!safe(permit, generation, now) || permit.serial <= lastGrant ||
        permit.armedUs <= session.connectedUs || now - permit.armedUs >= MaxCommandUs) return;
    // Only a fresh independent local edge can acquire. A first packet, a
    // previous grant or a later recovery of stale observations cannot do so.
    lastGrant = permit.serial;
    session.actor = (uint64_t(generation) << 32) | lastGrant;
    session.lastCommandUs = permit.armedUs;
    gate.armHi.store(uint32_t(permit.armedUs >> 32));
    gate.armLo.store(uint32_t(permit.armedUs));
    gate.ttl.store(uint32_t(permit.expiresUs - permit.armedUs));
    gate.serial.store(lastGrant);
    if (!robotRosActorCurrent(session.actor) || !robotRosAcquire(session.actor, permit.armedUs, session.lease) ||
        !session.lease || !robotRosActorCurrent(session.actor)) return retire("ROS_CONTROL_ACQUIRE_DENIED");
    gate.acquired.store(true);
    gate.reason.store("");
}

void cancel() {
    gate.cancelled.store(true);
    inhibit(gate.generation.load(), gate.serial.load());
}

void hooks(MicroRosHooks& hooks) {
    hooks.authorized = authorized;
    hooks.input = input;
    hooks.revoke = revoke;
    hooks.denied = denied;
}

void status(JsonObject agent) {
    agent["controlArmed"] = gate.acquired.load() && gate.serial.load() != 0 && !gate.cancelled.load();
    agent["controlReason"] = gate.reason.load();
}
} // namespace RosControl
} // namespace FastBee::Robot
#endif
