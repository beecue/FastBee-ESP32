// Same complete native translation unit as test_screen_panel_manager.cpp.
// Only the persisted envelope crosses the process boundary on simulated boot.
#include <cassert>
#include <cmath>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#define FASTBEE_TEST_OFFLINE_PANEL 1
#define FASTBEE_BOARD_JC1060P470C 1
#define FASTBEE_JC_P4_DISPLAY 1
#define FASTBEE_ENABLE_SCREEN_PANEL 1
#define FASTBEE_ENABLE_SCREEN_UI 1
#define FASTBEE_ENABLE_REMOTE_RESOURCES 0
#define FASTBEE_ENABLE_POINT_HISTORY 0
#include "ScreenPanelNativeDependencies.h"
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <freertos/semphr.h>

// Native mutex creation normally injects a failure. Run the success path here.
#define xSemaphoreCreateMutex() xSemaphoreCreateRecursiveMutex()
#define heap_caps_get_free_size(caps) ESP.getFreeHeap()
#define esp_timer_get_time() static_cast<int64_t>(micros())
#include "network/FixedJsonField.cpp"
#include "core/ScreenPanelManager.cpp"
#undef esp_timer_get_time
#undef heap_caps_get_free_size
#undef xSemaphoreCreateMutex

#ifdef FASTBEE_TEST_JC_RASTER
#include "screen_jc_raster.inc"
#endif

