// Synthetic binding, production parser and both rule validation paths.
#include "core/PeriphExecConfigValidation.h"
#include "core/CameraCondition.h"
#include <cassert>
#include <map>
#include <string>

namespace FastBee {
static BoardProfile board{};
const BoardProfile& getCompiledBoardProfile() { return board; }
const BoardPinProfile* findBoardPin(const BoardProfile&, uint8_t) { return nullptr; }
bool boardPinHasCapabilities(const BoardPinProfile&, uint16_t) { return false; }
} // namespace FastBee

int main() {
    using namespace FastBee;
    using namespace FastBee::Camera;
    struct Owner : SlotOwner {
        bool attached = true;
        bool busy = false;
        bool retireDuringRead = false;
        mutable uint32_t generation = 9;
        ChannelStatus status;
        bool eventCurrent(const UartEventOrigin& origin, std::string_view id) const override {
            return attached && (id.empty() || eventBound(id)) && origin.configEpoch == 3 &&
                   origin.receiveGeneration == generation;
        }
        bool snapshot(ChannelStatus& out) const override {
            if (busy) return false;
            out = status;
            if (retireDuringRead) ++generation;
            return true;
        }
        bool attach(const char*) override { return false; }
        bool detach(const char*) override { return false; }
        bool canRemove(const char*) const override { return false; }
        bool eventBound(std::string_view id) const override { return attached && id == "front"; }
    } owner;
    Slot slot{"test/front", nullptr, 0, true, &owner};
    board.key = "test";
    board.camera = &slot;
    {
        auto origin = UartEventOrigin::captured(3, owner.generation);
        origin.cameraSource = static_cast<unsigned>(Event::Recovered) + 1;
        auto& state = owner.status;
        state.eventRevision = 1;
        state.active = state.detecting = state.registered = true;
        state.presence = 1;
        state.presenceSeconds = 12;
        state.presenceValidUntil = 500;
        state.count = UINT32_MAX;
        uint32_t value = 42;
        auto valid = [&](std::string_view field, uint64_t now = 499) {
            value = 42;
            const bool ok = readField(owner, "front", field, origin, now, value);
            if (!ok) assert(value == 42);
            return ok;
        };
        assert(valid("active") && value == 1);
        assert(valid("registered") && value == 1);
        assert(valid("streaming") && value == 0);
        assert(valid("detecting") && value == 1);
        assert(!valid("unknown"));
        assert(!readField(owner, "rear", "active", origin, 499, value));
        assert(!readField(owner, "", "active", origin, 499, value));
        assert(!readField(owner, "front", "active", {}, 499, value));
        auto matches = [&](std::string_view condition, uint8_t op, uint64_t now = 499) {
            auto copy = origin;
            return captureCondition(copy, condition, op) && conditionCurrent(owner, copy, now);
        };
        assert(matches("", 9) && matches("active:1", 0) && matches("registered:0", 1));
        assert(!matches("registered:1", 1) && !matches("streaming:1", 0));
        auto parent = origin;
        assert(captureCondition(parent, "active:1", 0));
        assert(!captureCondition(parent, "streaming:1", 0));
        auto child = parent;
        assert(conditionCurrent(owner, child, 499));
        state.active = false;
        assert(!conditionCurrent(owner, child, 499));
        state.active = true;
        child.cameraSource = 0;
        assert(!child.unbound() && !child.matches(3, 9) && !conditionCurrent(owner, child, 499));
        child = parent;
        child.cameraField = 255;
        assert(!conditionCurrent(owner, child, 499));
        child = parent;
        child.cameraOperator = 2;
        assert(!conditionCurrent(owner, child, 499));
#if FASTBEE_ENABLE_CAMERA_PERSON
        assert(matches("count:4294967295", 0) && !matches("count:4294967294", 0));
        assert(matches("count:4294967294", 2) && matches("count:4294967294", 1));
        assert(matches("presenceSeconds:13", 3) && matches("presenceSeconds:12", 4));
        assert(matches("presenceSeconds:12", 5) && !matches("presenceSeconds:11", 5));
        assert(valid("presence") && value == 1);
        assert(valid("presenceSeconds") && value == 12);
        assert(valid("count") && value == UINT32_MAX);
        state.presence = 0;
        assert(valid("presence") && value == 0);
        assert(matches("presence:0", 0) && matches("presence:1", 1));
        assert(!matches("presence:0", 0, 500) && !matches("presence:1", 1, 500));
        state.presence = -1;
        assert(!matches("presence:0", 0) && !matches("presence:1", 1) && !matches("count:0", 1));
#else
        assert(!valid("presence") && !valid("presenceSeconds") && !valid("count"));
        assert(!matches("presence:1", 0) && !matches("count:0", 1));
#endif
        for (const auto* field : {"presence", "presenceSeconds", "count"}) {
            state.presence = 0;
            assert(!valid(field, 500) && !valid(field, 501));
            state.detecting = false;
            assert(!valid(field));
            state.detecting = true;
            state.presence = -1;
            assert(!valid(field));
            state.presence = 2;
            assert(!valid(field));
        }
        owner.busy = true;
        assert(!valid("active"));
        owner.busy = false;
        origin.cameraSource = 0;
        assert(!valid("active"));
        origin.cameraSource = static_cast<unsigned>(Event::Recovered) + 1;
        owner.retireDuringRead = true;
        assert(!valid("active"));
        owner.retireDuringRead = false;
        assert(!valid("active"));
    }
    char id[EventIdBytes];
    std::string_view peripheral;
    Event parsed;
    for (const auto* invalid : {"cam:", "cam::person_enter", "cam:a:b:person_enter", "cam:a:unknown",
                               "cam:a:person_enter ", "CAM:a:person_enter", "cam: a:person_enter"}) {
        assert(!parseEvent(invalid, peripheral, parsed) && peripheral.empty() && parsed == Event::Invalid);
    }
    assert(!makeEvent(id, std::string(41, 'x'), Event::Recovered));
    assert(!makeEvent(id, "front", Event::Invalid));
    assert(!makeEvent(id, "front:back", Event::CaptureError));
    std::string longest(40, 'x');
    for (unsigned i = 0; i < 8; ++i) {
        const auto event = static_cast<Event>(i);
        const bool enabled = FASTBEE_ENABLE_CAMERA_PERSON || i >= 5;
        assert(makeEvent(id, longest, event) == enabled);
        assert(bool(*eventLabel(event)) == enabled);
        if (!enabled) continue;
        assert(parseEvent(id, peripheral, parsed) && peripheral == longest && parsed == event);
        if (event == Event::CountReached) assert(std::strlen(id) + 1 == sizeof(id));
    }
    PeriphExecRule rule;
    rule.id = "test";
    rule.name = "test";
    auto& t = rule.triggers.emplace_back();
    auto& a = rule.actions.emplace_back();
    t.triggerType = 4;
    a.actionType = 21;
    a.targetPeriphId = "device_event";
    JsonDocument doc;
    auto accepted = [&](bool binding = true) {
        doc.clear();
        doc["name"] = "test";
        doc["id"] = rule.id.c_str();
        auto trigger = doc["triggers"].to<JsonArray>().add<JsonObject>();
        trigger["triggerType"] = t.triggerType;
        trigger["operatorType"] = t.operatorType;
        trigger["eventId"] = t.eventId.c_str();
        trigger["triggerPeriphId"] = t.triggerPeriphId.c_str();
        trigger["compareValue"] = t.compareValue.c_str();
        auto action = doc["actions"].to<JsonArray>().add<JsonObject>();
        action["actionType"] = a.actionType;
        action["targetPeriphId"] = a.targetPeriphId.c_str();
        action["actionValue"] = a.actionValue.c_str();
        const auto* raw = PeriphExecConfig::validateRule(doc.as<JsonObjectConst>(), binding);
        const auto* decoded = PeriphExecConfig::validateRule(rule, binding);
        assert(!doc.overflowed() && ((!raw && !decoded) || (raw && decoded && !std::strcmp(raw, decoded))));
        return !raw;
    };
    t.eventId = "cam:front:person_enter";
    assert(accepted() == bool(FASTBEE_ENABLE_CAMERA_PERSON));
    assert(accepted(false));
    t.eventId = "cam:front:recovered";
    assert(accepted());
    {
        using namespace PeriphExecConfig;
        auto draft = rule;
        draft.id = "exec_camera_recovered";
        draft.name = "恢复正常";
        draft.runtimeRevision = 7;
        draft.enabled = draft.reportAfterExec = false;
        assert(cameraTemplate(draft));
        auto enable = draft;
        enable.enabled = enable.reportAfterExec = true;
        assert(sameCameraTemplate(draft, enable) && sameCameraTemplate(enable, draft));
        auto changed = enable;
        changed.runtimeRevision = 8;
        assert(!sameCameraTemplate(draft, changed));
        changed = enable;
        changed.actions.front().targetPeriphId = "other";
        assert(!sameCameraTemplate(draft, changed));
        changed = enable;
        changed.actions.front().targetPeriphId = "modbus:1";
        assert(!cameraTemplate(changed));
        changed = enable;
        changed.name = "custom";
        assert(!cameraTemplate(changed));
        changed = enable;
        changed.triggers.front().compareValue = "active:1";
        assert(!cameraTemplate(changed));
        changed = enable;
        changed.reportAfterExec = false;
        assert(!sameCameraTemplate(draft, changed));

        std::map<String, PeriphExecRule> rules;
        assert(!cameraConflict(rules, draft));
        rules.emplace(draft.id, draft);
        assert(!cameraConflict(rules, enable, &draft.id));
        assert(cameraConflict(rules, draft) && cameraConflict(rules, rule));
        auto custom = rule;
        custom.actions.front().actionType = 1;
        assert(cameraConflict(rules, custom));
        rules.clear();
        rules.emplace(custom.id, custom);
        assert(!cameraConflict(rules, rule));
        assert(cameraConflict(rules, draft));
        rules[custom.id] = rule;
        assert(cameraConflict(rules, rule));
        custom.triggers.front().eventId = "device_event";
        rules[custom.id] = custom;
        assert(!cameraConflict(rules, draft) && cameraConflict(rules, enable));
        custom.enabled = false;
        rules.clear();
        rules.emplace(enable.id, enable);
        assert(!cameraConflict(rules, custom) && cameraConflict(rules, custom, nullptr, true));
        custom.triggers.front().eventId = enable.id;
        assert(cameraConflict(rules, custom, nullptr, true));
        rules.clear();
        changed = enable;
        changed.actions.push_back(a);
        assert(!cameraTemplate(changed) && cameraConflict(rules, changed));
        JsonDocument import;
        auto rows = import["rules"].to<JsonArray>();
        rows.add(doc.as<JsonObjectConst>());
        rows.add(doc.as<JsonObjectConst>());
        rows[1]["id"] = "custom";
        rows[1]["enabled"] = false;
        const char* issue = validateDocument(import.as<JsonVariantConst>());
        assert(issue && !std::strcmp(issue,"CONFIG_CAMERA_DUPLICATE_SOURCE"));
    }
    {
        PeriphExecConfig::RuleReferenceIndex index;
        assert(index.add(doc["id"]));
        assert(!index.recordCompletionRule(doc.as<JsonObjectConst>()));
        const auto* duplicate = index.recordCompletionRule(doc.as<JsonObjectConst>());
        assert(duplicate && !std::strcmp(duplicate, "CONFIG_CAMERA_DUPLICATE_SOURCE"));
        index.peripheralImportPending = true;
        const char* issue = index.recordCompletionRule(doc.as<JsonObjectConst>());
        assert(issue && std::strcmp(issue, "CONFIG_CAMERA_PERIPHERALS_PENDING") == 0);
        doc["triggers"][0]["eventId"] = "legacy_device_event";
        assert(!index.recordCompletionRule(doc.as<JsonObjectConst>()));
    }
    owner.attached = false;
    assert(!accepted() && accepted(false));
    owner.attached = true;
    slot.verified = false;
    assert(!accepted());
    slot.verified = true;
    t.triggerPeriphId = "other";
    assert(!accepted());
    t.triggerPeriphId = "";
    t.compareValue = "ignored";
    assert(!accepted());
    for (const auto* bad : {":1", "active:", "presence:2", "registered:00", "active:01",
                            "active:1:0", "detecting:+1", "count: 1", "count:-1", "count:1.0",
                            "count:4294967296", "count:00000000000", "presenceSeconds:00", "UNKNOWN:0"}) {
        t.compareValue = bad;
        assert(!accepted() && !accepted(false));
    }
    for (uint8_t op = 0; op <= 9; ++op) {
        t.operatorType = op;
        t.compareValue = "streaming:0";
        assert(accepted() == (op <= 1));
        t.compareValue = "presence:0";
        assert(accepted() == (op <= 1 && FASTBEE_ENABLE_CAMERA_PERSON));
        assert(accepted(false) == (op <= 1));
        t.compareValue = "count:4294967295";
        assert(accepted() == (op <= 5 && FASTBEE_ENABLE_CAMERA_PERSON));
        assert(accepted(false) == (op <= 5));
        t.compareValue = "";
        assert(accepted());
    }
    t.operatorType = 0;
    t.compareValue = "";
    t.triggerType = 1;
    assert(!accepted());
    t.triggerType = 4;
    t.eventId = "cam:front:invalid";
    assert(!accepted() && !accepted(false));
    t.eventId = "cam:front:recovered";
    a.targetPeriphId = "cam:front:recovered";
    assert(!accepted());
    a.targetPeriphId = "";
    a.actionValue = "cam:front:recovered";
    assert(!accepted());
    a.actionValue = "device_event";
    assert(accepted());
    rule.id = "cam:front:recovered";
    assert(!accepted());
}
