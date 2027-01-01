#pragma once

#include <cstdint>

namespace FastBee::Camera {

// Single owner. The SIP layer assigns increasing nonzero IDs to validated
// transactions, retaining the same ID on retransmission. Never use RTP SSRC as ID.
class Uplink {
public:
    enum class Phase { Idle, Pending, AwaitAck, Streaming, Draining, Stuck };
    enum class Result { Accepted, Duplicate, Busy, Rejected };

    // A new SIP transport must continue the same device-wide sequence.
    uint64_t nextId() const { return lastId_ + 1; }

    Result invite(uint64_t id, uint32_t now, bool admitted) {
        tick(now);
        if (!id || !admitted) return Result::Rejected;
        if (phase_ != Phase::Idle) {
            if (id == lastId_ && phase_ != Phase::Draining && phase_ != Phase::Stuck)
                return Result::Duplicate;
            return Result::Busy;
        }
        if (id <= lastId_) return Result::Rejected;
        lastId_ = id;
        change(Phase::Pending, now);
        return Result::Accepted;
    }

    bool answer(uint64_t id, uint32_t now) {
        tick(now);
        if (id != lastId_ || phase_ != Phase::Pending) return false;
        change(Phase::AwaitAck, now);
        return true;
    }

    bool ack(uint64_t id, uint32_t now) {
        tick(now);
        if (id != lastId_ || phase_ != Phase::AwaitAck) return false;
        change(Phase::Streaming, now);
        return true;
    }

    bool cancel(uint64_t id, uint32_t now) {
        return tick(now) == Phase::Pending && stop(id, now);
    }

    bool stop(uint64_t id, uint32_t now) {
        if (id != lastId_ || phase_ == Phase::Idle || phase_ == Phase::Draining ||
            phase_ == Phase::Stuck) return false;
        change(Phase::Draining, now);
        return true;
    }

    bool released(uint64_t id) {
        if (id != lastId_ || phase_ != Phase::Draining) return false;
        phase_ = Phase::Idle;
        return true;
    }

    // Call from the owner's periodic tick even when no SIP packets arrive.
    Phase tick(uint32_t now) {
        const uint32_t elapsed = now - since_;
        if (phase_ == Phase::Draining && elapsed >= 5000) phase_ = Phase::Stuck;
        if ((phase_ == Phase::Pending && elapsed >= 5000) ||
            (phase_ == Phase::AwaitAck && elapsed >= 32000) ||
            (phase_ == Phase::Streaming && elapsed >= 1800000)) stop(lastId_, now);
        return phase_;
    }

    bool canSend(uint64_t id, uint32_t now) {
        if (tick(now) != Phase::Streaming || lastId_ != id) return false;
#if FASTBEE_JC_V3_GB
        // On the JC7 the 30 minute watchdog covers abandoned calls, not a
        // continuously serviced stream. Endpoint still gates each datagram
        // on registration, generation, network identity and explicit consent.
        since_ = now;
#endif
        return true;
    }

private:
    void change(Phase phase, uint32_t now) {
        phase_ = phase;
        since_ = now;
    }
    uint64_t lastId_ = 0;
    uint32_t since_ = 0;
    Phase phase_ = Phase::Idle;
};

}  // namespace FastBee::Camera
