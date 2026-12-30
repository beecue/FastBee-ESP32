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
    assert(draft["settings"]["brightnessPercent"] == 55 && draft["settings"]["homePageId"] == "desk");
    assert(measureJson(draft) + 128 < ScreenPanelManager::MAX_CONFIG_BYTES);
    std::string text;
    serializeJson(draft, text);
    std::ofstream layout("starter.json", std::ios::binary);
    layout << text;
    layout.close();
    assert(layout);
#if FASTBEE_JC_V3_APP
    const char* ids[] = {"desk", "health", "display", "media"};
    const unsigned counts[] = {5, 5, 4, 3};
    JsonDocument invalid;
    invalid.set(draft);
    invalid["pages"][3]["cards"][0]["requireConfirmation"] = true;
    assert(!manager.validateCandidate(invalid.as<JsonVariantConst>(), checked, error));
    invalid.set(draft);
    invalid["pages"][3]["cards"][1]["systemActionId"] = "jc-snapshot";
    assert(!manager.validateCandidate(invalid.as<JsonVariantConst>(), checked, error));
#else
    const char* ids[] = {"desk", "health", "display"};
    const unsigned counts[] = {5, 5, 4};
#endif
    constexpr unsigned pageCount = sizeof(ids) / sizeof(ids[0]);
    ScreenPanelSnapshot snapshot;
    ScreenPanelSnapshotCache cache;
    for (unsigned i = 0; i < pageCount; ++i) {
        if (i) assert(manager.setActivePage(ids[i]));
        assert(manager.getActiveSnapshot(snapshot, cache));
        assert(snapshot.activePageIndex == i && snapshot.pageCount == pageCount && snapshot.cardCount == (pageCount == 4 ? 17 : 14));
        const auto& page = snapshot.pages[i];
        assert(!strcmp(page.id, ids[i]) && !strcmp(snapshot.bottomNavPageIds[i].data(), ids[i]));
        assert(page.cardCount == counts[i] && page.logicalWidth == 1024 && page.logicalHeight == 600);
        for (unsigned j = 0; j < page.cardCount; ++j) {
            auto& card = snapshot.cards[page.firstCard + j];
            assert(!card.controlRef[0] && card.kind != ScreenCardKind::CONTROL);
#if FASTBEE_JC_V3_APP
            if (i == 3) {
                const char* expected[] = {"jc-snapshot", "local-audio", "volume"};
                assert(card.kind == ScreenCardKind::SYSTEM && !strcmp(card.systemActionId, expected[j]));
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
}

int main(int argc, char** argv) {
    assert(argc == 2);
    const std::string mode(argv[1]);
    const bool edited = mode == "edited-save" || mode == "edited-boot";
    const bool desktop = edited || mode == "desktop-save" || mode == "desktop-boot";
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
                assert(manager.setActivePage(target));
                assert(manager.getActiveSnapshot(snapshot, cache));
                assert(!strcmp(snapshot.pages[snapshot.activePageIndex].id, target));
                assert(manager.setActivePage("apps") && manager.getActiveSnapshot(snapshot, cache));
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
            assert(manager.setActivePage(entry.targetPageId));
            assert(manager.getActiveSnapshot(snapshot, cache) && snapshot.activePageIndex == i);
#ifdef FASTBEE_TEST_JC_RASTER
            renderPage(snapshot, (std::string("apps-") + snapshot.pages[i].id).c_str());
#endif
            assert(manager.setActivePage("apps"));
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
    printf("JC revision=%u pages=%u cards=%u normalized=%zu envelope=%zu nativeArena=%zu\n",
           revision, snapshot.pageCount, snapshot.cardCount, measureJson(loaded),
           before.at(path).length(), snapshot.storage.bytes);
}
