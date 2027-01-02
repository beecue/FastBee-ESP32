#include <unity.h>

#ifdef UNIT_TEST

#define FASTBEE_ENABLE_POINT_HISTORY 0
#define FASTBEE_ENABLE_REMOTE_RESOURCES 0
#define FASTBEE_ENABLE_SCREEN_PANEL 1

#define FASTBEE_TEST_OFFLINE_PANEL 1
#include "helpers/ScreenPanelNativeDependencies.h"
// Give the test separate manager instances so only MockLittleFS survives a simulated reboot.
#define private public
#include "core/ScreenPanelManager.h"
#undef private

// Native tests do not build src/. Compile the implementation in this one test
// translation unit so the public validator is exercised rather than mirrored.
#include "../src/network/FixedJsonField.cpp"
#include "../src/core/ScreenPanelManager.cpp"

namespace {

JsonDocument baseConfig() {
    JsonDocument doc;
    const char* json = R"json({
        "schemaVersion":1,
        "displayRef":null,
        "settings":{
            "brightnessPercent":70,
            "idleSleepSeconds":120,
            "homePageId":"home",
            "themeId":"dark",
            "background":{"presetId":"solid"},
            "allowSystemRestart":false
        },
        "pages":[{
            "id":"home",
            "title":"Home",
            "layoutId":"mixed-grid",
            "layoutMode":"canvas",
            "logicalWidth":480,
            "logicalHeight":480,
            "rotation":0,
            "cards":[]
        }]
    })json";
    TEST_ASSERT_FALSE(static_cast<bool>(deserializeJson(doc, json)));
    return doc;
}

JsonObject addCard(JsonDocument& config, const char* id, const char* kind,
                   const char* visual, int x, int y, int w, int h) {
    JsonObject card = config["pages"][0]["cards"].add<JsonObject>();
    card["id"] = id;
    card["kind"] = kind;
    card["visualType"] = visual;
    card["title"] = id;
    card["rect"]["x"] = x;
    card["rect"]["y"] = y;
    card["rect"]["w"] = w;
    card["rect"]["h"] = h;
    return card;
}

void test_screen_panel_preflight_checks_live_contracts_without_persisting() {
    ScreenPanelManager& manager = ScreenPanelManager::instance();
    const auto revision = manager.revision();
    const bool persisted = manager.hasPersistedConfig();
    JsonDocument config = baseConfig(), normalized;
    JsonObject card = addCard(config, "rssi", "data", "gauge", 0, 0, 240, 160);
    card["sourceRef"] = "system.wifiRssi";
    card["rangeMin"] = -110;
    card["rangeMax"] = 0;
    card["unit"] = "dBm";
    String error;
    TEST_ASSERT_TRUE_MESSAGE(manager.validateCandidate(config.as<JsonVariantConst>(), normalized, error), error.c_str());
    card["unit"] = "V";
    TEST_ASSERT_FALSE(manager.validateCandidate(config.as<JsonVariantConst>(), normalized, error));
    TEST_ASSERT_TRUE(error.indexOf("unit mismatch") >= 0);
    TEST_ASSERT_EQUAL_UINT32(revision, manager.revision());
    TEST_ASSERT_EQUAL(persisted, manager.hasPersistedConfig());

    PeriphExecRule rule;
    rule.id = "fan";
    rule.allowPanelControl = true;
    rule.enabled = false;
    ExecAction action;
    action.actionType = static_cast<uint8_t>(ExecActionType::ACTION_HIGH);
    action.targetPeriphId = "fanPin";
    action.useReceivedValue = false;
    rule.actions.push_back(action);
    JsonDocument control;
    control["visualType"] = "action";
    control["bindingFingerprint"] = "00000000";
    TEST_ASSERT_FALSE(manager.validateMigrationControl(rule, control.as<JsonObjectConst>(), error));
    TEST_ASSERT_EQUAL_STRING("MIGRATION_PANEL_RULE_UNSAFE", error.c_str());
    rule.enabled = true;
    TEST_ASSERT_FALSE(manager.validateMigrationControl(rule, control.as<JsonObjectConst>(), error));
    TEST_ASSERT_EQUAL_STRING("MIGRATION_PANEL_BINDING_CHANGED", error.c_str());
}

