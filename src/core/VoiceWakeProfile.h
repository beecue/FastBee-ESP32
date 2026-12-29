#pragma once

#include "VoiceWakeMatcher.h"
#include <cstddef>
#include <nvs.h>

namespace FastBee {

// The label is a reminder, not a speech model. The three examples are
// enrolled through separate physical local-only recording gestures.
struct AudioService::WakeProfile {
    static constexpr uint32_t LearnMs = 180000;
    static constexpr uint32_t PageLeaseMs = 2500;
    static constexpr const char* Key = "wake-v1";
    char word[19]{};
    uint8_t count = 0;
    VoiceWakeMatcher::Sample samples[3]{};
    // Appended so the exact previous record can load with consent off.
    uint16_t consent = 0;
    bool handsFree() const { return consent == 0x4846; }
    void setHandsFree(bool enabled) { consent = enabled ? 0x4846 : 0; }

    static bool validLabel(const char* name) {
        if (!name) return false;
        const size_t len = strlen(name);
        if (len < 9 || len > 18 || len % 3) return false;
        const auto* s = reinterpret_cast<const uint8_t*>(name);
        for (size_t i = 0; i < len; i += 3) {
            if (s[i] < 0xe4 || s[i] > 0xe9 || (s[i] == 0xe4 && s[i+1] < 0xb8) ||
                (s[i+1] & 0xc0) != 0x80 || (s[i+2] & 0xc0) != 0x80) return false;
        }
        return true;
    }

    static WakeProfile* allocate() {
        constexpr unsigned caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
        if (heap_caps_get_free_size(caps) < sizeof(WakeProfile) + 65536 ||
            heap_caps_get_largest_free_block(caps) < sizeof(WakeProfile)) return nullptr;
        void* storage = heap_caps_malloc(sizeof(WakeProfile), caps);
        return storage ? new (storage) WakeProfile{} : nullptr;
    }
    void destroy() {
        auto* p = reinterpret_cast<volatile uint8_t*>(this);
        for (size_t i = 0; i < sizeof(*this); ++i) p[i] = 0;
        heap_caps_free(this);
    }
    static WakeProfile* load(bool& failed) {
        nvs_handle_t handle;
        const auto rc = nvs_open("fb-voice", NVS_READONLY, &handle);
        failed = rc != ESP_OK && rc != ESP_ERR_NVS_NOT_FOUND;
        if (rc != ESP_OK) return nullptr;
        size_t size = 0;
        const auto result = nvs_get_blob(handle, Key, nullptr, &size);
        const size_t expected = size;
        auto* profile = result == ESP_OK && (size == sizeof(WakeProfile) ||
                        size == offsetof(WakeProfile, consent)) ? allocate() : nullptr;
        bool ok = profile && nvs_get_blob(handle, Key, profile, &size) == ESP_OK && size == expected &&
                  (profile->consent == 0 || profile->handsFree()) && profile->count == 3 && !profile->word[18] &&
                  validLabel(profile->word);
        nvs_close(handle);
        if (ok) for (auto& sample : profile->samples) ok &= VoiceWakeMatcher::valid(sample);
        if (ok) {
            // Keep legacy enrollment but never restore microphone consent
            // from a saved template. Each activation is local and volatile.
            profile->setHandsFree(false);
            return profile;
        }
        if (profile) profile->destroy();
        failed = result != ESP_ERR_NVS_NOT_FOUND;
        return nullptr;
    }
    static bool erase() {
        nvs_handle_t handle;
        const auto rc = nvs_open("fb-voice", NVS_READWRITE, &handle);
        if (rc != ESP_OK) return false;
        const auto result = nvs_erase_key(handle, Key);
        size_t size = 0;
        const bool ok = result == ESP_ERR_NVS_NOT_FOUND ||
                        (result == ESP_OK && nvs_commit(handle) == ESP_OK &&
                         nvs_get_blob(handle, Key, nullptr, &size) == ESP_ERR_NVS_NOT_FOUND);
        nvs_close(handle);
        return ok;
    }
    bool save() const {
        nvs_handle_t handle;
        if (handsFree() || count != 3 || !validLabel(word)) return false;
        for (const auto& sample : samples) if (!VoiceWakeMatcher::valid(sample)) return false;
        auto* check = allocate();
        if (!check) return false;
        bool ok = false;
        if (nvs_open("fb-voice", NVS_READWRITE, &handle) == ESP_OK) {
            if (nvs_set_blob(handle, Key, this, sizeof(*this)) == ESP_OK) {
                size_t size = sizeof(*check);
                ok = nvs_commit(handle) == ESP_OK &&
                     nvs_get_blob(handle, Key, check, &size) == ESP_OK &&
                     size == sizeof(*check) && !memcmp(check, this, sizeof(*this));
                if (!ok) erase(); // A profile that failed verification must not arm after reboot.
            }
            nvs_close(handle);
        }
        check->destroy();
        return ok;
    }
};

} // namespace FastBee
