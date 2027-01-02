#pragma once

#include "protocols/VoiceDeviceClient.h"
#include <esp_mac.h>
#include <nvs.h>
#include <cstring>

namespace FastBee {

// One NVS value, excluded from configuration exports and browser access.
// Never forward a binding restored onto a different board or cloud build.
// Access is serialized by AudioService. Copies live only on the stack.
class VoiceBindingStore {
    static constexpr const char* kNamespace = "fb-voice";
    static constexpr const char* kKey = "binding-v1";
#if FASTBEE_JC_V3_APP
    // The private NVS belongs to the P4. Its identity must also be available
    // on a cold start before the hosted C6 has a network interface.
    static constexpr auto kBoardMac = ESP_MAC_EFUSE_FACTORY;
#else
    static constexpr auto kBoardMac = ESP_MAC_WIFI_STA;
#endif
    struct Record {
        char host[sizeof(kVoiceHost)];
        uint8_t mac[6];
        char secret[65];
    } record_{};

public:
    VoiceBindingStore() = default;
    VoiceBindingStore(const VoiceBindingStore&) = delete;
    VoiceBindingStore& operator=(const VoiceBindingStore&) = delete;
    ~VoiceBindingStore() {
        for (volatile char& byte : record_.secret) byte = 0;
    }

    char (&credential())[65] { return record_.secret; }

    bool load() {
        nvs_handle_t handle;
        if (nvs_open(kNamespace, NVS_READONLY, &handle) != ESP_OK) return false;
        size_t size = sizeof(record_);
        const auto err = nvs_get_blob(handle, kKey, &record_, &size);
        nvs_close(handle);
        uint8_t mac[6];
        return err == ESP_OK && size == sizeof(record_) && kVoiceHost[0] &&
               !memcmp(record_.host, kVoiceHost, sizeof(kVoiceHost)) &&
               esp_read_mac(mac, kBoardMac) == ESP_OK && !memcmp(mac, record_.mac, sizeof(mac)) &&
               !record_.secret[64] && strspn(record_.secret, "0123456789abcdef") == 64;
    }

    bool save() {
        if (!kVoiceHost[0] || record_.secret[64] || strspn(record_.secret, "0123456789abcdef") != 64 ||
            esp_read_mac(record_.mac, kBoardMac) != ESP_OK) return false;
        memcpy(record_.host, kVoiceHost, sizeof(kVoiceHost));
        nvs_handle_t handle;
        if (nvs_open(kNamespace, NVS_READWRITE, &handle) != ESP_OK) return false;
        const bool saved = nvs_set_blob(handle, kKey, &record_, sizeof(record_)) == ESP_OK &&
                           nvs_commit(handle) == ESP_OK;
        nvs_close(handle);
        VoiceBindingStore check;
        return saved && check.load() && !memcmp(&check.record_, &record_, sizeof(record_));
    }

    static bool forget() {
        nvs_handle_t handle;
        const auto opened = nvs_open(kNamespace, NVS_READONLY, &handle);
        if (opened == ESP_ERR_NVS_NOT_FOUND) return true;
        if (opened != ESP_OK) return false;
        nvs_close(handle);
        if (nvs_open(kNamespace, NVS_READWRITE, &handle) != ESP_OK) return false;
        const auto err = nvs_erase_key(handle, kKey);
        const bool erased = err == ESP_ERR_NVS_NOT_FOUND || (err == ESP_OK && nvs_commit(handle) == ESP_OK);
        size_t length = 0;
        const bool absent = nvs_get_blob(handle, kKey, nullptr, &length) == ESP_ERR_NVS_NOT_FOUND;
        nvs_close(handle);
        return erased && absent;
    }
};

} // namespace FastBee