void test_screen_panel_normalized_byte_limit_preserves_previous_input() {
    JsonDocument config = baseConfig(), normalized;
    config["displayRef"] = "screen";
    config["settings"]["homePageId"] = "p0";
    auto pages = config["pages"].to<JsonArray>();
    for (int index = 0; index < 8; ++index) {
        JsonObject page = pages.add<JsonObject>();
        page["id"] = std::string("p") + std::to_string(index);
        page["title"] = "设备页";
        page["logicalWidth"] = 1024;
        page["logicalHeight"] = 600;
        page["layoutMode"] = "canvas";
        page["layoutId"] = "mixed-grid";
        page["rotation"] = 0;
        for (int i = 0; i < 3; ++i) {
            auto card = page["cards"].add<JsonObject>();
            card["id"] = std::string("bar") + std::to_string(index * 3 + i);
            card["kind"] = "data";
            card["visualType"] = "bar";
            card["title"] = "值";
            card["precision"] = 1;
            card["unit"] = "V";
            for (int j = 0; j < 4; ++j) {
                auto ref = std::string("sensor.") + std::to_string(j) + "." + std::string(76, 's');
                if (!j) card["sourceRef"] = ref;
                card["sourceRefs"].add(ref);
            }
            card["rangeMin"] = 0;
            card["rangeMax"] = 100;
            card["rect"]["x"] = 8 + i * 334;
            card["rect"]["y"] = 12;
            card["rect"]["w"] = 320;
            card["rect"]["h"] = 438;
            for (auto key : {"background", "card", "text", "accent"}) card["palette"][key] = "#334455";
        }
    }
    String error;
    const auto valid = [&]() {
        return ScreenPanelManager::validateConfig(config.as<JsonVariantConst>(), normalized, error);
    };
    TEST_ASSERT_TRUE(valid());
    size_t remaining = ScreenPanelManager::MAX_CONFIG_BYTES - measureJson(normalized);
    for (auto page : pages) {
        for (JsonObject card : page["cards"].as<JsonArray>()) {
            const auto extra = std::min<size_t>(60, remaining);
            card["title"] = std::string("值") + std::string(extra, 'y');
            remaining -= extra;
        }
    }
    TEST_ASSERT_EQUAL_UINT32(0, remaining);
    TEST_ASSERT_TRUE(valid());
    TEST_ASSERT_EQUAL_UINT32(ScreenPanelManager::MAX_CONFIG_BYTES, measureJson(normalized));
    auto last = pages[7]["cards"][2].as<JsonObject>();
    const auto title = last["title"].as<std::string>();
    last["title"] = title + "X";
    TEST_ASSERT_FALSE(valid());
    TEST_ASSERT_TRUE(error.indexOf("too large") >= 0);
    last["title"] = title;
    TEST_ASSERT_TRUE(valid());
}

// Exercise the actual save path with built-in sources only. Escaped quotes let
// a legal UTF-8 title approach the byte limit without exceeding its 64 B cap.
JsonDocument makePanelStorageFixture() {
    JsonDocument config = baseConfig();
    auto pages = config["pages"].to<JsonArray>();
    auto decorate = [](JsonObject item) {
        item["pixelArt"] = std::string(64, 'A');
        for (auto key : {"background", "card", "text", "accent"}) item["palette"][key] = "#334455";
    };
    for (int i = 0; i < 8; ++i) {
        const auto id = std::string(39, 'p') + std::to_string(i);
        auto page = pages.add<JsonObject>();
        page["id"] = id;
        if (!i) config["settings"]["homePageId"] = id;
        page["title"] = std::string("页") + std::string(60, '"');
        page["layoutMode"] = "canvas";
        page["logicalWidth"] = 1024;
        page["logicalHeight"] = 600;
        page["themeId"] = "high-contrast";
        page["background"]["presetId"] = "solid";
        decorate(page);
        for (int j = 0; j < 3; ++j) {
            auto card = page["cards"].add<JsonObject>();
            card["id"] = std::string(38, 'b') + std::to_string(i) + std::to_string(j);
            card["iconId"] = std::string(24, 'i');
            card["kind"] = "data";
            card["visualType"] = "value";
            card["sourceRef"] = "system.freeHeap";
            card["unit"] = "free heap (byte)";
            card["title"] = "值";
            card["rangeMin"] = 100000000;
            card["rangeMax"] = 999999999;
            card["highAt"] = 888888888;
            card["highColor"] = "#CC3333";
            card["rect"]["x"] = 8 + j * 334;
            card["rect"]["y"] = 12;
            card["rect"]["w"] = 320;
            card["rect"]["h"] = 438;
            decorate(card);
        }
    }
    return config;
}

