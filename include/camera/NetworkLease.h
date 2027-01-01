#pragma once

#if FASTBEE_ENABLE_CAMERA || FASTBEE_JC_V3_GB
#include "gb/PlayOffer.h"
#include <atomic>
#include <cstdio>
#if (FASTBEE_HIWONDER_CAMERA_TRIAL || FASTBEE_JC_V3_GB) && defined(ESP_PLATFORM)
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#endif

namespace FastBee::Camera {

struct ChannelNetwork {
    uint64_t generation = 0;
    char localIp[16]{};
    bool authorized = false;
};

// Only the network manager publishes STA addresses. Link events can revoke
// a publication even while the manager is sampling the current interface.
// Address and mask use network byte order expressed as a big-endian number.
class NetworkLease {
public:
    uint32_t ticket() const { return epoch_.load(std::memory_order_acquire); }
    void revoke() {
        // Saturation permanently closes the lease until reboot.
        if (epoch_.fetch_add(1, std::memory_order_acq_rel) == UINT32_MAX)
            exhausted_.store(true, std::memory_order_release);
    }

    bool publish(uint32_t ticket, uint32_t address, uint32_t mask, uint64_t nowMs) {
        Guard guard(lock_);
        const uint32_t hosts = ~mask;
        // An obsolete callback cannot revoke a newer interface publication.
        if (!ticket || ticket != this->ticket() || exhausted_.load(std::memory_order_acquire)) return false;
        if (!guard.held || nowMs < sampled_ || !mask ||
            (hosts & (hosts + 1)) || hosts < 3 || !unicast(address) ||
            !(address & hosts) || (address & hosts) == hosts) {
            revoke();
            return false;
        }
        if (epochAtPublish_ != ticket || local_ != address || mask_ != mask || !fresh(nowMs)) {
            if (generation_ == UINT64_MAX) {
                exhausted_.store(true, std::memory_order_release);
                return false;
            }
            ++generation_;
        }
        local_ = address;
        mask_ = mask;
        sampled_ = nowMs;
        epochAtPublish_ = ticket;
        return ticket == this->ticket() && !exhausted_.load(std::memory_order_acquire);
    }

    // The two exact peer addresses originate in the validated, versioned
    // admin configuration. The SIP offer cannot authorize a third endpoint.
    ChannelNetwork read(const char* sip, const char* media, uint64_t nowMs) const {
        ChannelNetwork out;
#if FASTBEE_HIWONDER_CAMERA_TRIAL || (FASTBEE_JC_V3_GB && defined(ESP_PLATFORM))
        const auto server = parse(sip);
        const auto receiver = parse(media);
        uint32_t local, epoch;
        {
            Guard guard(lock_);
            // The supervisor can publish between the caller's clock sample
            // and this read. Check actual age, never grant extra lifetime.
            nowMs = uint64_t(esp_timer_get_time()) / 1000;
            if (!generation_ || !fresh(nowMs) || !allowed(server) || !allowed(receiver))
                return out;
            local = local_;
            epoch = epochAtPublish_;
            out.generation = generation_;
        }
#else
        Guard guard(lock_);
        if (!guard.held || !generation_ || !fresh(nowMs) || !allowed(parse(sip)) || !allowed(parse(media)))
            return out;
        const auto local = local_;
        const auto epoch = epochAtPublish_;
        out.generation = generation_;
#endif
        std::snprintf(out.localIp, sizeof(out.localIp), "%u.%u.%u.%u",
                      unsigned(local >> 24), unsigned((local >> 16) & 255),
                      unsigned((local >> 8) & 255), unsigned(local & 255));
#if FASTBEE_HIWONDER_CAMERA_TRIAL || (FASTBEE_JC_V3_GB && defined(ESP_PLATFORM))
        // Formatting can be preempted. Reject a replaced or expired lease
        // but allow a normal refresh of the same interface generation.
        Guard verify(lock_);
        if (generation_ != out.generation || !fresh(uint64_t(esp_timer_get_time()) / 1000)) return {};
#endif
        if (epoch != ticket() || exhausted_.load(std::memory_order_acquire)) return {};
        out.authorized = true;
        return out;
    }

private:
#if FASTBEE_HIWONDER_CAMERA_TRIAL || (FASTBEE_JC_V3_GB && defined(ESP_PLATFORM))
    // A busy reader must not revoke a healthy STA, and a concurrent
    // publication must not look like a link failure to the SIP dialog.
    // No allocation, strings, I/O or callback under the SMP critical section.
    mutable portMUX_TYPE lock_ = portMUX_INITIALIZER_UNLOCKED;
    struct Guard {
        portMUX_TYPE& mux;
        static constexpr bool held = true;
        explicit Guard(portMUX_TYPE& m) : mux(m) { portENTER_CRITICAL(&mux); }
        ~Guard() { portEXIT_CRITICAL(&mux); }
    };
#else
    mutable std::atomic_flag lock_ = ATOMIC_FLAG_INIT;
    struct Guard {
        std::atomic_flag& flag;
        bool held;
        explicit Guard(std::atomic_flag& f) : flag(f), held(!f.test_and_set(std::memory_order_acquire)) {}
        ~Guard() { if (held) flag.clear(std::memory_order_release); }
    };
#endif
    bool fresh(uint64_t now) const { return now >= sampled_ && now - sampled_ < 1500; }
    static bool unicast(uint32_t ip) {
        const unsigned first = ip >> 24;
        return first && first != 127 && first < 224 && (ip >> 16) != 0xa9fe;
    }
    static uint32_t parse(const char* text) {
        if (!text || !Gb::PlayOffer::ipv4(text)) return 0;
        uint32_t ip = 0, part = 0;
        for (; *text; ++text) {
            if (*text == '.') {
                ip = (ip << 8) | part;
                part = 0;
            } else part = part * 10 + (*text - '0');
        }
        return (ip << 8) | part;
    }
    bool allowed(uint32_t ip) const {
        return unicast(ip) && ip != local_ && ip != (local_ & mask_) && ip != (local_ | ~mask_);
    }
    std::atomic<uint32_t> epoch_{1};
    std::atomic<bool> exhausted_{false};
    uint32_t epochAtPublish_ = 0, local_ = 0, mask_ = 0;
    uint64_t generation_ = 0, sampled_ = 0;
};

inline NetworkLease& networkLease() {
    static NetworkLease lease;
    return lease;
}

}  // namespace FastBee::Camera
#endif
