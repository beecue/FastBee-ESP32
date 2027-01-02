#pragma once

#include "Udp.h"
#include "PlayDialog.h"
#include "Registrar.h"
#if (FASTBEE_HIWONDER_CAMERA_TRIAL || FASTBEE_JC_V3_GB) && defined(ESP_PLATFORM)
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <type_traits>
#endif

namespace FastBee::Camera::Gb {

#if FASTBEE_JC_V3_GB
// Pace each JC7 access unit independently. Bound stalls on the hosted C6
// interface without carrying a fragment or a pacing debt into the next IDR.
struct JcRtpPacing {
    template<class Clock, class Yield>
    bool allow(Clock& clock, Yield yield) {
        if (!packets) began = clock();
        else if (packets % 4 == 0) yield();
        ++packets;
        return uint32_t(clock() - began) < 240;
    }
    uint32_t packets = 0, began = 0;
};
#endif

// One serialized owner. Profile strings are immutable and outlive the endpoint.
// The peripheral and network managers supply binding and online generations.
// Allocate only after resource admission. No background tasks or heap queues.
template<class Service, class Socket = Udp>
class Endpoint {
public:
    using Text = Sip::Text;
    struct Profile {
        PlayProfile play;
        Text device, domain, name, sipIp;
        uint16_t serverPort;
        Digest::Policy auth;
#if FASTBEE_JC_V3_GB
        bool javaUdp = false;
#endif
    };

    Endpoint(Service& service, Profile p)
#if FASTBEE_JC_V3_GB
        : service_(service), p_(p), java_{p.domain, p.sipIp, p.serverPort},
          dialog_(service, p.javaUdp ? &java_ : nullptr),
          registrar_({p.device, p.play.server, p.domain, p.play.localIp, p.play.sipPort},
                     p.javaUdp ? &java_ : nullptr) {}
#else
        : service_(service), p_(p), dialog_(service),
          registrar_({p.device, p.play.server, p.domain, p.play.localIp, p.play.sipPort}) {}
#endif
    Endpoint(const Endpoint&) = delete;
    Endpoint& operator=(const Endpoint&) = delete;
    ~Endpoint() { stop(lastTick_, false); }

    // The production channel can lose network authorization during capture
    // or encoding. Recheck immediately before each outbound datagram.
    void watchPeer(const void* context, bool (*authorized)(const void*)) {
        context_ = context;
        authorized_ = authorized;
    }

    // One open attempt per call. Network manager owns bounded reconnect policy.
    bool start(uint32_t now, uint64_t generation, uint32_t lease, uint32_t heartbeat,
               uint32_t bootRandom) {
#if FASTBEE_JC_V3_GB
        if (registrar_.unregisterPending()) return false;
        if (p_.javaUdp && (p_.auth.mode != Digest::Mode::LegacyMd5 || p_.auth.realm != p_.domain ||
            p_.domain.size() != 10 || p_.domain.find_first_not_of("0123456789") != Text::npos ||
            !Messages::validJavaName(p_.name))) return false;
#endif
        if (generation_ || !generation || !peerCurrent() || !p_.play.valid() ||
            !service_.available(p_.play.revision) ||
            !Messages::validName(p_.name) || p_.auth.realm.empty() || p_.auth.realm.size() > 64 ||
            !PlayOffer::ipv4(p_.sipIp) || !p_.serverPort ||
            !registrar_.configure(lease, heartbeat, bootRandom) ||
            !connect(sip_, p_.play.sipPort, p_.sipIp, p_.serverPort)) return false;
        generation_ = generation;
        lastTick_ = now;
        return true;
    }

    bool running() const { return generation_ != 0; }
    bool registered(uint32_t now) const { return running() && registrar_.registered(now); }
#if FASTBEE_JC_V3_GB
    bool exhausted() const { return registrar_.exhausted(); }
    bool authenticationFailed() const { return registrar_.authenticationFailed(); }
#endif
    bool streaming() const { return session() != 0; }
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
    uint32_t mediaAccepted() const { return mediaAccepted_; }
    uint32_t mediaRejected() const { return mediaRejected_; }
    uint32_t mediaTimeouts() const { return mediaTimeouts_; }
#endif
    bool catalogSent() const { return catalogSent_; }
    uint64_t session() const {
        const auto id = dialog_.session();
        return mediaOpen_ && dialog_.mediaPort() && service_.owns(p_.play.revision, id) ? id : 0;
    }