void test_screen_panel_storage_limit_preserves_and_recovers_last_commit() {
    using Result = ScreenPanelManager::SaveResult;
    const char* path = ScreenPanelManager::CONFIG_FILE;
    const String backup = String(path) + ".bak";
    LittleFS.remove(path);
    LittleFS.remove(backup);
    ScreenPanelManager writer;
    writer._mutex = xSemaphoreCreateRecursiveMutex();
    String error;
    auto save = [&](ScreenPanelManager& manager, const JsonDocument& candidate, uint32_t revision) {
        allowPanelNativeRuntimeDependencies() = true;
        const auto result = manager.saveConfig(candidate.as<JsonVariantConst>(), revision, error);
        allowPanelNativeRuntimeDependencies() = false;
        return result;
    };
    JsonDocument original = baseConfig(), oldLayout;
    TEST_ASSERT_TRUE(ScreenPanelManager::validateConfig(original.as<JsonVariantConst>(), oldLayout, error));
    TEST_ASSERT_TRUE_MESSAGE(save(writer, original, 1) == Result::SAVED, error.c_str());
    const auto previous = g_mockFiles.at(path);

    JsonDocument config = makePanelStorageFixture(), normalized;
    auto pages = config["pages"].as<JsonArray>();
    JsonDocument envelope;
    TEST_ASSERT_FALSE(static_cast<bool>(deserializeJson(envelope, previous.c_str())));
    TEST_ASSERT_TRUE_MESSAGE(writer.validateCandidate(config.as<JsonVariantConst>(), normalized, error), error.c_str());
    envelope["revision"] = 3;
    envelope["config"].set(normalized);
    size_t remaining = ScreenPanelManager::MAX_CONFIG_BYTES - measureJson(envelope);
    for (JsonObject page : pages) {
        for (JsonObject card : page["cards"].as<JsonArray>()) {
            const auto extra = std::min<size_t>(120, remaining);
            card["title"] = std::string("值") + std::string(extra / 2, '"') + std::string(extra % 2, 'x');
            remaining -= extra;
        }
    }
    TEST_ASSERT_EQUAL_UINT32(0, remaining);
    TEST_ASSERT_TRUE_MESSAGE(writer.validateCandidate(config.as<JsonVariantConst>(), normalized, error), error.c_str());
    TEST_ASSERT_TRUE_MESSAGE(save(writer, config, 2) == Result::SAVED, error.c_str());
    const auto committed = g_mockFiles.at(path);
    // Revision 3 uses one decimal digit, making the storage wrapper exactly 64 bytes.
    TEST_ASSERT_EQUAL_UINT32(ScreenPanelManager::MAX_CONFIG_BYTES - 64, measureJson(normalized));
    TEST_ASSERT_EQUAL_UINT32(ScreenPanelManager::MAX_CONFIG_BYTES, committed.length());
    TEST_ASSERT_EQUAL_STRING(previous.c_str(), g_mockFiles.at(backup).c_str());

    ScreenPanelManager reopened;
    reopened._mutex = xSemaphoreCreateRecursiveMutex();
    TEST_ASSERT_TRUE(reopened.initialize());
    JsonDocument out;
    bool persisted = false;
    uint32_t revision = 0;
    TEST_ASSERT_TRUE(reopened.copyConfig(out, revision, persisted));
    TEST_ASSERT_TRUE(persisted && revision == 3 && out.as<JsonVariantConst>() == normalized.as<JsonVariantConst>());
    auto last = pages[7]["cards"][2].as<JsonObject>();
    last["title"] = last["title"].as<std::string>() + "X";
    TEST_ASSERT_TRUE(ScreenPanelManager::validateConfig(config.as<JsonVariantConst>(), out, error));
    TEST_ASSERT_EQUAL_UINT32(measureJson(normalized) + 1, measureJson(out));
    TEST_ASSERT_FALSE(reopened.validateCandidate(config.as<JsonVariantConst>(), out, error));
    TEST_ASSERT_EQUAL_STRING("Screen panel storage capacity exceeded", error.c_str());
    TEST_ASSERT_TRUE(save(reopened, config, 3) == Result::INVALID_CONFIG);
    TEST_ASSERT_EQUAL_STRING("Screen panel storage capacity exceeded", error.c_str());
    TEST_ASSERT_EQUAL_UINT32(3, reopened.revision());
    TEST_ASSERT_EQUAL_STRING(committed.c_str(), g_mockFiles.at(path).c_str());
    TEST_ASSERT_EQUAL_STRING(previous.c_str(), g_mockFiles.at(backup).c_str());
    TEST_ASSERT_FALSE(LittleFS.exists(String(path) + ".tmp"));
    TEST_ASSERT_TRUE(reopened.releaseActiveLayout());
    TEST_ASSERT_TRUE(reopened.copyConfig(out, revision, persisted));
    TEST_ASSERT_TRUE(persisted && revision == 3 && out.as<JsonVariantConst>() == normalized.as<JsonVariantConst>());

    // A user-approved rollback saves the prior layout as a new revision.
    TEST_ASSERT_TRUE_MESSAGE(save(reopened, oldLayout, 3) == Result::SAVED, error.c_str());
    ScreenPanelManager rolledBack;
    TEST_ASSERT_TRUE(rolledBack.copyConfig(out, revision, persisted));
    TEST_ASSERT_TRUE(persisted && revision == 4 && out.as<JsonVariantConst>() == oldLayout.as<JsonVariantConst>());
    TEST_ASSERT_EQUAL_STRING(committed.c_str(), g_mockFiles.at(backup).c_str());

    // A damaged primary on the next boot must recover even an exact-limit backup.
    g_mockFiles[path] = "{";
    ScreenPanelManager recovered;
    TEST_ASSERT_TRUE(recovered.copyConfig(out, revision, persisted));
    TEST_ASSERT_TRUE(persisted && revision == 3 && out.as<JsonVariantConst>() == normalized.as<JsonVariantConst>());
    TEST_ASSERT_EQUAL_STRING(committed.c_str(), g_mockFiles.at(backup).c_str());
    LittleFS.remove(path);
    LittleFS.remove(backup);
}

