#pragma once

#include <cstddef>
#include <cstdint>

namespace FastBee {
namespace Screen {

// The browser center-crops to RGB888. Four unpadded base64 characters form
// exactly one pixel. The renderer never opens a PNG or allocates a full frame.
struct ScreenPhoto {
    static constexpr size_t WIDTH = 48, HEIGHT = 32, COUNT = WIDTH * HEIGHT;
    static constexpr size_t LENGTH = COUNT * 4;

    static int digit(unsigned char c) {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        return c == '+' ? 62 : c == '/' ? 63 : -1;
    }

    // FNV-1a is a storage integrity check, not an authorization mechanism.
    static bool decode(const char* data, size_t length, uint16_t* out = nullptr, uint32_t* id = nullptr) {
        if (!data || length != LENGTH) return false;
        uint32_t hash = 2166136261U;
        for (size_t i = 0; i < COUNT; ++i) {
            uint32_t pixel = 0;
            for (unsigned j = 0; j < 4; ++j) {
                const auto c = static_cast<unsigned char>(*data++);
                const int value = digit(c);
                if (value < 0) return false;
                if (id) hash = (hash ^ c) * 16777619U;
                pixel = (pixel << 6) | unsigned(value);
            }
            if (out) {
                // Same 60% luminance as the Web preview.
                const unsigned r = (pixel >> 16) * 3 / 5, g = ((pixel >> 8) & 255) * 3 / 5;
                const unsigned b = (pixel & 255) * 3 / 5;
                out[i] = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3);
            }
        }
        if (id) *id = hash;
        return true;
    }

    static uint16_t mix(uint32_t a, uint32_t b, unsigned f) {
        const auto rb = (a & 0xf81fU) * (32 - f) + (b & 0xf81fU) * f;
        const auto g = (a & 0x07e0U) * (32 - f) + (b & 0x07e0U) * f;
        return ((rb >> 5) & 0xf81fU) | ((g >> 5) & 0x07e0U);
    }

    static void paint(const uint16_t* pixels, uint16_t* stripe, unsigned width, unsigned height,
                      unsigned top, unsigned rows) {
        if (!pixels || !stripe || !width || top >= height || rows > height - top) return;
        const unsigned step = width > 1 ? ((WIDTH - 1) << 16) / (width - 1) : 0;
        for (unsigned y = top; y < top + rows; ++y) {
            const unsigned v = height > 1 ? y * ((HEIGHT - 1) * 32) / (height - 1) : 0;
            const auto* a = pixels + (v >> 5) * WIDTH;
            const auto* b = v >> 5 == HEIGHT - 1 ? a : a + WIDTH;
            for (unsigned x = 0, u = 0; x < width; ++x, u += step) {
                unsigned i = u >> 16, j = i == WIDTH - 1 ? i : i + 1;
                const unsigned f = (u >> 11) & 31;
                *stripe++ = mix(mix(a[i], a[j], f), mix(b[i], b[j], f), v & 31);
            }
        }
    }
};

}  // namespace Screen
}  // namespace FastBee
