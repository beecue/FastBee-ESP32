#pragma once

#include "Messages.h"
#include "Digest.h"
#include "Registration.h"
#include "Sip.h"
#if FASTBEE_JC_V3_GB
#include "JavaPeer.h"
#endif

namespace FastBee::Camera::Gb {

// Owned by one network generation. Stop before replacing the immutable profile.
// Never infer peer authorization for incoming calls from a REGISTER response.
class Registrar {
public:
    using Text = Sip::Text;
    using Request = Registration::Request;
    struct Profile {
        Text device, server, domain, localIp;
        uint16_t port;
    };

#if FASTBEE_JC_V3_GB
    explicit Registrar(Profile p, const JavaPeer* java = nullptr)
        : p_(p), java_(java), messages_(java != nullptr) {}
#else
    explicit Registrar(Profile p) : p_(p) {}
#endif
    ~Registrar() { clear(); }
    Registrar(const Registrar&) = delete;
    Registrar& operator=(const Registrar&) = delete;

    bool configure(uint32_t lease, uint32_t beat, uint32_t bootRandom) {
        if (!bootRandom || !PlayOffer::channelId(p_.device) || !PlayOffer::channelId(p_.server) ||
            p_.domain.empty() || p_.domain.size() > 63 ||
            p_.domain.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.-")
                != Text::npos ||
            !PlayOffer::ipv4(p_.localIp) || !p_.port || !registration_.configure(lease, beat)) return false;
        seed_ = bootRandom;
#if FASTBEE_JC_V3_GB
        authenticationFailed_ = false;
#endif
        return true;
    }

    bool registered(uint32_t now) const { return registration_.registered(now); }
    bool exhausted() const { return registration_.exhausted(); }
#if FASTBEE_JC_V3_GB
    bool authenticationFailed() const { return authenticationFailed_; }
    // Only the owner doing an orderly shutdown may retain the SIP socket.
    // Reuse the single client transaction and never renew a lease while closing.
    template<class Send>
    bool beginUnregister(uint32_t now, Send&& send) {
        clear();
        deferred_.erase();
        queryCall_.reset();
        confirmed_ = false;
        job_ = registration_.poll(now, false, true);
        started_ = now;
        challenged_ = false;
        return unregisterPending() && issue(now, {}, send);
    }
    bool unregisterPending() const { return job_.request == Request::Unregister; }
    bool unregisterConfirmed() const { return confirmed_; }
    bool unregisterExpired(uint32_t now) const { return now - started_ >= 1500; }
    void abortUnregister() { if (unregisterPending()) clear(); }

    template<class Send>
    void retryUnregister(uint32_t now, Send&& send) {
        if (unregisterPending() && now - last_ >= interval_) {
            last_ = now;
            interval_ *= 2;
            if (!send(wire_.view())) clear();
        }
    }

    template<class Send>
    void idle(uint32_t now, const Messages::Channel& channel, Send&& send) {
        if (deferred_.view().empty() || queryPending_ || job_.request != Request::None) return;
        if (now - deferredAt_ < 5000 && registered(now)) query(deferred_.view(), true, now, channel, send);
        deferred_.erase();
    }
#endif

