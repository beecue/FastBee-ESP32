#pragma once
#include <cstdint>
inline uint32_t boardRam = 8u << 20;
inline bool esp_psram_is_initialized() { return boardRam != 0; }
inline uint32_t esp_psram_get_size() { return boardRam; }
