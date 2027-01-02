#pragma once

#include <ArduinoJson.h>
#include <cstring>
#include <memory>
#include <new>
#include "core/PeripheralExecution.h"
#if FASTBEE_ENABLE_AUDIO
#include "core/ActionValueContract.h"
#endif
#include "core/ResourceProfile.h"
#include "core/RuleCompletionGraph.h"
#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_LIDAR_MS200
#include "robot/RobotSensorEvents.h"
#endif
#if FASTBEE_ENABLE_CAMERA
#include "camera/Events.h"
#include "core/CameraCondition.h"
#endif

namespace FastBee {
namespace PeriphExecConfig {

constexpr size_t kMaxBytes = 96 * 1024;
#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_LIDAR_MS200
inline bool robotEventAllowed(uint8_t type, const char* id, const char* target, const char* filter, uint8_t op) {
    if (std::strncmp(id, "robot:", 6)) return true;
    if (type != static_cast<uint8_t>(ExecTriggerType::EVENT_TRIGGER) || *target || *filter || op) return false;
    for (uint8_t source : {Robot::BatteryLowSource, Robot::LidarNearSource}) {
        const auto* name = Robot::robotSensorEventName(source);
        if (name && !std::strcmp(name, id)) return true;
    }
    return false;
}
#endif

#if FASTBEE_ENABLE_CAMERA
// Never enter PeripheralManager under the rule mutex. The slot owner exposes
// only its current attached identity and does not require a running stream.
inline const char* validateCameraSource(uint8_t type, std::string_view id,
        std::string_view target, std::string_view filter, uint8_t op, bool requireBinding) {
    if (!Camera::eventPrefix(id)) return nullptr;
    Camera::Event event;
    std::string_view peripheral;
    if (type != static_cast<uint8_t>(ExecTriggerType::EVENT_TRIGGER) ||
        !Camera::parseEvent(id, peripheral, event) ||
        (!target.empty() && target != peripheral))
        return "CONFIG_CAMERA_EVENT_INVALID";
    UartEventOrigin condition;
    if (!Camera::captureCondition(condition, filter, op, requireBinding))
        return "CONFIG_CAMERA_CONDITION_INVALID";
    // Retain dormant rules at boot and when saving an unrelated edit.
    // Runtime dispatch independently checks the live owner and generation.
    if (!requireBinding) return nullptr;
    if (!Camera::eventSupported(event)) return "CONFIG_CAMERA_EVENT_UNAVAILABLE";
    const auto* slot = Camera::compiledSlot();
    return slot && slot->owner->eventBound(peripheral) ? nullptr : "CONFIG_CAMERA_EVENT_UNBOUND";
}

inline bool cameraTarget(uint8_t type, const char* target, const char* value, bool dynamic) {
    const char* id = fixedRuleActionEvent(type, target, value, dynamic, nullptr);
    return id && Camera::eventPrefix(id);
}

// The shortcut owns only the exact, unmodified single-event template. A name,
// source, or target match alone never grants permission to edit a custom rule.
inline bool cameraTemplate(const PeriphExecRule& rule) {
    if (rule.triggers.size() != 1 || rule.actions.size() != 1 || rule.execMode ||
        rule.protocolType || !rule.scriptContent.isEmpty() || rule.allowPanelControl ||
        rule.recordHistory || !rule.id.startsWith("exec_camera_")) return false;
    const auto& t = rule.triggers.front();
    const auto& a = rule.actions.front();
    Camera::Event event;
    std::string_view peripheral;
    return t.triggerType == static_cast<uint8_t>(ExecTriggerType::EVENT_TRIGGER) &&
           t.triggerPeriphId.isEmpty() && t.compareValue.isEmpty() && !t.operatorType &&
           !t.timerMode && t.timePoint.isEmpty() && t.intervalSec == 60 &&
           t.pollResponseTimeout == 1000 && t.pollMaxRetries == 2 && t.pollInterPollDelay == 100 &&
           Camera::parseEvent({t.eventId.c_str(), t.eventId.length()}, peripheral, event) &&
           Camera::eventSupported(event) && rule.name == Camera::eventLabel(event) &&
           std::string_view(rule.id.c_str(), rule.id.length()).substr(12) == Camera::EventNames[static_cast<size_t>(event)] &&
           a.actionType == static_cast<uint8_t>(ExecActionType::ACTION_TRIGGER_EVENT) &&
           !a.targetPeriphId.isEmpty() && a.targetPeriphId.length() <= ResourceProfile::MAX_PERIPHERAL_ID_LEN &&
           !a.targetPeriphId.startsWith("exec_") && !a.targetPeriphId.startsWith("mc:") &&
           !a.targetPeriphId.startsWith("cam:") && !a.targetPeriphId.startsWith("modbus:") &&
           a.actionValue.isEmpty() &&
           !a.useReceivedValue && !a.syncDelayMs && !a.execMode;
}

inline bool emitsDeviceEvent(const PeriphExecRule& rule) {
    for (const auto& a : rule.actions)
        if (a.actionType == static_cast<uint8_t>(ExecActionType::ACTION_TRIGGER_EVENT)) return true;
    return false;
}

template<class Topics>
size_t cameraEventTopicCount(const Topics& topics) {
    size_t count = 0;
    for (const auto& topic : topics)
        if (topic.enabled && topic.topicType == decltype(topic.topicType)::DEVICE_EVENT) {
            if (topic.topic.isEmpty()) return 0;
            ++count;
        }
    return count;
}

// Called under _rulesMutex, including for disabled drafts. Other independent
// camera automations (e.g. a local output) do not consume a report slot.
template<class Rules>
const char* cameraConflict(const Rules& rules, const PeriphExecRule& candidate,
                           const String* replacing = nullptr, bool activating = false) {
    const bool shortcut = cameraTemplate(candidate);
    for (const auto& trigger : candidate.triggers) {
        if (trigger.triggerType != static_cast<uint8_t>(ExecTriggerType::EVENT_TRIGGER)) continue;
        if (!trigger.eventId.startsWith("cam:")) {
            if (candidate.enabled || activating) for (const auto& row : rules) {
                if (replacing && row.first == *replacing) continue;
                const auto& other = row.second;
                if (other.enabled && cameraTemplate(other) &&
                    (trigger.eventId == other.id || trigger.eventId == other.actions.front().targetPeriphId))
                    return "CONFIG_CAMERA_LINK_DOWNSTREAM";
            }
            continue;
        }
        size_t reports = 0;
        for (const auto& action : candidate.actions)
            if (action.actionType == static_cast<uint8_t>(ExecActionType::ACTION_TRIGGER_EVENT)) ++reports;
        if (reports > 1) return "CONFIG_CAMERA_DUPLICATE_SOURCE";
        for (const auto& row : rules) {
            if (replacing && row.first == *replacing) continue;
            const auto& other = row.second;
            for (const auto& t : other.triggers) {
                if (t.triggerType != static_cast<uint8_t>(ExecTriggerType::EVENT_TRIGGER)) continue;
                // A template must remain the sole match so the stop action
                // never becomes ambiguous after a concurrent custom save.
                if (t.eventId == trigger.eventId && (shortcut || cameraTemplate(other) ||
                    (reports && emitsDeviceEvent(other))))
                    return "CONFIG_CAMERA_DUPLICATE_SOURCE";
                if (shortcut && candidate.enabled && other.enabled &&
                    (t.eventId == candidate.id || t.eventId == candidate.actions.front().targetPeriphId))
                    return "CONFIG_CAMERA_LINK_DOWNSTREAM";
            }
        }
    }
    return nullptr;
}

inline bool sameCameraTemplate(const PeriphExecRule& saved, const PeriphExecRule& replacement) {
    return saved.runtimeRevision && saved.runtimeRevision != UINT64_MAX &&
           saved.runtimeRevision == replacement.runtimeRevision &&
           cameraTemplate(saved) && cameraTemplate(replacement) &&
           saved.id == replacement.id && saved.enabled != replacement.enabled &&
           saved.triggers.front().eventId == replacement.triggers.front().eventId &&
           saved.actions.front().targetPeriphId == replacement.actions.front().targetPeriphId &&
           replacement.enabled == replacement.reportAfterExec;
}
#endif

// No allocation, truncation or default conversion in these checks. Null/missing
// optional fields remain compatible with older files and receive loader defaults.
inline bool textFits(JsonVariantConst value, size_t maxBytes, bool required = false) {
    if (value.isNull()) return !required;
    if (!value.is<const char*>()) return false;
    const JsonString text = value.as<JsonString>();
    return (!required || text.size() != 0) && text.size() <= maxBytes &&
           std::strlen(text.c_str()) == text.size();
}

inline bool uintFits(JsonVariantConst value, uint32_t maxValue) {
    return value.isNull() || (value.is<uint32_t>() && value.as<uint32_t>() <= maxValue);
}

inline bool boolFits(JsonVariantConst value) {
    return value.isNull() || value.is<bool>() || uintFits(value, 1);
}

#if FASTBEE_ENABLE_CAMERA
// Staged imports require a live binding. A board accepts a single camera
// instance, so the eight event bits cover its entire report namespace.
inline const char* recordCameraReports(JsonObjectConst rule, uint8_t& used) {
    size_t reports = 0;
    for (JsonObjectConst action : rule["actions"].as<JsonArrayConst>())
        if (action["actionType"].as<uint8_t>() == static_cast<uint8_t>(ExecActionType::ACTION_TRIGGER_EVENT))
            ++reports;
    if (!reports) return nullptr;
    uint8_t added = 0;
    for (JsonObjectConst trigger : rule["triggers"].as<JsonArrayConst>()) {
        std::string_view source;
        Camera::Event event;
        if (Camera::parseEvent(trigger["eventId"] | "", source, event))
            added |= 1U << static_cast<unsigned>(event);
    }
    if ((used & added) || (added && reports > 1)) return "CONFIG_CAMERA_DUPLICATE_SOURCE";
    used |= added;
    return nullptr;
}
#endif

// Exact rule IDs plus bounded temporary emission strings for streaming validation.
// No hashes or truncation that could mistake a collision for an exact match.
struct RuleReferenceIndex {
#if FASTBEE_ENABLE_CAMERA
    // Captured before taking the rules lock, only for the staged commit path.
    bool peripheralImportPending = false;
    uint8_t cameraReports = 0;
#endif
    char ids[ResourceProfile::MAX_PERIPH_EXEC_RULES][ResourceProfile::MAX_RULE_ID_LEN + 1];
    size_t count = 0;
    size_t emittedBytes = 0;
    RuleCompletionGraph completion;
    // At most profile.rules * MAX_ACTIONS_PER_RULE exact IDs. Strings are
    // copied once during the first streaming pass and released with the index.
    // No hash collisions or fixed-buffer truncation can invent/drop an edge.
    std::unique_ptr<char[]> emitted[ResourceProfile::MAX_PERIPH_EXEC_RULES][MAX_ACTIONS_PER_RULE];

