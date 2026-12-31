#pragma once
#include <cstdint>

// Exercise micros() rollover while maintaining an uninterrupted 64-bit clock.
inline uint64_t testMicros = UINT32_MAX - 26000;
inline int64_t esp_timer_get_time() { return ++testMicros; }
