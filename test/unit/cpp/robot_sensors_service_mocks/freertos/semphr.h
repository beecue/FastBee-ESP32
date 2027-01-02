#pragma once
#define xSemaphoreTakeRecursive sensorTakeRecursive
#include "../../ads1115_driver_mocks/freertos/semphr.h"
#undef xSemaphoreTakeRecursive

// Inject contention without sleeping. Track attempts to wait on this bus
// while the shared sensor task is expected to yield immediately.
inline bool denySensorBus = false;
inline unsigned sensorBusWaits = 0;
inline BaseType_t xSemaphoreTakeRecursive(SemaphoreHandle_t mutex, TickType_t ticks) {
    if (denySensorBus && mutex->bus) {
        if (ticks) ++sensorBusWaits;
        return pdFALSE;
    }
    return sensorTakeRecursive(mutex, ticks);
}