void test_screen_panel_normalizes_a_valid_bounded_config() {
    JsonDocument config = baseConfig();
    JsonObject card = addCard(config, "temperature", "data", "value",
                              0, 0, 160, 80);
    card["sourceRef"] = "sensor.room.temperature";

    JsonDocument normalized;
    String error;
    TEST_ASSERT_TRUE(ScreenPanelManager::validateConfig(
        config.as<JsonVariantConst>(), normalized, error));
    TEST_ASSERT_TRUE(error.isEmpty());
    TEST_ASSERT_EQUAL_UINT32(70, normalized["settings"]["brightnessPercent"]);
    TEST_ASSERT_TRUE(normalized["settings"]["touchBeepEnabled"].as<bool>());
    TEST_ASSERT_EQUAL_UINT32(60, normalized["settings"]["controlConfirmIdleSeconds"]);
    TEST_ASSERT_EQUAL_STRING(
        "value", normalized["pages"][0]["cards"][0]["visualType"]);
    TEST_ASSERT_TRUE(normalized["settings"]["palette"].isUnbound());
    config["settings"]["palette"]["background"] = "#102030";
    config["pages"][0]["palette"]["text"] = "#FFffff";
    card["palette"]["accent"] = "#00Cc88";
    card["highAt"] = -2.5;
    card["highColor"] = "#F00000";
    card["pixelArt"] = "80010000000000000000000000000000000000000000000000000000000000FF";
    TEST_ASSERT_TRUE(ScreenPanelManager::validateConfig(config.as<JsonVariantConst>(), normalized, error));
    JsonDocument roundTrip;
    TEST_ASSERT_TRUE(ScreenPanelManager::validateConfig(normalized.as<JsonVariantConst>(), roundTrip, error));
    TEST_ASSERT_TRUE(normalized.as<JsonVariantConst>() == roundTrip.as<JsonVariantConst>());
    card["highAt"] = "30";
    TEST_ASSERT_FALSE(ScreenPanelManager::validateConfig(config.as<JsonVariantConst>(), normalized, error));
    card.remove("highAt");
    TEST_ASSERT_FALSE(ScreenPanelManager::validateConfig(config.as<JsonVariantConst>(), normalized, error));
    card.remove("highColor");
    card["palette"]["accent"] = nullptr;
    TEST_ASSERT_FALSE(ScreenPanelManager::validateConfig(config.as<JsonVariantConst>(), normalized, error));
}

void test_screen_panel_touch_preferences_and_widgets_are_bounded() {
    JsonDocument config = baseConfig(), normalized;
    String error;
    config["settings"]["touchBeepEnabled"] = false;
    for (int value : {15, 60, 600}) {
        config["settings"]["controlConfirmIdleSeconds"] = value;
        TEST_ASSERT_TRUE(ScreenPanelManager::validateConfig(config.as<JsonVariantConst>(), normalized, error));
        TEST_ASSERT_EQUAL_INT(value, normalized["settings"]["controlConfirmIdleSeconds"].as<int>());
        TEST_ASSERT_FALSE(normalized["settings"]["touchBeepEnabled"].as<bool>());
    }
    for (int value : {-1, 0, 14, 601}) {
        config["settings"]["controlConfirmIdleSeconds"] = value;
        TEST_ASSERT_FALSE(ScreenPanelManager::validateConfig(config.as<JsonVariantConst>(), normalized, error));
    }
    config["settings"]["controlConfirmIdleSeconds"] = 60;
    config["settings"]["touchBeepEnabled"] = 1;
    TEST_ASSERT_FALSE(ScreenPanelManager::validateConfig(config.as<JsonVariantConst>(), normalized, error));
    config["settings"]["touchBeepEnabled"] = true;
    JsonObject card = addCard(config, "beep", "system", "switch", 16, 16, 448, 80);
    card["systemActionId"] = "touch-beep";
    TEST_ASSERT_TRUE(ScreenPanelManager::validateConfig(config.as<JsonVariantConst>(), normalized, error));
    card["systemActionId"] = "sleep-time"; card["visualType"] = "switch";
    TEST_ASSERT_TRUE(ScreenPanelManager::validateConfig(config.as<JsonVariantConst>(), normalized, error));
    card["visualType"] = "select";
    TEST_ASSERT_TRUE(ScreenPanelManager::validateConfig(config.as<JsonVariantConst>(), normalized, error));
    card["systemActionId"] = "touch-beep"; card["visualType"] = "action";
    TEST_ASSERT_FALSE(ScreenPanelManager::validateConfig(config.as<JsonVariantConst>(), normalized, error));
    card["systemActionId"] = "confirm-idle"; card["visualType"] = "select";
    TEST_ASSERT_TRUE(ScreenPanelManager::validateConfig(config.as<JsonVariantConst>(), normalized, error));
    card["visualType"] = "switch";
    TEST_ASSERT_FALSE(ScreenPanelManager::validateConfig(config.as<JsonVariantConst>(), normalized, error));
    TEST_ASSERT_FALSE(ScreenPanelManager::instance().queueSetting("touchBeepEnabled", 2, error));
    TEST_ASSERT_EQUAL_STRING("Invalid screen setting", error.c_str());
    TEST_ASSERT_FALSE(ScreenPanelManager::instance().queueSetting("controlConfirmIdleSeconds", 14, error));
    TEST_ASSERT_EQUAL_STRING("Invalid screen setting", error.c_str());
    config = baseConfig();
    JsonObject motor = addCard(config, "motor", "control", "motor", 16, 16, 448, 400);
    motor["controlRef"] = "motor.test"; motor["requireConfirmation"] = false;
    TEST_ASSERT_TRUE(ScreenPanelManager::validateConfig(config.as<JsonVariantConst>(), normalized, error));
    TEST_ASSERT_FALSE(normalized["pages"][0]["cards"][0]["requireConfirmation"].as<bool>());
    motor["requireConfirmation"] = true;
    TEST_ASSERT_TRUE(ScreenPanelManager::validateConfig(config.as<JsonVariantConst>(), normalized, error));
    TEST_ASSERT_TRUE(normalized["pages"][0]["cards"][0]["requireConfirmation"].as<bool>());
    motor["requireConfirmation"] = "false";
    TEST_ASSERT_FALSE(ScreenPanelManager::validateConfig(config.as<JsonVariantConst>(), normalized, error));
    TEST_ASSERT_TRUE(error.indexOf("requireConfirmation must be boolean") >= 0);
}

