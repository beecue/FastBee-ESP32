#pragma once

#if FASTBEE_ENABLE_CAMERA
#include "camera/gb/Endpoint.h"
#include "camera/NetworkLease.h"
#include "camera/ChannelSettings.h"
#include "camera/Slot.h"
#include "core/CameraService.h"
#include <memory>
#include <new>

namespace FastBee::Camera {

// Serialized by CameraSlotOwner. The settings storage has a stable address.
// Context owns network snapshots, rule references, resource measurements,
// frame pacing (monotonic 90 kHz PTS) and optional post-capture event delivery.
// Its calls must be bounded and must not acquire the peripheral manager lock.
template<class Service, class Context, class Crypto, class Socket = Gb::Udp>
class CameraChannel {
    using Terminal = Gb::Endpoint<Service, Socket>;
public:
    CameraChannel(Service& service, Context& context, Crypto& crypto, const ChannelSettings& settings)
        : service_(service), context_(context), crypto_(crypto), settings_(settings) {}
    ~CameraChannel() { close(context_.clock()); }
    CameraChannel(const CameraChannel&) = delete;
    CameraChannel& operator=(const CameraChannel&) = delete;

    bool canRemove(const char* id) const {
        return id && *id && context_.current(settings_.revision) &&
               std::strcmp(id, settings_.config.peripheralId) != 0 && context_.canRemove(id);
    }

    bool eventConfigCurrent(uint32_t revision) const {
        return revision && revision == settings_.revision && context_.current(revision);
    }

    void close(uint32_t now) {
        if (endpoint_) {
            endpoint_->stop(now, sameNetwork(context_.snapshot()));
            endpoint_.reset();
            service_.signalling(false);
        }
        sentFor_ = 0;
    }

#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
    // Called by the owner before publishing the replacement settings. The
    // endpoint borrows old profile strings through the final unregister.
    void reconfigure(uint32_t now, bool videoChanged, bool personChanged) {
        if (videoChanged) {
            close(now);
            failures_ = 0;
        }
#if FASTBEE_ENABLE_CAMERA_PERSON
        if (personChanged) {
            service_.disarm(now);
            armedOnce_ = false;
        }
#else
        (void)personChanged;
#endif
    }
#endif

    // The worker has already returned the endpoint and all driver resources.
    void endWorker() {
        failures_ = 0;
#if FASTBEE_ENABLE_CAMERA_PERSON
        armedOnce_ = false;
#endif
    }