    // An authenticated MESSAGE has two independent transactions: its SIP
    // acknowledgement and our outbound XML response. Reuse the single slot.
    template<class Send>
    bool query(Text packet, bool authorized, uint32_t now, const Messages::Channel& channel,
               Send&& send) {
        Sip req;
        if (!authorized || !registered(now) || channel.device != p_.device ||
            !req.parse(packet, javaMode()) || req.status || req.method != "MESSAGE" ||
            !Sip::same(req.type, "Application/MANSCDP+xml") ||
            !Sip::target(req.uri, p_.device) || !Sip::identity(req.from, p_.server) ||
            !Sip::identity(req.to, p_.device)) return false;
#if FASTBEE_JC_V3_GB
        if (java_ && !java_->query(req, p_)) return false;
#endif
        if (!javaMode() && !req.toTag.empty()) return false;
        const bool duplicate = now - queryAt_ < 32000 && req.call == queryCall_.view() &&
            req.branch == queryBranch_.view() && req.sequence == querySeq_;
        if (!duplicate && (queryPending_ || job_.request != Request::None)) {
#if FASTBEE_JC_V3_GB
            // FastBee Java sends DeviceInfo and Catalog back to back and
            // may query Catalog before acknowledging a heartbeat. Defer
            // one validated read-only query, never credentials or controls.
            if (java_ && deferred_.view().empty() && packet.size() <= DeferredBytes &&
                !messages_.respond(req.body, channel).empty()) {
                deferred_.add(packet);
                deferredAt_ = now;
            }
#endif
            return false;
        }
        const auto xml = messages_.respond(req.body, channel);
        if (xml.empty()) return false;
        SipBuffer<896> ack;
        ack.add("SIP/2.0 200 OK\r\n");
        ack.header("Via", req.via);
        ack.header("From", req.from);
        ack.add("To: "); ack.add(req.to);
        if (req.toTag.empty()) {
            ack.add(";tag=fb"); ack.add(seed_); ack.add("-");
            ack.add(duplicate ? queryTag_ : sequence_);
        }
        ack.add("\r\n");
        ack.header("Call-ID", req.call);
        ack.add("CSeq: "); ack.add(req.sequence); ack.add(" MESSAGE\r\n");
        ack.finish();
        if (ack.view().empty() || !send(ack.view())) return false;
        if (duplicate) return true;
        queryTag_ = sequence_;
        started_ = now;
        queryPending_ = true;
        if (!issue(now, {}, send, xml)) return false;
        queryAt_ = now;
        querySeq_ = req.sequence;
        queryCall_.reset(); queryCall_.add(req.call);
        queryBranch_.reset(); queryBranch_.add(req.branch);
        return true;
    }

    // Send consumes a borrowed view synchronously. Only one active client transaction.
    template<class Send>
    void poll(uint32_t now, bool enabled, bool online, Send&& send) {
#if FASTBEE_JC_V3_GB
        if (authenticationFailed_ && enabled && online) return;
        if (!enabled || !online || !registered(now) || now - deferredAt_ >= 5000) deferred_.erase();
#endif
        const auto job = registration_.poll(now, enabled, online);
        if (!enabled || !online || now - queryAt_ >= 32000) queryCall_.reset();
        if (!enabled || !online || now - started_ >= 5000) clear();
        if (job.request != Request::None) {
            // Registration and keepalive always preempt a query retry.
            clear();
            job_ = job;
            started_ = now;
            challenged_ = false;
            if (!issue(now, {}, send) || job.request == Request::Unregister) clear();
        } else if ((queryPending_ || job_.request != Request::None) && now - last_ >= interval_) {
            last_ = now;
            if (interval_ < 4000) interval_ *= 2;
            if (!send(wire_.view())) fail(now);
        }
    }

    // Borrow a credential from the local owner for this call only.
    template<class Crypto, class Send>
    void receiveDigest(Text data, uint32_t now, Digest& digest, Digest::Policy policy,
                       Text password, Crypto& crypto, Send&& send) {
        Digest::Output authorization;
#if FASTBEE_JC_V3_GB
        policy.javaUdp = javaMode();
#endif
        receive(data, now, [&](Text challenge, Text method, Text uri, Text device) {
            digest.authorize(policy, challenge, method, uri, device, password, crypto, authorization);
            return authorization.view();
        }, send);
        authorization.erase();
    }

    // Only the configured peer may enter this method. The credential provider
    // must verify the realm, algorithm and nonce before producing Authorization.
    template<class Sign, class Send>
    void receive(Text data, uint32_t now, Sign&& sign, Send&& send) {
        if ((!queryPending_ && job_.request == Request::None) || now - started_ >= 5000) return;
        Sip res, sent;
        if (!res.parse(data) || res.status < 200 || !sent.parse(wire_.view()) ||
            res.call != sent.call || res.method != sent.method || res.sequence != sent.sequence ||
            res.from != sent.from || res.branch != sent.branch ||
            (res.toTag.empty() && !(javaMode() && res.to == sent.to)) ||
            res.to.substr(0, res.to.find(';')) != sent.to) return;
        if (queryPending_) { clear(); return; }
        const bool reg = job_.request == Request::Register || job_.request == Request::Unregister;
        if (reg && res.status == 401 && !challenged_ && Sip::same(res.challenge.substr(0, 7), "Digest ")) {
            const auto value = sign(res.challenge, sent.method, sent.uri, p_.device);
            const Text auth = value;
            if (auth.size() <= 7 || auth.size() > 480 || auth.substr(0, 7) != "Digest ") {
                rejectAuth(now);
                return;
            }
            for (unsigned char c : auth) if (c < 32 || c >= 127) { rejectAuth(now); return; }
            challenged_ = true;
            issue(now, auth, send);
            return;
        }
#if FASTBEE_JC_V3_GB
        if (unregisterPending()) {
            // An old REGISTER success or a second challenge must not re-arm the camera.
            confirmed_ = challenged_ && res.status == 200 && res.body.empty() && res.expires == "0";
            clear();
            return;
        }
        if (reg && (res.status == 401 || res.status == 403)) {
            rejectAuth(now);
            return;
        }
        if (!reg && (res.status == 401 || res.status == 403)) registration_.invalidate();
#endif
        uint32_t seconds = 0;
        const bool ok = res.status == 200 && res.body.empty() &&
            (!reg || (challenged_ && Sip::number(res.expires, seconds) &&
                      seconds <= registration_.requestedSeconds()));
        registration_.complete(job_.ticket, now, ok, seconds);
        clear();
    }

private:
    bool javaMode() const {
#if FASTBEE_JC_V3_GB
        return java_ != nullptr;
#else
        return false;
#endif
    }
    void rejectAuth(uint32_t now) {
#if FASTBEE_JC_V3_GB
        authenticationFailed_ = true;
        registration_.invalidate();
        deferred_.erase();
#endif
        fail(now);
    }
    void clear() {
        queryPending_ = false;
        job_ = {Request::None, 0};
        wire_.erase();
    }
    void fail(uint32_t now) {
        if (!queryPending_) registration_.complete(job_.ticket, now, false);
        clear();
    }

