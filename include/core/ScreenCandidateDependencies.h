#pragma once
#include <ArduinoJson.h>
#include <cstring>

namespace FastBee::Screen {
// Only use a live binding if its prerequisites will still exist after this batch.
// New channels must be observed after activation before a screen may bind them.
inline bool sameBinding(JsonArrayConst before, JsonArrayConst after, const char* id) {
    for (JsonObjectConst old : before) {
        if (std::strcmp(old["id"] | "", id)) continue;
        for (JsonObjectConst next : after) {
            if (!std::strcmp(next["id"] | "", id)) return (next["enabled"] | true) && old == next;
        }
    }
    return false;
}

inline bool dependenciesReady(JsonVariantConst screen, bool rules,
                              JsonVariantConst before, JsonVariantConst after) {
    const char* key = rules ? "rules" : "peripherals";
    const auto old = before[key].as<JsonArrayConst>();
    const auto next = after[key].as<JsonArrayConst>();
    const char* display = screen["displayRef"] | "";
    if (!rules && display[0] && !sameBinding(old, next, display)) return false;
    for (JsonObjectConst page : screen["pages"].as<JsonArrayConst>()) {
        for (JsonObjectConst card : page["cards"].as<JsonArrayConst>()) {
            const char* control = card["controlRef"] | "";
            if (rules) {
                if (!std::strncmp(control, "rule.", 5) && !sameBinding(old, next, control + 5)) return false;
                continue;
            }
            const char* ref = card["sourceRef"] | "";
            if (control[0] || (ref[0] && std::strncmp(ref, "system.", 7)) || card["sourceRefs"].size()) {
                // Channel IDs are opaque. Do not infer physical identity from their spelling.
                if (old != next) return false;
            }
        }
    }
    return true;
}
}
