#pragma once
#include <cassert>
#include <cstdint>
#include <cstring>

// The test dispatches the task after startRobotAgent releases its mutex.
namespace AgentHost {
using Task = void (*)(void*);
inline Task pending = nullptr;
inline void (*onDelay)() = nullptr;
inline unsigned created = 0, deleted = 0, delays = 0;
inline bool canCreate = true;
inline uint64_t timeMs = 1000;
inline uint32_t advanceOnRead = 0;

inline void dispatch(void (*step)() = nullptr) {
    assert(pending && created == deleted + 1);
    const auto task = pending;
    pending = nullptr;
    onDelay = step;
    delays = 0;
    task(nullptr);
    onDelay = nullptr;
    assert(deleted == created);
}
}  // namespace AgentHost

inline uint32_t millis() {
    const auto now = static_cast<uint32_t>(AgentHost::timeMs);
    AgentHost::timeMs += AgentHost::advanceOnRead;
    return now;
}

constexpr int pdPASS = 1;
inline uint32_t pdMS_TO_TICKS(uint32_t ms) { return ms; }
inline int xTaskCreate(AgentHost::Task task, const char* name, uint32_t stack, void* arg,
                       unsigned priority, void* handle) {
    using namespace AgentHost;
    assert(task && !pending && !arg && !handle && !strcmp(name, "robot-ros"));
    assert(stack == 12288 && priority == 1);
    if (!canCreate) return 0;
    ++created;
    pending = task;
    return pdPASS;
}
inline void vTaskDelay(uint32_t ticks) {
    assert(ticks > 0 && ++AgentHost::delays < 100);
    AgentHost::timeMs += ticks;
    if (AgentHost::onDelay) AgentHost::onDelay();
}
inline void vTaskDelete(void* task) {
    assert(!task);
    ++AgentHost::deleted;
}
