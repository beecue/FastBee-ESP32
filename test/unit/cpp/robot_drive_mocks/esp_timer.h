#pragma once
#include <cstdint>

// The output task can run later than the shared wheel sample.
inline uint64_t driveNowUs = 0;
inline int64_t esp_timer_get_time() { return int64_t(driveNowUs); }