    ChannelStatus poll(const char* id, uint64_t binding, uint32_t now) {
        ChannelStatus out;
        const auto& cfg = settings_.config;
        if (!settings_.revision || !context_.current(settings_.revision) || !id ||
            std::strcmp(cfg.peripheralId, id) || cfg.validate(FASTBEE_ENABLE_CAMERA_PERSON) ||
            !service_.available(binding)) {
            close(now);
            service_.disable(now);
            out.reason = "CAMERA_CONFIG_UNAVAILABLE";
            return out;
        }
        if (binding_ != binding) {
            close(now);
            endWorker();
            binding_ = binding;
        }
#if FASTBEE_ENABLE_CAMERA_PERSON
        if (cfg.person && !service_.detecting()) {
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
            if (!service_.retiringDetector() && (!armedOnce_ || now - armAt_ >= 30000)) {
#else
            if (!armedOnce_ || now - armAt_ >= 30000) {
#endif
                armAt_ = now;
                armedOnce_ = true;
                service_.arm(binding, now);
            }
#if !(FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM))
            if (!service_.detecting()) out.reason = "CAMERA_PERSON_UNAVAILABLE";
#endif
        }
#endif
        if (cfg.video && settings_.password[0] && !out.reason) {
            out.reason = signal(now);
        } else {
            close(now);
            if (cfg.video && !settings_.password[0]) out.reason = "CAMERA_CREDENTIAL_UNAVAILABLE";
        }
        uint64_t pts = 0;
        bool live = endpoint_ && endpoint_->streaming();
        bool frames = live || service_.detecting();
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
        // A configured account is not an active stream. All consumers use
        // one due frame, including while registering or waiting for ACK.
        const bool preview = localPreview().wanted();
        frames |= preview;
#endif
        if (frames && context_.frameDue(pts)) {
            auto clock = [this] { return context_.clock(); };
            if (live) {
                // Recheck after polling. A network or policy change between
                // ACK and frame acquisition must not send on the old socket.
                if (!sameNetwork(context_.snapshot()) || !context_.current(settings_.revision) ||
                    !admitted(true)) {
                    close(now);
                    out.reason = "CAMERA_STREAM_SUSPENDED";
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
                    live = false;
#endif
                } else if (endpoint_->pump(generation_, true, pts, clock)) {
                    sentFor_ = endpoint_->session();
                } else {
                    if (dropped_ != UINT32_MAX) ++dropped_;
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
                    if (!endpoint_->streaming()) out.reason = "CAMERA_STREAM_SUSPENDED";
#endif
                }
            }
            if (!live) {
                service_.pump(binding, 0, pts, clock, [](const uint8_t*, size_t) { return false; });
            }
        }
        out.detecting = service_.detecting();
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
        out.videoReason = out.reason;
        out.reason = nullptr;
#endif
#if FASTBEE_ENABLE_CAMERA_PERSON
        if (out.detecting)
            out.events = context_.person(binding, out) & 0x1f;
#endif
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
        out.personReason = service_.retiringDetector() ? "CAMERA_PERSON_CLEANUP" :
            cfg.person && !out.detecting ? "CAMERA_PERSON_UNAVAILABLE" : out.reason;
        out.reason = out.videoReason;
#endif
        const auto completed = context_.clock();
        if (endpoint_ && (!endpoint_->running() || !sameNetwork(context_.snapshot()))) {
            close(completed);
            out.reason = "CAMERA_NETWORK_CHANGED";
        }
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
        if (service_.retiringEncoder()) out.reason = "CAMERA_ENCODER_CLEANUP";
        out.videoReason = out.reason;
        if (!out.reason) out.reason = out.personReason;
#endif
        out.eventRevision = settings_.revision;
        out.events |= service_.takeHealthEvents() & 0xe0;
        out.active = endpoint_ || out.detecting;
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
        out.active |= preview;
#endif
        out.dropped = dropped_;
        if (endpoint_) {
            out.networkGeneration = generation_;
            out.registered = endpoint_->registered(completed);
            out.catalogSent = endpoint_->catalogSent();
            out.session = endpoint_->session();
            out.streaming = out.session != 0;
            out.firstFrameSent = out.streaming && sentFor_ == out.session;
        }
        return out;
    }

private:
    // admit must check the measured board floor, contiguous allocation,
    // internal RAM/TLS reserves, PSRAM and worker stack both before and after.
    bool admitted(bool allocated) const {
        const auto r = context_.resources();
        return MemoryBudget::hasWebStreamingHeadroom(r.internal, r.largest) &&
               context_.admit(sizeof(Terminal), allocated);
    }

    static bool usable(const ChannelNetwork& n) {
        return n.authorized && n.generation && std::memchr(n.localIp, 0, sizeof(n.localIp)) &&
               Gb::PlayOffer::ipv4(n.localIp);
    }
    bool sameNetwork(const ChannelNetwork& n) const {
        return usable(n) && n.generation == generation_ && !std::strcmp(n.localIp, ip_);
    }

    const char* failed(uint32_t now, const char* reason) {
        close(now);
        lastAttempt_ = now;
        if (failures_ < MaxAttempts) ++failures_;
        return reason;
    }

    const char* signal(uint32_t now) {
        const auto net = context_.snapshot();
        if (!usable(net) || net.generation < generation_) {
            close(now);
            return "CAMERA_NETWORK_UNAVAILABLE";
        }
        if (net.generation != generation_) {
            close(now);
            generation_ = net.generation;
            std::memcpy(ip_, net.localIp, sizeof(ip_));
            failures_ = 0;
        } else if (!sameNetwork(net)) {
            close(now);
            return "CAMERA_NETWORK_CHANGED";
        }
        const auto& cfg = settings_.config;
        uint32_t entropy = 0;
        if (!endpoint_) {
            if (failures_ >= MaxAttempts) return "CAMERA_RETRY_LIMIT";
            if (failures_ && now - lastAttempt_ < (1000U << (failures_ - 1)))
                return "CAMERA_RETRY_WAIT";
            typename Terminal::Profile profile{};
            if (!cfg.profile(ip_, binding_, profile)) return "CAMERA_PROFILE_INVALID";
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
            // A denied preflight did not allocate a socket or start a SIP
            // attempt. Preserve backoff and every actual failure on this lease.
            if (!admitted(false)) return "CAMERA_MEMORY";
#else
            if (!admitted(false)) return failed(now, "CAMERA_MEMORY");
#endif
            if (!random(entropy)) return failed(now, "CAMERA_ENTROPY");
            endpoint_.reset(new (std::nothrow) Terminal(service_, profile));
            if (!endpoint_ || !admitted(true)) return failed(now, "CAMERA_MEMORY");
            endpoint_->watchPeer(this, [](const void* context) {
                const auto& self = *static_cast<const CameraChannel*>(context);
                return self.context_.current(self.settings_.revision) && self.sameNetwork(self.context_.snapshot());
            });
            if (!endpoint_->start(now, generation_, cfg.lease, cfg.heartbeat, entropy))
                return failed(now, "CAMERA_SOCKET");
            service_.signalling(true);
            lastRegistered_ = now;
        }
        if (!admitted(true)) return failed(now, "CAMERA_MEMORY");
        if (!random(entropy)) return failed(now, "CAMERA_ENTROPY");
        if (!sameNetwork(context_.snapshot())) return failed(now, "CAMERA_NETWORK_CHANGED");
        endpoint_->poll(now, generation_, true, settings_.password, entropy, crypto_);
        if (!endpoint_->running()) return failed(context_.clock(), "CAMERA_NETWORK_CHANGED");
        if (endpoint_->registered(now)) {
            lastRegistered_ = now;
            failures_ = 0;
        } else if (now - lastRegistered_ >= 180000) {
            // The registrar already has its own seven-attempt bound. Never
            // recreate it in a loop after sustained authentication failure.
            failures_ = MaxAttempts;
            return failed(now, "CAMERA_REGISTRATION_TIMEOUT");
        }
        return nullptr;
    }

    bool random(uint32_t& value) {
        return crypto_.random(reinterpret_cast<unsigned char*>(&value), sizeof(value)) && value;
    }

    static constexpr unsigned MaxAttempts = 5;
    Service& service_;
    Context& context_;
    Crypto& crypto_;
    const ChannelSettings& settings_;
    char ip_[16]{};
    uint64_t binding_ = 0, generation_ = 0, sentFor_ = 0;
    uint32_t lastRegistered_ = 0, lastAttempt_ = 0, dropped_ = 0;
    unsigned failures_ = 0;
#if FASTBEE_ENABLE_CAMERA_PERSON
    uint32_t armAt_ = 0;
    bool armedOnce_ = false;
#endif
    std::unique_ptr<Terminal> endpoint_;
};

}  // namespace FastBee::Camera
#endif
