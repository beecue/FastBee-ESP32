#pragma once

#if FASTBEE_ENABLE_CAMERA
#include "core/BoardProfile.h"
#include "core/UartEventOrigin.h"
#include "camera/Events.h"
#include "camera/LocalPreview.h"
#include <cstring>
#include <string_view>
#if FASTBEE_HIWONDER_CAMERA_TRIAL && FASTBEE_ENABLE_CAMERA_PERSON && defined(ESP_PLATFORM)
#include <memory>
#include "camera/ChannelSettings.h"
#endif

namespace FastBee::Camera {

// Nonblocking hooks into the existing peripheral owner. Attach only publishes a
// binding. Detach must reject while capture/encoder resources are still held.
// An owner must not enter the peripheral manager recursively from these hooks.
struct ChannelStatus {
    bool active = false, registered = false, streaming = false, detecting = false;
    bool catalogSent = false, firstFrameSent = false;
    uint32_t dropped = 0, count = 0;
#if FASTBEE_HIWONDER_CAMERA_TRIAL
    uint32_t maxSupervisorMs = 0, workerStarts = 0;
    uint32_t cameraStackFree = 0, cameraDmaBlock = 0;
    uint32_t samplesValid = 0, lastInferenceUs = 0, modelStarts = 0;
    uint32_t inferenceStackFree = 0, inferenceSampleAgeMs = UINT32_MAX;
    uint8_t inferencePending = 0;
    const char* videoReason = nullptr;
    const char* personReason = nullptr;
#endif
    int8_t presence = -1; // -1 unknown, 0 confirmed empty, 1 confirmed occupied
    uint32_t presenceSeconds = 0;
    uint64_t presenceValidUntil = 0; // monotonic milliseconds
    uint64_t countValidUntil = 0;
    uint64_t remaining = 0, session = 0;
    uint64_t networkGeneration = 0;
    bool networkStale = false;
    const char* reason = nullptr; // static diagnostic code, never a SIP message
    uint32_t eventRevision = 0;
    uint32_t eventCount = 0; // event-bearing polls since the current binding was observed
    uint8_t eventMask = 0;   // last nonempty event set, for diagnostics only
    uint8_t events = 0; // one owner cycle only, never replay missed observations
    uint8_t publishSource = 0; // one-based Event, zero if there is no current MQTT result
    bool published = false; // local MQTT client return value only
};

struct SlotOwner {
    virtual void boot() {}
    virtual bool needsSta() const { return true; }
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
    virtual bool canPreview() const { return false; }
#endif
    virtual void supervise(bool, bool) {}
    // A requested disable must take effect even if persistence rolls back.
    // Only a successful explicit camera save can clear the temporary hold.
    virtual void holdForDisable(bool) {}
    virtual void featureSaved(bool) {}
    virtual bool disableComplete() const { return false; }
    virtual bool releaseStuck() const { return false; }
    virtual bool supportsConcurrent() const { return false; }
#if FASTBEE_HIWONDER_CAMERA_TRIAL && FASTBEE_ENABLE_CAMERA_PERSON && defined(ESP_PLATFORM)
    virtual bool canStage(const ChannelSettings&, const ChannelSettings&) const { return false; }
    virtual void stageVerified(std::unique_ptr<ChannelSettings>) {}
    virtual uint32_t appliedRevision() const { return 0; }
#endif
    virtual bool shutdown() { return true; }
    virtual bool eventBound(std::string_view) const { return false; }
    virtual bool eventCurrent(const UartEventOrigin&, std::string_view = {}) const { return false; }
    virtual void recordPublish(const UartEventOrigin&, bool) {}
    virtual bool snapshot(ChannelStatus&) const { return false; }
    // For the status page only. Never authorize an event or a stop from this.
    virtual bool diagnostics(ChannelStatus& status, uint32_t& ageMs) const {
        ageMs = 0;
        return snapshot(status);
    }
    virtual bool requestStop(uint64_t) { return false; }
    // The configuration transaction excludes other writers, but not the
    // camera worker. Freeze new sessions before the first NVS operation.
    virtual bool beginSettingsWrite() { return false; }
    virtual void finishSettingsWrite(bool) {}
    virtual bool attach(const char* peripheralId) = 0;
    virtual bool detach(const char* peripheralId) = 0;
    virtual bool canRemove(const char* peripheralId) const = 0;
protected:
    ~SlotOwner() = default;
};

// First profile: one fixed slot, dedicated pins only. Every listed GPIO is
// reserved by the board even with no configured instance. Never infer a bus.
struct Slot {
    static constexpr size_t IdBytes = 64;
    static constexpr size_t MaxPins = 24;
    struct Pin { uint8_t gpio; uint16_t capabilities; };
    const char* id;  // "<board key>/<slot key>"
    const Pin* pins;
    size_t count;
    bool verified;
    SlotOwner* owner;

    bool owns(uint8_t gpio) const {
        for (size_t i = 0; pins && i < count && i < MaxPins; ++i)
            if (pins[i].gpio == gpio) return true;
        return false;
    }

    bool valid(const BoardProfile& board) const {
        if (!verified || !owner || !id || !board.key || !*board.key || count > MaxPins ||
            (count && !pins)) return false;
        const std::string_view name(id), key(board.key);
        if (name.size() >= IdBytes || name.size() <= key.size() + 1 ||
            name.substr(0, key.size()) != key || name[key.size()] != '/' ||
            name.substr(key.size() + 1).find_first_not_of(
                "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_-.") != name.npos) return false;
        for (size_t i = 0; i < count; ++i) {
            const auto& entry = pins[i];
            const auto* pin = findBoardPin(board, entry.gpio);
            if (!pin || pin->policy != PinPolicy::HARD_FORBIDDEN || pin->risks ||
                !(entry.capabilities & (PIN_CAP_INPUT | PIN_CAP_OUTPUT)) ||
                !boardPinHasCapabilities(*pin, entry.capabilities)) return false;
            for (size_t j = 0; j < i; ++j) if (pins[j].gpio == entry.gpio) return false;
        }
        return true;
    }

    bool matches(const char (&value)[IdBytes]) const {
        return std::memchr(value, 0, IdBytes) && std::strcmp(value, id) == 0;
    }
};

inline const Slot* slotFor(const BoardProfile& board) {
    return board.camera && board.camera->valid(board) ? board.camera : nullptr;
}

inline const Slot* compiledSlot() { return slotFor(getCompiledBoardProfile()); }

inline bool eventMatches(const SlotOwner& owner, std::string_view id, const UartEventOrigin& origin) {
    std::string_view peripheral;
    Event event;
    return parseEvent(id, peripheral, event) && eventSupported(event) &&
           origin.cameraSource == static_cast<unsigned>(event) + 1 &&
           owner.eventCurrent(origin, peripheral);
}

}  // namespace FastBee::Camera
#endif
