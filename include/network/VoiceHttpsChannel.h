#pragma once

#if FASTBEE_ENABLE_VOICE_CHAT && defined(ARDUINO_ARCH_ESP32)
#include "protocols/VoiceDeviceClient.h"
#include "core/MemoryBudget.h"
#include "network/TlsMemory.h"
#include <WiFiClientSecure.h>
#if FASTBEE_JC_V3_APP
#include <WiFi.h>
#endif
#include <mbedtls/sha256.h>
#include <esp_mac.h>
#include <esp_random.h>

extern const uint8_t x509_crt_bundle_start[] asm("_binary_x509_crt_bundle_start");
extern const uint8_t x509_crt_bundle_end[] asm("_binary_x509_crt_bundle_end");

namespace FastBee {

// Server trust and device identity are firmware-owned. No browser-provided
// host, certificate or identity is accepted.
class VoiceHttpsChannel final : public VoiceChannel {
public:
    VoiceHttpsChannel() = default;
    VoiceHttpsChannel(const VoiceHttpsChannel&) = delete;
    VoiceHttpsChannel& operator=(const VoiceHttpsChannel&) = delete;
    ~VoiceHttpsChannel() override { close(); }

    bool provisioned() const override {
        return kVoiceHost[0] && x509_crt_bundle_end - x509_crt_bundle_start > 0;
    }
    bool pairingMaterial(uint8_t nonce[32], uint8_t mac[6]) override {
#if FASTBEE_JC_V3_APP
        // The P4 has no on-chip Wi-Fi interface. Match /api/device/info
        // exactly, using only the hosted C6 station for the enterprise proof.
        if (!provisioned() || WiFi.status() != WL_CONNECTED || !WiFi.macAddress(mac)) return false;
#else
        if (!provisioned() || esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK) return false;
#endif
        esp_fill_random(nonce, 32);
        return true;
    }
    bool connect() override {
        if (!provisioned()) return false;
        // This protocol never pipelines. Pending bytes belong to an old
        // response and must not be treated as admission for a fresh press.
        if (connected_ && tls_.available() == 0 && tls_.connected()) return true;
        close();
        if (!TlsMemory::usesPsram() || MemoryBudget::dram8Free() < MemoryBudget::MQTTS_READY_DRAM_FREE ||
            MemoryBudget::dram8Largest() < MemoryBudget::MQTTS_READY_LARGEST_BLOCK) return false;
        tls_.setCACertBundle(x509_crt_bundle_start,
                            static_cast<size_t>(x509_crt_bundle_end - x509_crt_bundle_start));
        tls_.setHandshakeTimeout(2);
        tls_.setConnectionTimeout(2000);
        connected_ = tls_.connect(kVoiceHost, 443, 2000) == 1;
        if (!connected_) close();
        return connected_;
    }
    size_t write(const uint8_t* data, size_t length) override {
        return connected_ ? tls_.write(data, length) : 0;
    }
    int read(uint8_t* data, size_t length) override {
        if (!connected_) return 0;
        const int pending = tls_.available();
        if (pending > 0) return tls_.read(data, static_cast<size_t>(pending) < length ? pending : length);
        if (pending < 0 || !tls_.connected()) return 0;
        delay(1);
        return -1;
    }
    void close() override {
        tls_.stop();
        connected_ = false;
    }
    bool sha256(const uint8_t* data, size_t length, uint8_t out[32]) override {
        return mbedtls_sha256(data, length, out, 0) == 0;
    }
private:
    WiFiClientSecure tls_;
    bool connected_ = false;
};

} // namespace FastBee
#endif