void test_screen_panel_rejects_unknown_fields_and_page_overflow() {
    JsonDocument config = baseConfig();
    config["unexpected"] = true;
    JsonDocument normalized;
    String error;
    TEST_ASSERT_FALSE(ScreenPanelManager::validateConfig(
        config.as<JsonVariantConst>(), normalized, error));
    TEST_ASSERT_TRUE(error.indexOf("unknown field") >= 0);

    config = baseConfig();
    JsonArray pages = config["pages"].as<JsonArray>();
    for (int i = 1; i < 8; ++i) {
        JsonObject page = pages.add<JsonObject>();
        page["id"] = String("page-") + i;
        page["title"] = "Page";
        page["cards"].to<JsonArray>();
    }
    TEST_ASSERT_TRUE(ScreenPanelManager::validateConfig(
        config.as<JsonVariantConst>(), normalized, error));
    TEST_ASSERT_EQUAL_UINT32(8, normalized["pages"].size());
    JsonObject extra = pages.add<JsonObject>();
    extra["id"] = "page-overflow";
    extra["title"] = "Overflow";
    extra["cards"].to<JsonArray>();
    TEST_ASSERT_FALSE(ScreenPanelManager::validateConfig(
        config.as<JsonVariantConst>(), normalized, error));
    TEST_ASSERT_TRUE(error.indexOf("1 to 8 pages") >= 0);
}

void test_screen_panel_allows_inert_templates_but_rejects_bad_references() {
    JsonDocument config = baseConfig();
    auto weather = addCard(config, "weather", "weather", "weather", 0, 0, 220, 120);
    weather["sourceRef"] = "";
    auto action = addCard(config, "action", "control", "action", 0, 140, 220, 80);
    action["controlRef"] = "";
    auto toggle = addCard(config, "switch", "control", "switch", 0, 240, 220, 80);
    toggle["controlRef"] = "";
    JsonDocument normalized;
    String error;
    TEST_ASSERT_TRUE(ScreenPanelManager::validateConfig(config.as<JsonVariantConst>(), normalized, error));
    weather["sourceRef"] = "https://not-a-source";
    TEST_ASSERT_FALSE(ScreenPanelManager::validateConfig(config.as<JsonVariantConst>(), normalized, error));
    weather["sourceRef"] = "";
    action["controlRef"] = 123;
    TEST_ASSERT_FALSE(ScreenPanelManager::validateConfig(config.as<JsonVariantConst>(), normalized, error));
    action["controlRef"] = "";
    weather["kind"] = "data";
    weather["visualType"] = "value";
    TEST_ASSERT_FALSE(ScreenPanelManager::validateConfig(config.as<JsonVariantConst>(), normalized, error));
}

void test_screen_panel_rejects_overlap_and_too_many_series() {
    JsonDocument config = baseConfig();
    addCard(config, "clock-a", "clock", "clock", 0, 0, 100, 100);
    addCard(config, "clock-b", "clock", "clock", 50, 50, 100, 100);
    JsonDocument normalized;
    String error;
    TEST_ASSERT_FALSE(ScreenPanelManager::validateConfig(
        config.as<JsonVariantConst>(), normalized, error));
    TEST_ASSERT_TRUE(error.indexOf("overlaps") >= 0);

    config = baseConfig();
    JsonObject chart = addCard(config, "bars", "chart", "bar",
                               0, 0, 300, 180);
    chart["sourceRef"] = "source.primary";
    JsonArray sources = chart["sourceRefs"].to<JsonArray>();
    for (int i = 0; i < 5; ++i) sources.add(String("source.") + i);
    TEST_ASSERT_FALSE(ScreenPanelManager::validateConfig(
        config.as<JsonVariantConst>(), normalized, error));
    TEST_ASSERT_TRUE(error.indexOf("at most 4") >= 0);
}

void test_screen_panel_restart_requires_permission_and_confirmation() {
    JsonDocument config = baseConfig();
    JsonObject restart = addCard(config, "restart", "system", "action",
                                 0, 0, 120, 64);
    restart["systemActionId"] = "restart";
    restart["requireConfirmation"] = true;
    JsonDocument normalized;
    String error;
    TEST_ASSERT_FALSE(ScreenPanelManager::validateConfig(
        config.as<JsonVariantConst>(), normalized, error));

    config["settings"]["allowSystemRestart"] = true;
    TEST_ASSERT_TRUE(ScreenPanelManager::validateConfig(
        config.as<JsonVariantConst>(), normalized, error));
    config["pages"][0]["cards"][0]["requireConfirmation"] = false;
    TEST_ASSERT_FALSE(ScreenPanelManager::validateConfig(
        config.as<JsonVariantConst>(), normalized, error));
}

