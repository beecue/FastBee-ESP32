#pragma once
#include <atomic>
#include <cassert>
#include <cstring>
#include <thread>

using TaskHandle_t = void*;
constexpr int pdPASS = 1, eSuspended = 2, eRunning = 3;
inline void (*workerFn)(void*) = nullptr;
inline void* workerArgument = nullptr;
inline std::thread readerTask;
inline int readerStarts = 0, readerReaps = 0;
inline bool denyReader = false;
inline std::atomic<bool> gateReader{false}, gateSuspend{false}, beforeSuspend{false}, suspended{false};
struct Suspension {};

inline int xTaskCreate(void (*fn)(void*), const char* name, int stack, void* argument, int priority, TaskHandle_t* handle) {
    if (std::strcmp(name, "sdBackground")) {
        assert(!std::strcmp(name, "sdAudio") && !workerFn && !handle);
        workerFn = fn;
        workerArgument = argument;
        return pdPASS;
    }
    assert(!readerTask.joinable() && handle && stack == 8192 && priority == 1);
    if (denyReader) return 0;
    *handle = &readerTask;
    ++readerStarts;
    beforeSuspend = suspended = false;
    readerTask = std::thread([fn, argument] {
        while (gateReader) std::this_thread::yield();
        try { fn(argument); assert(false); }
        catch (const Suspension&) { suspended = true; }
    });
    return pdPASS;
}
inline void runWorker() { assert(workerFn); workerFn(workerArgument); assert(!workerFn); }
inline void vTaskSuspend(void* self) {
    assert(!self);
    beforeSuspend = true;
    while (gateSuspend) std::this_thread::yield();
    throw Suspension{};
}
inline int eTaskGetState(TaskHandle_t task) {
    assert(task == &readerTask && readerTask.joinable());
    return suspended ? eSuspended : eRunning;
}
inline void vTaskDelete(TaskHandle_t task) {
    if (!task) { workerFn = nullptr; return; }
    assert(eTaskGetState(task) == eSuspended);
    readerTask.join();
    ++readerReaps;
}