    const char* captureRuleEmissions(JsonObjectConst rule, char* (*allocate)(size_t)) {
        if (!count || count > RuleCompletionGraph::Capacity ||
            rule["actions"].size() > MAX_ACTIONS_PER_RULE) return "CONFIG_RULE_EVENT_GRAPH_LIMIT";
        size_t used = 0;
        const bool enabled = rule["enabled"].isNull() || rule["enabled"].as<bool>();
        for (JsonObjectConst action : rule["actions"].as<JsonArrayConst>()) {
            if (enabled && hasDynamicRuleEventTarget(action["actionType"].as<uint8_t>(),
                    action["targetPeriphId"].as<const char*>(), action["useReceivedValue"].as<bool>()))
                return "CONFIG_RULE_EVENT_DYNAMIC_TARGET";
            const char* event = fixedRuleActionEvent(action["actionType"].as<uint8_t>(),
                action["targetPeriphId"].as<const char*>(), action["actionValue"].as<const char*>(),
                action["useReceivedValue"].as<bool>(), ids[count - 1]);
            if (!event || !*event) continue;
            bool duplicate = false;
            for (size_t i = 0; i < used; ++i)
                if (std::strcmp(emitted[count - 1][i].get(), event) == 0) duplicate = true;
            if (duplicate) continue;
            const size_t length = std::strlen(event);
            // Bound aggregate streaming scratch independently of allocator
            // health; every actual copy uses the supplied guarded allocator.
            if (length >= kMaxBytes || length + 1 > kMaxBytes - emittedBytes)
                return "CONFIG_RULE_EVENT_GRAPH_LIMIT";
            std::unique_ptr<char[]> copy(allocate ? allocate(length + 1) : nullptr);
            if (!copy) return "CONFIG_MEMORY_PRESSURE";
            std::memcpy(copy.get(), event, length + 1);
            emitted[count - 1][used++] = std::move(copy);
            emittedBytes += length + 1;
        }
        return nullptr;
    }

