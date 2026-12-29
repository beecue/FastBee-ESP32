#pragma once

#include <cstddef>
#include <cstdint>

namespace FastBee::Screen {

// Packed R,G,B bytes in display order. The backend supplies separate,
// non-overlapping storage for one scanline or stripe. No frame allocation.
inline bool expandRgb565(const uint16_t* input, size_t pixels,
                         uint8_t* output, size_t capacity) {
    if (!input || !output || pixels > capacity / 3U) return false;
    for (size_t i = 0; i < pixels; ++i) {
        const uint16_t value = input[i];
        *output++ = static_cast<uint8_t>((value >> 11) * 255U / 31U);
        *output++ = static_cast<uint8_t>(((value >> 5) & 63U) * 255U / 63U);
        *output++ = static_cast<uint8_t>((value & 31U) * 255U / 31U);
    }
    return true;
}

} // namespace FastBee::Screen
