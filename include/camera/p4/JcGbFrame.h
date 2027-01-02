#pragma once

#include "camera/boards/JcStill.h"
#include "camera/p4/H264Encoder.h"

namespace FastBee::Camera::P4 {
struct JcGbFrame {
    static constexpr uint16_t Width = JcStill::previewWidth, Height = 368;
    static constexpr unsigned Fps = 5;
    static void configure(esp_h264_enc_cfg_hw_t& config) {
        config.gop = config.fps = Fps;
        config.rc = {240000, 22, 46};
    }

    // Same centre crop and decimation as the local preview. Four black
    // lines at each edge keep the picture undistorted on a 16x16 MB grid.
    // The CSI and encoder use separate buffers with independent DMA owners.
    static void pack(const uint16_t* frame, uint8_t* raw) {
        constexpr unsigned row = 3 * Width / 2;
        constexpr unsigned border = (Height - JcStill::previewHeight) / 2;
        static_assert(Width % 16 == 0 && Height % 16 == 0 && border == 4);
        static_assert(JcStill::width == Width * 2 + 8 && JcStill::height == JcStill::previewHeight * 2 + 8);
        for (unsigned i = 0; i < border * row; i += 3) {
            auto* end = raw + (Height - border) * row;
            raw[i] = end[i] = 128;
            raw[i + 1] = raw[i + 2] = end[i + 1] = end[i + 2] = 16;
        }
        for (unsigned y = 0; y < JcStill::previewHeight; y += 2) {
            const auto* top = frame + (2 * y + 4) * JcStill::width + 4;
            const auto* bottom = top + 2 * JcStill::width;
            auto* u = raw + (y + border) * row;
            auto* v = u + row;
            // BT.601 limited range with one chroma pair per 2x2 block.
            for (unsigned x = 0; x < 2 * Width; x += 4) {
                const Pixel a(top[x]), b(top[x + 2]), c(bottom[x]), d(bottom[x + 2]);
                const int r = a.r + b.r + c.r + d.r, g = a.g + b.g + c.g + d.g;
                const int blue = a.b + b.b + c.b + d.b;
                constexpr int bias = 128 * 1024 + 512;
                *u++ = (bias - 38 * r - 74 * g + 112 * blue) >> 10;
                *u++ = a.y();
                *u++ = b.y();
                *v++ = (bias + 112 * r - 94 * g - 18 * blue) >> 10;
                *v++ = c.y();
                *v++ = d.y();
            }
        }
    }

private:
    struct Pixel {
        int r, g, b;
        explicit Pixel(uint16_t word) : r(word >> 11), g((word >> 5) & 63), b(word & 31) {
            r = (r << 3) | (r >> 2);
            g = (g << 2) | (g >> 4);
            b = (b << 3) | (b >> 2);
        }
        uint8_t y() const { return 16 + ((66 * r + 129 * g + 25 * b + 128) >> 8); }
    };
};
} // namespace FastBee::Camera::P4
