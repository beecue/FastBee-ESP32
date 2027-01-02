#include <Arduino.h>
#include <ArduinoJson.h>
#include "network/FixedJsonField.h"
#include "core/FeatureInstanceRegistry.h"
#include <atomic>
#include <cassert>
#include <cstring>
#include <string>
#include <vector>
#define private public
#include "core/RuntimeFeatureManager.h"
#undef private
#include "network/FeatureStatusResponse.h"

// Use mutable service buffers to expose accidental borrowed pointers after capture.
static std::string background, playback;
static bool playing;
static unsigned backgroundReads, playbackReads, activeReads;

namespace FastBee {
namespace Screen {
struct SdBackground {
    static const char* status() { ++backgroundReads; return background.c_str(); }
};
}
struct AudioService {
    static AudioService& instance() { static AudioService service; return service; }
    const char* sdPlaybackState() const { ++playbackReads; return playback.c_str(); }
    bool sdPlaybackActive() const { ++activeReads; return playing; }
};
void RuntimeFeatureManager::generateDefaults() { assert(false); }
void RuntimeFeatureManager::syncBudgetState() { assert(false); }
bool RuntimeFeatureManager::applyDependencyRules() { assert(false); return false; }
#include "sd_status_actual.inc"
}

using FastBee::FeatureStatusResponse;
using FastBee::RuntimeFeatureManager;

static void configure(RuntimeFeatureManager& manager, bool enabled) {
    manager.loaded_ = true;
    manager.registerFeature({"sdAudio", "SD 卡 WAV 播放", "peripheral", 32, 16384,
                             FASTBEE_ENABLE_SD_AUDIO != 0, enabled});
    manager.registerFeature({"screenPanel", "屏幕", "peripheral", 1, 1, true, true});
    manager.registerFeature({"sdBackground", "SD 卡屏幕背景", "peripheral", 16, 9216,
                             FASTBEE_ENABLE_SD_BACKGROUND != 0, enabled, "SD", "screenPanel"});
    manager.registerFeature({"audio", "其他音频", "peripheral", 1, 1, false, false});
}

static void roundTrip(const char* image, const char* wav, bool busy, bool enabled, size_t capacity) {
    RuntimeFeatureManager manager;
    configure(manager, enabled);
    background = image;
    playback = wav;
    playing = busy;
    JsonDocument expected;
    expected["success"] = true;
    manager.getStatusJson(expected["data"].to<JsonVariant>());
    std::string wire;
    serializeJson(expected, wire);
    backgroundReads = playbackReads = activeReads = 0;
    FeatureStatusResponse response(manager);
    assert(response._sourceValid() && response._code == 200 && response._sendContentLength);
    assert(response._contentType == "application/json");
    assert(backgroundReads == FASTBEE_ENABLE_SD_BACKGROUND);
    assert(playbackReads == FASTBEE_ENABLE_SD_AUDIO && activeReads == FASTBEE_ENABLE_SD_AUDIO);
    background[0] = playback[0] = 'X';
    playing = !busy;
    manager.features_[0].userEnabled = !enabled;
    std::string body;
    std::vector<uint8_t> chunk(capacity);
    while (const size_t used = response._fillBuffer(chunk.data(), capacity)) {
        assert(used <= capacity && body.size() + used <= response._contentLength);
        body.append(reinterpret_cast<const char*>(chunk.data()), used);
    }
    assert(body.size() == response._contentLength && !response._fillBuffer(chunk.data(), capacity));
    assert(backgroundReads == FASTBEE_ENABLE_SD_BACKGROUND);
    assert(playbackReads == FASTBEE_ENABLE_SD_AUDIO && activeReads == FASTBEE_ENABLE_SD_AUDIO);
    JsonDocument actual;
    assert(!deserializeJson(actual, body) && !deserializeJson(expected, wire));
    assert(actual.as<JsonVariantConst>() == expected.as<JsonVariantConst>());
    const auto rows = actual["data"]["features"].as<JsonArrayConst>();
    assert(rows.size() == 4);
    for (size_t i = 0; i < rows.size(); ++i) {
        const auto row = rows[i];
        if (i == 0 && FASTBEE_ENABLE_SD_AUDIO) {
            assert(row["sdMediaState"] == wav && row["sdPlaybackActive"].is<bool>());
            assert(row["sdPlaybackActive"].as<bool>() == busy && row["active"].as<bool>() == enabled);
        } else {
            assert(row["sdPlaybackActive"].isNull());
            if (i == 2 && FASTBEE_ENABLE_SD_BACKGROUND) assert(row["sdMediaState"] == image);
            else assert(row["sdMediaState"].isNull());
        }
    }
}

int main() {
    for (size_t capacity : {1U, 17U, 2048U}) {
        roundTrip("loading", "playing", true, true, capacity);
        roundTrip("ready", "transmitted", false, true, capacity);
        roundTrip("SD_BACKGROUND_UNAVAILABLE", "SD_AUDIO_PIN_BUSY", false, true, capacity);
        roundTrip("idle", "idle", false, false, capacity);
        roundTrip("cleanup_pending", "cleanup_pending", true, false, capacity);
    }
    RuntimeFeatureManager manager;
    configure(manager, true);
    background = playback = "idle";
#if FASTBEE_ENABLE_SD_BACKGROUND
    background.assign(31, 'a');
    assert(FeatureStatusResponse(manager)._sourceValid());
    background.push_back('a');
    assert(!FeatureStatusResponse(manager)._sourceValid());
    background.clear();
    assert(!FeatureStatusResponse(manager)._sourceValid());
    background = "ready";
#endif
#if FASTBEE_ENABLE_SD_AUDIO
    playback.assign(23, 'a');
    assert(FeatureStatusResponse(manager)._sourceValid());
    playback.push_back('a');
    assert(!FeatureStatusResponse(manager)._sourceValid());
    playback.clear();
    assert(!FeatureStatusResponse(manager)._sourceValid());
    playback = "idle";
#endif
#if FASTBEE_ENABLE_SD_AUDIO || FASTBEE_ENABLE_SD_BACKGROUND
    const size_t index = FASTBEE_ENABLE_SD_AUDIO ? 0 : 2;
    manager.registerFeature(manager.features_[index].meta);
    assert(!FeatureStatusResponse(manager)._sourceValid());
#endif
    return 0;
}
