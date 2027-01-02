#include "robot/MicroRosClient.h"

#if FASTBEE_ENABLE_MICRO_ROS
#include "MicroRosTransport.h"
#include "MicroRosValidation.h"

#include <cmath>
#include <cstring>
#include <new>

namespace FastBee::Robot {
namespace Wire = MicroRosTransport;
namespace Check = MicroRosValidation;
namespace {

enum class Phase : uint8_t { Waiting, Connecting, Adding, Synchronizing, Running, Quarantined };

struct Cursor {
    uint32_t lastMs = 0;
    uint32_t sequence = 0;
    bool used = false;

    bool due(uint32_t now, uint8_t hz) const {
        return !used || now - lastMs >= (1000u + hz - 1u) / hz;
    }
    void mark(uint32_t now) {
        lastMs = now;
        used = true;
    }
};

#if !FASTBEE_ROS_PUBLISH_ONLY
bool accepted(const MicroRosMapping& m, const MicroRosInput& msg) {
    if (m.type == MicroRosType::Float32) return std::isfinite(msg.scalar.f32);
    if (m.type == MicroRosType::Twist) {
        return std::abs(msg.speedMps) <= m.maxSpeedMps && std::abs(msg.yawRadps) <= m.maxYawRadps;
    }
    return true;
}
#endif

const char* bindings(const MicroRosConfig& c, const MicroRosHooks& h, bool probeOnly) {
#if FASTBEE_ENABLE_MICRO_ROS_UDP
    if (!h.staReady) return "sta-check-required";
    if (!Check::ipv4(c.host) && !h.resolve) return "resolver-required";
#else
    const auto& p = h.serial;
    const bool uart = p.kind == MicroRosSerial::Kind::Uart && (p.controller == 1 || p.controller == 2);
    const bool cdc = p.kind == MicroRosSerial::Kind::UsbCdc;
    if ((!uart && !cdc) || !p.exclusive || p.sharesLogs || p.sharesConsole ||
        !p.acquire || !p.release || !p.owned || !p.read || !p.write || (uart && !p.baud))
        return "dedicated-serial-required";
#if FASTBEE_ROBOT_PROFILE == 6
    if (!uart || !Check::serialFits(c, p.baud)) return "serial-budget";
#endif
#endif
    if (probeOnly) return nullptr;
    for (uint8_t i = 0; i < c.count; ++i) {
        const auto& m = c.mappings[i];
        if (m.subscribe && (!h.authorized || !h.input || !h.revoke)) return "input-gate-required";
        if (!m.subscribe && !h.sample) return "sample-source-required";
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
        // Until a complete line budget including framing/retries is measured, disallow raw scans.
        if (m.type == MicroRosType::LaserScan) return "serial-scan-unverified";
#endif
    }
    return nullptr;
}
}  // namespace

struct MicroRosClient::Session {
    MicroRosConfig config;
    MicroRosHooks hooks;
    bool probeOnly;
    Phase phase = Phase::Waiting;
    uint8_t added = 0, next = 0;
    Cursor cursors[MicroRosConfig::capacity] = {};
    uint32_t attemptMs = 0, delayMs = 0, backoff = 500;
    uint32_t pingMs = 0, syncMs = 0;
    bool opened = false;
};

MicroRosClient& microRosClient() {
    static MicroRosClient client;
    return client;
}

bool MicroRosClient::start(const MicroRosConfig& config, const MicroRosHooks& hooks, bool probeOnly) {
    if (session_) return false;
    status_ = {};
    // A reachability probe never creates entities or grants output rights.
    // It can validate a draft before actuator limits have been commissioned.
    const char* error = Check::endpoint(config);
    if (!error) error = Check::mappings(config, probeOnly);
    if (!error) error = bindings(config, hooks, probeOnly);
    if (!error) {
        session_ = new (std::nothrow) Session{config, hooks, probeOnly};
        if (!session_) error = "no-memory";
    }
    if (error) {
        status_.reason = error;
        return false;
    }
    status_.state = "waiting";
    return true;
}

bool MicroRosClient::close() {
    auto& s = *session_;
    if (s.phase == Phase::Quarantined) return false;
    if (status_.generation && s.hooks.revoke) s.hooks.revoke(s.hooks.context, status_.generation);
    status_.generation = 0;
    status_.synchronized = false;
    if (s.opened && !Wire::close()) {
        s.phase = Phase::Quarantined;
        status_.state = "blocked";
        status_.reason = "cleanup-unconfirmed";
        return false;
    }
    s.opened = false;
    s.added = s.next = 0;
    // Preserve publication sequence across reconnects. No cached input survives.
    for (uint8_t i = 0; i < s.config.count; ++i) {
        if (s.config.mappings[i].subscribe) s.cursors[i] = {};
    }
    return true;
}

bool MicroRosClient::stop() {
    if (session_ && !close()) return false;
    delete session_;
    session_ = nullptr;
    status_.state = "stopped";
    status_.reason = "";
    return true;
}

void MicroRosClient::failed(const char* reason) {
    if (!close()) return;
    auto& s = *session_;
    if (s.probeOnly) {
        delete session_;
        session_ = nullptr;
        status_.state = "unreachable";
    } else {
        s.phase = Phase::Waiting;
        s.attemptMs = Wire::now();
        s.delayMs = s.backoff + Wire::jitter() % 251;
        if (s.backoff < 16000) s.backoff *= 2;
        status_.state = "backoff";
        ++status_.retries;
    }
    status_.reason = reason;
}

void MicroRosClient::tick() {
    if (!session_ || session_->phase == Phase::Quarantined) return;
    auto& s = *session_;
    const auto& c = s.config;
    const auto& h = s.hooks;
    const uint32_t now = Wire::now();
    if (s.phase == Phase::Waiting && now - s.attemptMs < s.delayMs) return;
#if FASTBEE_ENABLE_MICRO_ROS_UDP
    if (!h.staReady(h.context)) return failed("sta-offline");
#else
    if (s.phase != Phase::Waiting && !h.serial.owned(h.context)) return failed("serial-revoked");
#endif
    switch (s.phase) {
        case Phase::Waiting: {
            const char* host = c.host;
#if FASTBEE_ENABLE_MICRO_ROS_UDP
            char address[16] = {};
            if (!Check::ipv4(host)) {
                if (!h.resolve(h.context, host, address) || !memchr(address, 0, sizeof(address)) ||
                    !Check::ipv4(address)) return failed("resolution-failed");
                host = address;
            }
#endif
            s.opened = true;
            if (!Wire::probe(c, h, host)) return failed("agent-unreachable");
            if (s.probeOnly) {
                if (stop()) status_.state = "reachable";
                return;
            }
            s.phase = Phase::Connecting;
            status_.state = "connecting";
            status_.reason = "";
            return;
        }
        case Phase::Connecting:
            if (!Wire::connect(c)) return failed("session-failed");
            s.phase = Phase::Adding;
            status_.state = "creating";
            return;
        case Phase::Adding: {
            char absolute[112];
            if (!Check::topic(c, s.added, absolute) ||
                !Wire::add(s.added, c.mappings[s.added], absolute)) return failed("entity-failed");
            if (++s.added == c.count) {
                s.phase = Phase::Synchronizing;
                status_.state = "synchronizing";
            }
            return;
        }
        case Phase::Synchronizing:
            status_.synchronized = Wire::synchronize();
            if (!status_.synchronized) {
                for (uint8_t i = 0; i < c.count; ++i) {
                    if (Check::stamped(c.mappings[i].type)) return failed("clock-unsynchronized");
                }
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
                // Scalars can run without ROS time, but a serial fault during sync invalidates the lease.
                if (!Wire::poll()) return failed("poll-failed");
#endif
            }
            s.pingMs = s.syncMs = Wire::now();
            s.phase = Phase::Running;
            if (epoch_ == UINT32_MAX) return failed("generation-exhausted");
            ++epoch_;
            status_.generation = epoch_;
            status_.state = "running";
            return;
        case Phase::Running:
            if (now - s.pingMs >= 1000) {
                if (!Wire::ping()) return failed("agent-lost");
                s.pingMs = Wire::now();
                s.backoff = 500;
                return;
            }
            if (now - s.syncMs >= 60000) {
                const bool synchronized = Wire::synchronize();
                if (!synchronized && status_.synchronized) return failed("clock-lost");
                status_.synchronized = synchronized;
                s.syncMs = Wire::now();
                return;
            }
            return run();
        case Phase::Quarantined: return;
    }
}

void MicroRosClient::run() {
    auto& s = *session_;
    const auto& c = s.config;
    const auto& h = s.hooks;
    if (!Wire::poll()) return failed("poll-failed");
#if !FASTBEE_ROS_PUBLISH_ONLY
    // Keep-last, depth one. Drain before publishing. Never defer a rejected command.
    for (uint8_t i = 0; i < c.count; ++i) {
        const auto& m = c.mappings[i];
        if (!m.subscribe) continue;
        MicroRosInput msg;
        bool taken = false;
        msg.receivedMs = Wire::now();
        msg.generation = status_.generation;
        if (!Wire::take(i, m.type, msg, taken)) return failed("receive-failed");
        if (!taken) continue;
        ++status_.rx;
        auto& cursor = s.cursors[i];
        const bool zero = m.type == MicroRosType::Twist && !msg.speedMps && !msg.yawRadps;
        if (!accepted(m, msg)) {
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
            if (h.denied) h.denied(h.context, msg.generation);
#endif
            ++status_.rejected;
            continue;
        }
        if ((!zero && !cursor.due(msg.receivedMs, m.hz)) ||
            !h.authorized(h.context, m, msg.generation) || Wire::now() - msg.receivedMs > m.maxAgeMs ||
            !h.input(h.context, m, msg)) {
            ++status_.rejected;
            continue;
        }
        cursor.mark(msg.receivedMs);
    }
#endif
    // At most one new sample per worker slice. Never retry an ambiguous publish.
    for (uint8_t n = 0; n < c.count; ++n) {
        const uint8_t i = s.next;
        s.next = (i + 1) % c.count;
        const auto& m = c.mappings[i];
        auto& cursor = s.cursors[i];
        const uint32_t now = Wire::now();
        if (m.subscribe || !cursor.due(now, m.hz)) continue;
        cursor.mark(now);
        MicroRosSample sample;
        if (!h.sample(h.context, m, sample)) {
            ++status_.skipped;
            return;
        }
        const uint32_t age = Wire::now() - sample.sampledMs;
        const uint32_t diff = sample.sequence - cursor.sequence;
        bool ok = true;
        if (age > m.maxAgeMs || !sample.sequence || (cursor.sequence && (!diff || diff >= 0x80000000u)) ||
            !Check::validSample(m.type, sample)) {
            ++status_.skipped;
        } else {
            cursor.sequence = sample.sequence;
            ok = Wire::publish(i, m, sample, age);
            if (ok) ++status_.tx;
        }
        if (h.releaseSample) h.releaseSample(h.context, sample);
        if (!ok) return failed("publish-failed");
        return;
    }
}
}  // namespace FastBee::Robot
#endif
