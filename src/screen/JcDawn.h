#pragma once

#include <cstdint>
#include <cstring>

namespace FastBee::Screen::JcDawn {

#include "JcDawnData.inc"

static_assert(sizeof(kPreview) == 144 * 88 * sizeof(uint16_t));
static_assert(sizeof(kRows) == 601 * sizeof(uint16_t) && kRows[600] == sizeof(kSpans) / sizeof(kSpans[0]));
static_assert(sizeof(kPreview) + sizeof(kRows) + sizeof(kSpans) <= 92 * 1024);

// Match every decoded pixel. Switching a photo in place must immediately
// disable the built-in image, even if the buffer address and size are reused.
inline bool matches(const uint16_t* pixels, unsigned width) {
    return width == 144 && pixels && std::memcmp(pixels, kPreview, sizeof(kPreview)) == 0;
}

// Decode only the requested rows, straight into the renderer's stripe.
// Fixed spatial dithering preserves smooth skies without temporal changes.
inline void paint(uint16_t* stripe, unsigned top, unsigned rows) {
    if (!stripe || top >= 600 || rows > 600 - top) return;
    static constexpr uint8_t order[64] = {
        2, 0, 1, 3, 0, 2, 3, 1, 2, 0, 3, 1, 3, 1, 0, 2,
        1, 3, 2, 0, 2, 3, 1, 0, 3, 1, 3, 2, 0, 2, 0, 1,
        3, 2, 1, 0, 2, 1, 3, 0, 1, 2, 0, 3, 1, 3, 0, 2,
        0, 3, 2, 1, 3, 0, 2, 1, 2, 0, 2, 3, 1, 0, 3, 1
    };
    for (unsigned y = top; y < top + rows; ++y, stripe += 1024) {
        const unsigned phase = (y * 2654435769U) >> 26;
        unsigned x = 0;
        for (unsigned i = kRows[y]; i < kRows[y + 1]; ++i) {
            const uint32_t span = kSpans[i];
            const unsigned end = (span >> 22) + 1;
            const unsigned r = (span >> 15) & 127, g = (span >> 7) & 255, b = span & 127;
            uint16_t colors[4];
            for (unsigned q = 0; q < 4; ++q)
                colors[q] = (((r + q) >> 2) << 11) | (((g + 3 - q) >> 2) << 5) | ((b + (q ^ 2)) >> 2);
            for (; x < end; ++x) stripe[x] = colors[order[(phase + x) & 63]];
        }
    }
}

}  // namespace FastBee::Screen::JcDawn