    const char* recordCompletionRule(JsonObjectConst rule) {
        if (count > RuleCompletionGraph::Capacity) return "CONFIG_RULE_EVENT_GRAPH_LIMIT";
        if (rule["triggers"].size() > MAX_TRIGGERS_PER_RULE) return "CONFIG_RULE_EVENT_GRAPH_LIMIT";
        const char* id = rule["id"].as<const char*>();
        size_t target = 0;
        while (target < count && std::strcmp(ids[target], id ? id : "") != 0) ++target;
        if (target == count) return "CONFIG_RULE_EVENT_GRAPH_LIMIT";
#if FASTBEE_ENABLE_CAMERA
        if (!peripheralImportPending)
            if (const char* issue = recordCameraReports(rule, cameraReports)) return issue;
#endif
        // Match decodeConfigRule's legacy default and accepted boolean/0/1 forms.
        completion.setEnabled(target, rule["enabled"].isNull() || rule["enabled"].as<bool>());
        for (JsonObjectConst trigger : rule["triggers"].as<JsonArrayConst>()) {
            if (trigger["triggerType"].as<uint8_t>() != static_cast<uint8_t>(ExecTriggerType::EVENT_TRIGGER)) continue;
            const char* sourceId = trigger["eventId"].as<const char*>();
            if (!sourceId || !*sourceId) continue;
#if FASTBEE_ENABLE_CAMERA
            if (peripheralImportPending && Camera::eventPrefix(sourceId))
                return "CONFIG_CAMERA_PERIPHERALS_PENDING";
#endif
            for (size_t source = 0; source < count; ++source) {
                if (std::strcmp(ids[source], sourceId) == 0) completion.addEdge(source, target);
                for (size_t i = 0; i < MAX_ACTIONS_PER_RULE; ++i)
                    if (emitted[source][i] && std::strcmp(emitted[source][i].get(), sourceId) == 0)
                        completion.addEdge(source, target);
            }
        }
        return nullptr;
    }

