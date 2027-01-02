#pragma once

#if FASTBEE_ENABLE_SCREEN_PANEL && FASTBEE_ENABLE_CAMERA

#include "camera/Slot.h"
#include "core/ScreenPanelManager.h"
#include <cstdio>

namespace FastBee::Screen {

// One nonblocking owner read per screen refresh (including all bar series).
// A failed read is not retried until the next refresh. Never retain a binding,
// event provenance, frame, or a previous observation across refreshes.
class CameraSources {
public:
    enum class Field : uint8_t { Active, Registered, Streaming, Detecting, Presence, Duration, Count };
    struct Source {
        const char* ref;
        const char* label;
        Field field;
        const char* unit; // null for status fields
    };
    inline static constexpr Source sources[] = {
        {"system.cameraActive", "摄像头通道活动", Field::Active, nullptr},
        {"system.cameraRegistered", "摄像头已注册", Field::Registered, nullptr},
        {"system.cameraStreaming", "摄像头上行会话", Field::Streaming, nullptr},
#if FASTBEE_ENABLE_CAMERA_PERSON
        {"system.cameraDetecting", "人员检测运行", Field::Detecting, nullptr},
        {"system.cameraPresence", "人员在场", Field::Presence, nullptr},
        {"system.cameraPresenceSeconds", "当前在场或离场时长", Field::Duration, "s"},
        {"system.cameraCount", "窗口内进入次数", Field::Count, "次"},
#endif
    };

    static const Source* find(std::string_view ref) {
        if (ref.substr(0, 13) != "system.camera") return nullptr;
        for (const auto& source : sources) if (ref == source.ref) return &source;
        return nullptr;
    }

    ScreenValueQuality read(const Source& source, uint64_t nowMs, uint32_t& value) {
        using Quality = ScreenValueQuality;
        if (!sampled_) {
            sampled_ = true;
            const auto* slot = Camera::compiledSlot();
            if (slot && !slot->owner->snapshot(status_)) quality_ = Quality::UNKNOWN;
            else if (slot && status_.eventRevision &&
                     (!status_.reason || (std::strcmp(status_.reason, "CAMERA_RESTART_REQUIRED") &&
                                          std::strcmp(status_.reason, "CAMERA_RELEASE_STUCK") &&
                                          std::strcmp(status_.reason, "CAMERA_DISABLE_NOT_SAVED") &&
                                          std::strcmp(status_.reason, "CAMERA_SETTINGS_UNAVAILABLE"))))
                quality_ = Quality::GOOD;
        }
        if (quality_ != Quality::GOOD) return quality_;
        const auto& s = status_;
        switch (source.field) {
            case Field::Active: value = s.active; break;
            case Field::Registered:
            case Field::Streaming:
                if (s.networkStale) return Quality::STALE;
                if (!s.networkGeneration || (s.streaming && !s.session)) return Quality::UNKNOWN;
                value = source.field == Field::Registered ? s.registered : s.streaming;
                break;
#if FASTBEE_ENABLE_CAMERA_PERSON
            case Field::Detecting: value = s.detecting; break;
            case Field::Presence:
            case Field::Duration:
            case Field::Count:
                if (!s.active || !s.detecting || s.presence < 0 || s.presence > 1) return Quality::UNKNOWN;
                if (nowMs >= s.presenceValidUntil) return Quality::STALE;
                if (source.field == Field::Count) {
                    // A confirmed zero has no running count window. A positive
                    // count must have a deadline; expired windows are not zero.
                    if ((s.count || s.countValidUntil) && nowMs >= s.countValidUntil) return Quality::STALE;
                    value = s.count;
                } else value = source.field == Field::Duration ? s.presenceSeconds : uint32_t(s.presence);
                break;
#else
            default: (void)nowMs; return Quality::UNKNOWN;
#endif
        }
        return Quality::GOOD;
    }

    template <class Snapshot>
    bool fill(std::string_view ref, Snapshot& target, uint64_t nowMs) {
        const auto* source = find(ref);
        if (!source) return false;
        uint32_t value = 0;
        target.quality = read(*source, nowMs, value);
        target.value[0] = 0;
        target.updatedMs = 0;
        if (source->unit && !target.unit[0]) std::snprintf(target.unit, sizeof(target.unit), "%s", source->unit);
        if (target.quality == ScreenValueQuality::GOOD) {
            std::snprintf(target.value, sizeof(target.value), "%lu", static_cast<unsigned long>(value));
            target.updatedMs = static_cast<uint32_t>(nowMs);
        }
        return true;
    }

private:
    Camera::ChannelStatus status_{};
    ScreenValueQuality quality_ = ScreenValueQuality::OFFLINE;
    bool sampled_ = false;
};

} // namespace FastBee::Screen
#endif
