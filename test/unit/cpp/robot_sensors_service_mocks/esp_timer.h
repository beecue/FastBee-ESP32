#pragma once
#include <Arduino.h>
inline int64_t esp_timer_get_time() {
    static uint64_t base = 0;
    static uint32_t previous = 0;
    if (fakeMs < previous) base += UINT64_C(1) << 32;
    previous = fakeMs;
    return static_cast<int64_t>(base + fakeMs) * 1000;
}