    template<class Send>
    bool issue(uint32_t now, Text authorization, Send& send, Text response = {}) {
        if (sequence_ == 0x7fffffff) { fail(now); return false; }
        ++sequence_;
        const bool message = queryPending_ || job_.request == Request::Keepalive;
        const Text method = message ? "MESSAGE" : "REGISTER";
        auto& b = wire_;
        b.erase();
        auto address = [&](Text id) { b.add("sip:"); b.add(id); b.add("@"); b.add(p_.domain); };
        auto local = [&] { b.add(p_.localIp); b.add(":"); b.add(p_.port); };
        b.add(method); b.add(" "); address(p_.server); b.add(" SIP/2.0\r\n");
        b.add("Via: SIP/2.0/UDP "); local(); b.add(";rport;branch=z9hG4bK");
        b.add(seed_); b.add("-"); b.add(sequence_); b.add("\r\n");
        b.add("From: <"); address(p_.device); b.add(">;tag=fb"); b.add(seed_); b.add("\r\n");
        b.add("To: <"); address(message ? p_.server : p_.device); b.add(">\r\n");
        b.add("Call-ID: fb"); b.add(seed_);
        if (message) { b.add("-"); b.add(sequence_); }
        b.add("\r\nCSeq: "); b.add(sequence_); b.add(" "); b.add(method); b.add("\r\n");
        b.header("Max-Forwards", "70");
        if (message) {
            SipBuffer<10> sn;
            sn.add(sequence_);
            const auto xml = queryPending_ ? response : messages_.heartbeat(p_.device, sn.view());
            if (xml.empty()) { fail(now); return false; }
            b.finish("Application/MANSCDP+xml", xml);
        } else {
            b.add("Contact: <sip:"); b.add(p_.device); b.add("@"); local(); b.add(">\r\n");
            b.add("Expires: ");
            b.add(job_.request == Request::Unregister ? 0U : registration_.requestedSeconds());
            b.add("\r\n");
            if (!authorization.empty()) b.header("Authorization", authorization);
            b.finish();
        }
        interval_ = 500;
        last_ = now;
        if (b.view().empty() || !send(b.view())) { fail(now); return false; }
        return true;
    }

    const Profile p_;
#if FASTBEE_JC_V3_GB
    const JavaPeer* const java_;
    static constexpr size_t DeferredBytes = 1280;
    SipBuffer<DeferredBytes> deferred_;
    uint32_t deferredAt_ = 0;
    bool authenticationFailed_ = false;
    bool confirmed_ = false;
#endif
    Registration registration_;
    Registration::Work job_{Request::None, 0};
    Messages messages_;
    SipBuffer<1536> wire_;
    SipBuffer<96> queryCall_;
    SipBuffer<80> queryBranch_;
    uint32_t querySeq_ = 0, queryAt_ = 0, queryTag_ = 0;
    bool queryPending_ = false;
    uint32_t seed_ = 0, sequence_ = 0, started_ = 0, last_ = 0, interval_ = 0;
    bool challenged_ = false;
};

}  // namespace FastBee::Camera::Gb
