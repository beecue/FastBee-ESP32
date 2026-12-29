#pragma once

// Only replace the board selector. Keep real pin lookup and planner code.
#define getCompiledBoardProfile baseBoardProfile
#include "BoardProfile.cpp"
#undef getCompiledBoardProfile

namespace FastBee {
static BoardProfile fixture = baseBoardProfile();
const BoardProfile& getCompiledBoardProfile() { return fixture; }
}

static void checkCameraSlot() {
    using namespace FastBee;
    struct Owner : Camera::SlotOwner {
        int calls = 0;
        bool attach(const char*) override { ++calls; return true; }
        bool detach(const char*) override { ++calls; return true; }
        bool canRemove(const char*) const override { return false; }
    } owner;
    struct Form : PeripheralFormFields {
        const char* slot = nullptr;
        bool has(const char* key) const override { return slot && !strcmp(key, "slotId"); }
        String value(const char* key, const char* fallback) const override { return has(key) ? slot : fallback; }
        int intValue(const char*, int fallback) const override { return fallback; }
        bool boolValue(const char*, bool fallback) const override { return fallback; }
    } form;
    static_assert(static_cast<int>(PeripheralType::CAMERA) == 39);
    assert(!isPeripheralTypeImplemented(PeripheralType::CAMERA));
    BoardPinProfile table[16];
    Camera::Slot::Pin pins[10];
    for (uint8_t i = 0; i < 10; ++i) {
        table[i] = {i, PIN_CAP_INPUT, PinPolicy::HARD_FORBIDDEN};
        pins[i] = {i, PIN_CAP_INPUT};
    }
    Camera::Slot slot{"test-board/front", pins, 10, false, &owner};
    fixture.key = "test-board";
    fixture.pins = table;
    for (uint8_t i = 10; i < 16; ++i)
        table[i] = {i, PIN_CAP_INPUT | PIN_CAP_OUTPUT, PinPolicy::RECOMMENDED};
    fixture.pinCount = 16;
    fixture.camera = &slot;
    assert(!isPeripheralTypeUserConfigurable(PeripheralType::CAMERA));
    slot.verified = true;
    table[0].policy = PinPolicy::RECOMMENDED;
    assert(!Camera::compiledSlot());
    table[0].policy = PinPolicy::HARD_FORBIDDEN;
    pins[1].gpio = 0;
    assert(!Camera::compiledSlot());
    pins[1].gpio = 1;
    assert(isPeripheralTypeUserConfigurable(PeripheralType::CAMERA));
    assert(getPeripheralPinCount(PeripheralType::CAMERA) == 0);
    PeripheralConfig config;
    config.type = PeripheralType::CAMERA;
    config.id = "cam1";
    config.name = "Front";
    String error;
    assert(!Camera::applyInstance(form, config, true, error));
    form.slot = slot.id;
    assert(Camera::applyInstance(form, config, true, error));
    form.slot = "other-board/front";
    assert(!Camera::applyInstance(form, config, false, error));
    form.slot = nullptr;
    assert(Camera::applyInstance(form, config, false, error));
    assert(slot.matches(config.params.camera.slotId));
    JsonDocument catalog, listing;
    Camera::describeSlot(catalog.to<JsonObject>(), false);
    assert(catalog["slotId"] == slot.id && catalog["maxInstances"] == 1 &&
           catalog["fixedPins"].size() == 10 && catalog["featureKey"] == "camera");
    Camera::describeInstance(listing.to<JsonObject>(), config, false);
    assert(listing["bindingValid"] == true && listing["params"]["slotId"] == slot.id &&
           listing["featureActive"] == false);

    PeripheralManager manager;
    std::vector<PeripheralConfig> candidates;
    PreflightContext context;
    PreflightResult result;
    JsonDocument doc;
    const char* sample = R"({"peripherals":[{"id":"cam1","name":"Front","type":39,"enabled":false,"pins":[],"params":{"slotId":"test-board/front"}}]})";
    auto load = [&] { assert(!deserializeJson(doc, sample)); };
    auto prepare = [&] { return manager.prepareConfigurationImport(doc, candidates, context, result, error); };
    load();
    auto restorable = [&] {
        return Camera::restorableInstance(doc["peripherals"][0], doc["peripherals"]);
    };
    assert(restorable());
    doc["peripherals"][0]["future"] = true;
    assert(!restorable());
    load();
    doc["peripherals"].add(doc["peripherals"][0]);
    assert(!restorable());
    load();
    assert(prepare() && candidates.size() == 1 && result.allowed && result.claimCount == 11);
    assert(candidates.front().pinCount == 0 && slot.matches(candidates.front().params.camera.slotId));
    assert(result.claims[0].kind == ResourceKind::CAMERA_SLOT);
    auto duplicate = config;
    duplicate.id = "cam2";
    preflightPeripheralChange(fixture, &config, 1, duplicate, PreflightOperation::ADD, nullptr, context, result);
    assert(!result.allowed && result.hasIssue(PreflightIssueCode::CAMERA_SLOT_BUSY));
    preflightPeripheralChange(fixture, &config, 1, config, PreflightOperation::UPDATE, nullptr, context, result);
    assert(result.allowed);
    PeripheralConfig other;
    other.id = "out";
    other.type = PeripheralType::GPIO_DIGITAL_OUTPUT;
    other.enabled = true;
    other.pins[0] = 1;
    other.pinCount = 1;
    preflightPeripheralChange(fixture, nullptr, 0, other, PreflightOperation::ADD, nullptr, context, result);
    assert(!result.allowed && result.hasIssue(PreflightIssueCode::PIN_HARD_FORBIDDEN));
    preflightPeripheralChange(fixture, &config, 1, other, PreflightOperation::ADD, nullptr, context, result);
    assert(result.hasIssue(PreflightIssueCode::GPIO_CONFLICT));

    // Even a disabled fixed camera still owns its pins. Test both display
    // and touch roles against the real planner on the synthetic board.
    PeripheralConfig screen;
    screen.id = "screen";
    screen.type = PeripheralType::SCREEN_DISPLAY;
    screen.enabled = true;
    screen.pinCount = 0;
    initializeDisplayDefaults(screen);
    auto& display = screen.params.display;
    display.mosi = 10;
    display.sclk = 11;
    display.cs = 12;
    display.dc = 13;
    copyPeripheralConfigText(display.touchBackend, "gt911");
    display.touchSda = 14;
    display.touchScl = 15;
    const auto& disabled = candidates.front();
    assert(!disabled.enabled);
    auto checkDisplay = [&] {
        preflightPeripheralChange(fixture, &disabled, 1, screen, PreflightOperation::ADD, nullptr, context, result);
    };
    checkDisplay();
    assert(result.allowed);
    for (auto* pin : {&display.cs, &display.touchSda}) {
        const auto prior = *pin;
        *pin = 1;
        checkDisplay();
        assert(!result.allowed && result.hasIssue(PreflightIssueCode::PIN_HARD_FORBIDDEN));
        assert(result.hasIssue(PreflightIssueCode::GPIO_CONFLICT));
        *pin = prior;
    }
    checkDisplay();
    assert(result.allowed);

    LittleFS.files[PERIPHERAL_CONFIG_FILE] = "OLD";
    doc["peripherals"][0]["pins"].add(255);
    assert(!prepare());
    load();
    doc["peripherals"][0]["params"]["slotId"] = "other-board/front";
    assert(!restorable());
    assert(!prepare());
    load();
    doc["peripherals"][0]["params"]["driver"] = "unknown";
    assert(!prepare());
    load();
    doc["peripherals"].add(doc["peripherals"][0]);
    doc["peripherals"][1]["id"] = "cam2";
    assert(!prepare() && error == "CONFIG_IMPORT_SINGLETON_CONFLICT");
    load();
    slot.verified = false;
    assert(!prepare());
    slot.verified = true;
    manager.peripherals[config.id] = config;
    doc["peripherals"].to<JsonArray>();
    assert(!prepare() && error == "CAMERA_REFERENCE_IN_USE");
    assert(LittleFS.files.at(PERIPHERAL_CONFIG_FILE) == "OLD");
    load();
    assert(prepare());
    {
        File probe = LittleFS.open("/probe", "w");
        const uint8_t data[] = {1, 2, 3};
        assert(probe.write(data, sizeof(data)) == sizeof(data));
        probe.close();
        probe = LittleFS.open("/probe", "r");
        PeripheralWriteVerifier verifier{probe, {}};
        assert(verifier.write(1) == 1 && verifier.write(3) == 0 && !verifier.valid);
        assert(verifier.write(2) == 0);
        probe.close();
    }
    LittleFS.corruptClose = std::string(PERIPHERAL_CONFIG_FILE) + ".tmp";
    assert(!manager.saveConfiguration());
    assert(!LittleFS.files.count(LittleFS.corruptClose));
    assert(LittleFS.files.at(PERIPHERAL_CONFIG_FILE) == "OLD");
    LittleFS.corruptClose.clear();
    manager.peripherals[config.id].name = "sensor.temp";
    LittleFS.mutateJsonOnClose = true;
    assert(!manager.saveConfiguration());
    assert(LittleFS.files.at(PERIPHERAL_CONFIG_FILE) == "OLD");
    LittleFS.mutateJsonOnClose = false;
    manager.peripherals[config.id].name = config.name;
    failCommit = true;
    assert(!manager.saveConfiguration() && LittleFS.files.at(PERIPHERAL_CONFIG_FILE) == "OLD");
    failCommit = false;
    assert(manager.saveConfiguration());
    JsonDocument stored;
    assert(!deserializeJson(stored, LittleFS.files.at(PERIPHERAL_CONFIG_FILE)));
    assert(stored.as<JsonVariantConst>() == doc.as<JsonVariantConst>());
    assert(owner.calls == 0);
}
