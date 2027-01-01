#pragma once

#include "PlayOffer.h"
#include "Sip.h"
#if FASTBEE_JC_V3_GB
#include "JavaPeer.h"
#endif
#include "../Uplink.h"
#include "../PsRtp.h"

namespace FastBee::Camera::Gb {

// Configuration views must refer to the immutable active profile. Only the
// transport owner can deliver requests; it must authorize the peer separately.
struct PlayProfile {
    Sip::Text channel, server, localIp, mediaIp;
    uint16_t sipPort, rtpPort, firstMediaPort, lastMediaPort;
    uint64_t revision;

    bool valid() const {
        return revision && PlayOffer::channelId(channel) && PlayOffer::channelId(server) &&
               PlayOffer::ipv4(localIp) && PlayOffer::ipv4(mediaIp) && sipPort && rtpPort &&
               sipPort != rtpPort && firstMediaPort && lastMediaPort >= firstMediaPort;
    }
};

template<class Service>
class PlayDialog {
public:
    using Text = Sip::Text;
    enum class State { Idle, Trying, AwaitAck, Streaming };
#if FASTBEE_JC_V3_GB
    explicit PlayDialog(Service& service, const JavaPeer* java = nullptr) : service_(service), java_(java) {}
#else
    explicit PlayDialog(Service& service) : service_(service) {}
#endif
    ~PlayDialog() { saved_.erase(); }
    PlayDialog(const PlayDialog&) = delete;
    PlayDialog& operator=(const PlayDialog&) = delete;

    State state() const { return state_; }
    uint64_t session() const { return state_ == State::Idle ? 0 : serial_; }
    uint16_t mediaPort() const { return state_ == State::Streaming ? offer_.port : 0; }

    void stop(uint32_t now) {
        if (state_ == State::Idle) return;
        service_.stop(serial_, now);
        retire(now);
    }

    // Must run from the same owner even in the absence of new datagrams.
    template<class Send>
    void poll(const PlayProfile& profile, bool authorized, uint32_t now, Send&& send) {
        synchronize(profile, authorized, now);
        if (state_ == State::Trying) {
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
            // One worker poll may be shorter than a Hosted Wi-Fi round trip.
            // Service CANCEL, media revocation and local frames without sleeping.
            if (uint32_t(now - lastSent_) < 180) return;
#endif
            if (!service_.answer(serial_, now)) { stop(now); return; }
            state_ = State::AwaitAck;
            lastSent_ = now;
            interval_ = 500;
            if (!reply(invite_, "200 OK", send, true)) stop(now);
        } else if (state_ == State::AwaitAck && now - lastSent_ >= interval_) {
            lastSent_ = now;
            if (interval_ < 4000) interval_ *= 2;
            if (!reply(invite_, "200 OK", send, true)) stop(now);
        }
    }

