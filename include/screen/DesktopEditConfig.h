#pragma once

#include <ArduinoJson.h>
#include <cstring>
#include "screen/DesktopEditor.h"

namespace FastBee {
namespace Screen {

// Only the settings worker calls this on its own copy of the checked revision.
// Exchange complete slots. Sizes, margins and rotations stay valid without
// rounding coordinates through the touch/display coordinate transforms.
inline bool applyAppSwap(JsonDocument& config, const AppSwap& move) {
    JsonObject page = config["pages"][move.page].as<JsonObject>();
    if (page["layoutMode"] != "canvas" || move.source == move.target) return false;
    const auto cards = page["cards"].as<JsonArray>();
    auto eligible = [](JsonObject card) {
        return card["kind"] == "page-link" && !strncmp(card["iconId"] | "", "app-", 4) &&
               card["rect"].is<JsonObjectConst>();
    };
    JsonObject from = cards[move.source].as<JsonObject>(), to = cards[move.target].as<JsonObject>();
    if (!eligible(from) || !eligible(to)) return false;
    for (const char* key : {"x", "y", "w", "h"}) {
        auto a = from["rect"][key], b = to["rect"][key];
        if (!a.is<uint16_t>() || !b.is<uint16_t>()) return false;
        const auto saved = a.as<uint16_t>();
        a = b.as<uint16_t>();
        b = saved;
    }
    return !config.overflowed();
}

}  // namespace Screen
}  // namespace FastBee