void test_screen_panel_validates_fixed_system_actions_and_brightness_value() {
    JsonDocument config = baseConfig();
    JsonObject brightness = addCard(config, "brightness", "system", "action",
                                    0, 0, 120, 64);
    brightness["systemActionId"] = "brightness";
    JsonDocument normalized;
    String error;
    TEST_ASSERT_TRUE(ScreenPanelManager::validateConfig(
        config.as<JsonVariantConst>(), normalized, error));
    TEST_ASSERT_EQUAL_INT(70,
        normalized["pages"][0]["cards"][0]["actionValue"].as<int>());

    brightness["actionValue"] = 1;
    TEST_ASSERT_TRUE(ScreenPanelManager::validateConfig(
        config.as<JsonVariantConst>(), normalized, error));
    brightness["actionValue"] = 100;
    TEST_ASSERT_TRUE(ScreenPanelManager::validateConfig(
        config.as<JsonVariantConst>(), normalized, error));
    brightness["actionValue"] = 0;
    TEST_ASSERT_TRUE(ScreenPanelManager::validateConfig(
        config.as<JsonVariantConst>(), normalized, error));
    brightness["actionValue"] = 101;
    TEST_ASSERT_FALSE(ScreenPanelManager::validateConfig(
        config.as<JsonVariantConst>(), normalized, error));

    config = baseConfig();
    JsonObject sleep = addCard(config, "sleep", "system", "action",
                               0, 0, 120, 64);
    sleep["systemActionId"] = "sleep";
    TEST_ASSERT_TRUE(ScreenPanelManager::validateConfig(
        config.as<JsonVariantConst>(), normalized, error));
    sleep["actionValue"] = 70;
    TEST_ASSERT_FALSE(ScreenPanelManager::validateConfig(
        config.as<JsonVariantConst>(), normalized, error));
    sleep.remove("actionValue");
    sleep["systemActionId"] = "buzzer";
    TEST_ASSERT_TRUE(ScreenPanelManager::validateConfig(
        config.as<JsonVariantConst>(), normalized, error));
    sleep["systemActionId"] = "wifi-restart";
    TEST_ASSERT_FALSE(ScreenPanelManager::validateConfig(
        config.as<JsonVariantConst>(), normalized, error));
}

void test_screen_panel_received_input_requires_actual_boolean_capability() {
    JsonDocument choices;
    auto controls = choices.to<JsonArray>();
    auto remoteSwitch = controls.add<JsonObject>();
    remoteSwitch["controlRef"] = "remote.lamp";
    remoteSwitch["type"] = "switch";
    auto scene = controls.add<JsonObject>();
    scene["controlRef"] = "remote.scene";
    scene["type"] = "action";
    auto remoteNumber = controls.add<JsonObject>();
    remoteNumber["controlRef"] = "remote.level";
    remoteNumber["type"] = "number";
    remoteNumber["writable"] = true;
    PeriphExecRule rule;
    rule.allowPanelControl = true;
    ExecAction action;
    action.actionType = static_cast<uint8_t>(ExecActionType::ACTION_MODBUS_REG_WRITE);
    action.actionValue = "5:100";
    rule.actions.push_back(action);
    String error;
    TEST_ASSERT_TRUE(panelRuleInputKind(rule, controls) == PanelRuleInputKind::TRIGGER);
    TEST_ASSERT_TRUE(validatePanelControlInput(panelRuleInputKind(rule, controls), "action", error));
    TEST_ASSERT_FALSE(validatePanelControlInput(panelRuleInputKind(rule, controls), "switch", error));
    for (auto type : {ExecActionType::ACTION_MODBUS_COIL_WRITE,
                      ExecActionType::ACTION_STEPPER_CONTROL,
                      ExecActionType::ACTION_HIGH}) {
        rule.actions[0].actionType = static_cast<uint8_t>(type);
        rule.actions[0].useReceivedValue = true;
        TEST_ASSERT_TRUE(panelRuleInputKind(rule, controls) == PanelRuleInputKind::UNSUPPORTED);
        TEST_ASSERT_FALSE(validatePanelControlInput(panelRuleInputKind(rule, controls), "switch", error));
        TEST_ASSERT_FALSE(validatePanelControlInput(panelRuleInputKind(rule, controls), "action", error));
        TEST_ASSERT_TRUE(error.indexOf("fixed-value") >= 0);
    }
    PanelNumericConstraints numeric;
    rule.actions[0].actionType = static_cast<uint8_t>(ExecActionType::ACTION_MODBUS_REG_WRITE);
    rule.actions[0].actionValue = "5:$value";
    TEST_ASSERT_TRUE(panelRuleInputKind(rule, controls, &numeric) == PanelRuleInputKind::NUMBER);
    TEST_ASSERT_TRUE(numeric.bounded && numeric.integerOnly);
    TEST_ASSERT_TRUE(numeric.minimum == 0.0);
    TEST_ASSERT_TRUE(numeric.maximum == 65535.0);
    TEST_ASSERT_TRUE(validatePanelControlInput(PanelRuleInputKind::NUMBER, "number", error));
    rule.actions[0].actionValue = "5:100";
    TEST_ASSERT_TRUE(panelRuleInputKind(rule, controls) == PanelRuleInputKind::UNSUPPORTED);

    for (auto type : {ExecActionType::ACTION_BLINK, ExecActionType::ACTION_BREATHE,
                      ExecActionType::ACTION_SET_PWM, ExecActionType::ACTION_SET_DAC,
                      ExecActionType::ACTION_DISPLAY_NUMBER}) {
        rule.actions[0].actionType = static_cast<uint8_t>(type);
        rule.actions[0].actionValue = "$value";
        TEST_ASSERT_TRUE(panelRuleInputKind(rule, controls) == PanelRuleInputKind::NUMBER);
    }
    rule.actions[0].actionType = static_cast<uint8_t>(ExecActionType::ACTION_REMOTE_CHANNEL);
    rule.actions[0].actionValue = "";
    rule.actions[0].targetPeriphId = "lamp";
    TEST_ASSERT_TRUE(panelRuleInputKind(rule, controls) == PanelRuleInputKind::BOOLEAN);
    TEST_ASSERT_TRUE(validatePanelControlInput(panelRuleInputKind(rule, controls), "switch", error));
    TEST_ASSERT_FALSE(validatePanelControlInput(panelRuleInputKind(rule, controls), "action", error));
    rule.actions[0].targetPeriphId = "remote.lamp";
    TEST_ASSERT_TRUE(panelRuleInputKind(rule, controls) == PanelRuleInputKind::BOOLEAN);
    for (const char* target : {"scene", "missing"}) {
        rule.actions[0].targetPeriphId = target;
        TEST_ASSERT_TRUE(panelRuleInputKind(rule, controls) == PanelRuleInputKind::UNSUPPORTED);
    }
    rule.actions[0].targetPeriphId = "level";
    TEST_ASSERT_TRUE(panelRuleInputKind(rule, controls) == PanelRuleInputKind::NUMBER);
    remoteNumber["writable"] = false;
    TEST_ASSERT_TRUE(panelRuleInputKind(rule, controls) == PanelRuleInputKind::UNSUPPORTED);
    remoteNumber["writable"] = true;
    rule.actions[0].useReceivedValue = false;
    TEST_ASSERT_TRUE(panelRuleInputKind(rule, controls) == PanelRuleInputKind::TRIGGER);
    rule.actions[0].useReceivedValue = true;
    rule.actions[0].targetPeriphId = "lamp";
    // A boolean action must not hide another action that expects a numeric value.
    action.actionValue = "5:$value";
    action.useReceivedValue = true;
    rule.actions.push_back(action);
    TEST_ASSERT_TRUE(panelRuleInputKind(rule, controls) == PanelRuleInputKind::UNSUPPORTED);
}

