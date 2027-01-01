#pragma once
#include <cstdint>
inline int64_t clockUs = 5000000;
inline int64_t esp_timer_get_time() { return clockUs; }