    // entropy comes from the production random source, never from the SDP.
    template<class Send>
    void receive(const PlayProfile& p, bool authorized, uint32_t now,
                 Text packet, uint32_t entropy, Send&& send) {
        synchronize(p, authorized, now);
        if (!authorized || !p.valid()) return;
        Sip req;
        if (!req.parse(packet) || req.status || !Sip::target(req.uri, p.channel) ||
            !Sip::identity(req.from, p.server) || !Sip::identity(req.to, p.channel)) return;
#if FASTBEE_JC_V3_GB
        if (java_ && !java_->dialog(req, p)) return;
#endif
        if (req.method == "INVITE") {
            // A retransmission of a rejected second call must not become a
            // new upstream when the first caller hangs up or times out.
            for (const auto& item : closed_) {
                if (item.call.view() == req.call) {
                    reply(req, item.busy ? "486 Busy Here" : "481 Call/Transaction Does Not Exist", send);
                    return;
                }
            }
            if (state_ != State::Idle) {
                if (packet != saved_.view()) {
                    if (req.call != invite_.call) remember(req.call, now, true);
                    reply(req, "486 Busy Here", send);
                } else if (state_ == State::Trying) reply(req, "100 Trying", send);
                else reply(req, "200 OK", send, true);
                return;
            }
            if (!req.toTag.empty()) {
                reply(req, "481 Call/Transaction Does Not Exist", send);
                return;
            }
            PlayOffer next;
            if (!Sip::same(req.type, "application/sdp") || !parseOffer(req, p, next)) {
                reply(req, "488 Not Acceptable Here", send);
                return;
            }
            const uint64_t id = service_.nextSessionId();
            if (!entropy || overflow_ || !freeSlot() || !id ||
                service_.invite(p.revision, id, now) != Uplink::Result::Accepted) {
                reply(req, "503 Service Unavailable", send);
                return;
            }
            serial_ = id;
            profile_ = p;
            offer_ = next;
            saved_.reset();
            saved_.add(packet);
            tag_.reset();
            tag_.add("fb"); tag_.add(entropy); tag_.add("-"); tag_.add(static_cast<uint32_t>(serial_));
            state_ = State::Trying;
            lastSent_ = now;
            if (!invite_.parse(saved_.view()) || !reply(req, "100 Trying", send)) stop(now);
            return;
        }
        if (!req.body.empty()) return;
        if (now - closedAt_ < Window && lastClose_.matches(req)) {
            reply(req, "200 OK", send, false, closeTag_.view());
            return;
        }
        const bool same = state_ != State::Idle && req.call == invite_.call &&
                          req.fromTag == invite_.fromTag;
        if (req.method == "CANCEL") {
            if (!same || req.sequence != invite_.sequence || req.via != invite_.via ||
                req.uri != invite_.uri || req.to != invite_.to || req.from != invite_.from) {
                reply(req, "481 Call/Transaction Does Not Exist", send);
                return;
            }
            reply(req, "200 OK", send);
            if (state_ == State::Trying) {
                rememberClose(req, now);
                service_.cancel(serial_, now);
                reply(invite_, "487 Request Terminated", send);
                retire(now);
            }
            return;
        }
        const bool dialog = same && req.toTag == tag_.view();
        if (req.method == "ACK") {
            if (!dialog || req.sequence != invite_.sequence || state_ != State::AwaitAck) return;
            if (!service_.ack(serial_, now, offer_.ssrc, offer_.payload,
                              static_cast<uint16_t>(entropy), entropy)) {
                stop(now);
                return;
            }
            writeFailures_ = 0;
            state_ = State::Streaming;
        } else if (req.method == "BYE") {
            if (dialog && state_ != State::Trying && req.sequence > invite_.sequence) {
                rememberClose(req, now);
                stop(now);
                reply(req, "200 OK", send);
            } else reply(req, "481 Call/Transaction Does Not Exist", send);
        } else reply(req, "501 Not Implemented", send);
    }

    template<class Clock, class Sink>
    bool pump(const PlayProfile& profile, bool authorized, uint64_t pts90k, Clock clock, Sink&& sink) {
        synchronize(profile, authorized, clock());
        if (state_ != State::Streaming) return false;
        const auto step = service_.pump(profile.revision, serial_, pts90k, clock, sink);
        const auto now = clock();
        synchronize(profile, authorized, now);
        if (!step.offeredToMux || state_ != State::Streaming) return false;
        if (step.media == PsRtp::Result::Sent) {
            writeFailures_ = 0;
            return true;
        }
        // Count failed writes, not skipped dependent frames awaiting the next IDR.
        if (step.media == PsRtp::Result::Interrupted && ++writeFailures_ >= 3) stop(now);
        return false;
    }

private:
    bool parseOffer(const Sip& req, const PlayProfile& p, PlayOffer& next) const {
#if FASTBEE_JC_V3_GB
        if (java_) return java_->offer(req, p, next);
#endif
        return PlayOffer::parse(req.subject, p.channel, req.body, p.mediaIp,
                                p.firstMediaPort, p.lastMediaPort, next);
    }
    static constexpr uint32_t Window = 32000;
    // Preserve the transaction even when optional headers fill the entire
    // datagram. Do not retain those headers or expand the old 896-byte cache.
    struct LastClose {
        SipBuffer<192> via;
        SipBuffer<160> from, to;
        SipBuffer<128> uri;
        SipBuffer<96> call;
        uint32_t sequence = 0;
        bool cancel = false;

        bool matches(const Sip& req) const {
            return req.method == (cancel ? "CANCEL" : "BYE") && req.sequence == sequence &&
                   req.call == call.view() && req.uri == uri.view() && req.via == via.view() &&
                   req.from == from.view() && req.to == to.view();
        }
        void erase() {
            via.erase(); from.erase(); to.erase(); uri.erase(); call.erase();
        }
        void store(const Sip& req) {
            erase();
            via.add(req.via); from.add(req.from); to.add(req.to); uri.add(req.uri); call.add(req.call);
            sequence = req.sequence;
            cancel = req.method == "CANCEL";
        }
    };
    static_assert(sizeof(LastClose) <= 896);
    struct Closed { SipBuffer<96> call; uint32_t at = 0; bool busy = false; };
    Closed closed_[8];
    uint32_t overflowAt_ = 0;
    bool overflow_ = false;

