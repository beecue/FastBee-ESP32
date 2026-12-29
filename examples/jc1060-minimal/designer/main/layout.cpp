#include "layout.h"
#include <ArduinoJson.h>
#include <cstdlib>
#include <initializer_list>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

namespace Jc::Design {
namespace {
// Two documents share a fixed total allocation ceiling, including parser scratch.
class Pool final : public ArduinoJson::Allocator {
    struct alignas(std::max_align_t) Block { size_t bytes; };
    size_t used = 0;
public:
    bool exhausted = false;
    void* allocate(size_t n) override { return reallocate(nullptr, n); }
    void deallocate(void* p) override {
        if (!p) return;
        auto* prior = static_cast<Block*>(p)-1;
        used -= prior->bytes;
#ifdef ESP_PLATFORM
        heap_caps_free(prior);
#else
        std::free(prior);
#endif
    }
    void* reallocate(void* p, size_t n) override {
        auto* prior = p ? static_cast<Block*>(p)-1 : nullptr;
        size_t keep = used - (prior ? prior->bytes : 0);
        if (!n) { deallocate(p); return nullptr; }
        if (n > 96*1024 || keep+n+sizeof(Block) > 96*1024) { exhausted = true; return nullptr; }
        size_t bytes = n+sizeof(Block);
#ifdef ESP_PLATFORM
        auto* next = static_cast<Block*>(heap_caps_realloc(prior, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
#else
        auto* next = static_cast<Block*>(std::realloc(prior, bytes));
#endif
        if (!next) { exhausted = true; return nullptr; }
        next->bytes = bytes;
        used = keep + bytes;
        return next+1;
    }
};

constexpr const char* ids[] = {"jc-home", "jc-monitor", "jc-camera", "jc-voice", "jc-settings"};
constexpr int counts[] = {5, 5, 2, 2, 6};
constexpr Kind kinds[] = {
    Kind::Clock, Kind::Weather, Kind::Network, Kind::Link, Kind::Link,
    Kind::Signal, Kind::Trend, Kind::Network, Kind::Memory, Kind::Uptime,
    Kind::Link, Kind::Memory, Kind::Link, Kind::Network,
    Kind::Brightness, Kind::Sleep, Kind::Confirm, Kind::Network, Kind::Memory, Kind::Uptime
};
static_assert(sizeof(kinds) / sizeof(Kind) == cardCount);

int indexOf(JsonVariantConst id) {
    for (int i = 0; i < pageCount; ++i) if (id == ids[i]) return i;
    return -1;
}

bool number(JsonVariantConst v, int lo, int hi) {
    return v.is<int>() && v.as<int>() >= lo && v.as<int>() <= hi;
}

bool label(JsonVariantConst field, char (&out)[65]) {
    if (!field.is<const char*>()) return false;
    const auto s = field.as<JsonString>();
    const size_t n = s.size();
    if (!n || n >= sizeof(out) || n != std::strlen(s.c_str())) return false;
    auto* b = reinterpret_cast<const unsigned char*>(s.c_str());
    bool visible = false;
    for (size_t i = 0; i < n;) {
        unsigned a = b[i++];
        if (a < 32 || a == 127 || a >= 240) return false;
        if (a != 32) visible = true;
        if (a < 128) continue;
        if (a < 0xc2 || i >= n || (b[i] & 0xc0) != 0x80 ||
            (a == 0xe0 && b[i] < 0xa0) || (a == 0xed && b[i] >= 0xa0)) return false;
        ++i;
        if (a >= 224 && (i >= n || (b[i++] & 0xc0) != 0x80)) return false;
    }
    std::memcpy(out, s.c_str(), n+1);
    return visible;
}

int digit(char ch) {
    if (ch >= '0' && ch <= '9') return ch-'0';
    if (ch >= 'a' && ch <= 'f') return ch-'a'+10;
    if (ch >= 'A' && ch <= 'F') return ch-'A'+10;
    return -1;
}

bool colors(JsonVariantConst v, Colors& c) {
    if (!v.is<JsonObjectConst>() || !v.size()) return false;
    for (auto pair : v.as<JsonObjectConst>()) {
        const auto s = pair.value().as<JsonString>();
        if (s.size() != 7 || s.c_str()[0] != '#') return false;
        unsigned rgb = 0;
        for (int i = 1; i <= 6; ++i) {
            int n = digit(s.c_str()[i]);
            if (n < 0) return false;
            rgb = rgb*16+n;
        }
        uint16_t color = ((rgb >> 8) & 0xf800) | ((rgb >> 5) & 0x7e0) | ((rgb >> 3) & 31);
        const char* key = pair.key().c_str();
        if (!std::strcmp(key, "background")) c.background = color;
        else if (!std::strcmp(key, "card")) c.card = color;
        else if (!std::strcmp(key, "text")) c.text = color;
        else if (!std::strcmp(key, "accent")) c.accent = color;
        else return false;
    }
    return true;
}

bool style(JsonObjectConst src, JsonObject dst, Colors& c, char (&title)[65]) {
    if (!label(src["title"], title)) return false;
    dst["title"].set(src["title"]);
    if (src["palette"].isUnbound()) return dst["palette"].isUnbound();
    if (!colors(src["palette"], c)) return false;
    return dst["palette"].set(src["palette"]);
}

bool project(JsonObjectConst src, JsonObject base, Scene& scene) {
    auto s = src["settings"];
    auto d = base["settings"].as<JsonObject>();
    if (!number(s["brightnessPercent"], 10, 100) || !number(s["idleSleepSeconds"], 0, 86400) ||
        !number(s["controlConfirmIdleSeconds"], 15, 600) || src["pages"].size() != pageCount) return false;
    scene.brightness = s["brightnessPercent"].as<unsigned>();
    scene.sleep = s["idleSleepSeconds"].as<unsigned>();
    scene.confirm = s["controlConfirmIdleSeconds"].as<unsigned>();
    scene.home = indexOf(s["homePageId"]);
    Colors common{};
    if (scene.home < 0 || s["palette"].size() != 4 || !colors(s["palette"], common)) return false;
    for (auto key : {"brightnessPercent","idleSleepSeconds","controlConfirmIdleSeconds","homePageId","palette"})
        d[key].set(s[key]);
    int at = 0;
    for (int i = 0; i < pageCount; ++i) {
        auto page = src["pages"][i].as<JsonObjectConst>();
        auto dest = base["pages"][i].as<JsonObject>();
        auto& p = scene.pages[i];
        p.first = at;
        p.count = counts[i];
        p.colors = common;
        if (indexOf(page["id"]) != i || !style(page, dest, p.colors, p.title) ||
            page["cards"].size() != size_t(p.count)) return false;
        auto bg = page["background"]["presetId"];
        p.pattern = bg == "soft-gradient" ? 1 : bg == "grid" ? 2 : 0;
        if (!page["pixelArt"].isUnbound()) {
            JsonString art = page["pixelArt"].as<JsonString>();
            if (art.size() != 64) return false;
            for (int j = 0; j < 64; ++j) {
                int v = digit(art.c_str()[j]);
                if (v < 0) return false;
                p.art[j/4] = p.art[j/4]*16 + v;
            }
        }
        for (int j = 0; j < p.count; ++j, ++at) {
            auto card = page["cards"][j].as<JsonObjectConst>();
            auto target = dest["cards"][j].as<JsonObject>();
            auto& c = scene.cards[at];
            c.colors = p.colors;
            if (!style(card, target, c.colors, c.title)) return false;
            auto r = card["rect"];
            if (r.size() != 4 || !number(r["x"], 0, 1024) || !number(r["y"], 0, 600) ||
                !number(r["w"], 160, 1024) || !number(r["h"], 112, 600)) return false;
            c.rect = {r["x"].as<int>(),r["y"].as<int>(),r["w"].as<int>(),r["h"].as<int>()};
            if (c.rect.x+c.rect.w > 1024 || c.rect.y+c.rect.h > 600) return false;
            for (int k = p.first; k < at; ++k) if (c.rect.overlaps(scene.cards[k].rect)) return false;
            target["rect"].set(r);
            c.kind = kinds[at];
            c.destination = indexOf(card["pageId"]);
            if (c.kind == Kind::Link && c.destination < 0) return false;
            if (c.kind == Kind::Brightness) target["actionValue"] = scene.brightness;
        }
    }
    // Complete equality after projecting only editable fields. This freezes schema,
    // identities, data bindings, link destinations, pixel art and safe action types.
    return at == cardCount && src == JsonObjectConst(base);
}
}  // namespace

Result Store::prepare(const char* schema, const char* input, size_t n, bool boot) {
    auto& next = records[active ^ 1U];
    if (!n || n > (boot ? maxJson : maxPost) || std::memchr(input, 0, n)) return Result::Invalid;
    Pool pool;
    JsonDocument incoming(&pool), model(&pool);
    if (deserializeJson(incoming, input, n, DeserializationOption::NestingLimit(9)) ||
        deserializeJson(model, schema, DeserializationOption::NestingLimit(9)))
        return pool.exhausted ? Result::Full : Result::Invalid;
    // Canonical compact JSON prevents duplicate keys, trailing data and hidden fields.
    size_t count = serializeJson(incoming, next.json, sizeof(next.json));
    if (count != n || std::memcmp(next.json, input, n)) return Result::Invalid;
    JsonObjectConst config = incoming.as<JsonObjectConst>();
    unsigned revision = 1;
    if (!boot) {
        if (config.size() != 2 || !config["expectedRevision"].is<unsigned>() ||
            !config["config"].is<JsonObjectConst>()) return Result::Invalid;
        if (config["expectedRevision"].as<unsigned>() != read().scene.revision) return Result::Conflict;
        revision = read().scene.revision + 1;
        if (!revision) return Result::Conflict;
        config = config["config"].as<JsonObjectConst>();
    }
    next.scene = {};
    next.scene.revision = revision;
    bool valid = project(config, model.as<JsonObject>(), next.scene);
    if (pool.exhausted || model.overflowed() || incoming.overflowed()) return Result::Full;
    if (!valid) return Result::Invalid;
    next.length = serializeJson(config, next.json, sizeof(next.json));
    if (next.length > maxJson || next.length != measureJson(config)) return Result::Full;
    if (!boot && next.length == read().length && !std::memcmp(read().json, next.json, next.length))
        next.scene.revision = read().scene.revision;
    return Result::Ok;
}
}  // namespace Jc::Design
