#pragma once
#include <Arduino.h>
#include <cassert>
#include <functional>

using TickType_t = uint32_t;
using portMUX_TYPE = int;
constexpr int portMUX_INITIALIZER_UNLOCKED = 0, pdPASS = 1;
inline void portENTER_CRITICAL(int* lock) { assert(*lock == 0); ++*lock; }
inline void portEXIT_CRITICAL(int* lock) { assert(*lock == 1); --*lock; }
inline TickType_t pdMS_TO_TICKS(uint32_t ms) { return ms; }
inline TickType_t xTaskGetTickCount() { return millis(); }
inline uint32_t uxTaskGetStackHighWaterMark(void*) { return 2048; }
inline void vTaskDelay(uint32_t ticks) { testMicros += ticks * 1000; }
inline unsigned testFrames = 0;
inline void (*testTask)(void*) = nullptr;
inline bool testCreationFails = false;
inline std::function<void(unsigned)> testOnFrame;
inline void vTaskDelayUntil(TickType_t* anchor, uint32_t ticks) {
    assert(ticks == 10 && testFrames < 100);
    testOnFrame(testFrames++);
    *anchor += ticks;
    testMicros = uint64_t(*anchor) * 1000;
}
inline int xTaskCreate(void (*entry)(void*), const char*, uint32_t stack, void*, int, void*) {
    assert(!testTask && stack >= 4096);
    if (testCreationFails) return 0;
    testTask = entry;
    testFrames = 0;
    return pdPASS;
}
inline void vTaskDelete(void*) { testTask = nullptr; }
struct RecursiveMutexGuard {
    explicit RecursiveMutexGuard(bool lock, uint32_t wait) : held(lock) { assert(wait == 0); }
    bool isLocked() const { return held; }
    bool held;
};