    void stop(uint32_t now, bool sameNetwork) {
#if FASTBEE_JC_V3_GB
        if (registrar_.unregisterPending()) {
            registrar_.abortUnregister();
            sip_.stop();
            clearInput();
        }
#endif
        if (!generation_) return;
        lastTick_ = now;
        generation_ = 0;
        catalogSent_ = false;
        dialog_.stop(now);
        closeMedia();
        registrar_.poll(now, false, sameNetwork, sender());
        sip_.stop();
        clearInput();
    }

#if FASTBEE_JC_V3_GB
    enum class Logout { Pending, Confirmed, Failed };

    // Cut capture and RTP first. A valid network lease allows only the
    // authenticated Expires: 0 exchange on the original connected socket.
    bool beginUnregister(uint32_t now, bool sameNetwork) {
        if (!sameNetwork || !peerCurrent() || !registered(now)) {
            stop(now, false);
            return false;
        }
        generation_ = 0;
        lastTick_ = now;
        expireDialog(now);
        clearInput();
        if (registrar_.beginUnregister(now, sender())) return true;
        sip_.stop();
        return false;
    }

    template<class Crypto>
    Logout pollUnregister(uint32_t now, bool peerAllowed, Text password, Crypto& crypto) {
        if (!registrar_.unregisterPending()) return Logout::Failed;
        if (!peerAllowed || !peerCurrent() || registrar_.unregisterExpired(now)) {
            stop(now, false);
            return Logout::Failed;
        }
        const auto packet = sip_.read(input_);
        if (peerCurrent() && packet.substr(0, 8) == "SIP/2.0 ")
            registrar_.receiveDigest(packet, now, digest_, p_.auth, password, crypto, sender());
        if (!packet.empty()) clearInput();
        registrar_.retryUnregister(now, sender());
        if (registrar_.unregisterPending()) return Logout::Pending;
        sip_.stop();
        return registrar_.unregisterConfirmed() ? Logout::Confirmed : Logout::Failed;
    }
#endif

    // A generation of zero means offline. Source filtering on UDP is not
    // sufficient authorization. Re-evaluate policy for every call and frame.
    template<class Crypto>
    void poll(uint32_t now, uint64_t generation, bool peerAllowed, Text password,
              uint32_t entropy, Crypto& crypto) {
        if (!active(now, generation, peerAllowed)) return;
        auto send = sender();
        registrar_.poll(now, true, true, send);
        // A late renewal response may register us again in this poll. It
        // cannot extend a dialog across a gap in the registration lease.
        if (!registered(now)) expireDialog(now);
        const auto packet = sip_.read(input_);
        if (!peerCurrent()) { stop(now, false); return; }
        if (packet.substr(0, 8) == "SIP/2.0 ") {
            registrar_.receiveDigest(packet, now, digest_, p_.auth, password, crypto, send);
        }
        const bool allowed = registered(now);
        if (!allowed) catalogSent_ = false;
#if FASTBEE_JC_V3_GB
        // SIP controls, especially BYE, always take priority over a held
        // read-only query. Only service the latter when the socket is idle.
        if (packet.empty() && allowed && p_.javaUdp)
            registrar_.idle(now, {p_.device, p_.play.channel, p_.name, true}, send);
#endif
        if (allowed && !packet.empty() && packet.substr(0, 8) != "SIP/2.0 ") {
            if (packet.substr(0, 8) == "MESSAGE ") {
                registrar_.query(packet, true, now, {p_.device, p_.play.channel, p_.name, true}, send);
            } else {
                const auto previous = dialog_.session();
                dialog_.receive(p_.play, true, now, packet, entropy, send);
                // receive() may retire a timed-out call and accept another in
                // the same tick. Give the new call a CANCEL window in either case.
                if (dialog_.state() == PlayDialog<Service>::State::Trying &&
                    dialog_.session() != previous) {
                    closeMedia();
                    clearInput();
                    return;
                }
            }
        }
        if (!packet.empty()) clearInput();
        if (!peerCurrent()) { stop(now, false); return; }
        dialog_.poll(p_.play, allowed, now, send);
        if (!dialog_.mediaPort()) closeMedia();
        else if (!mediaOpen_) {
            mediaOpen_ = connect(media_, p_.play.rtpPort, p_.play.mediaIp, dialog_.mediaPort());
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
            if constexpr (std::is_same_v<Socket, Udp>) {
                if (mediaOpen_) media_.markVideo();
            }
#endif
            if (!mediaOpen_) dialog_.stop(now);
        }
    }