void test_screen_panel_dynamic_refresh_clears_old_payload_without_changing_layout() {
    ScreenPanelCardSnapshot output{};
    ScreenPanelHistoryPoint oldPoints[10]{}, newPoints[10]{};
    output.history = {oldPoints, 10};
    snprintf(output.id, sizeof(output.id), "%s", "temperature");
    snprintf(output.title, sizeof(output.title), "%s", "Room");
    output.rect = {10, 20, 120, 80};
    output.kind = ScreenCardKind::CHART;
    output.visualType = ScreenVisualType::LINE;
    output.hasRange = true;
    output.rangeMin = -20;
    output.rangeMax = 80;
    output.interactive = true;
    output.requiresConfirmation = true;
    snprintf(output.value, sizeof(output.value), "%s", "123.45");
    snprintf(output.error, sizeof(output.error), "%s", "previous error");
    output.historyCount = 2;
    output.history[1].value = 99;
    output.historyStale = true;
    output.pending = true;
    output.operationId = 42;

    ScreenPanelCardSnapshot fresh{};
    fresh.history = {newPoints, 10};
    fresh.quality = ScreenValueQuality::UNKNOWN;
    snprintf(fresh.unit, sizeof(fresh.unit), "%s", "C");
    updatePanelDynamicFields(output, fresh);
    TEST_ASSERT_EQUAL_STRING("temperature", output.id);
    TEST_ASSERT_EQUAL_STRING("Room", output.title);
    TEST_ASSERT_EQUAL_UINT16(10, output.rect.x);
    TEST_ASSERT_TRUE(output.kind == ScreenCardKind::CHART);
    TEST_ASSERT_TRUE(output.visualType == ScreenVisualType::LINE);
    TEST_ASSERT_TRUE(output.hasRange && output.interactive && output.requiresConfirmation);
    TEST_ASSERT_EQUAL_FLOAT(-20, output.rangeMin);
    TEST_ASSERT_EQUAL_FLOAT(80, output.rangeMax);
    TEST_ASSERT_EQUAL_STRING("C", output.unit);
    TEST_ASSERT_EQUAL_STRING("", output.value);
    TEST_ASSERT_EQUAL_STRING("", output.error);
    TEST_ASSERT_FALSE(output.pending || output.historyStale);
    TEST_ASSERT_EQUAL_UINT32(0, output.operationId);
    TEST_ASSERT_EQUAL_UINT8(0, output.historyCount);
    TEST_ASSERT_EQUAL_FLOAT(0, output.history[1].value);
}

