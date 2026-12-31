#pragma once
#include <Arduino.h>
enum class ExecActionType : uint8_t { ACTION_SCRIPT };
struct PeriphExecManager {
    struct Rule {
        bool enabled = false;
        struct Trigger { String triggerPeriphId, eventId; } triggers[1];
        struct Action { uint8_t actionType = 0; String actionValue, targetPeriphId; } actions[1];
    };
    std::map<int, Rule> rules;
    static PeriphExecManager& getInstance() { static PeriphExecManager service; return service; }
    bool isInitialized() const { return true; }
    bool getRulesMutex() const { return true; }
    const auto& getRules() const { return rules; }
};