    void synchronize(const PlayProfile& p, bool authorized, uint32_t now) {
        service_.tick(now);
        for (auto& item : closed_) if (now - item.at >= Window) item.call.reset();
        if (overflow_ && now - overflowAt_ >= Window) overflow_ = false;
        if (now - closedAt_ >= Window && !lastClose_.call.view().empty()) {
            lastClose_.erase();
            closeTag_.erase();
        }
        if (state_ != State::Idle && (!authorized || !p.valid() || p.revision != profile_.revision ||
            p.channel != profile_.channel || p.server != profile_.server ||
            p.localIp != profile_.localIp || p.mediaIp != profile_.mediaIp ||
            p.sipPort != profile_.sipPort || p.rtpPort != profile_.rtpPort ||
            p.firstMediaPort != profile_.firstMediaPort || p.lastMediaPort != profile_.lastMediaPort ||
            !service_.owns(profile_.revision, serial_))) stop(now);
    }

    void rememberClose(const Sip& req, uint32_t now) {
        lastClose_.store(req);
        closeTag_ = tag_;
        closedAt_ = now;
    }

    Closed* freeSlot(bool reserveActive = false) {
        for (auto& item : closed_) {
            if (!item.call.view().empty()) continue;
            if (!reserveActive) return &item;
            reserveActive = false;
        }
        return nullptr;
    }

    void remember(Text call, uint32_t now, bool busy) {
        // Reserve a slot for the active call. Never evict a live record.
        if (auto* slot = freeSlot(busy)) {
            slot->call.add(call);
            slot->at = now;
            slot->busy = busy;
        } else {
            // Even if older records expire first, an uncached busy INVITE
            // must stay unable to start a stream for the whole retry window.
            overflow_ = true;
            overflowAt_ = now;
        }
    }

    void retire(uint32_t now) {
        remember(invite_.call, now, false);
        state_ = State::Idle;
        invite_ = {};
        saved_.erase();
        profile_ = {};
        offer_ = {};
    }

    template<class Send>
    bool reply(const Sip& req, Text status, Send& send, bool sdp = false, Text oldTag = {}) {
        auto& b = reply_;
        b.reset();
        b.add("SIP/2.0 "); b.add(status); b.add("\r\n");
        b.header("Via", req.via);
        b.header("From", req.from);
        b.add("To: "); b.add(req.to);
        if (req.toTag.empty() && status.front() != '1') {
            b.add(";tag=");
            if (!oldTag.empty()) b.add(oldTag);
            else b.add(req.call == invite_.call ? tag_.view() : Text("fb-reject"));
        }
        b.add("\r\n");
        b.header("Call-ID", req.call);
        b.add("CSeq: "); b.add(req.sequence); b.add(" "); b.add(req.method); b.add("\r\n");
        if (sdp) {
            b.add("Contact: <sip:"); b.add(profile_.channel); b.add("@");
            b.add(profile_.localIp); b.add(":"); b.add(profile_.sipPort); b.add(">\r\n");
            SipBuffer<320> answer;
            answer.add("v=0\r\no="); answer.add(profile_.channel); answer.add(" 0 0 IN IP4 ");
            answer.add(profile_.localIp); answer.add("\r\ns=Play\r\nc=IN IP4 ");
            answer.add(profile_.localIp); answer.add("\r\nt=0 0\r\nm=video ");
            answer.add(profile_.rtpPort); answer.add(" RTP/AVP "); answer.add(offer_.payload);
            answer.add("\r\na=sendonly\r\na=rtpmap:"); answer.add(offer_.payload);
            answer.add(" PS/90000\r\ny=");
            char ssrc[11];
            std::snprintf(ssrc, sizeof(ssrc), "%010lu", static_cast<unsigned long>(offer_.ssrc));
            answer.add(ssrc); answer.add("\r\n");
            if (answer.view().empty()) return false;
            b.finish("application/sdp", answer.view());
        } else b.finish();
        return !b.view().empty() && send(b.view());
    }

    Service& service_;
#if FASTBEE_JC_V3_GB
    const JavaPeer* const java_;
#endif
    PlayProfile profile_{};
    PlayOffer offer_{};
    Sip invite_;
    SipBuffer<Sip::MaxBytes> saved_;
    SipBuffer<1536> reply_;
    SipBuffer<32> tag_;
    LastClose lastClose_;
    SipBuffer<32> closeTag_;
    uint64_t serial_ = 0;
    State state_ = State::Idle;
    uint8_t writeFailures_ = 0;
    uint32_t lastSent_ = 0, interval_ = 0, closedAt_ = 0;
};

}  // namespace FastBee::Camera::Gb
