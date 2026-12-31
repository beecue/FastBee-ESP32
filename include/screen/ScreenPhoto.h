#pragma once

#include <cstddef>
#include <cstdint>

namespace FastBee {
namespace Screen {

// Unpadded Base64. Legacy RGB888 or opaque 4x4 blocks with two big-endian
// RGB565 endpoints and four rows of 2-bit interpolation indices (LSB first).
// Unique byte counts identify each geometry, without trusting client dimensions.
struct ScreenPhoto {
    static constexpr size_t WIDTH = 48, HEIGHT = 32, COUNT = WIDTH * HEIGHT;
    static constexpr size_t LENGTH = COUNT * 4;

    static constexpr unsigned maxWidth(bool p4, size_t filesystemBytes) {
        return p4 ? 180 : filesystemBytes >= 1024U * 1024U ? 144 : 120;
    }
    static constexpr unsigned widthForLength(size_t n) {
        return n == LENGTH ? WIDTH : n == 5760 ? 120 : n == 8448 ? 144 : n == 12480 ? 180 : 0;
    }
    static constexpr unsigned heightForWidth(unsigned w) {
        return w == WIDTH ? HEIGHT : w == 120 ? 72 : w == 144 ? 88 : w == 180 ? 104 : 0;
    }

    static int digit(unsigned char c) {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        return c == '+' ? 62 : c == '/' ? 63 : -1;
    }

    // FNV-1a is a storage integrity check, not an authorization mechanism.
    static bool decode(const char* data, size_t length, uint16_t* out = nullptr, uint32_t* id = nullptr) {
        const unsigned width = widthForLength(length);
        if (!data || !width) return false;
        uint32_t hash = 2166136261U, bits = 0;
        unsigned available = 0, used = 0, x = 0, y = 0;
        uint8_t block[8];
        for (size_t i = 0; i < length; ++i) {
            const auto c = static_cast<unsigned char>(data[i]);
            const int value = digit(c);
            if (value < 0) return false;
            if (id) hash = (hash ^ c) * 16777619U;
            if (!out) continue;
            bits = (bits << 6) | unsigned(value);
            available += 6;
            if (available < 8) continue;
            available -= 8;
            block[used++] = bits >> available;
            if (width == WIDTH) {
                if (used < 3) continue;
                const unsigned r = block[0] * 3 / 5, g = block[1] * 3 / 5, b = block[2] * 3 / 5;
                *out++ = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3);
            } else {
                if (used < 8) continue;
                const unsigned a = (unsigned(block[0]) << 8) | block[1];
                const unsigned b = (unsigned(block[2]) << 8) | block[3];
                uint16_t colors[4];
                for (unsigned k = 0; k < 4; ++k) {
                    // Linear interpolation and the same 60% shade as the designer.
                    const auto channel = [=](unsigned shift, unsigned mask) {
                        return (((a >> shift) & mask) * (3 - k) + ((b >> shift) & mask) * k) / 5;
                    };
                    colors[k] = (channel(11, 31) << 11) | (channel(5, 63) << 5) | channel(0, 31);
                }
                for (unsigned row = 0; row < 4; ++row)
                    for (unsigned col = 0; col < 4; ++col)
                        out[(y + row) * width + x + col] = colors[(block[4 + row] >> (2 * col)) & 3];
                x += 4;
                if (x == width) { x = 0; y += 4; }
            }
            used = 0;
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
                      unsigned top, unsigned rows, unsigned sourceWidth = WIDTH) {
        const unsigned sourceHeight = heightForWidth(sourceWidth);
        if (!sourceHeight || !pixels || !stripe || !width || top >= height || rows > height - top) return;
        const unsigned step = width > 1 ? ((sourceWidth - 1) << 16) / (width - 1) : 0;
        for (unsigned y = top; y < top + rows; ++y) {
            const unsigned v = height > 1 ? y * ((sourceHeight - 1) * 32) / (height - 1) : 0;
            const auto* a = pixels + (v >> 5) * sourceWidth;
            const auto* b = v >> 5 == sourceHeight - 1 ? a : a + sourceWidth;
            for (unsigned x = 0, u = 0; x < width; ++x, u += step) {
                unsigned i = u >> 16, j = i == sourceWidth - 1 ? i : i + 1;
                const unsigned f = (u >> 11) & 31;
                *stripe++ = mix(mix(a[i], a[j], f), mix(b[i], b[j], f), v & 31);
            }
        }
    }
};

}  // namespace Screen
}  // namespace FastBee
