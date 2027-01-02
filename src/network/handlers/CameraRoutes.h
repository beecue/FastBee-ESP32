#pragma once

#if FASTBEE_ENABLE_CAMERA
#include "core/CameraSettingsStore.h"
#include "core/MemoryBudget.h"
#include "core/PeripheralManager.h"
#include "core/RuntimeFeatureManager.h"
#include "core/AsyncExecTypes.h"
#include "systems/ConfigTransaction.h"
#include "camera/Slot.h"
#if FASTBEE_ENABLE_PERIPH_EXEC
#include "core/PeriphExecManager.h"
#include "core/PeriphExecConfigValidation.h"
#endif
#if FASTBEE_ENABLE_MQTT
#include "protocols/ProtocolManager.h"
#endif
#include <charconv>

namespace FastBee::Camera {

// No hardware access in a route. Status comes from the serialized owner's
// snapshot. A stop request carries the exact live session, never a wildcard.
inline void channelRequest(WebHandlerContext& ctx, AsyncWebServerRequest* request,
                           const char* action, JsonObjectConst body = {}) {
    auto fail = [&](int status, const char* code) { ctx.sendError(request, status, code); };
    const auto* slot = compiledSlot();
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
    if (!strcmp(action, "preview")) {
        // The board serves HTTP directly. Frame requests require the exact
        // browser origin, including the port, even for mDNS access.
        const auto& host = request->header("Host");
        if (host.isEmpty() || request->header("Origin") != "http://" + host)
            return fail(403, "CAMERA_ORIGIN");
        if (body.size() != 1 || !body["view"].is<bool>() || !body["view"].as<bool>())
            return fail(400, "CAMERA_BODY_INVALID");
        if (!slot || !slot->owner->canPreview()) return fail(409, "CAMERA_INACTIVE");
        if (!MemoryBudget::hasWebStreamingHeadroom(
                MemoryBudget::dram8Free(), MemoryBudget::dram8Largest())) return fail(503, "CAMERA_MEMORY");
        auto image = localPreview().request();
        if (!slot->owner->canPreview()) {
            localPreview().clear();
            return fail(409, "CAMERA_INACTIVE");
        }
        auto* response = image ? request->beginResponse("application/octet-stream", LocalPreview::Bytes,
            [image](uint8_t* out, size_t len, size_t index) -> size_t {
                if (index >= LocalPreview::Bytes) return 0;
                const size_t n = std::min(len, LocalPreview::Bytes - index);
                std::memcpy(out, image.get() + index, n);
                return n;
            }) : request->beginResponse(202);
        if (!response) return fail(503, "CAMERA_MEMORY");
        response->addHeader("Cache-Control", "private, no-store");
        response->addHeader("Cross-Origin-Resource-Policy", "same-origin");
        response->addHeader("X-Content-Type-Options", "nosniff");
        request->send(response);
        return;
    }
#endif
    JsonDocument result;
    if (!strcmp(action, "status")) {
        ChannelStatus status;
        uint32_t ageMs = 0;
        const bool available = slot && slot->owner->diagnostics(status, ageMs);
        if (available) result["snapshotAgeMs"] = ageMs;
        const bool requested = RuntimeFeatureManager::instance().isUserEnabled("camera");
        result["requested"] = requested;
        if (available) result["cleanupPending"] = (!requested ||
            (status.reason && !strcmp(status.reason, "CAMERA_DISABLE_NOT_SAVED"))) && !slot->owner->disableComplete();
        result["active"] = available && status.active;
        result["available"] = available;
#if FASTBEE_HIWONDER_CAMERA_TRIAL && FASTBEE_ENABLE_CAMERA_PERSON && defined(ESP_PLATFORM)
        if (slot) {
            char applied[11];
            snprintf(applied, sizeof(applied), "%lu", static_cast<unsigned long>(slot->owner->appliedRevision()));
            result["appliedRevision"] = applied;
            const bool pending = localPreview().wanted();
            result["previewPending"] = pending;
            result["previewLimited"] = pending && localPreview().limited();
        }
#endif
        result["freeInternal"] = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        result["largest"] = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        result["psram"] = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
        if (!available) result["reason"] = slot ? "OWNER_UNAVAILABLE" : "CAMERA_SLOT_INVALID";
        else {
            result["registered"] = status.registered;
            result["streaming"] = status.streaming;
            result["catalogSent"] = status.catalogSent;
            result["firstFrameSent"] = status.firstFrameSent;
            result["eventCount"] = status.eventCount;
#if FASTBEE_HIWONDER_CAMERA_TRIAL
            result["maxSupervisorMs"] = status.maxSupervisorMs;
            result["workerStarts"] = status.workerStarts;
            result["cameraStackFree"] = status.cameraStackFree;
            result["cameraDmaBlock"] = status.cameraDmaBlock;
            result["samplesValid"] = status.samplesValid;
            result["lastInferenceUs"] = status.lastInferenceUs;
            result["modelStarts"] = status.modelStarts;
            result["inferenceStackFree"] = status.inferenceStackFree;
            result["inferencePending"] = status.inferencePending;
            if (status.inferenceSampleAgeMs != UINT32_MAX)
                result["inferenceSampleAgeMs"] = status.inferenceSampleAgeMs + ageMs;
            if (status.videoReason) result["videoReason"] = status.videoReason;
            if (status.personReason) result["personReason"] = status.personReason;
#endif
            result["eventMask"] = status.eventMask;
            if (status.publishSource) {
                result["publishSource"] = eventLabel(static_cast<Event>(status.publishSource - 1));
                result["published"] = status.published;
            }
            result["dropped"] = status.dropped;
            result["reason"] = status.reason;
            result["detecting"] = status.detecting;
            if (status.detecting) {
                result["count"] = status.count;
                result["remaining"] = status.remaining;
                if (status.presence >= 0) {
                    result["presence"] = bool(status.presence);
                    result["presenceSeconds"] = status.presenceSeconds;
                }
            }
            char session[21];
            snprintf(session, sizeof(session), "%llu", static_cast<unsigned long long>(status.session));
            if (status.streaming && status.session) result["session"] = session;
        }
    } else if (!strcmp(action, "stop")) {
        auto text = body["session"].as<JsonString>();
        if (body.size() != 1 || !text.size() || text.size() > 20 || text.c_str()[0] == '0')
            return fail(400, "CAMERA_SESSION_INVALID");
        uint64_t id = 0;
        const auto* end = text.c_str() + text.size();
        const auto parsed = std::from_chars(text.c_str(), end, id);
        if (parsed.ec != std::errc{} || parsed.ptr != end || !id) return fail(400, "CAMERA_SESSION_INVALID");
        if (!slot || !slot->owner->requestStop(id)) return fail(409, "CAMERA_SESSION_CHANGED");
        result["accepted"] = true;
    } else {
        std::unique_lock<std::recursive_mutex> gate(ConfigTransaction::mutex(), std::try_to_lock);
        if (!gate) return fail(409, "CONFIG_BUSY");
        auto& manager = PeripheralManager::getInstance();
        RecursiveMutexGuard lock(manager.getMutex(), pdMS_TO_TICKS(50));
        if (!lock.isLocked() || manager.configurationImportPending()) return fail(409, "CONFIG_BUSY");
        if (!strcmp(action, "capabilities")) {
#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
            result["localPreview"] = slot != nullptr;
#if FASTBEE_ENABLE_CAMERA_PERSON
            result["liveSettings"] = slot && slot->owner->supportsConcurrent();
#endif
#endif
            result["person"] = bool(FASTBEE_ENABLE_CAMERA_PERSON);
            result["concurrent"] = slot && slot->owner->supportsConcurrent();
            result["rulesSupported"] = bool(FASTBEE_ENABLE_PERIPH_EXEC);
            result["slotAvailable"] = slot != nullptr;
#if FASTBEE_ENABLE_MQTT && FASTBEE_ENABLE_PERIPH_EXEC
            // Expose only the fan-out of the active client. A missing lease
            // is unknown, never evidence that the device has zero topics.
            if (ctx.protocolManager) {
                auto lease = ctx.protocolManager->acquireMQTTClient();
                if (lease && !lease->isConnectionTestOnly())
                    result["eventTopicCount"] = PeriphExecConfig::cameraEventTopicCount(lease->getConfig().publishTopics);
            }
#else
            result["eventTopicCount"] = 0;
#endif
            JsonArray list = result["peripherals"].to<JsonArray>();
            if (slot) for (const auto& p : manager.getPeripheralsByType(PeripheralType::CAMERA)) {
                if (!slot->matches(p.params.camera.slotId)) continue;
                auto entry = list.add<JsonObject>();
                entry["id"] = p.id;
                entry["name"] = p.name;
                entry["enabled"] = p.enabled;
#if FASTBEE_ENABLE_PERIPH_EXEC
                // A busy or unverified rule table leaves both fields absent.
                PeriphExecManager::getInstance().cameraRuleSummary(p.id.c_str(), entry);
#endif
            }
        } else {
            const bool write = !strcmp(action, "save");
            CameraSettingsStore store;
            std::unique_ptr<ChannelSettings> old(new (std::nothrow) ChannelSettings);
            if (!old || !store.load(*old, write)) return fail(503, "CAMERA_SETTINGS_UNAVAILABLE");
            if (write) {
                std::unique_ptr<ChannelSettings> draft(new (std::nothrow) ChannelSettings);
                if (!draft) return fail(503, "CAMERA_MEMORY");
                if (const char* error = draft->prepare(*old, body, FASTBEE_ENABLE_CAMERA_PERSON,
                                                        slot && slot->owner->supportsConcurrent()))
                    return fail(!strcmp(error, "revision") ? 409 : 400, error);
                if (!slot) return fail(409, "CAMERA_SLOT_INVALID");
                if (draft->config.peripheralId[0]) {
                    auto* p = manager.getPeripheral(draft->config.peripheralId);
                    if (!p || p->type != PeripheralType::CAMERA ||
                        !slot->matches(p->params.camera.slotId)) return fail(409, "CAMERA_SLOT_INVALID");
                }
#if FASTBEE_HIWONDER_CAMERA_TRIAL && FASTBEE_ENABLE_CAMERA_PERSON && defined(ESP_PLATFORM)
                const bool live = slot->owner->canStage(*old, *draft);
#else
                constexpr bool live = false;
#endif
                if (!live && !slot->owner->beginSettingsWrite()) return fail(409, "CAMERA_BUSY");
                const auto commit = store.save(*draft);
                if (!live || commit == CameraSettingsStore::Commit::Unconfirmed)
                    slot->owner->finishSettingsWrite(commit != CameraSettingsStore::Commit::Failed);
                if (commit == CameraSettingsStore::Commit::Failed) return fail(503, "CAMERA_STORAGE");
                if (commit != CameraSettingsStore::Commit::Verified) return fail(503, "CAMERA_READBACK_UNKNOWN");
#if FASTBEE_HIWONDER_CAMERA_TRIAL && FASTBEE_ENABLE_CAMERA_PERSON && defined(ESP_PLATFORM)
                if (live) {
                    const bool ready = draft->publicView(result);
                    slot->owner->stageVerified(std::move(draft));
                    if (!ready || !result["restartRequired"].set(false) || result.overflowed())
                        return fail(503, "CAMERA_MEMORY");
                    ctx.sendSuccess(request, result);
                    return;
                }
#endif
                old.swap(draft);
            }
            if (!old->publicView(result)) return fail(503, "CAMERA_MEMORY");
            if (write) result["restartRequired"] = true;
        }
    }
    if (result.overflowed()) return fail(503, "CAMERA_MEMORY");
    ctx.sendSuccess(request, result);
}

}  // namespace FastBee::Camera
#endif
