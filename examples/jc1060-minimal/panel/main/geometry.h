#pragma once

#include "screen/ScreenBacklight.h"
#include <cstdint>

namespace Jc {
constexpr int width = 1024, height = 600;
constexpr int frameBytes = width * height * sizeof(uint16_t);
constexpr int steps = 8;
constexpr int targetRadius = 24;
struct Point { int x, y; };

constexpr Point extent(unsigned rotation) {
    return (rotation & 1) ? Point{height, width} : Point{width, height};
}

// Same transform as FastBee's GT911 backend. Never clamp a bad sample into a hit.
constexpr Point logical(Point native, unsigned rotation) {
    switch (rotation) {
        case 1: return {native.y, width - 1 - native.x};
        case 2: return {width - 1 - native.x, height - 1 - native.y};
        case 3: return {height - 1 - native.y, native.x};
        default: return native;
    }
}

constexpr Point centre(int n, unsigned rotation) {
    const Point size = extent(rotation);
    return {36 + (n % 3) * (size.x - 73) / 2, 36 + (n / 3) * (size.y - 73) / 2};
}

constexpr int distance2(Point a, Point b) {
    return (a.x-b.x)*(a.x-b.x) + (a.y-b.y)*(a.y-b.y);
}

constexpr int targetAt(Point p, unsigned rotation) {
    for (int n = 0; n < 9; ++n) {
        if (distance2(p, centre(n, rotation)) <= targetRadius * targetRadius) return n;
    }
    return -1;
}

inline uint32_t duty(uint8_t percent, unsigned step) {
    using namespace FastBee::Screen;
    if (!step || step > steps) return 0;
    const uint32_t scaled = MIN_VISIBLE_BRIGHTNESS_PERCENT * 100U +
        normalizeBrightnessPercent(percent) * (100U - MIN_VISIBLE_BRIGHTNESS_PERCENT);
    return (scaled * 1023U * step + 5000U * steps) / (10000U * steps);
}

struct Chart {
    unsigned rotation = 0;
    uint16_t hits = 0;

    // Render in physical scanline order. Upper color bars, lower gray ramp,
    // a double border, crosshair targets and an asymmetric orientation marker.
    uint16_t pixel(Point native) const {
        const Point p = logical(native, rotation);
        const Point size = extent(rotation);
        const int x = p.x, y = p.y;
        if (x < 2 || y < 2 || x >= size.x-2 || y >= size.y-2) return 0xffff;
        if (x < 5 || y < 5 || x >= size.x-5 || y >= size.y-5) return 0;
        if (x >= 68 && x < 104 && y >= 8 && y-8 <= (x-68)/2) return 0xfd00;
        const int col = x < size.x/4 ? 0 : x < 3*size.x/4 ? 1 : 2;
        const int row = y < size.y/4 ? 0 : y < 3*size.y/4 ? 1 : 2;
        const int n = row*3 + col;
        const auto c = centre(n, rotation);
        const int d = distance2(p, c);
        if (d <= 28*28) {
            if (d > 26*26 || d < 4*4) return 0;
            if (d >= 23*23 || x == c.x || y == c.y) return 0xffff;
            return (hits & (1U << n)) ? 0x07e0 : 0x18e3;
        }
        if (y < size.y*3/4) {
            constexpr uint16_t bars[] = {0xffff,0xffe0,0x07ff,0x07e0,0xf81f,0xf800,0x001f,0};
            return bars[x*8/size.x];
        }
        const unsigned gray = x*64/size.x;
        return ((gray >> 1) << 11) | (gray << 5) | (gray >> 1);
    }
};
}  // namespace Jc