void test_screen_panel_reports_only_live_system_action_capabilities() {
    allowPanelNativeRuntimeDependencies() = true;
    auto& caps = panelNativeSystemActionCapabilities();
    caps = {};
    caps.displayReady = caps.touchConfigured = caps.touchReady = true;
    caps.brightness = caps.sleep = caps.restart = true;

    JsonDocument capabilityDocument;
    ScreenPanelManager::instance().appendCapabilities(
        capabilityDocument.to<JsonObject>());
    TEST_ASSERT_TRUE(capabilityDocument["brightness"]);
    TEST_ASSERT_TRUE(capabilityDocument["sleep"]);
    TEST_ASSERT_FALSE(capabilityDocument["buzzer"]);
    TEST_ASSERT_TRUE(capabilityDocument["systemRestart"]);
    JsonArrayConst actions = capabilityDocument["systemActions"].as<JsonArrayConst>();
    TEST_ASSERT_EQUAL_UINT32(5, actions.size());
    TEST_ASSERT_EQUAL_STRING("brightness", actions[0]);
    TEST_ASSERT_EQUAL_STRING("sleep", actions[1]);
    TEST_ASSERT_EQUAL_STRING("sleep-time", actions[2]);
    TEST_ASSERT_EQUAL_STRING("confirm-idle", actions[3]);
    TEST_ASSERT_EQUAL_STRING("restart", actions[4]);

    panelNativeSystemActionCapabilities() = {};
    capabilityDocument.clear();
    ScreenPanelManager::instance().appendCapabilities(
        capabilityDocument.to<JsonObject>());
    TEST_ASSERT_FALSE(capabilityDocument["brightness"]);
    TEST_ASSERT_FALSE(capabilityDocument["sleep"]);
    TEST_ASSERT_FALSE(capabilityDocument["buzzer"]);
    TEST_ASSERT_FALSE(capabilityDocument["systemRestart"]);
    TEST_ASSERT_FALSE(capabilityDocument["touchReady"]);
    TEST_ASSERT_TRUE(capabilityDocument["disabledReasons"]["systemRestart"].is<const char*>());
    TEST_ASSERT_EQUAL_UINT32(
        1, capabilityDocument["systemActions"].as<JsonArrayConst>().size());
    TEST_ASSERT_EQUAL_STRING("confirm-idle", capabilityDocument["systemActions"][0]);
    allowPanelNativeRuntimeDependencies() = false;
}

void test_screen_panel_copy_config_works_before_runtime_initialization() {
    auto& manager = ScreenPanelManager::instance();
    LittleFS.remove(ScreenPanelManager::CONFIG_FILE);
    LittleFS.remove((String(ScreenPanelManager::CONFIG_FILE) + ".bak").c_str());
    JsonDocument out;
    uint32_t revision = 0;
    bool persisted = true;
    TEST_ASSERT_TRUE(manager.copyConfig(out, revision, persisted));
    TEST_ASSERT_EQUAL_UINT32(1, revision);
    TEST_ASSERT_FALSE(persisted);
    TEST_ASSERT_EQUAL_STRING("home", out["settings"]["homePageId"]);

    JsonDocument envelope;
    envelope["storageVersion"] = 1;
    envelope["touchUiMigration"] = 2;
    envelope["revision"] = 7;
    envelope["config"].set(baseConfig());
    File file = LittleFS.open(ScreenPanelManager::CONFIG_FILE, "w");
    TEST_ASSERT_TRUE(file);
    serializeJson(envelope, file);
    file.close();
    out.clear();
    TEST_ASSERT_TRUE(manager.copyConfig(out, revision, persisted));
    TEST_ASSERT_EQUAL_UINT32(7, revision);
    TEST_ASSERT_TRUE(persisted);
    TEST_ASSERT_EQUAL_STRING("home", out["settings"]["homePageId"]);
    LittleFS.remove(ScreenPanelManager::CONFIG_FILE);
}

}  // namespace

#endif  // UNIT_TEST

void test_screen_panel_manager_group() {
#ifdef UNIT_TEST
    RUN_TEST(test_screen_panel_preflight_checks_live_contracts_without_persisting);
    RUN_TEST(test_screen_panel_normalized_byte_limit_preserves_previous_input);
    RUN_TEST(test_screen_panel_storage_limit_preserves_and_recovers_last_commit);
    RUN_TEST(test_screen_panel_normalizes_a_valid_bounded_config);
    RUN_TEST(test_screen_panel_touch_preferences_and_widgets_are_bounded);
    RUN_TEST(test_screen_panel_allows_inert_templates_but_rejects_bad_references);
    RUN_TEST(test_screen_panel_rejects_unknown_fields_and_page_overflow);
    RUN_TEST(test_screen_panel_rejects_overlap_and_too_many_series);
    RUN_TEST(test_screen_panel_restart_requires_permission_and_confirmation);
    RUN_TEST(test_screen_panel_validates_fixed_system_actions_and_brightness_value);
    RUN_TEST(test_screen_panel_received_input_requires_actual_boolean_capability);
    RUN_TEST(test_screen_panel_dynamic_refresh_clears_old_payload_without_changing_layout);
    RUN_TEST(test_screen_panel_reports_only_live_system_action_capabilities);
    RUN_TEST(test_screen_panel_copy_config_works_before_runtime_initialization);
#endif
}
