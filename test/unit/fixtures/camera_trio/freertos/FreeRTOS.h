#pragma once
#define pdMS_TO_TICKS(ms) (ms)
#ifndef CAMERA_RUNTIME_MOCK_CLOCK
using portMUX_TYPE = int;
#define portMUX_INITIALIZER_UNLOCKED 0
inline void portENTER_CRITICAL(portMUX_TYPE*) {}
inline void portEXIT_CRITICAL(portMUX_TYPE*) {}
#endif
