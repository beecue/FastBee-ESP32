#pragma once

#include "JcStill.h"
#include "camera/ChannelConfig.h"
#include "camera/NetworkLease.h"
#include "camera/Uplink.h"
#include "camera/PsRtp.h"

namespace FastBee::Camera {

// Owned by the SIP task. The display acknowledges the live indicator before
// the CSI driver captures anything. Never retain a borrowed encoder frame.
class JcGbMedia {
public:
    struct Step {
        bool offeredToMux = false;
        PsRtp::Result media = PsRtp::Result::Interrupted;
    };

    explicit JcGbMedia(uint32_t revision) : revision_(revision) {}
    // A reconnect changes the network generation, not the media binding.
    template<class Profile>
    bool profile(const ChannelConfig& cfg, const ChannelNetwork& peer, Profile& out) const {
        return peer.authorized && peer.generation && cfg.profile(peer.localIp, revision_, out);
    }
    bool available(uint64_t rev) const { return rev && rev == revision_; }
    bool owns(uint64_t rev, uint64_t id) const { return available(rev) && id && id == session_ && !draining_; }
    uint64_t nextSessionId() const { return link_.nextId(); }
    bool releasing() const { return draining_; }
    bool failed() const { return failed_; }
    uint32_t frames() const { return frames_; }
    uint32_t dropped() const { return dropped_; }
    bool first() const { return first_; }
    bool canTransmit() const { return capturing_ && !draining_ && JcStill::gbAllowed(); }

    void tick(uint32_t now) {
        if (!session_) return;
        if (capturing_ && !JcStill::gbAllowed()) stop(session_, now);
        if (link_.tick(now) == Uplink::Phase::Draining || draining_) release();
    }

    Uplink::Result invite(uint64_t rev, uint64_t id, uint32_t now) {
        const auto result = link_.invite(id, now, available(rev) && !draining_ && !failed_);
        if (result == Uplink::Result::Accepted) {
            session_ = id;
            first_ = false;
        }
        return result;
    }
    bool answer(uint64_t id, uint32_t now) { return link_.answer(id, now); }
    bool ack(uint64_t id, uint32_t now, uint32_t ssrc, uint8_t payload,
             uint16_t sequence, uint32_t timestamp) {
        if (!link_.ack(id, now) || !mux_.start(ssrc, payload, sequence, timestamp)) return false;
        capturing_ = JcStill::gbStart(now);
        lastFrame_ = now;
        if (!capturing_) stop(id, now);
        return capturing_;
    }
    void cancel(uint64_t id, uint32_t now) {
        if (link_.cancel(id, now)) release();
    }
    void stop(uint64_t id, uint32_t now) {
        if (session_ && id == session_ && link_.stop(id, now)) release();
    }
    void halt(uint32_t now) { stop(session_, now); }

    template<class Clock, class Sink>
    Step pump(uint64_t revision, uint64_t id, uint64_t pts, Clock clock, Sink&& sink) {
        const auto now = clock();
        if (!owns(revision, id) || !link_.canSend(id, now) || !capturing_ || !JcStill::gbAllowed())
            return {};
        const uint8_t* bytes = nullptr;
        size_t length = 0;
        const auto frame = JcStill::gbPoll(now, pts, bytes, length);
        if (frame == JcStill::GbResult::Failed || !JcStill::gbAllowed() ||
            uint32_t(clock() - lastFrame_) >= 8000) {
            failed_ = JcStill::gbFaulted() || JcStill::gbAllowed();
            stop(id, clock());
            return {};
        }
        if (frame != JcStill::GbResult::Frame) return {};
        const auto result = mux_.send(bytes, length, pts, [&](const uint8_t* data, size_t n) {
            return JcStill::gbAllowed() && link_.canSend(id, clock()) && sink(data, n);
        });
        if (result == PsRtp::Result::Sent) {
            lastFrame_ = clock();
            first_ = true;
            if (frames_ < UINT32_MAX) ++frames_;
        } else if (dropped_ < UINT32_MAX) ++dropped_;
        return {true, result};
    }

private:
    void release() {
        mux_.stop();
        if (capturing_ && !JcStill::gbStop()) {
            draining_ = true;
            return;
        }
        capturing_ = draining_ = false;
        if (!link_.released(session_)) failed_ = true;
        session_ = 0;
    }
    uint32_t revision_, lastFrame_ = 0, frames_ = 0, dropped_ = 0;
    uint64_t session_ = 0;
    bool capturing_ = false, draining_ = false, failed_ = false, first_ = false;
    Uplink link_;
    PsRtp mux_;
};

}  // namespace FastBee::Camera
