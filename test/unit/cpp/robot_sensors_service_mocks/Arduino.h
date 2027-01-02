#pragma once
#define millis hostElapsedMillis
#define delay hostDelay
#include "../../../mocks/Arduino.h"
#undef millis
#undef delay
#undef malloc
#undef free

inline uint32_t fakeMs = UINT32_MAX - 60;
inline uint32_t millis() { return fakeMs; }
inline unsigned blockingDelays = 0;
inline void delay(unsigned long ms) {
    ++blockingDelays;
    fakeMs += static_cast<uint32_t>(ms);
}
inline int sensorTestBusLockDepth = 0, adsTestCacheLockDepth = 0;
inline bool adsTestDenyCacheLock = false;
constexpr int SDA = 1, SCL = 2;
