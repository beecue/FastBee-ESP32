#pragma once
#include "robot/RobotRosGateway.h"

#if FASTBEE_ENABLE_MICRO_ROS_MOTION
#include <atomic>
#include <cstring>
#include <esp_timer.h>
#include <limits>

namespace FastBee::Robot {

// Board integration only. All methods are bounded and non-blocking. The board
// authenticates the peer AND the per-record transport, enforces one writer and
// independently cuts power on disconnect. Session changes discard pending data
// and require a new local edge with a strictly larger boot-local grant serial.
class RobotRosInterlock {
public:
    // Concurrent with the motor task. Report no grant on invalid peer/permit.
    virtual RobotRosPermit sample() const = 0;
    // Concurrent, idempotent, scoped to this grant. Inhibit even during a read.
    virtual void cutoff(uint32_t generation, uint32_t serial) = 0;
    virtual ~RobotRosInterlock() = default;
};

class RobotRosChannel : public RobotRosInterlock {
public:
    // Pop exactly one authenticated frame for this grant.
    // Reject missing, oversized or partial records. Never truncate or retry.
    virtual size_t readVerified(uint8_t* out, size_t capacity) = 0;
};

class RobotRosLink final : public RobotVerifiedLink {
public:
    static constexpr size_t Header = 56;
    static constexpr size_t Capacity = Header + 63;

    explicit RobotRosLink(RobotRosChannel& channel) : channel_(channel) {}

    RobotRosPermit observe(uint32_t generation) const override {
        const auto p = current();
        return generation == p.generation ? p : RobotRosPermit{};
    }

    bool take(RobotRosRecord& out) override {
        out = {};
        const auto before = current();
        if (!before.serial) return false;
        uint8_t frame[Capacity]{};
        const size_t length = channel_.readVerified(frame, sizeof(frame));
        RobotRosRecord packet;
        const bool decoded = decode(frame, length, packet);
        const auto p = current();
        const auto& proof = packet.proof;
        const int64_t stamp = esp_timer_get_time();
        if (!decoded || !p.serial || p.serial != before.serial || p.generation != before.generation ||
            p.review != before.review || p.armedUs != before.armedUs || p.expiresUs != before.expiresUs ||
            p.observedUs < before.observedUs || p.review != packet.review || p.generation != proof.generation ||
            p.serial != proof.serial || p.armedUs != wide(frame + 32) || proof.issuedUs <= p.armedUs ||
            stamp <= 0 || uint64_t(stamp) - proof.issuedUs >= 100000 || uint64_t(stamp) >= p.expiresUs ||
            uint64_t(stamp) - p.observedUs >= 50000 ||
            !proof.sequence || proof.sequence == UINT32_MAX || proof.generation < last_.generation ||
            proof.serial < last_.serial || proof.issuedUs < last_.issuedUs ||
            (proof.serial == last_.serial && (proof.generation != last_.generation ||
                                              proof.sequence <= last_.sequence)) ||
            p.serial <= retired_.load()) {
            cutoff(before.generation, before.serial);
            return false;
        }
        // The gateway still has to match the reviewed topic, value and limits.
        // A mismatch spends the record, even when the ROS packet is rejected.
        last_ = proof;
        out = packet;
        return true;
    }

    void cutoff(uint32_t generation, uint32_t serial) override {
        if (generation && serial) {
            advance(retired_, serial);
            channel_.cutoff(generation, serial);
        }
    }

private:
    RobotRosChannel& channel_;
    RobotRosProof last_{};  // single reader, the ROS worker
    mutable std::atomic<uint32_t> seen_{0}, retired_{0};

    // Never wait in the motor task. Conflicting handovers fail closed.
    static bool advance(std::atomic<uint32_t>& cursor, uint32_t serial) {
        auto prior = cursor.load();
        if (prior >= serial) return prior == serial;
        if (cursor.compare_exchange_strong(prior, serial)) return true;
        if (prior >= serial) return prior == serial;
        cursor.store(UINT32_MAX);
        return false;
    }

    RobotRosPermit current() const {
        const auto prior = seen_.load();
        const auto p = channel_.sample();
        const int64_t stamp = esp_timer_get_time();
        if (stamp <= 0 || !p.serial || p.serial == UINT32_MAX || !p.generation || !p.review ||
            !p.localApproval || !p.independentStop || !p.isolatedLink || !p.armedUs ||
            p.observedUs < p.armedUs || uint64_t(stamp) - p.observedUs >= 50000 ||
            uint64_t(stamp) >= p.expiresUs || p.expiresUs - p.armedUs > 30000000) {
            // A stale first sample cannot be refreshed into a valid grant either.
            advance(retired_, p.serial > prior ? p.serial : prior);
            return {};
        }
        if (!advance(seen_, p.serial) || p.serial <= retired_.load()) return {};
        return p;
    }