    bool add(JsonVariantConst value) {
        if (count >= ResourceProfile::MAX_PERIPH_EXEC_RULES ||
            !textFits(value, ResourceProfile::MAX_RULE_ID_LEN, true)) return false;
        std::strcpy(ids[count++], value.as<const char*>());
        return true;
    }

    bool contains(JsonVariantConst value) const {
        if (!textFits(value, ResourceProfile::MAX_RULE_ID_LEN, true)) return false;
        for (size_t i = 0; i < count; ++i)
            if (std::strcmp(ids[i], value.as<const char*>()) == 0) return true;
        return false;
    }
};

inline const char* validateRuleReferences(JsonObjectConst rule, const RuleReferenceIndex& index) {
    for (JsonObjectConst action : rule["actions"].as<JsonArrayConst>()) {
        const uint8_t type = action["actionType"].as<uint8_t>();
        if ((type == static_cast<uint8_t>(ExecActionType::ACTION_ENABLE_EXEC_RULE) ||
             type == static_cast<uint8_t>(ExecActionType::ACTION_DISABLE_EXEC_RULE)) &&
            !index.contains(action["targetPeriphId"])) return "CONFIG_RULE_REFERENCE";
    }
    return nullptr;
}

inline const char* validateRule(JsonObjectConst rule
#if FASTBEE_ENABLE_CAMERA
        , bool requireBinding = true
#endif
) {
    if (rule.isNull()) return "CONFIG_RULE_OBJECT";
    if (!textFits(rule["id"], ResourceProfile::MAX_RULE_ID_LEN, true)) return "CONFIG_RULE_ID";
#if FASTBEE_ENABLE_CAMERA
    if (Camera::eventPrefix(rule["id"].as<const char*>())) return "CONFIG_CAMERA_EVENT_RESERVED";
#endif
    if (!textFits(rule["name"], ResourceProfile::MAX_RULE_NAME_LEN, true)) return "CONFIG_RULE_NAME";
    if (!textFits(rule["scriptContent"], ResourceProfile::MAX_SCRIPT_CONTENT_LEN)) return "CONFIG_RULE_SCRIPT";
    if (!boolFits(rule["enabled"]) || !boolFits(rule["reportAfterExec"]) ||
        !boolFits(rule["allowPanelControl"]) || !boolFits(rule["recordHistory"]) ||
        !uintFits(rule["execMode"], 1) || !uintFits(rule["protocolType"], 5)) return "CONFIG_RULE_TYPE";
    const JsonArrayConst triggers = rule["triggers"].as<JsonArrayConst>();
    const JsonArrayConst actions = rule["actions"].as<JsonArrayConst>();
    if (triggers.isNull() || triggers.size() == 0 || triggers.size() > MAX_TRIGGERS_PER_RULE)
        return "CONFIG_TRIGGER_COUNT";
    if (actions.isNull() || actions.size() == 0 || actions.size() > MAX_ACTIONS_PER_RULE)
        return "CONFIG_ACTION_COUNT";
    for (JsonVariantConst value : triggers) {
        const JsonObjectConst t = value.as<JsonObjectConst>();
        if (t.isNull() || !uintFits(t["triggerType"], 5) || !uintFits(t["operatorType"], 9) ||
            !uintFits(t["timerMode"], 1) || !uintFits(t["intervalSec"], UINT32_MAX) ||
            !uintFits(t["pollResponseTimeout"], UINT16_MAX) || !uintFits(t["pollMaxRetries"], UINT8_MAX) ||
            !uintFits(t["pollInterPollDelay"], UINT16_MAX)) return "CONFIG_TRIGGER_TYPE";
        for (const char* field : {"triggerPeriphId", "compareValue", "timePoint", "eventId"}) {
            if (!textFits(t[field], kMaxBytes)) return "CONFIG_TRIGGER_TEXT";
        }
#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_LIDAR_MS200
        if (!robotEventAllowed(t["triggerType"].as<uint8_t>(), t["eventId"] | "", t["triggerPeriphId"] | "",
                               t["compareValue"] | "", t["operatorType"].as<uint8_t>())) return "CONFIG_ROBOT_EVENT";
#endif
#if FASTBEE_ENABLE_CAMERA
        if (const char* issue = validateCameraSource(t["triggerType"].as<uint8_t>(), t["eventId"] | "",
                t["triggerPeriphId"] | "", t["compareValue"] | "", t["operatorType"].as<uint8_t>(),
                requireBinding)) return issue;
#endif
    }
    for (JsonVariantConst value : actions) {
        const JsonObjectConst a = value.as<JsonObjectConst>();
        if (a.isNull() || !uintFits(a["actionType"], COMPILED_RULE_ACTION_MAX) || !uintFits(a["syncDelayMs"], UINT16_MAX) ||
            !uintFits(a["execMode"], 1) || !boolFits(a["useReceivedValue"])) return "CONFIG_ACTION_TYPE";
        if (!textFits(a["targetPeriphId"], kMaxBytes) ||
            !textFits(a["actionValue"], ResourceProfile::MAX_ACTION_VALUE_LEN)) return "CONFIG_ACTION_TEXT";
#if FASTBEE_ENABLE_CAMERA
        if (cameraTarget(a["actionType"].as<uint8_t>(), a["targetPeriphId"] | "",
                a["actionValue"] | "", a["useReceivedValue"].as<bool>())) return "CONFIG_CAMERA_EVENT_RESERVED";
#endif
#if FASTBEE_ENABLE_AUDIO
        const uint8_t type = a["actionType"].as<uint8_t>();
        if (isAudioRuleAction(type)) {
            if (rule["allowPanelControl"].as<bool>()) return "PANEL_ACTION_NOT_ALLOWED";
            if (const char* issue = validateAudioRuleAction(type, a["targetPeriphId"] | "",
                    a["actionValue"] | "", a["useReceivedValue"].as<bool>())) return issue;
        }
#endif
    }
    return nullptr;
}

// Used by ordinary CRUD/save as well as the on-disk validator. Runtime fields
// are deliberately ignored. All limits are the existing unified limits.
inline const char* validateRule(const PeriphExecRule& rule
#if FASTBEE_ENABLE_CAMERA
        , bool requireBinding = true
#endif
) {
    if (rule.id.isEmpty() || rule.id.length() > ResourceProfile::MAX_RULE_ID_LEN) return "CONFIG_RULE_ID";
#if FASTBEE_ENABLE_CAMERA
    if (Camera::eventPrefix(rule.id.c_str())) return "CONFIG_CAMERA_EVENT_RESERVED";
#endif
    if (rule.name.isEmpty() || rule.name.length() > ResourceProfile::MAX_RULE_NAME_LEN) return "CONFIG_RULE_NAME";
    if (rule.scriptContent.length() > ResourceProfile::MAX_SCRIPT_CONTENT_LEN) return "CONFIG_RULE_SCRIPT";
    if (rule.triggers.empty() || rule.triggers.size() > MAX_TRIGGERS_PER_RULE) return "CONFIG_TRIGGER_COUNT";
    if (rule.actions.empty() || rule.actions.size() > MAX_ACTIONS_PER_RULE) return "CONFIG_ACTION_COUNT";
    if (rule.execMode > 1 || rule.protocolType > 5) return "CONFIG_RULE_TYPE";
    for (const auto& t : rule.triggers) {
        if (t.triggerType > 5 || t.operatorType > 9 || t.timerMode > 1) return "CONFIG_TRIGGER_TYPE";
#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_LIDAR_MS200
        if (!robotEventAllowed(t.triggerType, t.eventId.c_str(), t.triggerPeriphId.c_str(), t.compareValue.c_str(),
                               t.operatorType)) return "CONFIG_ROBOT_EVENT";
#endif
#if FASTBEE_ENABLE_CAMERA
        if (const char* issue = validateCameraSource(t.triggerType, {t.eventId.c_str(), t.eventId.length()},
                {t.triggerPeriphId.c_str(), t.triggerPeriphId.length()}, {t.compareValue.c_str(), t.compareValue.length()},
                t.operatorType, requireBinding)) return issue;
#endif
    }
    for (const auto& a : rule.actions) {
        if (a.actionType > COMPILED_RULE_ACTION_MAX || a.execMode > 1) return "CONFIG_ACTION_TYPE";
        if (a.actionValue.length() > ResourceProfile::MAX_ACTION_VALUE_LEN) return "CONFIG_ACTION_TEXT";
#if FASTBEE_ENABLE_CAMERA
        if (cameraTarget(a.actionType, a.targetPeriphId.c_str(), a.actionValue.c_str(), a.useReceivedValue))
            return "CONFIG_CAMERA_EVENT_RESERVED";
#endif
#if FASTBEE_ENABLE_AUDIO
        if (isAudioRuleAction(a.actionType)) {
            if (rule.allowPanelControl) return "PANEL_ACTION_NOT_ALLOWED";
            if (const char* issue = validateAudioRuleAction(a)) return issue;
        }
#endif
    }
    return nullptr;
}

inline const char* validateDocument(JsonVariantConst root) {
    if (!root.is<JsonObjectConst>() || !root["rules"].is<JsonArrayConst>()) return "CONFIG_RULES_ARRAY";
    const JsonArrayConst rules = root["rules"].as<JsonArrayConst>();
    if (rules.size() > ResourceProfile::MAX_PERIPH_EXEC_RULES) return "CONFIG_RULE_COUNT";
    size_t index = 0;
#if FASTBEE_ENABLE_CAMERA
    uint8_t cameraReports = 0;
#endif
    for (JsonVariantConst value : rules) {
        const char* error = validateRule(value.as<JsonObjectConst>());
        if (error) return error;
#if FASTBEE_ENABLE_CAMERA
        if (const char* issue = recordCameraReports(value.as<JsonObjectConst>(), cameraReports)) return issue;
#endif
        for (size_t previous = 0; previous < index; ++previous) {
            if (std::strcmp(value["id"].as<const char*>(), rules[previous]["id"].as<const char*>()) == 0)
                return "CONFIG_DUPLICATE_ID";
        }
        ++index;
    }
    if (!root["irKeys"].isNull() && !root["irKeys"].is<JsonArrayConst>()) return "CONFIG_IR_ARRAY";
    // The document already owns every string. Borrow its values rather than
    // allocating the streaming index or duplicating event targets on the heap.
    RuleCompletionGraph graph(rules.size());
    size_t target = 0;
    for (JsonObjectConst rule : rules) {
        const bool enabled = rule["enabled"].isNull() || rule["enabled"].as<bool>();
        graph.setEnabled(target, enabled);
        if (enabled) for (JsonObjectConst action : rule["actions"].as<JsonArrayConst>())
            if (hasDynamicRuleEventTarget(action["actionType"].as<uint8_t>(),
                    action["targetPeriphId"].as<const char*>(), action["useReceivedValue"].as<bool>()))
                return "CONFIG_RULE_EVENT_DYNAMIC_TARGET";
        for (JsonObjectConst trigger : rule["triggers"].as<JsonArrayConst>()) {
            if (trigger["triggerType"].as<uint8_t>() != static_cast<uint8_t>(ExecTriggerType::EVENT_TRIGGER)) continue;
            const char* eventId = trigger["eventId"].as<const char*>();
            if (!eventId || !*eventId) continue;
            size_t source = 0;
            for (JsonObjectConst emitter : rules) {
                const char* id = emitter["id"].as<const char*>();
                if (std::strcmp(id, eventId) == 0) graph.addEdge(source, target);
                for (JsonObjectConst action : emitter["actions"].as<JsonArrayConst>()) {
                    const char* emitted = fixedRuleActionEvent(action["actionType"].as<uint8_t>(),
                        action["targetPeriphId"].as<const char*>(), action["actionValue"].as<const char*>(),
                        action["useReceivedValue"].as<bool>(), id);
                    if (emitted && std::strcmp(emitted, eventId) == 0) graph.addEdge(source, target);
                }
                ++source;
            }
        }
        ++target;
    }
    return graph.error();
}

} // namespace PeriphExecConfig
} // namespace FastBee
