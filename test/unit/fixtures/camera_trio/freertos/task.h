#pragma once
#include <esp_timer.h>
#ifndef CAMERA_RUNTIME_MOCK_CLOCK
inline void vTaskDelay(unsigned ms) { fakeMs += ms; }
#else
inline void vTaskDelay(unsigned) {}
#endif
