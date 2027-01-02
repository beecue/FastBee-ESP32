#pragma once

#include <Arduino.h>
#include <vector>

constexpr size_t MAX_ACTIONS_PER_RULE = 4;
struct MutexGuard {
    explicit MutexGuard(bool available, unsigned wait) : locked(available && wait == 0) {}
    bool isLocked() const { return locked; }
    bool locked;
};

enum class ExecTriggerType : uint8_t { TIMER_TRIGGER = 1, EVENT_TRIGGER = 4 };
struct ExecTrigger {
    uint8_t triggerType = 0, timerMode = 0;
    uint32_t intervalSec = 0;
    String triggerPeriphId, eventId;
};
struct ExecAction { String targetPeriphId; };
struct PeriphExecRule {
    uint64_t runtimeRevision = 9, outputActor = 77;
    String id = "pid-test";
    bool enabled = true;
    std::vector<ExecTrigger> triggers;
    std::vector<ExecAction> actions;
};
struct PeriphExecManager {
    static PeriphExecManager& getInstance() { static PeriphExecManager m; return m; }
    PeriphExecRule live;
    bool ready = false, current = true, busy = false;
    bool isInitialized() const { return ready; }
    bool getRulesMutex() const { return !busy; }
    bool isConfigurationRestartPending() const { return !current; }
    bool hasConfigurationLoadError() const { return false; }
    const PeriphExecRule* getRule(const String& id) const { return id == live.id ? &live : nullptr; }
};