static std::string readFile(const char* name) {
    std::ifstream input(name, std::ios::binary);
    assert(input);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

static void checkPage(ScreenPanelSnapshot& snapshot, size_t index) {
    constexpr const char* ids[] = {"jc-home", "jc-monitor", "jc-camera", "jc-voice", "jc-settings"};
    constexpr unsigned counts[] = {5, 5, 2, 2, 6};
    assert(snapshot.revision == 2 && snapshot.pageCount == 5 && snapshot.cardCount == 20);
    assert(snapshot.activePageIndex == index && snapshot.bottomNavCount == 5);
    assert(!strcmp(snapshot.homePageId, ids[0]));
    assert(!strcmp(snapshot.bottomNavPageIds[index].data(), ids[index]));
    const auto& page = snapshot.pages[index];
    assert(!strcmp(page.id, ids[index]) && page.cardCount == counts[index]);
    assert(page.logicalWidth == 1024 && page.logicalHeight == 600 && page.rotation == 0);
    assert(page.palette.mask == 15);
    if (index == 2 || index == 3) assert(page.pixelArt.visible);
    for (size_t i = 0; i < page.cardCount; ++i) {
        auto& card = snapshot.cards[page.firstCard + i];
        assert(!card.controlRef[0] && card.kind != ScreenCardKind::CONTROL);
        if (card.kind == ScreenCardKind::SYSTEM) {
            assert(index == 4 && (!strcmp(card.systemActionId, "brightness") ||
                   !strcmp(card.systemActionId, "sleep-time") || !strcmp(card.systemActionId, "confirm-idle")));
        }
        if (card.kind == ScreenCardKind::WEATHER) {
            assert(!card.hasWeatherTemperature && !strcmp(card.error, "binding_unconfigured"));
        }
        if (!card.sourceRef[0]) continue;
        if (!strcmp(card.sourceRef, "system.wifiRssi")) {
            assert(card.quality == ScreenValueQuality::OFFLINE && !card.value[0] && !card.historyCount);
            if (card.visualType == ScreenVisualType::LINE) assert(card.history.size() == 10);
            if (card.visualType == ScreenVisualType::GAUGE) assert(card.hasHighColor && card.highAt == -60);
        } else if (!strcmp(card.sourceRef, "system.network")) {
#if FASTBEE_JC_V3_APP
            assert(card.quality == ScreenValueQuality::OFFLINE && !strcmp(card.value, "离线 · 本机模式"));
#else
            assert(card.quality == ScreenValueQuality::UNKNOWN && !card.value[0]);
#endif
        } else {
            assert(!strcmp(card.sourceRef, "system.freeHeap") || !strcmp(card.sourceRef, "system.uptime"));
            assert(card.quality == ScreenValueQuality::GOOD && card.value[0]);
            // The native host's heap and uptime are not device measurements.
            card.quality = ScreenValueQuality::UNKNOWN;
            card.value[0] = '\0';
            card.updatedMs = 0;
        }
    }
#ifdef FASTBEE_TEST_JC_RASTER
    renderPage(snapshot, ids[index]);
#endif
}

static void checkStarter(ScreenPanelManager& manager) {
    JsonDocument draft, checked;
    bool persisted = true;
    uint32_t revision = 0;
    String error;
    assert(manager.copyConfig(draft, revision, persisted) && !persisted && revision == 1);
    assert(manager.validateCandidate(draft.as<JsonVariantConst>(), checked, error));
    assert(checked.as<JsonVariantConst>() == draft.as<JsonVariantConst>());
    assert(draft["displayRef"].isNull() && draft["settings"]["allowSystemRestart"] == false);
    assert(draft["settings"]["touchBeepEnabled"] == false && draft["settings"]["idleSleepSeconds"] == 120);
    assert(draft["settings"]["brightnessPercent"] == 55);
    assert(measureJson(draft) + 128 < ScreenPanelManager::MAX_CONFIG_BYTES);
    std::string text;
    serializeJson(draft, text);
    std::ofstream layout("starter.json", std::ios::binary);
    layout << text;
    layout.close();
    assert(layout);
#if FASTBEE_JC_V3_APP
    assert(draft["settings"]["homePageId"] == "apps");
    const char* nav[] = {"apps", "desk", "health", "display", "media"};
#if FASTBEE_ENABLE_VOICE_CHAT
    const char* ids[] = {"desk", "health", "display", "media", "apps", "voice"};
    const unsigned counts[] = {5, 5, 4, 3, 5, 1};
    constexpr unsigned cardCount = 23;
#else
    const char* ids[] = {"desk", "health", "display", "media", "apps"};
    const unsigned counts[] = {5, 5, 4, 3, 4};
    constexpr unsigned cardCount = 21;
#endif
    JsonDocument capabilities;
    auto& caps = panelNativeSystemActionCapabilities();
    caps.displayReady = caps.touchReady = true;
    manager.appendCapabilities(capabilities.to<JsonObject>());
    assert((capabilities["voiceChatCompiled"] | false) == bool(FASTBEE_ENABLE_VOICE_CHAT));
    for (const auto action : capabilities["systemActions"].as<JsonArrayConst>())
        assert(action != "voice-chat");  // initially disabled, even with the feature compiled
    JsonDocument invalid;
    invalid.set(draft);
    invalid["pages"][3]["cards"][0]["requireConfirmation"] = true;
    assert(!manager.validateCandidate(invalid.as<JsonVariantConst>(), checked, error));
    invalid.set(draft);
    invalid["pages"][3]["cards"][1]["systemActionId"] = "jc-snapshot";
    assert(!manager.validateCandidate(invalid.as<JsonVariantConst>(), checked, error));
    invalid.set(draft);
    invalid["pages"][4]["cards"][0]["systemActionId"] = "voice-chat";
    assert(!manager.validateCandidate(invalid.as<JsonVariantConst>(), checked, error));
    invalid.set(draft);
    invalid["pages"][3]["cards"][1]["systemActionId"] = "voice-chat";
    assert(manager.validateCandidate(invalid.as<JsonVariantConst>(), checked, error) == bool(FASTBEE_ENABLE_VOICE_CHAT));
#else
    assert(draft["settings"]["homePageId"] == "desk");
    const char* nav[] = {"desk", "health", "display"};
    const char* ids[] = {"desk", "health", "display"};
    const unsigned counts[] = {5, 5, 4};
    constexpr unsigned cardCount = 14;
#endif
    constexpr unsigned pageCount = sizeof(ids) / sizeof(ids[0]);
    ScreenPanelSnapshot snapshot;
    ScreenPanelSnapshotCache cache;
    assert(manager.getActiveSnapshot(snapshot, cache));
    assert(!strcmp(snapshot.pages[snapshot.activePageIndex].id, nav[0]));
    assert(snapshot.bottomNavCount == sizeof(nav) / sizeof(nav[0]));
    for (unsigned i = 0; i < snapshot.bottomNavCount; ++i)
        assert(!strcmp(snapshot.bottomNavPageIds[i].data(), nav[i]));
    for (unsigned i = 0; i < pageCount; ++i) {
        if (snapshot.activePageIndex != i) assert(manager.setActivePage(ids[i]));
        assert(manager.getActiveSnapshot(snapshot, cache));
        assert(snapshot.activePageIndex == i && snapshot.pageCount == pageCount && snapshot.cardCount == cardCount);
        const auto& page = snapshot.pages[i];
        assert(!strcmp(page.id, ids[i]));
        assert(page.cardCount == counts[i] && page.logicalWidth == 1024 && page.logicalHeight == 600);
        for (unsigned j = 0; j < page.cardCount; ++j) {
            auto& card = snapshot.cards[page.firstCard + j];
            assert(!card.controlRef[0] && card.kind != ScreenCardKind::CONTROL);
#if FASTBEE_JC_V3_APP
            if (i == 3) {
                const char* expected[] = {"jc-snapshot", "local-audio", "volume"};
                assert(card.kind == ScreenCardKind::SYSTEM && !strcmp(card.systemActionId, expected[j]));
            } else if (i == 4) {
                assert(page.canvas && !strcmp(page.backgroundPresetId, "dusk"));
                assert(card.kind == ScreenCardKind::PAGE_LINK && card.interactive && !card.systemActionId[0]);
                assert(!strncmp(card.iconId, "app-", 4) && !strcmp(card.targetPageId, ids[j == 4 ? 5 : j]));
                assert(card.rect.x == (page.cardCount == 5 ? 16 : 112) + 200 * j && card.rect.y == 216);
                assert(card.rect.w == 192 && card.rect.h == 168);
            } else if (i == 5) {
                assert(card.kind == ScreenCardKind::SYSTEM && !strcmp(card.systemActionId, "voice-chat"));
                assert(card.rect.w == 992 && card.rect.h == 568 && !card.requiresConfirmation);
            } else
#endif
            if (card.kind == ScreenCardKind::SYSTEM)
                assert(!strcmp(card.systemActionId, "brightness") || !strcmp(card.systemActionId, "sleep") ||
                       !strcmp(card.systemActionId, "sleep-time"));
            if (!strcmp(card.sourceRef, "system.wifiRssi")) {
                assert(card.quality == ScreenValueQuality::OFFLINE && !card.value[0] && !card.historyCount);
                if (card.visualType == ScreenVisualType::LINE) assert(card.history.size() == 10);
            }
            if (!strcmp(card.sourceRef, "system.uptime") || !strcmp(card.sourceRef, "system.freeHeap")) {
                assert(card.quality == ScreenValueQuality::GOOD);
                card.quality = ScreenValueQuality::UNKNOWN;
                card.value[0] = '\0';
                card.updatedMs = 0;
            }
        }
#ifdef FASTBEE_TEST_JC_RASTER
        renderPage(snapshot, ids[i]);
#endif
    }
    assert(cache.rebuildCount() == 1 && manager.setActivePage("desk"));
#if defined(FASTBEE_TEST_JC_RASTER) && FASTBEE_JC_V3_APP && FASTBEE_ENABLE_VOICE_CHAT
    checkJcTablet(snapshot);
#endif
}

int main(int argc, char** argv) {
    assert(argc == 2);
    const std::string mode(argv[1]);
    const bool edited = mode == "edited-save" || mode == "edited-boot";
    const bool photo = mode.substr(0, 6) == "photo-";
    const bool desktop = photo || edited || mode == "desktop-save" || mode == "desktop-boot";
    const char* envelopeFile = edited ? "edited-envelope.json" : desktop ? "desktop-envelope.json" : "envelope.json";
    const char* path = ScreenPanelManager::CONFIG_FILE;
    JsonDocument input, normalized;
    String error;
    assert(!deserializeJson(input, readFile(edited ? "edited.json" : desktop ? "desktop.json" : "layout.json")));
    if (!ScreenPanelManager::validateConfig(input.as<JsonVariantConst>(), normalized, error)) {
        fprintf(stderr, "JC validation: %s\n", error.c_str());
        return 1;
    }
    assert(normalized["displayRef"].isNull() && normalized["settings"]["allowSystemRestart"] == false);
    assert(measureJson(normalized) <= ScreenPanelManager::MAX_CONFIG_BYTES);
    auto& manager = ScreenPanelManager::instance();
    allowPanelNativeRuntimeDependencies() = true;
    if (photo) {
        using namespace FastBee::Screen;
        using Result = ScreenPanelManager::SaveResult;
        // A deterministic RGB gradient with a bright corner catches row,
        // channel and crop regressions that a uniform test image would miss.
        std::string rgb;
        constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (unsigned y = 0; y < ScreenPhoto::HEIGHT; ++y) {
            for (unsigned x = 0; x < ScreenPhoto::WIDTH; ++x) {
                const unsigned r = 22 + x * 3, g = 30 + y * 3, b = 98 + y * 4;
                const unsigned value = !x && !y ? 0xffffffU : ((r << 16) | (g << 8) | b);
                for (int shift : {18,12,6,0}) rgb += alphabet[(value >> shift) & 63];
            }
        }
        static_assert(ScreenPhoto::maxWidth(false,720896) == 120);
        static_assert(ScreenPhoto::maxWidth(false,2031616) == 144);
        static_assert(ScreenPhoto::maxWidth(true,0) == 180);
        const bool hd = mode.find("-hd-") != std::string::npos;
        if (hd) {
            for (const int w : {120,144,180}) {
                auto token = std::string("hd") + std::to_string(w);
                rgb = readFile(token.c_str());
                const auto rgba = readFile((token + ".raw").c_str());
                std::vector<uint16_t> decoded(w * ScreenPhoto::heightForWidth(w) + 2, 0xbeef);
                assert(!ScreenPhoto::decode(rgb.data(),rgb.size()-1));
                assert(!ScreenPhoto::decode(rgb.data(),rgb.size()+1));
                auto damaged = rgb;
                damaged.back() = '=';
                assert(!ScreenPhoto::decode(damaged.data(),damaged.size()));
                assert(ScreenPhoto::decode(rgb.data(),rgb.size(),decoded.data()+1));
                assert(decoded.front()==0xbeef && decoded.back()==0xbeef);
                assert(rgba.size()==(decoded.size()-2)*4);
                for (size_t i=0; i<rgba.size(); i+=4) {
                    const auto* c = reinterpret_cast<const uint8_t*>(rgba.data()+i);
                    assert(c[3]==255 && decoded[i/4+1]==((c[0]<<8)|(c[1]<<3)|(c[2]>>3)));
                }
            }
        }
        auto original = readFile("desktop-envelope.json");
        g_mockFiles[path] = original.c_str();
        if (mode == "photo-save" || mode == "photo-hd-save") {
            assert(manager.initialize());
            auto before = g_mockFiles;
            auto page = input["pages"][4].as<JsonObject>();
            for (auto bad : {rgb.substr(1), rgb + "/", std::string("=") + rgb.substr(1), std::string(1, '\0') + rgb.substr(1)}) {
                page["photo"] = bad;
                assert(manager.saveConfig(input.as<JsonVariantConst>(), 2, error) == Result::INVALID_CONFIG);
                assert(g_mockFiles == before);
            }
            page["photo"] = rgb;
            input["pages"][0]["photo"] = rgb;
            assert(manager.saveConfig(input.as<JsonVariantConst>(), 2, error) == Result::INVALID_CONFIG);
            assert(g_mockFiles == before);
            input["pages"][0].remove("photo");
            const auto first = page["cards"][0]["rect"]["x"].as<int>();
            const auto second = page["cards"][1]["rect"]["x"].as<int>();
            std::string binding = page["cards"][0]["pageId"].as<std::string>();
            assert(!applyAppSwap(input, {2,4,0,0}) && !applyAppSwap(input, {2,4,0,99}));
            assert(!applyAppSwap(input, {2,0,0,1}));
            assert(!applyAppSwap(input, {2,4,0,AppSwap::PLACE,999,555}));
            assert(!applyAppSwap(input, {2,4,0,AppSwap::PLACE,310,216}));
            assert(!applyAppSwap(input, {2,4,0,AppSwap::PLACE,113,216})); // 7 px
            if (hd) {
                assert(applyAppSwap(input, {2,4,0,AppSwap::PLACE,127,24}));
                assert(page["cards"][0]["rect"]["x"] == 127 && page["cards"][0]["rect"]["y"] == 24);
                assert(page["cards"][0]["rect"]["w"] == 192 && page["cards"][0]["pageId"] == binding);
            } else {
                assert(applyAppSwap(input, {2,4,0,1}));
                assert(first != second && page["cards"][0]["rect"]["x"] == second && page["cards"][1]["rect"]["x"] == first);
                assert(page["cards"][0]["pageId"] == binding);
            }
            assert(manager.saveConfig(input.as<JsonVariantConst>(), 1, error) == Result::REVISION_CONFLICT);
            assert(g_mockFiles == before);
            if (manager.saveConfig(input.as<JsonVariantConst>(), 2, error) != Result::SAVED) {
                fprintf(stderr, "photo save: %s (%zu bytes)\n", error.c_str(), measureJson(input));
                return 10;
            }
            const auto& saved = g_mockFiles.at(path);
            JsonDocument stored;
            assert(!deserializeJson(stored, saved.c_str(), saved.length()));
            assert(stored["storageVersion"] == (hd ? 3 : 2) && stored["photo"] == rgb);
            assert(stored["config"]["pages"][4]["photo"].is<uint32_t>());
            std::ofstream output("photo-envelope.json", std::ios::binary);
            output.write(saved.c_str(), saved.length());
            output.close();
            assert(output);
            return 0;
        }
        auto saved = readFile("photo-envelope.json");
        g_mockFiles[String(path) + ".bak"] = original.c_str();
        const bool corrupt = mode == "photo-corrupt" || mode == "photo-hd-corrupt";
        if (corrupt) saved.at(saved.find(rgb)) = rgb[0] == 'A' ? 'B' : 'A';  // valid syntax, different pixels
        g_mockFiles[path] = saved.c_str();
        auto before = g_mockFiles;
        assert(manager.initialize());
        uint32_t revision;
        bool persisted;
        JsonDocument loaded;
        assert(manager.copyConfig(loaded, revision, persisted) && persisted);
        assert(revision == (corrupt ? 2U : 3U) && g_mockFiles == before);
        ScreenPanelSnapshot snapshot;
        ScreenPanelSnapshotCache cache;
        assert(manager.getActiveSnapshot(snapshot, cache));
        if (corrupt) {
            assert(!snapshot.photo && loaded["pages"][4]["photo"].isUnbound());
            return 0;
        }
        assert(loaded["pages"][4]["photo"] == rgb);
        JsonDocument projected(loaded);
        assert(projectPhoto(projected) && projected["pages"][4]["photo"].is<uint32_t>());
        assert(measureJson(projected) + 6000 < measureJson(loaded));
        for (const char* fault : {"omit", "rename", "wrong", "inject"}) {
            JsonDocument invalid(projected);
            auto page = invalid["pages"][4].as<JsonObject>();
            if (!strcmp(fault, "omit")) page.remove("photo");
            if (!strcmp(fault, "rename")) page["id"] = "other";
            if (!strcmp(fault, "wrong")) page["photo"] = page["photo"].as<uint32_t>() + 1;
            if (!strcmp(fault, "inject")) page["photo"] = rgb;
            assert(!restoreLocalPhoto(invalid, loaded.as<JsonVariantConst>()));
        }
        assert(restoreLocalPhoto(projected, loaded.as<JsonVariantConst>()));
        assert(projected.as<JsonVariantConst>() == loaded.as<JsonVariantConst>());
        assert(snapshot.photoPage == 4 && snapshot.pages[4].canvas && snapshot.photo);
        if (hd) {
            assert(snapshot.photoWidth == 180 && loaded["pages"][4]["cards"][0]["rect"]["x"] == 127);
#ifdef FASTBEE_TEST_JC_RASTER
            renderPage(snapshot, "photo-hd");
            renderPage(snapshot, "photo-drag", true);
#endif
            return 0;
        }
        assert(loaded["pages"][4]["cards"][0]["rect"]["x"] == input["pages"][4]["cards"][1]["rect"]["x"]);
        const auto* pixels = snapshot.photo;
        assert(pixels[0] == 0x9cd3 && pixels[1] == 0x0887);
        // Last pixel is RGB(163, 123, 222) before the desktop dimming.
        assert(pixels[ScreenPhoto::COUNT - 1] == 0x6250);
#ifdef FASTBEE_TEST_JC_RASTER
        renderPage(snapshot, "photo");
        renderPage(snapshot, "photo-edit", true);
        renderPage(snapshot, "photo-recheck");
        assert(readFile("photo.rgb") == readFile("photo-recheck.rgb"));
        assert(readFile("photo.rgb") != readFile("photo-edit.rgb"));
#endif
        assert(manager.getActiveSnapshot(snapshot, cache) && snapshot.photo == pixels && cache.rebuildCount() == 1);
        loaded["pages"][4].remove("photo");
        assert(manager.saveConfig(loaded.as<JsonVariantConst>(), 3, error) == Result::SAVED);
        assert(manager.getActiveSnapshot(snapshot, cache) && !snapshot.photo);
        return 0;
    }
    if (mode == "edited-save") {
        using Result = ScreenPanelManager::SaveResult;
        g_mockFiles[path] = readFile("desktop-envelope.json").c_str();
        const auto original = g_mockFiles;
        assert(manager.initialize());
        assert(manager.saveConfig(input.as<JsonVariantConst>(), 1, error) == Result::REVISION_CONFLICT);
        assert(g_mockFiles == original);
        for (const char* field : {"background", "target"}) {
            JsonDocument bad(input);
            if (!strcmp(field, "background")) bad["pages"][4]["background"]["presetId"] = "broken";
            else bad["pages"][4]["cards"][0]["pageId"] = "removed";
            assert(manager.saveConfig(bad.as<JsonVariantConst>(), 2, error) == Result::INVALID_CONFIG);
            assert(g_mockFiles == original);
        }
        assert(manager.saveConfig(input.as<JsonVariantConst>(), 2, error) == Result::SAVED);
        const auto& bytes = g_mockFiles.at(path);
        std::ofstream output(envelopeFile, std::ios::binary);
        output.write(bytes.c_str(), bytes.length());
        output.close();
        assert(output);
        return 0;
    }
    if (mode == "save" || mode == "desktop-save") {
        const auto before = g_mockFiles;
        assert(manager.initialize());
        if (!desktop) checkStarter(manager);
        assert(g_mockFiles == before);
        using Result = ScreenPanelManager::SaveResult;
        if (manager.saveConfig(input.as<JsonVariantConst>(), 1, error) != Result::SAVED) {
            fprintf(stderr, "JC save: %s\n", error.c_str());
            return 2;
        }
        const auto saved = g_mockFiles;
        input["pages"][0]["cards"][0]["rect"]["x"] = 1024;
        assert(manager.saveConfig(input.as<JsonVariantConst>(), 2, error) == Result::INVALID_CONFIG);
        assert(!error.isEmpty() && g_mockFiles == saved);
        const auto& bytes = saved.at(path);
        JsonDocument envelope;
        assert(!deserializeJson(envelope, bytes.c_str(), bytes.length()));
        assert(envelope["storageVersion"] == 1 && envelope["revision"] == 2);
        assert(envelope["config"].as<JsonVariantConst>() == normalized.as<JsonVariantConst>());
        std::ofstream output(envelopeFile, std::ios::binary);
        output.write(bytes.c_str(), bytes.length());
        output.close();
        assert(output);
        return 0;
    }
    assert(mode == "boot" || mode == "desktop-boot" || mode == "edited-boot");
    g_mockFiles[path] = readFile(envelopeFile).c_str();
    const auto before = g_mockFiles;
    assert(manager.initialize());
    JsonDocument loaded;
    uint32_t revision = 0;
    bool persisted = false;
    assert(manager.copyConfig(loaded, revision, persisted) && persisted && revision == (edited ? 3U : 2U));
    assert(loaded.as<JsonVariantConst>() == normalized.as<JsonVariantConst>());
    assert(!manager.setActivePage("missing"));
    ScreenPanelSnapshot snapshot;
    ScreenPanelSnapshotCache cache;
    if (desktop) {
        assert(manager.getActiveSnapshot(snapshot, cache));
        assert(snapshot.pageCount == 5 && snapshot.activePageIndex == 4 && snapshot.cardCount == 21);
        const auto& page = snapshot.pages[4];
        assert(page.cardCount == 4 && !strcmp(page.id, "apps"));
        assert(!manager.setActivePage(snapshot, "missing"));
        assert(!manager.setActivePage(snapshot, nullptr));
        --snapshot.revision;
        assert(!manager.setActivePage(snapshot, snapshot.pages[0].id));
        ++snapshot.revision;
        // A second contact on the old frame must not override a pending switch.
        for (int cycle = 0; cycle < 32; ++cycle) {
            const auto index = cycle % 4;
            assert(manager.setActivePage(snapshot, snapshot.pages[index].id));
            assert(!manager.setActivePage(snapshot, "apps"));
            assert(manager.getActiveSnapshot(snapshot, cache) && snapshot.activePageIndex == index);
            assert(manager.setActivePage(snapshot, "apps"));
            assert(manager.getActiveSnapshot(snapshot, cache) && snapshot.activePageIndex == 4);
        }
        assert(cache.rebuildCount() == 1 && g_mockFiles == before);
        if (edited) {
            if (strcmp(page.backgroundPresetId, "lake") || strcmp(snapshot.backgroundPresetId, "grid")) {
                fprintf(stderr, "desktop background mismatch\n");
                return 4;
            }
            const auto& first = snapshot.cards[page.firstCard];
            const auto& second = snapshot.cards[page.firstCard + 1];
            assert(!strcmp(first.title, "查看详情") && !strcmp(second.title, first.title));
            assert(!strcmp(first.iconId, "app-clock") && !strcmp(second.iconId, "app-line"));
            if (strcmp(first.targetPageId, "media") || strcmp(second.targetPageId, "display")) {
                fprintf(stderr, "desktop target mismatch\n");
                return 3;
            }
            assert(!first.controlRef[0] && !first.systemActionId[0]);
#ifdef FASTBEE_TEST_JC_RASTER
            renderPage(snapshot, "edited");
#endif
            for (const auto* target : {"media", "display"}) {
                assert(manager.setActivePage(snapshot, target));
                assert(manager.getActiveSnapshot(snapshot, cache));
                assert(!strcmp(snapshot.pages[snapshot.activePageIndex].id, target));
                assert(manager.setActivePage(snapshot, "apps") && manager.getActiveSnapshot(snapshot, cache));
                assert(snapshot.activePageIndex == 4 && snapshot.revision == 3);
            }
            assert(g_mockFiles == before && cache.rebuildCount() == 1);
            printf("edited revision=%u\n", revision);
            return 0;
        }
        assert(!strcmp(page.backgroundPresetId, "dusk"));
#ifdef FASTBEE_TEST_JC_RASTER
        renderPage(snapshot, "apps");
#endif
        constexpr const char* icons[] = {"app-home", "app-line", "app-settings", "app-local-audio"};
        for (unsigned i = 0; i < 4; ++i) {
            const auto& entry = snapshot.cards[page.firstCard + i];
            assert(entry.kind == ScreenCardKind::PAGE_LINK && entry.interactive);
            assert(!strcmp(entry.iconId, icons[i]) && !strcmp(entry.targetPageId, snapshot.pages[i].id));
            assert(!entry.controlRef[0] && !entry.systemActionId[0]);
            assert(manager.setActivePage(snapshot, entry.targetPageId));
            assert(manager.getActiveSnapshot(snapshot, cache) && snapshot.activePageIndex == i);
#ifdef FASTBEE_TEST_JC_RASTER
            // Match the starter's deterministic sample values for the full-frame comparison.
            const auto& targetPage = snapshot.pages[i];
            for (unsigned n = 0; n < targetPage.cardCount; ++n) {
                auto& card = snapshot.cards[targetPage.firstCard + n];
                if (!strcmp(card.sourceRef, "system.uptime") || !strcmp(card.sourceRef, "system.freeHeap")) {
                    assert(card.quality == ScreenValueQuality::GOOD);
                    card.quality = ScreenValueQuality::UNKNOWN;
                    card.value[0] = '\0';
                    card.updatedMs = 0;
                }
            }
            renderPage(snapshot, (std::string("apps-") + snapshot.pages[i].id).c_str());
#endif
            assert(manager.setActivePage(snapshot, "apps"));
            assert(manager.getActiveSnapshot(snapshot, cache) && snapshot.activePageIndex == 4);
        }
        assert(g_mockFiles == before && cache.rebuildCount() == 1);
        printf("JC desktop revision=%u cards=%u normalized=%zu\n", revision, snapshot.cardCount, measureJson(normalized));
        return 0;
    }
    for (size_t index = 0; index < 5; ++index) {
        if (index) assert(manager.setActivePage(snapshot.bottomNavPageIds[index].data()));
        assert(manager.getActiveSnapshot(snapshot, cache));
        checkPage(snapshot, index);
        assert(cache.rebuildCount() == 1 && cache.refreshedCardCount() == snapshot.pages[index].cardCount);
    }
    assert(g_mockFiles == before);
    assert(!snapshot.compactNavigation && !loaded["settings"]["compactNavigation"].is<bool>());
    {
        using Result = ScreenPanelManager::SaveResult;
        auto settings = loaded["settings"].as<JsonObject>();
        const auto* home = settings["homePageId"].as<const char*>();
        const std::string first = home;
        auto pinned = settings["bottomNavPageIds"].to<JsonArray>();
        const auto rejected = [&]() {
            assert(manager.saveConfig(loaded.as<JsonVariantConst>(), 2, error) == Result::INVALID_CONFIG);
            assert(g_mockFiles == before && manager.getActiveSnapshot(snapshot, cache));
            assert(snapshot.revision == 2 && !snapshot.compactNavigation);
        };
        settings["compactNavigation"] = "true";
        rejected();
        settings["compactNavigation"] = true;
        rejected();
        pinned.add(snapshot.pages[2].id);
        rejected();
        pinned.clear();
        pinned.add(first.c_str());
        pinned.add(first.c_str());
        rejected();
        pinned.remove(1);
        pinned.add("missing");
        rejected();
        pinned.remove(1);
        pinned.add(snapshot.pages[3].id);
        assert(manager.saveConfig(loaded.as<JsonVariantConst>(), 2, error) == Result::SAVED);
        assert(manager.getActiveSnapshot(snapshot, cache) && snapshot.compactNavigation);
        assert(snapshot.bottomNavCount == 2 && first == snapshot.bottomNavPageIds[0].data());
        assert(!strcmp(snapshot.bottomNavPageIds[1].data(), snapshot.pages[3].id));
        JsonDocument envelope;
        assert(!deserializeJson(envelope, g_mockFiles.at(path).c_str()));
        assert(envelope["config"]["settings"]["compactNavigation"] == true);
        settings.remove("compactNavigation");
        assert(manager.saveConfig(loaded.as<JsonVariantConst>(), 3, error) == Result::SAVED);
        assert(manager.getActiveSnapshot(snapshot, cache) && !snapshot.compactNavigation);
        assert(snapshot.bottomNavCount == 2);
    }
    printf("JC revision=%u pages=%u cards=%u normalized=%zu envelope=%zu nativeArena=%zu\n",
           revision, snapshot.pageCount, snapshot.cardCount, measureJson(loaded),
           before.at(path).length(), snapshot.storage.bytes);
}
