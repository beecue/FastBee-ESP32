#pragma once

#include <ArduinoJson.h>
#include "screen/ScreenPhoto.h"

namespace FastBee {
namespace Screen {

inline bool readPhoto(JsonVariantConst value, uint16_t* pixels = nullptr, uint32_t* id = nullptr) {
    if (!value.is<const char*>()) return false;
    const JsonString encoded = value.as<JsonString>();
    return ScreenPhoto::decode(encoded.c_str(), encoded.size(), pixels, id);
}

// Default API reads and managed/MCP snapshots must not export the image.
// The authenticated local designer explicitly opts in when it needs pixels.
inline bool projectPhoto(JsonDocument& config) {
    for (JsonObject page : config["pages"].as<JsonArray>()) {
        if (page["photo"].isUnbound()) continue;
        uint32_t id;
        if (!readPhoto(page["photo"], nullptr, &id)) return false;
        page["photo"] = id;
    }
    return !config.overflowed();
}

// A managed edit may keep the existing reference, never inject pixel data
// or silently remove a local photo when rebuilding a page list.
inline bool restoreLocalPhoto(JsonDocument& candidate, JsonVariantConst current) {
    JsonObjectConst source;
    for (JsonObjectConst page : current["pages"].as<JsonArrayConst>())
        if (!page["photo"].isUnbound()) source = page;
    bool restored = false;
    for (JsonObject page : candidate["pages"].as<JsonArray>()) {
        if (page["photo"].isUnbound()) continue;
        uint32_t id;
        if (restored || source.isNull() || page["id"] != source["id"] || !page["photo"].is<uint32_t>() ||
            !readPhoto(source["photo"], nullptr, &id) || page["photo"] != id) return false;
        if (!page["photo"].set(source["photo"])) return false;
        restored = true;
    }
    return (source.isNull() || restored) && !candidate.overflowed();
}

}  // namespace Screen
}  // namespace FastBee