    template<class Clock>
    bool pump(uint64_t generation, bool peerAllowed, uint64_t pts90k, Clock clock) {
        const uint32_t now = clock();
        if (!active(now, generation, peerAllowed) || !mediaOpen_) return false;
#if FASTBEE_JC_V3_GB && defined(ESP_PLATFORM)
        JcRtpPacing pacing;
#elif FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
        bool firstPacket = true;
        uint32_t firstAt = 0;
#endif
        const bool result = dialog_.pump(p_.play, registered(now), pts90k, clock,
            [&](const uint8_t* bytes, size_t n) {
#if FASTBEE_JC_V3_GB && defined(ESP_PLATFORM)
                if (!pacing.allow(clock, [] { vTaskDelay(1); }) || !service_.canTransmit()) return false;
#endif
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
                // Protect the C5 link across access units as well as within
                // an IDR. Never retry a fragment after a revoke or timeout.
                static_assert(pdMS_TO_TICKS(8) > 0, "RTP pacing requires a tick of 8 ms or less");
                const auto before = clock();
                const unsigned gap = !firstPacket && uint32_t(before - firstAt) < 96 ? 12 : 8;
                if (!firstPacket || (paced_ && uint32_t(before - lastPacket_) < gap))
                    vTaskDelay(pdMS_TO_TICKS(gap));
                const auto at = clock();
                if (firstPacket) {
                    firstAt = at;
                    firstPacket = false;
                } else if (uint32_t(at - firstAt) >= 240) {
                    if (mediaTimeouts_ != UINT32_MAX) ++mediaTimeouts_;
                    return false;
                }
                if (!registered(at) || !peerCurrent()) return false;
                if (!media_.write(bytes, n)) {
                    if (mediaRejected_ != UINT32_MAX) ++mediaRejected_;
                    return false;
                }
                lastPacket_ = clock();
                paced_ = true;
                if (mediaAccepted_ != UINT32_MAX) ++mediaAccepted_;
                return true;
#else
                return registered(clock()) && peerCurrent() && media_.write(bytes, n);
#endif
            });
        const auto completed = clock();
        lastTick_ = completed;
        if (!peerCurrent()) { stop(completed, false); return false; }
        if (!registered(completed)) expireDialog(completed);
        else if (!dialog_.mediaPort()) closeMedia();
        return result && streaming();
    }

private:
    bool peerCurrent() const { return !authorized_ || authorized_(context_); }
    bool active(uint32_t now, uint64_t generation, bool peerAllowed) {
        lastTick_ = now;
        service_.tick(now);
        if (!generation_) return false;
        const bool current = generation_ == generation && peerAllowed && peerCurrent();
        if (current && service_.available(p_.play.revision)) return true;
        stop(now, current);
        return false;
    }
    bool connect(Socket& socket, uint16_t port, Text peer, uint16_t destination) {
        char local[16]{}, remote[16]{};
        p_.play.localIp.copy(local, 15);
        peer.copy(remote, 15);
        return socket.open(local, port, remote, destination);
    }
    auto sender() {
        return [this](Text data) {
            if (!peerCurrent() || !sip_.write(data.data(), data.size())) return false;
            // Inspect only the outbound XML body. An inbound query, its SIP
            // ACK or a successful local send is not a platform synchronization.
            if (data.substr(0, 8) == "MESSAGE ") {
                const auto body = data.find("\r\n\r\n");
                if (body != Text::npos &&
                    data.find("<Response><CmdType>Catalog</CmdType>", body + 4) != Text::npos)
                    catalogSent_ = true;
            }
            return true;
        };
    }
    void closeMedia() {
        if (mediaOpen_) media_.stop();
        mediaOpen_ = false;
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
        paced_ = false;
#endif
    }
    void expireDialog(uint32_t now) {
        catalogSent_ = false;
        dialog_.stop(now);
        closeMedia();
    }
    void clearInput() {
        volatile char* ptr = input_;
        for (size_t i = 0; i < sizeof(input_); ++i) ptr[i] = 0;
    }

    Service& service_;
    const void* context_ = nullptr;
    bool (*authorized_)(const void*) = nullptr;
    const Profile p_;
#if FASTBEE_JC_V3_GB
    const JavaPeer java_;
#endif
    PlayDialog<Service> dialog_;
    Registrar registrar_;
    Digest digest_;
    Socket sip_, media_;
    char input_[Sip::MaxBytes + 1]{};
    uint64_t generation_ = 0;
    uint32_t lastTick_ = 0;
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
    bool paced_ = false;
    uint32_t lastPacket_ = 0, mediaAccepted_ = 0, mediaRejected_ = 0, mediaTimeouts_ = 0;
#endif
    bool mediaOpen_ = false, catalogSent_ = false;
};

}  // namespace FastBee::Camera::Gb
