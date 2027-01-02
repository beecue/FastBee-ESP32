#pragma once
#include <cstdint>
inline uint32_t boardFlash = 16u << 20;
inline int esp_flash_get_physical_size(void*, uint32_t* bytes) {
    *bytes = boardFlash;
    return 0;
}
