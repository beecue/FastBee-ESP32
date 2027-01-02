#pragma once
#include <Arduino.h>
#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_LIDAR_MS200
#include "core/UartEventOrigin.h"
#endif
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
#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_LIDAR_MS200
    unsigned dispatched = 0;
    FastBee::UartEventOrigin origin{};
    String event;
    void dispatchEventMatchedRules(const String& id, const String&, const FastBee::UartEventOrigin& source) {
        ++dispatched;
        event = id;
        origin = source;
    }
#endif
};