    static uint32_t word(const uint8_t* p) {
        return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
    }

    static uint64_t wide(const uint8_t* p) {
        return (uint64_t(word(p)) << 32) | word(p + 4);
    }

    static bool number(const uint8_t* p, double& value) {
        static_assert(sizeof(double) == 8 && std::numeric_limits<double>::is_iec559);
        const auto bits = wide(p);
        if (((bits >> 52) & 0x7ff) == 0x7ff) return false;
        std::memcpy(&value, &bits, sizeof(value));
        return true;
    }

    // Network order !4sBBHIIIIQQdd followed by a counted absolute ASCII topic.
    // No authentication claims are accepted from this body.
    static bool decode(const uint8_t* b, size_t size, RobotRosRecord& r) {
        if (size <= Header || size > Capacity || std::memcmp(b, "FBR1", 4) || b[6] || b[7] ||
            Header + b[5] != size || b[Header] != '/') return false;
        size_t start = 1;
        for (size_t i = 1; i < b[5]; ++i) {
            const auto c = b[Header + i];
            if (c == '/' && i != start) start = i + 1;
            else if (!(c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                       (i != start && c >= '0' && c <= '9'))) return false;
        }
        std::memcpy(r.topic, b + Header, b[5]);
        const auto* leaf = r.topic + start;
        r.review = word(b + 8);
        r.proof = {word(b + 12), word(b + 16), word(b + 20), wide(b + 24)};
        double first;
        if (!number(b + 40, first)) return false;
        if (b[4] == 1) {
            r.type = MicroRosType::Twist;
            r.speedMps = first;
            return !std::strcmp(leaf, "cmd_vel") && number(b + 48, r.yawRadps);
        }
#if FASTBEE_ENABLE_MICRO_ROS_SCALAR
        if (wide(b + 48)) return false;
        if (b[4] == 4 && !std::strcmp(leaf, "beep") && first == 1) {
            r.type = MicroRosType::UInt16;
            r.scalar.u16 = 1;
            return true;
        }
        if ((b[4] == 2 && !std::strcmp(leaf, "servo_s1")) ||
            (b[4] == 3 && !std::strcmp(leaf, "servo_s2"))) {
            if (first < INT32_MIN || first > INT32_MAX || int32_t(first) != first) return false;
            r.type = MicroRosType::Int32;
            r.scalar.i32 = int32_t(first);
            return true;
        }
#endif
        return false;
    }
};

// Optional one-record handoff between the authenticated transport and the ROS
// worker. Only reserveVerified() reads the wire parser. No pointer survives it.
// The safety task never waits on the slot. A retired serial stays unusable even
// if a concurrent producer finishes copying its record after cutoff.
class RobotRosInbox final : public RobotVerifiedLink {
public:
    explicit RobotRosInbox(RobotRosInterlock& guard) : input_(guard), link_(input_) {}

    // Trusted board transport only. A failed reservation must not be retried.
    bool reserveVerified(const uint8_t* frame, size_t length) {
        if (busy_.test_and_set()) return false;
        discardRetired();
        bool accepted = false;
        if (!pending_.proof.serial) {
            input_.data = frame;
            input_.length = length;
            accepted = link_.take(pending_);
            input_.data = nullptr;
            input_.length = 0;
        }
        busy_.clear();
        return accepted;
    }

    RobotRosPermit observe(uint32_t generation) const override { return link_.observe(generation); }
    void cutoff(uint32_t generation, uint32_t serial) override { link_.cutoff(generation, serial); }

    bool take(RobotRosRecord& out) override {
        out = {};
        if (busy_.test_and_set()) return false;
        discardRetired();
        out = pending_;
        pending_ = {};
        busy_.clear();
        return out.proof.serial != 0;
    }

private:
    struct Input final : RobotRosChannel {
        explicit Input(RobotRosInterlock& source) : guard(source) {}
        RobotRosInterlock& guard;
        const uint8_t* data = nullptr;
        size_t length = 0;
        RobotRosPermit sample() const override { return guard.sample(); }
        void cutoff(uint32_t gen, uint32_t serial) override { guard.cutoff(gen, serial); }
        size_t readVerified(uint8_t* out, size_t capacity) override {
            if (!data || !length || length > capacity) return 0;
            std::memcpy(out, data, length);
            return length;
        }
    } input_;
    RobotRosLink link_;
    std::atomic_flag busy_ = ATOMIC_FLAG_INIT;
    RobotRosRecord pending_{};

    void discardRetired() {
        if (!pending_.proof.serial) return;
        const auto permit = observe(pending_.proof.generation);
        if (permit.serial != pending_.proof.serial || permit.review != pending_.review)
            pending_ = {};
    }
};
}  // namespace FastBee::Robot
#endif
