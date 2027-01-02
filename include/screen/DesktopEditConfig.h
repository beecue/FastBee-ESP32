#pragma once

#include <ArduinoJson.h>
#include <cstring>
#include "screen/DesktopEditor.h"

namespace FastBee {
namespace Screen {

// Only the settings worker calls this on its own copy of the checked revision.
// A free drop changes only the origin. Swaps still exchange complete slots.
inline bool applyAppSwap(JsonDocument& config, const AppSwap& move) {
    JsonObject page = config["pages"][move.page].as<JsonObject>();
    if (page["layoutMode"] != "canvas" || move.source == move.target) return false;
    const auto cards = page["cards"].as<JsonArray>();
    auto eligible = [](JsonObject card) {
        return card["kind"] == "page-link" && !strncmp(card["iconId"] | "", "app-", 4) &&
               card["rect"].is<JsonObjectConst>();
    };
    JsonObject from = cards[move.source].as<JsonObject>();
    if (!eligible(from)) return false;
    if (move.target == AppSwap::PLACE) {
        JsonObject r = from["rect"].as<JsonObject>();
        const int w = r["w"] | 0, h = r["h"] | 0;
        if ((r["x"] == move.x && r["y"] == move.y) ||
            w <= 0 || h <= 0 || move.x + w > (page["logicalWidth"] | 0) ||
            move.y + h > (page["logicalHeight"] | 0)) return false;
        for (size_t i = 0; i < cards.size(); ++i) {
            if (i == move.source) continue;
            const auto peer = cards[i]["rect"].as<JsonObjectConst>();
            if (!DesktopEditor::separated(move.x, move.y, w, h, peer["x"] | 0, peer["y"] | 0,
                                          peer["w"] | 0, peer["h"] | 0)) return false;
        }
        r["x"] = move.x;
        r["y"] = move.y;
        return !config.overflowed();
    }
    JsonObject to = cards[move.target].as<JsonObject>();
    if (!eligible(to)) return false;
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
