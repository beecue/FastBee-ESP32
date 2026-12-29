#pragma once
#include <cstdint>
#ifndef CAMERA_RUNTIME_MOCK_CLOCK
inline uint64_t fakeMs = 10000;
inline int64_t esp_timer_get_time() { return fakeMs * 1000; }
#endif
