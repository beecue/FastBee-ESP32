#pragma once

#include "core/ChipConfig.h"
#if FASTBEE_ENABLE_CAMERA || CHIP_IS_ESP32P4
#include <nvs.h>

namespace FastBee::Camera {

inline constexpr char SettingsNamespace[] = "fb_camera";
inline constexpr char ChannelKey[] = "channel";

// Factory reset also runs on P4 firmware with the camera compiled out. The
// record may be damaged or from a newer schema. Never deserialize it here.
// Caller holds ConfigTransaction and has retired any live camera owner.
inline bool eraseChannelForFactoryReset() {
    nvs_handle_t handle{};
    const auto existing = nvs_open(SettingsNamespace, NVS_READONLY, &handle);
    if (existing == ESP_ERR_NVS_NOT_FOUND) return true;
    if (existing != ESP_OK) return false;
    nvs_close(handle);
    if (nvs_open(SettingsNamespace, NVS_READWRITE, &handle) != ESP_OK) return false;
    const auto erased = nvs_erase_key(handle, ChannelKey);
    const bool committed = erased == ESP_ERR_NVS_NOT_FOUND ||
                           (erased == ESP_OK && nvs_commit(handle) == ESP_OK);
    nvs_close(handle);
    if (!committed) return false;
    const auto reopened = nvs_open(SettingsNamespace, NVS_READONLY, &handle);
    if (reopened == ESP_ERR_NVS_NOT_FOUND) return true;
    if (reopened != ESP_OK) return false;
    size_t size = 0;
    const auto readback = nvs_get_blob(handle, ChannelKey, nullptr, &size);
    nvs_close(handle);
    return readback == ESP_ERR_NVS_NOT_FOUND;
}

}  // namespace FastBee::Camera
#endif

#if FASTBEE_ENABLE_CAMERA || FASTBEE_JC_V3_GB
#include "camera/ChannelSettings.h"
#include <memory>
#include <new>

namespace FastBee::Camera {

// The application already persists network identity in NVS. Use one private
// value so an interrupted update cannot mix a new authority with an old
// password. No file download, config migration or factory JSON contains it.
// This does not imply NVS encryption is enabled on the target.
class CameraSettingsStore {
public:
    CameraSettingsStore() = default;
    CameraSettingsStore(const CameraSettingsStore&) = delete;
    CameraSettingsStore& operator=(const CameraSettingsStore&) = delete;
    ~CameraSettingsStore() {
        if (buffer_) {
            volatile char* p = buffer_.get();
            for (size_t i = 0; i < ChannelSettings::MaxBytes; ++i) p[i] = 0;
        }
        if (opened_) nvs_close(handle_);
    }

    // Caller holds ConfigTransaction throughout read, revision check and write.
    bool load(ChannelSettings& settings, bool write) {
        if (opened_) return false;
        const auto rc = nvs_open(SettingsNamespace, write ? NVS_READWRITE : NVS_READONLY, &handle_);
        if (rc == ESP_ERR_NVS_NOT_FOUND && !write) return true;
        if (rc != ESP_OK) return false;
        opened_ = true;
        buffer_.reset(new (std::nothrow) char[ChannelSettings::MaxBytes]);
        if (!buffer_) return false;
        size_t length = ChannelSettings::MaxBytes;
        const auto read = nvs_get_blob(handle_, ChannelKey, buffer_.get(), &length);
        if (read == ESP_ERR_NVS_NOT_FOUND) return true;
        if (read != ESP_OK || !length) return false;
        JsonDocument doc;
        return !deserializeJson(doc, buffer_.get(), length) && !doc.overflowed() &&
               settings.restore(doc.as<JsonObjectConst>());
    }

    enum class Commit { Failed, Unconfirmed, Verified };

    Commit save(const ChannelSettings& draft) {
        JsonDocument doc;
        if (!opened_ || !buffer_ || !draft.store(doc)) return Commit::Failed;
        const size_t expected = measureJson(doc);
        if (!expected || serializeJson(doc, buffer_.get(), ChannelSettings::MaxBytes) != expected ||
            nvs_set_blob(handle_, ChannelKey, buffer_.get(), expected) != ESP_OK) return Commit::Failed;
        if (nvs_commit(handle_) != ESP_OK) return Commit::Unconfirmed;
        size_t length = ChannelSettings::MaxBytes;
        std::memset(buffer_.get(), 0, length);
        JsonDocument readback;
        if (nvs_get_blob(handle_, ChannelKey, buffer_.get(), &length) != ESP_OK || length != expected ||
            deserializeJson(readback, buffer_.get(), length) || readback.overflowed() ||
            readback.as<JsonVariantConst>() != doc.as<JsonVariantConst>()) return Commit::Unconfirmed;
        return Commit::Verified;
    }

private:
    nvs_handle_t handle_{};
    bool opened_ = false;
    std::unique_ptr<char[]> buffer_;
};

}  // namespace FastBee::Camera
#endif
