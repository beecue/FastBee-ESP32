#pragma once
#define millis testBaseMillis
#include "../../../mocks/Arduino.h"
#undef millis
#undef malloc
#undef free
#include <esp_timer.h>

inline uint32_t millis() { return uint32_t(testMicros / 1000); }
