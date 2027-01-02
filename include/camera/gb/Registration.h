#pragma once

#include <cstdint>

namespace FastBee::Camera::Gb {

// One outstanding request. The transport owns SIP identifiers, challenges
// and credentials. Correlate responses with the ticket, never with wall time.
class Registration {
public:
    enum class Request { None, Register, Keepalive, Unregister };
    struct Work { Request request; uint64_t ticket; };

    bool configure(uint32_t expiresSeconds, uint32_t heartbeatSeconds) {
        if (enabled_ || pending_ != Request::None || expiresSeconds < 60 ||
            expiresSeconds > 86400 || heartbeatSeconds < 5 ||
            heartbeatSeconds >= expiresSeconds / 2) return false;
        requested_ = expiresSeconds * 1000;
        heartbeat_ = heartbeatSeconds * 1000;
        return true;
    }

    Work poll(uint32_t now, bool enabled, bool online) {
        const bool want = enabled && online && requested_;
        if (!want) {
            const bool logout = online && enabled_ && registered(now);
            enabled_ = valid_ = false;
            pending_ = Request::None;
            failures_ = 0;
            // Best effort only: never delay privacy shutdown for a reply.
            return logout ? Work{Request::Unregister, nextTicket()} : none();
        }
        if (!enabled_) {
            enabled_ = true;
            retry_ = 0;
        }
        if (valid_ && !registered(now)) valid_ = false;
        if (pending_ != Request::None) {
            if (now - sent_ < Timeout) return none();
            failed(now);
        }
        if (exhausted() || now - failedAt_ < retry_) return none();
        if (!valid_ || now - registeredAt_ >= lease_ - lease_ / 4)
            return issue(Request::Register, now);
        if (now - lastBeat_ >= heartbeat_) return issue(Request::Keepalive, now);
        return none();
    }

    bool complete(uint64_t ticket, uint32_t now, bool success, uint32_t grantedSeconds = 0) {
        if (pending_ == Request::None || ticket != ticket_ || now - sent_ >= Timeout) return false;
        if (!success) {
            failed(now);
            return true;
        }
        if (pending_ == Request::Register) {
            if (grantedSeconds < 60 || grantedSeconds > 86400 ||
                heartbeat_ >= grantedSeconds * 500) {
                failed(now);
                return false;
            }
            lease_ = grantedSeconds * 1000;
            registeredAt_ = now;
            valid_ = true;
        }
        lastBeat_ = now;
        failures_ = 0;
        retry_ = 0;
        pending_ = Request::None;
        return true;
    }

    bool registered(uint32_t now) const { return valid_ && now - registeredAt_ < lease_; }
    bool exhausted() const { return failures_ >= 7; }
#if FASTBEE_JC_V3_GB
    // A registrar may have lost its binding while our local lease still
    // appears valid. Invalidate it before the next frame and re-register
    // after the normal failure backoff, never resume the old dialog.
    void invalidate() { valid_ = false; }
#endif
    uint32_t requestedSeconds() const { return requested_ / 1000; }

private:
    static constexpr uint32_t Timeout = 5000;
    static Work none() { return {Request::None, 0}; }
    uint64_t nextTicket() { return ++ticket_; }
    Work issue(Request request, uint32_t now) {
        sent_ = now;
        pending_ = request;
        return {request, nextTicket()};
    }
    void failed(uint32_t now) {
        if (failures_ < 7) ++failures_;
        if (failures_ >= 3 || pending_ == Request::Register) valid_ = false;
        if (pending_ == Request::Keepalive) lastBeat_ = now;
        pending_ = Request::None;
        failedAt_ = now;
        retry_ = failures_ == 7 ? 60000U : 1000U << (failures_ - 1);
    }

    uint64_t ticket_ = 0;
    uint32_t registeredAt_ = 0, lastBeat_ = 0, sent_ = 0, failedAt_ = 0;
    uint32_t requested_ = 0, heartbeat_ = 0, lease_ = 0, retry_ = 0;
    uint8_t failures_ = 0;
    bool valid_ = false, enabled_ = false;
    Request pending_ = Request::None;
};

}  // namespace FastBee::Camera::Gb
