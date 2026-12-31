#pragma once
#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <cassert>
#include <functional>

#if defined(configSUPPORT_STATIC_ALLOCATION) && configSUPPORT_STATIC_ALLOCATION == 1
// The S3 qio_qspi IDF v5.5.4 archive has 352/92-byte objects. Also exercise
// a larger task control block. The production build uses its SDK's own types.
struct StaticTask_t { uint8_t bytes[ROBOT_TEST_TCB_BYTES]; };
struct StaticSemaphore_t { uint8_t bytes[92]; };
#endif
struct portMUX_TYPE { uint32_t owner = 0, depth = 0; };
#define portMUX_INITIALIZER_UNLOCKED {}
inline void portENTER_CRITICAL(portMUX_TYPE* lock) { assert(!lock->depth); ++lock->depth; }
inline void portEXIT_CRITICAL(portMUX_TYPE* lock) { assert(lock->depth == 1); --lock->depth; }
using TaskHandle_t = void*;
enum eTaskState { eRunning, eSuspended };
namespace FastBee::Robot { void pollRobotSensors(bool allowed); }

// Cooperative scheduler: the harness explicitly runs the queued job and
// observes or revokes it at deterministic delay boundaries.
namespace Schedule {
inline std::function<void()> queued;
inline std::function<void(uint32_t)> delayed;
inline bool failCreate = false;
inline bool suspended = false, holdRetirement = false;
inline uint32_t watermark = 1600, allocated = 0;
inline unsigned healthyChecks = 0;
inline unsigned created = 0, deleted = 0, delays = 0;

inline void run() {
    assert(queued);
    auto job = std::move(queued);
    queued = {};
    delays = 0;
    job();
    assert(suspended);
    if (holdRetirement) return;
    FastBee::Robot::pollRobotSensors(true);
    assert(deleted == created && !allocated);
}
}
inline BaseType_t xTaskCreate(void (*entry)(void*), const char* name, uint32_t stack, void* arg,
                              UBaseType_t priority, void*) {
    assert(stack && stack <= 6 * 1024 && priority == 1);
    assert(!std::strcmp(name, "robot-sense") && !Schedule::allocated);
    if (Schedule::failCreate) return pdFAIL;
    assert(!Schedule::queued && arg);
    Schedule::allocated = stack;
    Schedule::queued = [entry, arg] { entry(arg); };
    ++Schedule::created;
    return pdPASS;
}
#define INCLUDE_uxTaskGetStackHighWaterMark 1
inline UBaseType_t uxTaskGetStackHighWaterMark(void*) {
    assert(Schedule::allocated && Schedule::watermark <= Schedule::allocated);
    if (Schedule::healthyChecks) {
        --Schedule::healthyChecks;
        return 1600;
    }
    return Schedule::watermark;  // Inject a boundary, never a measured watermark.
}
inline TaskHandle_t xTaskGetCurrentTaskHandle() {
    assert(Schedule::allocated && !Schedule::suspended);
    return &Schedule::allocated;
}
inline void vTaskSuspend(TaskHandle_t task) {
    assert(!task && Schedule::allocated && !Schedule::suspended);
    Schedule::suspended = true;
}
inline eTaskState eTaskGetState(TaskHandle_t task) {
    assert(task == &Schedule::allocated && Schedule::allocated);
    return Schedule::suspended && !Schedule::holdRetirement ? eSuspended : eRunning;
}
inline void vTaskDelete(TaskHandle_t task) {
    assert(eTaskGetState(task) == eSuspended);
    Schedule::suspended = false;
    Schedule::allocated = 0;
    ++Schedule::deleted;
}
inline void vTaskDelay(TickType_t ticks) {
    assert(ticks && ++Schedule::delays <= 200);
    assert(!sensorTestBusLockDepth && !adsTestCacheLockDepth);
    fakeMs += ticks;
    assert(Schedule::delayed);
    Schedule::delayed(ticks);
}
