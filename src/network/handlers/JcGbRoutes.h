#pragma once

#include "core/JcGbService.h"
#include "core/CameraSettingsStore.h"
#include "systems/ConfigTransaction.h"
#include <charconv>
#include <mutex>

namespace FastBee::Camera {

// The native board has exactly one soldered channel. Internal binding and
// unrelated person-detection fields are never user-selectable in this API.
inline void channelRequest(WebHandlerContext& ctx, AsyncWebServerRequest* request,
                           const char* action, JsonObjectConst body = {}) {
    auto fail = [&](int code, const char* message) { ctx.sendError(request, code, message); };
    JsonDocument out;
    if (!strcmp(action, "capabilities")) {
        out["jcGb"] = true;
        out["slotAvailable"] = true;
        out["liveSettings"] = true;
        out["person"] = false;
        out["localPreview"] = false;
    } else if (!strcmp(action, "status")) {
        JcGb::status(out);
    } else if (!strcmp(action, "stop")) {
        auto text = body["session"].as<JsonString>();
        if (body.size() != 1 || !text.size() || text.size() > 20 || text.c_str()[0] == '0')
            return fail(400, "CAMERA_SESSION_INVALID");
        uint64_t id = 0;
        auto* end = text.c_str() + text.size();
        auto parsed = std::from_chars(text.c_str(), end, id);
        if (parsed.ec != std::errc{} || parsed.ptr != end || !id)
            return fail(400, "CAMERA_SESSION_INVALID");
        if (!JcGb::requestStop(id)) return fail(409, "CAMERA_SESSION_CHANGED");
        out["accepted"] = true;
    } else {
        std::unique_lock<std::recursive_mutex> gate(ConfigTransaction::mutex(), std::try_to_lock);
        if (!gate) return fail(409, "CONFIG_BUSY");
        const bool write = !strcmp(action, "save");
        CameraSettingsStore store;
        std::unique_ptr<ChannelSettings> current(new (std::nothrow) ChannelSettings);
        if (!current || !store.load(*current, write)) return fail(503, "CAMERA_SETTINGS_UNAVAILABLE");
        if (current->config.peripheralId[0] && strcmp(current->config.peripheralId, "jc-camera"))
            return fail(409, "CAMERA_SLOT_INVALID");
        if (write) {
            std::unique_ptr<ChannelSettings> next(new (std::nothrow) ChannelSettings);
            if (!next) return fail(503, "CAMERA_MEMORY");
            JsonDocument draft;
            if (!draft.set(body)) return fail(503, "CAMERA_MEMORY");
            if (!body["unlink"].is<bool>()) {
                auto config = draft["config"].as<JsonObject>();
                if (config.size() != 17 || !config["peripheralId"].isNull() ||
                    !config["person"].isNull() || !config["hours"].isNull() ||
                    !config["threshold"].isNull()) return fail(400, "schema");
                config["peripheralId"] = "jc-camera";
                config["person"] = false;
                config["hours"] = 24;
                config["threshold"] = 1;
            }
            if (draft.overflowed()) return fail(503, "CAMERA_MEMORY");
            if (const char* error = next->prepare(*current, draft.as<JsonObjectConst>(), false))
                return fail(!strcmp(error, "revision") ? 409 : 400, error);
            const auto saved = store.save(*next);
            if (saved == CameraSettingsStore::Commit::Failed) return fail(503, "CAMERA_STORAGE");
            JcGb::settingsChanged(saved == CameraSettingsStore::Commit::Verified);
            if (saved != CameraSettingsStore::Commit::Verified) return fail(503, "CAMERA_READBACK");
            current.swap(next);
        }
        if (!current->publicView(out)) return fail(503, "CAMERA_MEMORY");
        auto config = out["config"].as<JsonObject>();
        for (const char* field : {"peripheralId", "person", "hours", "threshold"}) config.remove(field);
        out["restartRequired"] = false;
    }
    if (out.overflowed()) return fail(503, "CAMERA_MEMORY");
    ctx.sendSuccess(request, out);
}

}  // namespace FastBee::Camera
