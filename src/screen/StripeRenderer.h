#ifndef STRIPE_RENDERER_H
#define STRIPE_RENDERER_H

#include "core/FeatureFlags.h"
#if FASTBEE_JC_V3_APP
#include "camera/boards/JcStill.h"
#endif
#if FASTBEE_ENABLE_SCREEN_UI && defined(ARDUINO_ARCH_ESP32)

#include <Arduino.h>
#include <U8g2lib.h>
#include <esp_heap_caps.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include "core/ScreenPanelManager.h"
#if FASTBEE_ENABLE_VOICE_CHAT
#include "core/AudioService.h"
#endif
#include "screen/ScreenBackend.h"
#include "screen/ScreenGeometry.h"
#include "screen/ScreenPhoto.h"
#if FASTBEE_JC_V3_APP && FASTBEE_SCREEN_DESKTOP_EDIT
#include "screen/JcDawn.h"
#endif
#include "screen/DesktopEditor.h"
#include "screen/ScreenInteraction.h"
#include "screen/StripeChangeCache.h"
#include "screen/WeatherStatusText.h"
#include "screen/PanelStatusText.h"
#include "screen/ScreenThemeVocabulary.h"
#if FASTBEE_SCREEN_LVGL
#include "screen/LvglDesktop.h"
#endif
#if FASTBEE_ENABLE_SD_BACKGROUND
#include "screen/SdBackground.h"
#endif

namespace FastBee {
namespace Screen {

constexpr uint16_t rgb565(uint8_t red, uint8_t green, uint8_t blue) {
    return static_cast<uint16_t>(((red & 0xF8U) << 8U) |
                                 ((green & 0xFCU) << 3U) |
                                 (blue >> 3U));
}
inline uint16_t blend565(uint16_t foreground, uint16_t background, uint8_t alpha) {
    const uint16_t inverse = 255U - alpha;
    const uint8_t fr = static_cast<uint8_t>(((foreground >> 11U) & 0x1FU) << 3U);
    const uint8_t fg = static_cast<uint8_t>(((foreground >> 5U) & 0x3FU) << 2U);
    const uint8_t fb = static_cast<uint8_t>((foreground & 0x1FU) << 3U);
    const uint8_t br = static_cast<uint8_t>(((background >> 11U) & 0x1FU) << 3U);
    const uint8_t bg = static_cast<uint8_t>(((background >> 5U) & 0x3FU) << 2U);
    const uint8_t bb = static_cast<uint8_t>((background & 0x1FU) << 3U);
    return rgb565(static_cast<uint8_t>((fr * alpha + br * inverse) / 255U),
                  static_cast<uint8_t>((fg * alpha + bg * inverse) / 255U),
                  static_cast<uint8_t>((fb * alpha + bb * inverse) / 255U));
}
// Label color that stays readable on a 5/6/5 fill: light fills get a near
// black label, dark fills stay white. Used for palette-derived action
// buttons so theme switches cannot push contrast below a readable level.
inline uint16_t textOn565(uint16_t fill) {
    const unsigned r = ((fill >> 11U) & 0x1FU) * 255U / 31U;
    const unsigned g = ((fill >> 5U) & 0x3FU) * 255U / 63U;
    const unsigned b = (fill & 0x1FU) * 255U / 31U;
    const unsigned luminance = (299U * r + 587U * g + 114U * b) / 1000U;
    return luminance > 140U ? rgb565(12, 14, 16) : rgb565(255, 255, 255);
}
struct Palette {
    uint16_t background;
    uint16_t backgroundAlt;
    uint16_t card;
    uint16_t cardBorder;
    uint16_t text;
    uint16_t muted;
    uint16_t accent;
    uint16_t success;
    uint16_t warning;
    uint16_t danger;
};

Palette paletteFor(const char* theme);

inline void applyPanelPalette(Palette& palette, const ScreenPanelPalette& colors) {
    if (colors.mask & ScreenPanelPalette::BACKGROUND) palette.background = colors.background;
    if (colors.mask & ScreenPanelPalette::CARD) palette.card = colors.card;
    if (colors.mask & ScreenPanelPalette::TEXT) {
        palette.text = colors.text;
        palette.muted = blend565(colors.text, palette.card, 204);
    }
    if (colors.mask & ScreenPanelPalette::ACCENT) palette.accent = colors.accent;
}

using PixelRect = ScreenPixelRect;

uint16_t decodeUtf8(const char*& text);

#if FASTBEE_JC_V3_APP
struct JcLabelGlyph {
    uint16_t code, offset;
    int8_t left, top;
    uint8_t width, height, advance;
};
#include "screen/fonts/JcLabelData.inc"

inline const JcLabelGlyph* jcLabelGlyph(uint16_t code) {
    const auto* end = kJcLabelGlyphs + sizeof(kJcLabelGlyphs) / sizeof(kJcLabelGlyphs[0]);
    const auto* glyph = std::lower_bound(kJcLabelGlyphs, end, code,
        [](const JcLabelGlyph& g, uint16_t c) { return g.code < c; });
    return glyph != end && glyph->code == code ? glyph : nullptr;
}
#endif

// Shared with screenMemoryAvailable(). Optional metadata must leave this free.
constexpr size_t SCREEN_PSRAM_RESERVE = 8U * 1024U;
void* allocatePreferred(size_t bytes);

class StripeCanvas;
extern StripeCanvas* activeFontCanvas;

class StripeCanvas {
public:
    StripeCanvas(uint16_t* pixels, uint16_t width, uint16_t fullHeight,
                 uint16_t stripeY, uint16_t stripeHeight)
        : _pixels(pixels), _width(width), _fullHeight(fullHeight),
          _stripeY(stripeY), _stripeHeight(stripeHeight) {
        memset(&_font, 0, sizeof(_font));
        _font.ll_hvline = fontLine;
        _font.cb = U8G2_R0;
        _font.width = width;
        _font.height = fullHeight;
        _font.pixel_buf_width = width;
        _font.pixel_buf_height = stripeHeight;
        _font.pixel_curr_row = stripeY;
        _font.user_x0 = 0;
        _font.user_x1 = width;
        _font.user_y0 = stripeY;
        _font.user_y1 = stripeY + stripeHeight;
        _font.buf_y0 = stripeY;
        _font.buf_y1 = stripeY + stripeHeight;
        // This canvas bypasses SetupBuffer: initialize its clip intersection too.
        // A zeroed intersection suppresses every glyph in U8g2_DrawHVLine.
        u8g2_SetMaxClipWindow(&_font);
        _font.draw_color = 1;
        activeFontCanvas = this;
        u8g2_SetFont(&_font, u8g2_font_wqy12_t_gb2312);
        u8g2_SetFontMode(&_font, 1);
        u8g2_SetFontDirection(&_font, 0);
        u8g2_SetFontPosTop(&_font);
    }

    ~StripeCanvas() {
        if (activeFontCanvas == this) activeFontCanvas = nullptr;
    }

    bool intersectsRows(int32_t top, int32_t bottom) const {
        return top < static_cast<int32_t>(_stripeY + _stripeHeight) &&
               bottom > static_cast<int32_t>(_stripeY);
    }

    void clear(uint16_t color) {
        std::fill(_pixels, _pixels + static_cast<size_t>(_width) * _stripeHeight,
                  color);
    }

    void gradient(uint16_t top, uint16_t bottom) {
        for (uint16_t localY = 0; localY < _stripeHeight; ++localY) {
            const uint16_t globalY = _stripeY + localY;
            const uint8_t alpha = _fullHeight <= 1 ? 0 : static_cast<uint8_t>(
                (static_cast<uint32_t>(globalY) * 255U) / (_fullHeight - 1U));
            const uint16_t color = blend565(bottom, top, alpha);
            std::fill(_pixels + static_cast<size_t>(localY) * _width,
                      _pixels + static_cast<size_t>(localY + 1U) * _width,
                      color);
        }
    }

    uint16_t stripeY() const { return _stripeY; }

private:
    // Quantize each gradient once per scanline. A small, spatially fixed
    // threshold pattern hides RGB565 bands without changing pixels between
    // frames. Stagger green against red to limit luminance variation.
    struct LandscapePaint {
        uint16_t tile[64];

        void shade(uint16_t top, uint16_t bottom, int y, int from, int to) {
            const int t = std::min(256, std::max(0, (y - from * 256) / (to - from)));
            const auto mix = [t](int a, int b) { return a * (256 - t) + b * t; };
            const int r = mix(top >> 11, bottom >> 11);
            const int g = mix((top >> 5) & 63, (bottom >> 5) & 63);
            const int b = mix(top & 31, bottom & 31);
            uint16_t colors[8];
            for (int k = 0; k < 8; ++k) {
                const int q = 16 + 32 * k;
                colors[k] = (((r + q) >> 8) << 11) | (((g + 256 - q) >> 8) << 5) |
                            ((b + (q ^ 128)) >> 8);
            }
            static constexpr uint8_t order[64] = {
                5, 1, 3, 6, 0, 4, 7, 2, 4, 0, 6, 2, 7, 3, 1, 5,
                2, 6, 4, 1, 5, 7, 3, 0, 6, 3, 7, 5, 1, 4, 0, 2,
                7, 4, 2, 0, 5, 3, 6, 1, 3, 5, 0, 7, 2, 6, 1, 4,
                1, 7, 5, 3, 6, 0, 4, 2, 5, 0, 4, 6, 2, 1, 7, 3
            };
            const unsigned phase = (static_cast<uint32_t>(y) * 2654435769U) >> 26;
            for (unsigned i = 0; i < 64; ++i) tile[i] = colors[order[(phase + i) & 63]];
        }

        void span(uint16_t* line, int x, int end) const {
            while (x < end) {
                const int offset = x & 63;
                const int n = std::min(end - x, 64 - offset);
                memcpy(line + x, tile + offset, n * sizeof(uint16_t));
                x += n;
            }
        }
    };

public:
    void landscape(uint16_t base, bool lake = false) {
        // Heights in 1/256 screen units. Quadratic B-splines interpolate
        // adjoining foothills, with subpixel coverage at the silhouette.
        // All positions refer to the full canvas, including partial stripes.
        static constexpr uint8_t ridge[][64] = {
            {137,135,131,132,129,125,127,130, 131,130,134,136,138,137,140,142,
             141,138,136,137,140,143,144,147, 150,151,153,152,154,158,157,155,
             153,149,148,145,144,140,137,138, 135,132,127,125,127,124,119,122,
             124,128,127,129,133,135,139,140, 138,134,136,135,131,132,129,126},
            {145,143,144,147,151,153,154,156, 154,153,150,148,145,143,144,146,
             150,152,151,154,157,158,161,163, 165,168,167,169,171,172,170,169,
             166,164,162,163,160,156,154,150, 148,149,152,150,147,145,144,141,
             139,138,141,142,146,144,141,139, 135,133,131,134,135,139,142,141},
            {153,154,156,159,158,161,162,166, 169,171,172,176,175,177,178,176,
             173,169,168,166,163,164,167,169, 174,176,179,182,184,185,186,188,
             186,187,183,182,177,176,174,171, 168,167,164,163,160,158,160,162,
             164,162,159,156,155,153,151,152, 154,154,151,149,146,144,143,140},
            {164,166,170,173,175,178,179,182, 184,183,186,188,191,194,195,197,
             199,198,201,202,203,204,201,200, 197,195,196,198,200,203,205,206,
             209,211,209,207,205,202,201,196, 193,190,186,183,182,179,175,174,
             171,168,169,170,172,171,169,166, 165,163,160,158,159,158,156,153}
        };
        struct Layer { int start, end; uint16_t nearColor, mist; };
        static constexpr Layer dusk[] = {
            {119, 158, rgb565(73, 73, 128), rgb565(158, 104, 141)},
            {131, 172, rgb565(56, 61, 113), rgb565(111, 91, 136)},
            {140, 188, rgb565(35, 47, 88), rgb565(76, 77, 122)},
            {153, 211, rgb565(28, 39, 74), rgb565(14, 25, 47)}
        };
        static constexpr Layer jade[] = {
            {119, 158, rgb565(25, 87, 115), rgb565(92, 150, 155)},
            {131, 172, rgb565(22, 74, 98), rgb565(56, 117, 133)},
            {140, 188, rgb565(15, 56, 77), rgb565(30, 89, 109)},
            {153, 211, rgb565(12, 42, 65), rgb565(10, 58, 76)}
        };
        const auto* layers = lake ? jade : dusk;
        const uint16_t sky = lake ? rgb565(17, 87, 109) : rgb565(46, 70, 120);
        const uint16_t horizon = lake ? rgb565(93, 164, 159) : rgb565(197, 114, 135);
        const int scale = lake ? std::max(1, _fullHeight * 3 / 4) : _fullHeight;
        LandscapePaint paint;
        for (int row = 0; row < _stripeHeight; ++row) {
            auto* line = _pixels + size_t(row) * _width;
            const int y = _stripeY + row;
            const int t = (uint32_t(y) << 16) / _fullHeight;
            if (lake && t >= 184 * 256) {
                paint.shade(rgb565(36, 102, 116), rgb565(9, 34, 57), t, 184, 256);
                paint.span(line, 0, _width);
                continue;
            }
            const int sample = y * 256 - (lake ? _fullHeight * 22 : 0);
            const int depth = lake ? std::max(0, sample) * 256U / scale : t;
            // Start with the nearest layer that covers the entire row.
            int first = 3;
            while (first >= 0 && sample < layers[first].end * scale + 256) --first;
            if (first < 0) {
                if (t < 96 * 256) paint.shade(base, sky, t, 0, 96);
                else paint.shade(sky, horizon, t, 96, lake ? 140 : 154);
                paint.span(line, 0, _width);
            }
            for (int layer = std::max(first, 0); layer < 4; ++layer) {
                const Layer& band = layers[layer];
                if (sample < band.start * scale) break;
                paint.shade(band.nearColor, band.mist, depth, band.start,
                            layer == 3 && !lake ? 256 : band.end);
                if (layer == first) {
                    paint.span(line, 0, _width);
                    continue;
                }
                const auto* points = ridge[layer];
                int start = 0;
                for (int i = 0; i < 64; ++i) {
                    const int j = lake ? 63 - i : i;
                    const int a = points[lake ? std::min(63, j + 1) : std::max(0, j - 1)];
                    const int b = points[j];
                    const int c = points[lake ? std::max(0, j - 1) : std::min(63, j + 1)];
                    if (sample >= std::max({a, b, c}) * scale + 256) continue;
                    const int left = i * _width / 64, right = (i + 1) * _width / 64;
                    paint.span(line, start, left);
                    start = right;
                    if (left == right || sample < std::min({a, b, c}) * scale) continue;
                    // Only evaluate curves in segments crossing this scanline.
                    const int step = 65536 / (right - left);
                    int u = step / 2;
                    for (int x = left; x < right; ++x, u += step) {
                        const int f = u >> 10, g = 64 - f;
                        const int bend = (a - b) * g * g + (c - b) * f * f;
                        const int alpha = sample - b * scale - bend * scale / 8192;
                        if (alpha >= 255) line[x] = paint.tile[x & 63];
                        else if (alpha > 0) line[x] = blend565(paint.tile[x & 63], line[x], alpha);
                    }
                }
                paint.span(line, start, _width);
            }
        }
        if (lake) {
            const int radius = std::min(_width, _fullHeight) / 26;
            const int x = _width * 4 / 5, y = _fullHeight / 11;
            // Preserve the actual sky inside the crescent.
            const int offset = radius / 3, inner = radius * 4 / 5;
            for (int dy = std::max(-radius, _stripeY - y);
                 dy <= std::min(radius, _stripeY + _stripeHeight - 1 - y); ++dy) {
                for (int dx = -radius; dx <= radius; ++dx) {
                    if (dx * dx + dy * dy <= radius * radius &&
                        (dx + offset) * (dx + offset) + (dy + offset) * (dy + offset) > inner * inner)
                        pixel(x + dx, y + dy, rgb565(157, 211, 209));
                }
            }
            // Short glints below the moon, clipped to this stripe by fillRect.
            static constexpr uint8_t reflection[][3] = {
                {186,80,2}, {189,79,4}, {193,81,3}, {198,77,5}, {199,83,2},
                {205,80,6}, {211,78,3}, {219,82,4}, {228,76,5}, {238,81,3}
            };
            for (const auto& glint : reflection) {
                const int length = _width * glint[2] / 100;
                fillRect(_width * glint[1] / 100 - length / 2, _fullHeight * glint[0] / 256,
                         length, 1, rgb565(65, 126, 138));
            }
            static constexpr uint8_t stars[][2] = {{7, 17}, {13, 9}, {27, 19}, {44, 6}, {58, 14},
                                                     {69, 7}, {71, 16}, {86, 12}, {93, 21}};
            for (const auto& star : stars)
                pixel(_width * star[0] / 100, _fullHeight * star[1] / 100, rgb565(97, 154, 162));
        }
    }

    void pixel(int16_t x, int16_t y, uint16_t color) {
        if (x < 0 || x >= static_cast<int16_t>(_width) ||
            y < static_cast<int16_t>(_stripeY) ||
            y >= static_cast<int16_t>(_stripeY + _stripeHeight)) return;
        _pixels[static_cast<size_t>(y - _stripeY) * _width + x] = color;
    }

#if FASTBEE_JC_V3_APP
    // Sample only the stripe we own. A photo can change behind every pixel
    // along a rounded icon edge, even when its page palette stays constant.
    uint16_t stripePixel(int x, int y, uint16_t fallback) const {
        if (x < 0 || x >= _width || y < _stripeY || y >= _stripeY + _stripeHeight)
            return fallback;
        return _pixels[static_cast<size_t>(y - _stripeY) * _width + x];
    }

    // Fit the whole label before touching the buffer. Unknown, free-form or
    // oversized text uses the regular renderer and its normal clipping rules.
    bool tabletLabel(int x, int top, const char* text, int limit, uint16_t ink, bool centered = false) {
        if (!text || !*text || limit <= 0) return false;
        if (!intersectsRows(top - 3, top + 28)) return true;
        int width = 0;
        for (const char* p = text; *p;) {
            const auto* g = jcLabelGlyph(decodeUtf8(p));
            if (!g || width + g->advance > limit) return false;
            width += g->advance;
        }
        if (centered) x -= width / 2;
        while (*text) {
            const auto& g = *jcLabelGlyph(decodeUtf8(text));
            const int y = top + g.top, left = x + g.left;
            const int last = std::min<int>(g.height, _stripeY + _stripeHeight - y);
            const int stride = (g.width + 7) / 8;
            for (int row = std::max<int>(0, _stripeY - y); row < last; ++row) {
                const auto* bits = kJcLabelCoverage + g.offset + row * stride;
                auto* pixels = _pixels + static_cast<size_t>(y + row - _stripeY) * _width;
                for (int col = 0; col < g.width; ++col) {
                    const int alpha = (bits[col / 8] >> (4 * (col % 8))) & 15;
                    if (!alpha || left + col < 0 || left + col >= _width) continue;
                    auto& dst = pixels[left + col];
                    dst = alpha == 15 ? ink : blend565(ink, dst, alpha * 17);
                }
            }
            x += g.advance;
        }
        return true;
    }

    void snapshotImage(int x, int y, int w, int h, bool live) {
        const auto* frame = Camera::JcStill::pixels();
        if (!frame || w < 2 || h < 2) return;
        const int sw = live ? Camera::JcStill::previewWidth : Camera::JcStill::width;
        const int sh = live ? Camera::JcStill::previewHeight : Camera::JcStill::height;
        const int dw = std::min(w, h * sw / sh), dh = dw * sh / sw;
        if (!dh) return;
        x += (w - dw) / 2;
        y += (h - dh) / 2;
        const int last = std::min<int>(y + dh, _stripeY + _stripeHeight);
        for (int row = std::max<int>(y, _stripeY); row < last; ++row) {
            const auto* source = frame + ((row - y) * sh / dh) * sw;
            for (int col = 0; col < dw; ++col)
                pixel(x + col, row, source[col * sw / dw]);
        }
    }
#endif

    void fillRect(int16_t x, int16_t y, int16_t width, int16_t height,
                  uint16_t color) {
        if (width <= 0 || height <= 0) return;
        const int16_t x0 = std::max<int16_t>(0, x);
        const int16_t x1 = std::min<int16_t>(_width, x + width);
        const int16_t y0 = std::max<int16_t>(_stripeY, y);
        const int16_t y1 = std::min<int16_t>(_stripeY + _stripeHeight, y + height);
        if (x0 >= x1 || y0 >= y1) return;
        for (int16_t row = y0; row < y1; ++row) {
            std::fill(_pixels + static_cast<size_t>(row - _stripeY) * _width + x0,
                      _pixels + static_cast<size_t>(row - _stripeY) * _width + x1,
                      color);
        }
    }

    void rect(int16_t x, int16_t y, int16_t width, int16_t height,
              uint16_t color) {
        if (width <= 0 || height <= 0) return;
        line(x, y, x + width - 1, y, color);
        line(x, y + height - 1, x + width - 1, y + height - 1, color);
        line(x, y, x, y + height - 1, color);
        line(x + width - 1, y, x + width - 1, y + height - 1, color);
    }

    void roundedRect(int16_t x, int16_t y, int16_t width, int16_t height,
                     uint8_t radius, uint16_t fill, uint16_t border) {
        if (width <= 0 || height <= 0) return;
        radius = static_cast<uint8_t>(std::min<int16_t>(
            radius, std::min<int16_t>(width / 2, height / 2)));
        // Two rounded fills produce one border. Drawing a rectangular border
        // inside the rounded fill left extra vertical lines behind every card.
        const auto spanFill = [&](int16_t left, int16_t top, int16_t w,
                                  int16_t h, int16_t r, uint16_t color) {
            const int16_t first = std::max<int16_t>(top, _stripeY);
            const int16_t last = std::min<int16_t>(top + h, _stripeY + _stripeHeight);
            for (int16_t row = first; row < last; ++row) {
                const int16_t edge = std::min<int16_t>(row - top, top + h - 1 - row);
                int16_t inset = 0;
                if (edge < r) {
                    const int16_t dy = r - edge - 1;
                    while (inset < r && (r - inset - 1) * (r - inset - 1) + dy * dy >= r * r) ++inset;
                }
                fillRect(left + inset, row, w - 2 * inset, 1, color);
            }
        };
        spanFill(x, y, width, height, radius, border);
        if (width > 2 && height > 2)
            spanFill(x + 1, y + 1, width - 2, height - 2,
                     radius > 0 ? radius - 1 : 0, fill);
    }

    void line(int16_t x0, int16_t y0, int16_t x1, int16_t y1,
              uint16_t color) {
        // Reject only the entire primitive. Clipping its endpoints would
        // change Bresenham's error term at stripe boundaries.
        if (!intersectsRows(std::min<int32_t>(y0, y1),
                            std::max<int32_t>(y0, y1) + 1)) return;
        int16_t dx = abs(x1 - x0);
        const int16_t sx = x0 < x1 ? 1 : -1;
        int16_t dy = -abs(y1 - y0);
        const int16_t sy = y0 < y1 ? 1 : -1;
        int16_t error = dx + dy;
        for (;;) {
            pixel(x0, y0, color);
            if (x0 == x1 && y0 == y1) break;
            const int16_t twice = error * 2;
            if (twice >= dy) { error += dy; x0 += sx; }
            if (twice <= dx) { error += dx; y0 += sy; }
        }
    }

    void circle(int16_t centerX, int16_t centerY, int16_t radius,
                uint16_t color, bool filled = false) {
        if (radius <= 0) return;
        if (!intersectsRows(static_cast<int32_t>(centerY) - radius,
                            static_cast<int32_t>(centerY) + radius + 1)) return;
        int16_t x = radius;
        int16_t y = 0;
        int16_t decision = 1 - radius;
        while (x >= y) {
            if (filled) {
                line(centerX - x, centerY + y, centerX + x, centerY + y, color);
                line(centerX - x, centerY - y, centerX + x, centerY - y, color);
                line(centerX - y, centerY + x, centerX + y, centerY + x, color);
                line(centerX - y, centerY - x, centerX + y, centerY - x, color);
            } else {
                pixel(centerX + x, centerY + y, color);
                pixel(centerX + y, centerY + x, color);
                pixel(centerX - y, centerY + x, color);
                pixel(centerX - x, centerY + y, color);
                pixel(centerX - x, centerY - y, color);
                pixel(centerX - y, centerY - x, color);
                pixel(centerX + y, centerY - x, color);
                pixel(centerX + x, centerY - y, color);
            }
            ++y;
            if (decision <= 0) decision += 2 * y + 1;
            else { --x; decision += 2 * (y - x) + 1; }
        }
    }

    // Scale tiers: 1 = wqy12 native (12px), 2 = wqy12 X2 (24px). Tiers 3 and
    // 4 use the larger wqy16 face (X2 = 32px, native = 16px) when
    // FASTBEE_SCREEN_LARGE_FONT is compiled in; without it they degrade to
    // tiers 2 and 1 so smaller-Flash builds keep identical pixels and never
    // reference the large font symbol.
    static constexpr uint8_t renderedTier(uint8_t scale) {
#if FASTBEE_SCREEN_LARGE_FONT
        return scale;
#else
        return scale == 3 ? 2 : scale >= 4 ? 1 : scale;
#endif
    }

    uint16_t text(int16_t x, int16_t y, const char* value, uint16_t color,
                  uint16_t maxWidth, uint8_t scale = 1) {
        if (!value || !value[0] || maxWidth == 0) return 0;
        const uint8_t tier = renderedTier(scale);
        const bool largeFace = tier >= 3;
        const uint8_t drawScale = tier == 3 ? 2 : tier >= 4 ? 1 : tier;
        _fontColor = color;
        uint16_t cursor = static_cast<uint16_t>(std::max<int16_t>(0, x));
        const uint16_t limit = static_cast<uint16_t>(
            std::min<uint32_t>(_width, static_cast<uint32_t>(cursor) + maxWidth));
        const char* current = value;
        bool truncated = false;
        while (*current && cursor < limit) {            const uint16_t codepoint = decodeUtf8(current);
            const uint8_t* font = selectFont(codepoint, largeFace);
            if (!font) {
                const uint16_t replacementWidth = (largeFace ? 14U : 10U) * drawScale;
                if (cursor + replacementWidth > limit) { truncated = true; break; }
                rect(cursor, y, replacementWidth - 2,
                     (largeFace ? 15U : 11U) * drawScale, _fontColor);
                line(cursor + 2, y + 2, cursor + replacementWidth - 4,
                     y + (largeFace ? 13U : 9U) * drawScale - 2, _fontColor);
                cursor += replacementWidth;
                continue;
            }
            u8g2_SetFont(&_font, font);
            const int8_t glyphWidth = u8g2_GetGlyphWidth(&_font, codepoint);
            const uint16_t advance = static_cast<uint16_t>(
                std::max<int16_t>(4, glyphWidth)) * drawScale;
            if (cursor + advance > limit) { truncated = true; break; }
            const u8g2_uint_t drawn = drawScale == 2
                ? u8g2_DrawGlyphX2(&_font, cursor, y, codepoint)
                : u8g2_DrawGlyph(&_font, cursor, y, codepoint);
            cursor += drawn > 0 ? drawn : advance;
        }
        // Text is cut whenever content remains: either an overflow break or
        // the cursor reaching the limit with more string left.
        if (truncated || *current) {
            // Mark the cut: give the ellipsis the last character slot so a
            // clipped label is visibly distinct from a complete one. The
            // wqy12 gb2312 font ships a U+2026 glyph (verified), and the
            // fallback path stays silent when nothing was drawn yet.
            const uint16_t startX = static_cast<uint16_t>(std::max<int16_t>(0, x));
            if (cursor > startX) {
                const uint16_t back = std::min<uint16_t>(
                    cursor - startX, (largeFace ? 16U : 12U) * drawScale);
                const uint8_t* ellipsisFont = selectFont(0x2026U, largeFace);
                if (ellipsisFont) {
                    u8g2_SetFont(&_font, ellipsisFont);
                    if (drawScale == 2) u8g2_DrawGlyphX2(&_font, cursor - back, y, 0x2026U);
                    else u8g2_DrawGlyph(&_font, cursor - back, y, 0x2026U);
                }
            }
        }
        return cursor - static_cast<uint16_t>(std::max<int16_t>(0, x));
    }

    // Match text() advances so a wrapped line never splits a UTF-8 character.
    int lineWidth(const char*& text, int width, uint8_t scale, bool* readable = nullptr) {
        const uint8_t tier = renderedTier(scale);
        int used = 0;
        while (*text && *text != '\n' && *text != '\r') {
            const char* next = text;
            const auto code = decodeUtf8(next);
            const bool large = tier >= 3;
            const auto* font = selectFont(code, large);
            if (readable && !font) *readable = false;
            const int glyph = font ? std::max<int>(4, u8g2_GetGlyphWidth(&_font, code)) : (large ? 14 : 10);
            const int advance = glyph * (tier == 2 || tier == 3 ? 2 : 1);
            if (used + advance > width) break;
            used += advance;
            text = next;
        }
        return used;
    }
#if FASTBEE_ENABLE_VOICE_CHAT
    int voiceLine(const char*& text, int width, uint8_t scale, bool* readable = nullptr) {
        return lineWidth(text, width, scale, readable);
    }
#endif

    void dim(uint8_t opacity) {
        const size_t count = static_cast<size_t>(_width) * _stripeHeight;
        for (size_t i = 0; i < count; ++i) {
            _pixels[i] = blend565(rgb565(0, 0, 0), _pixels[i], opacity);
        }
    }

private:
    static void fontLine(u8g2_t* font, u8g2_uint_t x, u8g2_uint_t y,
                         u8g2_uint_t length, uint8_t direction) {
        StripeCanvas* canvas = activeFontCanvas;
        if (!canvas || font->draw_color == 0) return;
        for (u8g2_uint_t offset = 0; offset < length; ++offset) {
            const int16_t px = static_cast<int16_t>(x + (direction == 0 ? offset : 0));
            const int16_t py = static_cast<int16_t>(y + (direction == 1 ? offset : 0));
            if (px >= 0 && px < static_cast<int16_t>(canvas->_width) &&
                py >= 0 && py < static_cast<int16_t>(canvas->_stripeHeight)) {
                canvas->_pixels[static_cast<size_t>(py) * canvas->_width + px] =
                    canvas->_fontColor;
            }
        }
    }

    const uint8_t* selectFont(uint16_t codepoint, bool large = false) {
        // The small Chinese example subsets omit ordinary UI characters such
        // as those in navigation/status labels. This flash-resident GB2312
        // font covers configurable Simplified Chinese without a RAM atlas.
        const uint8_t* font = u8g2_font_wqy12_t_gb2312;
#if FASTBEE_SCREEN_LARGE_FONT
        if (large) font = u8g2_font_wqy16_t_gb2312;
#else
        (void)large;
#endif
        u8g2_SetFont(&_font, font);
        return u8g2_IsGlyph(&_font, codepoint) ? font : nullptr;
    }

    uint16_t* _pixels;
    uint16_t _width;
    uint16_t _fullHeight;
    uint16_t _stripeY;
    uint16_t _stripeHeight;
    uint16_t _fontColor = 0xFFFF;
    u8g2_t _font{};
};


enum class NumericControlHit : uint8_t { NONE = 0, DECREMENT, INCREMENT, EXECUTE };

// Fault bits painted as a small warning strip while a fault is active. Normal
// frames pass SCREEN_FAULT_NONE and cost nothing extra.
enum ScreenFaultFlag : uint8_t {
    SCREEN_FAULT_NONE = 0,
    SCREEN_FAULT_RENDER_RETRY = 0x01,
    SCREEN_FAULT_TOUCH = 0x02,
};

class StripeRenderer {
public:
    bool begin(IDisplayBackend* display, const DisplayConfigParams& config,
               String& error) {
        end();
        if (!display || !display->ready()) {
            error = "SCREEN_RENDER_DISPLAY_NOT_READY";
            return false;
        }
        _display = display;
        const DisplayCapabilities capabilities = display->capabilities();
        _width = capabilities.width;
        _height = capabilities.height;
        _lines = std::max<uint16_t>(1, std::min<uint16_t>(
            config.bufferLines, _height));
        if (_width == 0 || _height == 0) {
            error = "SCREEN_RENDER_DIMENSIONS_INVALID";
            return false;
        }
        const size_t pixels = static_cast<size_t>(_width) * _lines;
        _buffer = static_cast<uint16_t*>(allocatePreferred(pixels * sizeof(uint16_t)));
        if (!_buffer) {
            error = "SCREEN_RENDER_BUFFER_ALLOCATION_FAILED";
            return false;
        }
        _bufferBytes = pixels * sizeof(uint16_t);
#if FASTBEE_JC_P4_DISPLAY
        const bool cacheStripes = config.matchesJcBoard();
#else
        const bool cacheStripes = strcasecmp(config.backend, "rgb") == 0;
#endif
        if (cacheStripes) {
            const size_t count = (_height + _lines - 1U) / _lines;
            const size_t bytes = count * sizeof(StripeChangeCache::Entry);
#if FASTBEE_ENABLE_RGB_800X480 || FASTBEE_JC_P4_DISPLAY
            // The frame, snapshot and stripe are already allocated. Without
            // metadata submit() still flushes every stripe normally.
            if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) < bytes + SCREEN_PSRAM_RESERVE) {
                error = "";
                return true;
            }
#endif
            _stripeEntries = static_cast<StripeChangeCache::Entry*>(allocatePreferred(bytes));
#if FASTBEE_ENABLE_RGB_800X480 || FASTBEE_JC_P4_DISPLAY
            // Account for allocator overhead and other tasks since the first check.
            if (_stripeEntries &&
                heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) < SCREEN_PSRAM_RESERVE) {
                heap_caps_free(_stripeEntries);
                _stripeEntries = nullptr;
            }
#endif
            if (_stripeEntries) {
                _stripeCache.reset(_stripeEntries, count);
                _bufferBytes += bytes;
            }
        }
        error = "";
        return true;
    }

    void end() {
#if FASTBEE_SCREEN_LVGL
        _desktop.end();
#endif
#if FASTBEE_ENABLE_SD_BACKGROUND
        _background.reset();
#endif
        _stripeCache.reset();
        if (_stripeEntries) heap_caps_free(_stripeEntries);
        _stripeEntries = nullptr;
        if (_buffer) heap_caps_free(_buffer);
        _buffer = nullptr;
        _bufferBytes = 0;
        _display = nullptr;
        _width = _height = _lines = 0;
        _navigationOpen = false;
    }

    ~StripeRenderer() { end(); }

    size_t bufferBytes() const {
        size_t bytes = _bufferBytes;
#if FASTBEE_SCREEN_LVGL
        bytes += _desktop.bytes();
#endif
#if FASTBEE_ENABLE_SD_BACKGROUND
        bytes += _background.bytes();
#endif
        return bytes;
    }
#if FASTBEE_SCREEN_LVGL
    bool animationDue(uint32_t now) const { return _desktop.due(now); }
    bool pollDesktop(uint32_t now, bool sleeping) { return _desktop.poll(now, sleeping); }
    bool releaseDesktop(uint32_t now) { return _desktop.release(now); }
#endif
#if FASTBEE_ENABLE_SD_BACKGROUND
    bool pollSdBackground(uint32_t now, bool sleeping) {
        return _background.poll(now, _width, _height, sleeping);
    }
#endif
    uint16_t width() const { return _width; }
    uint16_t height() const { return _height; }
#if FASTBEE_SCREEN_DESKTOP_EDIT
    DesktopEditor editor;

    int editHit(const ScreenPanelSnapshot& snapshot, uint16_t x, uint16_t y) const {
        if (_width < 200 || _height < 160 || x >= _width || y >= _height ||
            snapshot.activePageIndex >= snapshot.pageCount || _navigationOpen) return DesktopEditor::NO_ICON;
        if (y >= contentHeight()) {
            if (x < _width / 4) return DesktopEditor::CANCEL;
            if (x >= _width * 3 / 4) return DesktopEditor::SAVE;
            return DesktopEditor::NO_ICON;
        }
        const auto& page = snapshot.pages[snapshot.activePageIndex];
        if (!page.canvas) return DesktopEditor::NO_ICON;
        // Between drags the old rectangle can be empty. Only the visible
        // draft is a grab handle. During a drag, test the original slots.
        const bool placed = editor.positioned && !editor.dragging && editor.target < 0 &&
            !editor.conflict() && editor.current(snapshot.revision, snapshot.activePageIndex) &&
            editor.source >= 0 && editor.source < page.cardCount && page.firstCard + editor.source < snapshot.cardCount;
        if (placed) {
            auto rect = snapshot.cards[page.firstCard + editor.source].rect;
            rect.x = editor.x;
            rect.y = editor.y;
            if (screenRectContains(mapRect(rect, page), x, y)) return editor.source;
        }
        const int hit = hitTest(snapshot, x, y);
        if (hit < 0 || (placed && hit == page.firstCard + editor.source)) return DesktopEditor::NO_ICON;
        const auto& card = snapshot.cards[hit];
        if (card.kind != ScreenCardKind::PAGE_LINK || !appIcon(card.iconId)) return DesktopEditor::NO_ICON;
        return hit - page.firstCard;
    }

    bool dragEdit(const ScreenPanelSnapshot& snapshot, uint16_t px, uint16_t py, int hit, uint32_t now) {
        auto& e = editor;
        if (e.pending() || e.conflict() || !e.current(snapshot.revision, snapshot.activePageIndex) ||
            snapshot.activePageIndex >= snapshot.pageCount) return false;
        const auto& page = snapshot.pages[snapshot.activePageIndex];
        if (!page.canvas || e.source < 0 || e.source >= page.cardCount ||
            page.firstCard + page.cardCount > snapshot.cardCount) return false;
        const auto& origin = snapshot.cards[page.firstCard + e.source].rect;
        if (!e.down && e.presented) {
            // The draft may already show the source in a different slot.
            // Re-grab that visible icon, not its pre-edit hit rectangle.
            if (e.target >= page.cardCount) return false;
            auto placed = e.target >= 0 ? snapshot.cards[page.firstCard + e.target].rect : origin;
            if (e.target < 0 && e.positioned) { placed.x = e.x; placed.y = e.y; }
            if (!screenRectContains(mapRect(placed, page), px, py)) return false;
            e.grabX = px;
            e.grabY = py;
            e.baseX = placed.x;
            e.baseY = placed.y;
            e.dragging = true;
            e.drawPending = e.moved = false;
            e.presented = false;
        }
        if (!e.dragging) return false;
        const int dx = int(px) - e.grabX, dy = int(py) - e.grabY;
        if (!e.moved && std::abs(dx) < 4 && std::abs(dy) < 4) return false;
        if (!e.moved && !e.positioned && e.target < 0) { e.baseX = origin.x; e.baseY = origin.y; }
        const auto previousX = e.x, previousY = e.y;
        const bool wasBlocked = e.blocked, wasPlaced = e.positioned, firstMove = !e.moved;
        e.moved = true;
        e.result = EditResult::Idle;
        const int lw = page.logicalWidth, lh = page.logicalHeight;
        const unsigned rotation = page.rotation;
        const bool vertical = rotation == 90 || rotation == 270;
        const auto scale = [](int delta, int extent, int pixels) {
            return (delta * extent + (delta < 0 ? -pixels : pixels) / 2) / pixels;
        };
        e.blocked = px >= _width || py >= contentHeight() || lw < origin.w || lh < origin.h;
        const int target = hit >= 0 && hit != e.source ? hit : DesktopEditor::NO_ICON;
        if (!e.blocked && target < 0) {
            const int u = scale(dx, vertical ? lh : lw, _width);
            const int v = scale(dy, vertical ? lw : lh, contentHeight());
            const int x = e.baseX + (rotation == 90 ? v : rotation == 180 ? -u : rotation == 270 ? -v : u);
            const int y = e.baseY + (rotation == 90 ? -u : rotation == 180 ? -v : rotation == 270 ? u : v);
            const int left = std::max(0, std::min(lw - origin.w, x));
            const int top = std::max(0, std::min(lh - origin.h, y));
            for (int i = 0; i < page.cardCount; ++i) {
                if (i == e.source) continue;
                const auto& r = snapshot.cards[page.firstCard + i].rect;
                if (!DesktopEditor::separated(left, top, origin.w, origin.h, r.x, r.y, r.w, r.h)) {
                    e.blocked = true;
                    break;
                }
            }
            // Keep the last clear slot visible while crossing another card
            // or the toolbar. Never make a blocked drop eligible for save.
            if (!e.blocked) {
                e.x = left;
                e.y = top;
                e.positioned = left != origin.x || top != origin.y;
            }
        }
        return e.refreshDrag(firstMove || wasBlocked != e.blocked || target != e.target ||
                             wasPlaced != e.positioned || previousX != e.x || previousY != e.y, now);
    }
    bool editing() const { return editor.active(); }
#else
    bool editing() const { return false; }
#endif
    void invalidate() { _stripeCache.invalidate(); }

#if FASTBEE_JC_V3_GB
    // Touch always follows the last fully flushed position. A move is
    // deferred while a finger is down, never retargeting an active gesture.
    bool updateGbIndicator(uint32_t now, bool contact) {
        _gb = _gbShown;
        const auto ticket = Camera::JcStill::gbTicket();
        if (ticket == _gbShown.ticket && (!ticket || now - _gbShown.moved < 15000))
            return false;
        _gb.ticket = ticket;
        _gb.moved = now;
        // While held, refresh the visible heartbeat without moving the stop target.
        if (!contact || ticket != _gbShown.ticket)
            _gb.box = {int16_t(_gbShown.box.x > _width / 2 ? 12 : _width - 188), 10, 176, 46};
        return true;
    }
    uint32_t gbShown() const { return _gbShown.ticket; }
    bool gbStopHit(int x, int y) const {
        return gbShown() && screenRectContains(_gbShown.box, x, y);
    }
#endif
#if FASTBEE_BOARD_OSPTEK_4PRO
    bool setPictureBrightness(uint8_t percent) {
        percent = normalizeBrightnessPercent(percent);
        if (percent == _pictureBrightness) return false;
        _pictureBrightness = percent;
        return true;
    }
#endif
#if FASTBEE_ENABLE_VOICE_CHAT
    using VoicePhase = AudioService::VoicePhase;
    bool canWakeOnCard(const ScreenPanelCardSnapshot& card, const ScreenPanelPageSnapshot& page) const {
        return wideVoiceCard(mapRect(card.rect, page));
    }
    // One snapshot per display, shared by all voice cards and all stripes.
    bool updateVoice(AudioService& audio) {
        char answer[sizeof(_voiceAnswer)]{};
        uint32_t remaining = 0;
        bool textOnly = false;
        uint32_t ticket = 0;
        size_t total = 0;
        const auto phase = audio.voicePresentation(answer, sizeof(answer), &remaining, &textOnly, &ticket,
                                                   _voiceOffset, &total);
        if (phase != VoicePhase::Ready || _voiceOffset >= total) _voiceOffset = 0;
        _voiceTotal = total;
        if (phase != VoicePhase::Confirm) ticket = 0;
        const uint32_t limit = phase == VoicePhase::Confirm ? 15000 :
            phase == VoicePhase::Recording || phase == VoicePhase::Listening ||
            phase == VoicePhase::HandsFreeRecording ? 5000 : 0;
        const uint8_t seconds = static_cast<uint8_t>((std::min(limit, remaining) + 999) / 1000);
        if (phase == _voicePhase && ticket == _voiceTicket && seconds == _voiceSeconds && textOnly == _voiceTextOnly &&
            !strcmp(answer, _voiceAnswer)) return false;
        _voiceTicket = ticket;
        _voiceTextOnly = textOnly;
        _voicePhase = phase;
        _voiceSeconds = seconds;
        memcpy(_voiceAnswer, answer, sizeof(answer));
        return true;
    }
    // Only the answer body advances. Confirmation labels are never paged.
    bool voiceAnswerTap(const PixelRect& bounds, int x, int y) {
        if (_voicePhase != VoicePhase::Ready || _handsFreeConfirm || !_voiceAnswer[0] ||
            !wideVoiceCard(bounds) || !screenRectContains(voiceBody(bounds), x, y)) return false;
        StripeCanvas measure(nullptr, 1, 1, 0, 1);
        const size_t end = voicePageEnd(measure, voiceBody(bounds));
        _voiceOffset = end < _voiceTotal ? end : 0;
        return true;
    }
    bool speaking() const { return _voicePhase == VoicePhase::Speaking; }
    bool voiceCanStop() const {
#if FASTBEE_JC_V3_APP
        if (_voicePhase == VoicePhase::Sending) return true;
#endif
        return speaking();
    }
    bool needsVoiceAddress() const {
#if FASTBEE_JC_V3_APP
        if (_voicePhase == VoicePhase::Disabled) return true;
#endif
        return _voicePhase == VoicePhase::Unpaired || _voicePhase == VoicePhase::Failed;
    }
    bool updateVoiceAddress(const char* address) {
        if (!strcmp(address, _voiceAddress)) return false;
        snprintf(_voiceAddress, sizeof(_voiceAddress), "%s", address);
        return true;
    }
    void clearVoice() {
        _voiceOffset = _voiceTotal = 0;
        _voicePhase = VoicePhase::Disabled;
        _voiceTicket = 0;
        _voiceTextOnly = false;
        _voiceSeconds = 0;
        _voiceAddress[0] = 0;
        updateHandsFree(false, false, false, nullptr);
        memset(_voiceAnswer, 0, sizeof(_voiceAnswer));
    }
    bool updateHandsFree(bool learned, bool enabled, bool confirming, const char* word,
                         const char* notice = nullptr) {
        const bool available = learned && word && *word && strlen(word) < sizeof(_wakeWord);
        enabled = available && enabled;
        confirming = available && !enabled && confirming;
        if (!available) word = "";
        if (!notice || strlen(notice) >= sizeof(_handsFreeNotice)) notice = "";
        if (_handsFreeEnabled == enabled && _handsFreeConfirm == confirming &&
            !strcmp(_wakeWord, word) && !strcmp(_handsFreeNotice, notice)) return false;
        _handsFreeEnabled = enabled;
        _handsFreeConfirm = confirming;
        memcpy(_wakeWord, word, strlen(word) + 1);
        memcpy(_handsFreeNotice, notice, strlen(notice) + 1);
        return true;
    }
    // These choices are local consent only and never share the worker's action ticket.
    int handsFreeChoice(const PixelRect& bounds, int x, int y) const {
        if (_navigationOpen || !showHandsFree(bounds)) return 0;
        if (!_handsFreeConfirm)
            return screenRectContains(handsFreeButton(bounds), x, y) ? (_handsFreeEnabled ? 4 : 3) : 0;
        if (screenRectContains(voiceChoiceButton(bounds, false), x, y)) return 1;
        if (!screenRectContains(voiceChoiceButton(bounds, true), x, y)) return 0;
        StripeCanvas measure(nullptr, 1, 1, 0, 1);
        return voicePromptFits(measure, bounds, true) ? 2 : 0;
    }
    uint32_t voiceChoiceTicket() const { return _voiceTicket; }
    bool handsFreeActive() const {
        return _voicePhase == VoicePhase::Listening || _voicePhase == VoicePhase::HandsFreeRecording;
    }
    bool voiceBusy() const {
        return handsFreeActive() || _voicePhase == VoicePhase::Sending || _voicePhase == VoicePhase::Speaking ||
               _voicePhase == VoicePhase::Confirm;
    }
    int voiceChoice(const PixelRect& bounds, int x, int y) const {
        if (_navigationOpen || !_voiceTicket || _voicePhase != VoicePhase::Confirm ||
            !wideVoiceCard(bounds) || x < 0 || y < 0 || x >= _width || y >= contentHeight()) return 0;
        if (screenRectContains(voiceChoiceButton(bounds, false), x, y)) return 1;
        if (!screenRectContains(voiceChoiceButton(bounds, true), x, y)) return 0;
        // Only measure glyphs on a hit in the affirmative area. Never draw here.
        StripeCanvas measure(nullptr, 1, 1, 0, 1);
        return voicePromptFits(measure, bounds) ? 2 : 0;
    }
#endif
    void setPressed(const char* cardId, uint16_t x = 0, uint16_t y = 0) {
        snprintf(_pressedCard, sizeof(_pressedCard), "%s", cardId ? cardId : "");
        _pressedX = x; _pressedY = y;
    }
    bool controlPressed(const ScreenPanelCardSnapshot& card, const PixelRect& bounds) const {
        return _pressedCard[0] && !strcmp(card.id, _pressedCard) &&
            screenRectContains(bounds, _pressedX, _pressedY);
    }

#if FASTBEE_JC_V3_APP
    // Keep both buttons fixed. Starting a monitor and authorizing LAN
    // sharing require distinct targets, even on a compact card.
    struct StillLayout {
        PixelRect image{}, shutter{}, other{};
        bool wide;
        explicit StillLayout(const PixelRect& r) : wide(r.w >= 520 && r.h >= 216) {
            const int pad = wide ? 16 : 8;
            const int w = wide ? std::min<int>(216, r.w / 4) : std::min<int>(188, (r.w - 3 * pad) / 2);
            const int h = wide ? std::min<int>(76, r.h / 4) : std::min<int>(56, r.h / 3);
            const int x = wide ? r.x + r.w - pad - w : r.x + (r.w + pad) / 2;
            const int y = wide ? r.y + (r.h - h) / 2 : r.y + r.h - pad - h;
            shutter = {int16_t(x), int16_t(y), int16_t(w), int16_t(h)};
            other = {int16_t(wide ? x : x - w - pad), int16_t(wide ? y + h + 10 : y),
                     int16_t(w), int16_t(h)};
            image = {int16_t(r.x + pad), int16_t(r.y + pad),
                     int16_t(wide ? x - r.x - 2 * pad : r.w - 2 * pad),
                     int16_t(wide ? r.h - 2 * pad : y - r.y - 2 * pad)};
        }
        Camera::JcStill::Button hit(int x, int y) const {
            if (screenRectContains(shutter, x, y)) return Camera::JcStill::primary();
            if (screenRectContains(other, x, y)) return Camera::JcStill::secondary();
            return Camera::JcStill::Button::None;
        }
    };

    // The normal page cache must stay cold until the application takes over.
    bool renderJcBootPage() {
        if (!_display || !_buffer || !_display->ready()) return false;
        invalidate();
        for (uint16_t y = 0; y < _height; y += _lines) {
            const uint16_t rows = std::min<uint16_t>(_lines, _height - y);
            StripeCanvas canvas(_buffer, _width, _height, y, rows);
            canvas.clear(0x10E4);
            const auto centered = [&](const char* label, int offset, uint16_t color, uint8_t scale) {
                const char* cursor = label;
                const int width = canvas.lineWidth(cursor, _width, scale);
                canvas.text((_width - width) / 2, _height / 2 + offset, label, color, _width, scale);
            };
            centered("FastBee", -42, 0xFFFF, 3);
            centered("正在启动", 12, 0x5F3B, 2);
            if (!_display->pushPixels(0, y, _width, rows, _buffer, size_t(_width) * rows)) return false;
        }
        return true;
    }
#endif

    bool render(const ScreenPanelSnapshot& snapshot,
                const char* confirmationCardId, String& error) {
        return render(snapshot, confirmationCardId, error, SCREEN_FAULT_NONE);
    }

    bool render(const ScreenPanelSnapshot& snapshot,
                const char* confirmationCardId, String& error,
                uint8_t faultFlags) {
        if (!_display || !_buffer || !_display->ready()) {
            error = "SCREEN_RENDER_NOT_READY";
            return false;
        }
        const uint8_t pageIndex = snapshot.pageCount == 0 ? 0 :
            std::min<uint8_t>(snapshot.activePageIndex, snapshot.pageCount - 1U);
        const ScreenPanelPageSnapshot* page = snapshot.pageCount > 0
            ? &snapshot.pages[pageIndex] : nullptr;
        const char* theme = page && page->themeId[0] ? page->themeId : snapshot.themeId;
        const Palette safety = paletteFor(theme);
        Palette palette = safety;
        if (page) applyPanelPalette(palette, page->palette);
        const char* background = page && page->backgroundPresetId[0]
            ? page->backgroundPresetId : snapshot.backgroundPresetId;
        const bool gradient = background && !strcmp(background, kScreenBackgroundSoftGradient);
        const bool lake = !strcmp(background, kScreenBackgroundLake);
        const bool wallpaper = lake || !strcmp(background, kScreenBackgroundDusk);
        const bool dark = !strcmp(theme, kScreenThemeDark);
#if FASTBEE_JC_V3_APP
        // Sample once, before painting any stripes. In particular, a minute
        // transition must not put the top and bottom of a digit out of sync.
#if FASTBEE_SCREEN_DESKTOP_EDIT
        _tabletPhoto = page && snapshot.photo && snapshot.photoPage == pageIndex;
        const bool dawn = _tabletPhoto && _width == 1024 && _height == 600 && !strcmp(page->id, "apps") &&
                          JcDawn::matches(snapshot.photo, snapshot.photoWidth);
#endif
        _tablet = page && dark && (_tabletPhoto || !strcmp(background, kScreenBackgroundSolid)) &&
                  tabletLayout(snapshot, *page);
        if (_tablet) {
            const time_t now = time(nullptr);
            _tabletTimeValid = now >= 1609459200 && localtime_r(&now, &_tabletLocal);
        }
#endif
        bool apps = false;
        if (page && (gradient || wallpaper) && dark) {
            for (unsigned i = page->firstCard; i < page->firstCard + page->cardCount && i < snapshot.cardCount; ++i) {
                const auto& card = snapshot.cards[i];
                if (card.kind == ScreenCardKind::PAGE_LINK && appIcon(card.iconId)) {
                    apps = true;
                    break;
                }
            }
        }
#if FASTBEE_RGB_SCAN_TELEMETRY == 1 && (FASTBEE_BOARD_OSPTEK_4PRO || FASTBEE_RGB_REQUIRE_BOUNCE)
        _weatherVisible = false;
#endif
#if FASTBEE_SCREEN_LVGL
        if (apps && wallpaper
#if FASTBEE_JC_V3_APP
            && !(_tablet && _tabletPhoto)
#endif
        ) {
            _desktop.prepare(_buffer, _width, _lines, pageIndex, millis(),
                             !faultFlags && !_pressedCard[0] && !_navigationOpen && !editing() &&
                             !(confirmationCardId && confirmationCardId[0]));
        } else {
            _desktop.leave();
        }
#endif
        for (uint16_t stripeY = 0; stripeY < _height; stripeY += _lines) {
            const uint16_t stripeHeight = std::min<uint16_t>(_lines, _height - stripeY);
            StripeCanvas canvas(_buffer, _width, _height, stripeY, stripeHeight);
#if FASTBEE_SCREEN_DESKTOP_EDIT
            if (page && snapshot.photo && snapshot.photoPage == pageIndex) {
#if FASTBEE_JC_V3_APP
                if (dawn) JcDawn::paint(_buffer, stripeY, stripeHeight);
                else
#endif
                    ScreenPhoto::paint(snapshot.photo, _buffer, _width, _height, stripeY, stripeHeight, snapshot.photoWidth);
            } else
#endif
            if (dark && (wallpaper || apps)) {
                canvas.landscape(palette.background, lake);
            } else if (gradient) {
                canvas.gradient(palette.background, palette.backgroundAlt);
            } else {
                canvas.clear(palette.background);
            }
#if FASTBEE_SCREEN_DESKTOP_EDIT
            if (!snapshot.photo || snapshot.photoPage != pageIndex)
#endif
                drawBackgroundDecoration(canvas, background, palette);
#if FASTBEE_ENABLE_SD_BACKGROUND
            if (page) _background.paint(_buffer, size_t(_width) * stripeY, size_t(_width) * stripeHeight);
#endif
            if (page) drawPage(canvas, snapshot, *page, palette, safety);
            else drawEmpty(canvas, palette);
#if FASTBEE_SCREEN_WORKER_ISOLATION == 1
            // Page titles are metadata in the normal card layout. Paint the
            // temporary phase label explicitly so observers can identify it.
            if (page && (strcmp(page->title, "A: HOLD") == 0 ||
                         strcmp(page->title, "B: SNAPSHOT") == 0 ||
                         strcmp(page->title, "C: RENDER") == 0)) {
                canvas.fillRect(0, 0, _width, 18, safety.background);
                canvas.text(4, 2, page->title, safety.warning, _width - 8, 1);
            }
#endif
            // Neither an imported palette nor a page menu may obscure a
            // confirmation prompt or the indication of a failed touch panel.
#if FASTBEE_SCREEN_DESKTOP_EDIT
            if (editing()) drawEditBar(canvas, safety);
#endif
            if (_navigationOpen) drawPageMenu(canvas, snapshot, safety);
            if (confirmationCardId && confirmationCardId[0])
                drawConfirmation(canvas, snapshot, confirmationCardId, safety);
#if FASTBEE_JC_V3_GB
            if (_gb.ticket) {
                const auto& box = _gb.box;
                canvas.roundedRect(box.x, box.y, box.w, box.h, 16, 0xa8c5, 0xffff);
                canvas.circle(box.x + 16, box.y + 23, 5, 0xffff, true);
                canvas.text(box.x + 30, box.y + 14, _gb.ticket == 1 ? "GB 关闭中" : "GB 停止共享",
                            0xffff, box.w - 34, 2);
            }
#endif
            if (faultFlags != SCREEN_FAULT_NONE)
                drawFaultIndicator(canvas, safety, faultFlags);
            const size_t pixelCount = static_cast<size_t>(_width) * stripeHeight;
#if FASTBEE_BOARD_OSPTEK_4PRO
            scalePictureBrightness(_buffer, pixelCount, _pictureBrightness);
#endif
            if (!_stripeCache.submit(stripeY / _lines, _buffer, pixelCount, [&]() {
                    return _display->pushPixels(0, stripeY, _width, stripeHeight,
                                                _buffer, pixelCount);
                })) {
                error = "SCREEN_RENDER_FLUSH_FAILED";
                return false;
            }
        }
#if FASTBEE_JC_V3_GB
        _gbShown = _gb;
#endif
#if FASTBEE_RGB_SCAN_TELEMETRY == 1 && (FASTBEE_BOARD_OSPTEK_4PRO || FASTBEE_RGB_REQUIRE_BOUNCE)
        // Only acknowledge a completed, unobscured frame. Never print the city or source.
        static bool reported = false;
        if (!reported && _weatherVisible && !_navigationOpen && !faultFlags &&
            !(confirmationCardId && confirmationCardId[0])) {
            Serial.printf("[WEATHER] rendered=1 temp10=%d\n", _weather10);
            reported = true;
        }
#endif
        error = "";
        return true;
    }

    int hitTest(const ScreenPanelSnapshot& snapshot, uint16_t x, uint16_t y) const {
        if (_navigationOpen) return -1;
        if (y >= contentHeight()) return -1;
        if (snapshot.pageCount == 0) return -1;
        const uint8_t pageIndex = std::min<uint8_t>(
            snapshot.activePageIndex, snapshot.pageCount - 1U);
        const ScreenPanelPageSnapshot& page = snapshot.pages[pageIndex];
        for (int index = page.cardCount - 1; index >= 0; --index) {
            const size_t cardIndex = page.firstCard + static_cast<size_t>(index);
            if (cardIndex >= snapshot.cardCount) continue;
            const ScreenPanelCardSnapshot& card = snapshot.cards[cardIndex];
            // Trend charts answer taps even though panel config never marks
            // them interactive; a still tap selects the nearest plotted sample.
            if (!card.interactive && card.visualType != ScreenVisualType::LINE) continue;
            const PixelRect rect = mapRect(card.rect, page);
            if (screenRectContains(rect, x, y) && actionHitTest(snapshot, card, x, y)) {
                return static_cast<int>(cardIndex);
            }
        }
        return -1;
    }

    // Map a tap inside a trend chart to the index of the nearest plotted
    // sample, using the same axis math as the plot so the selection always
    // matches the dot under the finger. -1 when nothing is plottable.
    int historyTapIndex(const ScreenPanelCardSnapshot& card, const PixelRect& rect,
                        uint16_t tapX) const {
        const int16_t width = rect.w - 62;
        if (!card.historyCount || width < 20) return -1;
        const HistoryAxis axis = historyAxis(card);
        int best = 0;
        int32_t bestDistance = -1;
        for (uint8_t i = 0; i < card.historyCount; ++i) {
            const int16_t pointX = static_cast<int16_t>(
                rect.x + 48 + historyFraction(card, i, axis) * width);
            const int32_t distance = std::abs(static_cast<int32_t>(tapX) - pointX);
            if (bestDistance < 0 || distance < bestDistance) {
                bestDistance = distance;
                best = i;
            }
        }
        return best;
    }

    static constexpr uint16_t FOOTER_HEIGHT = 72;
    uint16_t contentHeight() const {
        return _height > FOOTER_HEIGHT + 24 ? _height - FOOTER_HEIGHT : _height;
    }
    uint8_t navigationCount(const ScreenPanelSnapshot& snapshot) const {
        if (!snapshot.compactNavigation) return std::min<uint8_t>(5, snapshot.pageCount);
        return navigationTabs(snapshot).count;
    }
    int navigationPageIndex(const ScreenPanelSnapshot& snapshot, uint8_t tab) const {
        const auto tabs = navigationTabs(snapshot);
        return tab < tabs.count ? tabs.page[tab] : -1;
    }
    bool navigationOpen() const { return _navigationOpen; }
    void toggleNavigation() { _navigationOpen = !_navigationOpen; }
    void closeNavigation() { _navigationOpen = false; }
    PixelRect pageMenuRect(uint8_t page) const {
        const int columns = _width >= 240 ? 2 : 1;
        const int width = (_width - 24 - (columns - 1) * 8) / columns;
        const int rows = (ScreenPanelSnapshot::MAX_PAGES + columns - 1) / columns;
        const int height = std::min<int>(64, (contentHeight() - 42) / rows - 6);
        return {static_cast<int16_t>(12 + (page % columns) * (width + 8)),
                static_cast<int16_t>(36 + (page / columns) * (height + 6)),
                static_cast<int16_t>(width), static_cast<int16_t>(height)};
    }
    int pageMenuHit(const ScreenPanelSnapshot& snapshot, uint16_t x, uint16_t y) const {
        if (!_navigationOpen) return -1;
        for (uint8_t i = 0; i < snapshot.pageCount; ++i)
            if (screenRectContains(pageMenuRect(i), x, y)) return i;
        return -1;
    }
    bool homeHitTest(const ScreenPanelSnapshot& snapshot, uint16_t x, uint16_t y) const {
        return snapshot.pageCount && pageNavigationHit(snapshot, x, y) == 0;
    }
    int pageNavigationHit(const ScreenPanelSnapshot& snapshot, uint16_t x, uint16_t y) const {
        if (_height <= FOOTER_HEIGHT + 24 || y < contentHeight() + 4 || y >= _height - 4 || !_width) return -1;
        const uint8_t tabCount = navigationCount(snapshot);
        if (!tabCount) return -1;
        const int tab = static_cast<int>(x) * tabCount / _width;
        return tab >= 0 && tab < tabCount ? tab : -1;
    }

    bool actionHitTest(const ScreenPanelSnapshot& snapshot,
                       const ScreenPanelCardSnapshot& card,
                       uint16_t x, uint16_t y) const {
        const PixelRect bounds = cardBounds(snapshot, card);
        if (card.kind == ScreenCardKind::PAGE_LINK) {
            return screenRectContains(appIcon(card.iconId) ? bounds : navigationButton(bounds), x, y);
        }
        if (card.visualType == ScreenVisualType::MOTOR_CONTROL) {
            if (!card.controlRef[0]) return false;
            const ScreenMotorLayout layout{bounds};
            if (!layout.valid()) return false;
            if (screenRectContains(layout.stop(), x, y) ||
                screenRectContains(layout.direction(0), x, y) ||
                screenRectContains(layout.direction(1), x, y)) return true;
            for (unsigned row = 0; row < 2; ++row)
                for (unsigned col = 0; col < 3; ++col)
                    if (screenRectContains(layout.adjust(row, col), x, y)) return true;
            return false;
        }
        // A trend chart's whole surface selects the nearest plotted sample.
        if (card.visualType == ScreenVisualType::LINE) return true;
        if (card.kind == ScreenCardKind::DATA ||
            card.kind == ScreenCardKind::CHART ||
            card.kind == ScreenCardKind::CLOCK ||
            card.kind == ScreenCardKind::WEATHER) return false;
        if (card.visualType == ScreenVisualType::SLIDER) {
            return x >= bounds.x + 14 && x < bounds.x + bounds.w - 14 &&
                   y >= bounds.y + bounds.h - 50 && y < bounds.y + bounds.h - 4;
        }
        if (card.visualType == ScreenVisualType::SELECT) {
            return screenRectContains(screenSelectButton(bounds, false), x, y) ||
                   screenRectContains(screenSelectButton(bounds, true), x, y);
        }
        if (card.visualType == ScreenVisualType::ACTION) {
#if FASTBEE_JC_V3_APP
#if FASTBEE_JC_V3_GB
            if (gbShown() && card.kind == ScreenCardKind::SYSTEM && !strcmp(card.systemActionId, "jc-snapshot"))
                return screenRectContains(StillLayout(bounds).other, x, y);
#endif
            if (card.kind == ScreenCardKind::SYSTEM && !strcmp(card.systemActionId, "jc-snapshot"))
                return StillLayout(bounds).hit(x, y) != Camera::JcStill::Button::None;
#endif
#if FASTBEE_ENABLE_VOICE_CHAT
            if (card.kind == ScreenCardKind::SYSTEM && !strcmp(card.systemActionId, "voice-chat")) {
                if (_voicePhase == VoicePhase::Confirm) return voiceChoice(bounds, x, y) != 0;
                if (handsFreeChoice(bounds, x, y)) return true;
                if (_handsFreeConfirm) return false;
                if (_voicePhase == VoicePhase::Ready && wideVoiceCard(bounds) &&
                    screenRectContains(voiceBody(bounds), x, y) && _voiceAnswer[0]) {
                    StripeCanvas measure(nullptr, 1, 1, 0, 1);
                    return _voiceOffset || voicePageEnd(measure, voiceBody(bounds)) < _voiceTotal;
                }
                if (!voiceCanPress() && !voiceCanStop()) return false;
                if (wideVoiceCard(bounds)) return screenRectContains(voiceButton(bounds), x, y);
            }
#endif
            const int16_t buttonY = bounds.y + std::max<int16_t>(34, bounds.h / 2 - 1);
            const int16_t buttonH = std::min<int16_t>(44, bounds.h - (buttonY - bounds.y) - 6);
            return buttonH > 0 && screenRectContains({static_cast<int16_t>(bounds.x + 10), buttonY,
                                                       static_cast<int16_t>(bounds.w - 20), buttonH}, x, y);
        }
        if (card.visualType == ScreenVisualType::SWITCH) {
            // The whole card is the toggle hot zone (>=44px even on small
            // legacy cards); the track stays as the visual anchor only.
            return true;
        }
        if (card.visualType == ScreenVisualType::NUMBER_CONTROL) {
            return numericControlHitTest(snapshot, card, x, y) != NumericControlHit::NONE;
        }
        return false;
    }
    bool feedbackHitTest(const ScreenPanelSnapshot& snapshot, uint16_t x, uint16_t y) const {
        if (_navigationOpen) return pageMenuHit(snapshot, x, y) >= 0 || pageNavigationHit(snapshot, x, y) >= 0;
        if (pageNavigationHit(snapshot, x, y) >= 0) return true;
        if (!snapshot.pageCount || y >= contentHeight()) return false;
        const int hit = hitTest(snapshot, x, y);
        return hit >= 0 && !(snapshot.cards[hit].kind == ScreenCardKind::SYSTEM &&
            !strcmp(snapshot.cards[hit].systemActionId, "sleep"));
    }

    // Capture a specific control, never its containing card. A release in a
    // different button, or a press beginning in padding, cannot issue commands.
    int tapTarget(const ScreenPanelSnapshot& snapshot, uint16_t x, uint16_t y,
                  const char* confirmationCardId) const {
        const int tab = pageNavigationHit(snapshot, x, y);
        if (tab >= 0) return 0x1000 + tab;
        if (_navigationOpen) {
            const int page = pageMenuHit(snapshot, x, y);
            return page >= 0 ? 0x1100 + page : 0;
        }
        if (confirmationCardId && confirmationCardId[0]) {
            bool motor = false;
            for (uint8_t i = 0; i < snapshot.cardCount; ++i)
                if (!strcmp(snapshot.cards[i].id, confirmationCardId))
                    motor = snapshot.cards[i].visualType == ScreenVisualType::MOTOR_CONTROL;
            if (motor && confirmationStopHit(x, y)) return 0x1200;
            bool confirmed = false;
            return confirmationChoice(x, y, confirmed, motor) ? 0x1201 + confirmed : 0;
        }
        const int index = hitTest(snapshot, x, y);
        if (index < 0) return 0;
        const auto& card = snapshot.cards[index];
        const PixelRect bounds = cardBounds(snapshot, card);
        int control = 1;
#if FASTBEE_JC_V3_APP
        // Capture the action, too. A transition during the gesture must
        // never turn a stale shutter press into a sharing authorization.
        if (card.kind == ScreenCardKind::SYSTEM && !strcmp(card.systemActionId, "jc-snapshot"))
            control = static_cast<int>(StillLayout(bounds).hit(x, y));
#endif
        if (card.visualType == ScreenVisualType::MOTOR_CONTROL) {
            const ScreenMotorLayout layout{bounds};
            if (screenRectContains(layout.stop(), x, y)) control = 3;
            for (unsigned col = 0; col < 2; ++col)
                if (screenRectContains(layout.direction(col), x, y)) control = 1 + col;
            for (unsigned row = 0; row < 2; ++row) for (unsigned col = 0; col < 3; ++col)
                if (screenRectContains(layout.adjust(row, col), x, y)) control = 4 + row * 3 + col;
        } else if (card.visualType == ScreenVisualType::SELECT) {
            control = screenRectContains(screenSelectButton(bounds, true), x, y) ? 2 : 1;
        } else if (card.visualType == ScreenVisualType::NUMBER_CONTROL) {
            control = static_cast<int>(numericControlHitTest(snapshot, card, x, y));
        }
        return 1 + index * 16 + control;
    }

    PixelRect cardBounds(const ScreenPanelSnapshot& snapshot, const ScreenPanelCardSnapshot& card) const {
        return mapRect(card.rect, snapshot.pages[snapshot.activePageIndex]);
    }

    NumericControlHit numericControlHitTest(
            const ScreenPanelSnapshot& snapshot,
            const ScreenPanelCardSnapshot& card,
            uint16_t x, uint16_t y) const {
        if (snapshot.pageCount == 0 ||
            card.visualType != ScreenVisualType::NUMBER_CONTROL) {
            return NumericControlHit::NONE;
        }
        const uint8_t pageIndex = std::min<uint8_t>(
            snapshot.activePageIndex, snapshot.pageCount - 1U);
        const PixelRect rect = mapRect(card.rect, snapshot.pages[pageIndex]);
        const int16_t executeTop = rect.y + rect.h - 38;
        if (x >= rect.x + 10 && x < rect.x + rect.w - 10 &&
            y >= executeTop && y < executeTop + 29) {
            return NumericControlHit::EXECUTE;
        }
        const int16_t stepTop = rect.y + 31;
        // Step buttons are drawn 44x44; keep the hit region identical to the
        // painted buttons so touches outside a button never register.
        const int16_t stepBottom = std::min<int16_t>(executeTop - 4, stepTop + 44);
        if (y < stepTop || y >= stepBottom) return NumericControlHit::NONE;
        if (x >= rect.x + 10 && x < rect.x + 54) {
            return NumericControlHit::DECREMENT;
        }
        if (x >= rect.x + rect.w - 54 && x < rect.x + rect.w - 10) {
            return NumericControlHit::INCREMENT;
        }
        return NumericControlHit::NONE;
    }

    bool confirmationChoice(uint16_t x, uint16_t y, bool& confirmed, bool motor = false) const {
        confirmed = screenRectContains(confirmationButton(motor ? 2 : 1, motor ? 3 : 2), x, y);
        return confirmed || screenRectContains(confirmationButton(0, motor ? 3 : 2), x, y);
    }
    bool confirmationStopHit(uint16_t x, uint16_t y) const {
        return screenRectContains(confirmationButton(1, 3), x, y);
    }

private:
    struct NavigationTabs {
        std::array<int8_t, ScreenPanelSnapshot::MAX_BOTTOM_NAV_PAGES> page{};
        uint8_t count = 0;
        int8_t selected = -1;
    };

    // Hit testing and both renderers resolve the same logical IDs. An
    // unpinned page stays accessible through the final "More" slot (-2).
    NavigationTabs navigationTabs(const ScreenPanelSnapshot& snapshot) const {
        NavigationTabs tabs;
        if (!snapshot.pageCount) return tabs;
        tabs.count = 1; // Fall back to the first page if home is missing.
        for (uint8_t i = 0; i < snapshot.pageCount; ++i) {
            if (!strcmp(snapshot.pages[i].id, snapshot.homePageId)) { tabs.page[0] = i; break; }
        }
        const auto append = [&](uint8_t index) {
            if (tabs.count >= tabs.page.size()) return;
            for (uint8_t i = 0; i < tabs.count; ++i) if (tabs.page[i] == index) return;
            tabs.page[tabs.count++] = index;
        };
        for (uint8_t j = 0; j < snapshot.bottomNavCount && j < snapshot.bottomNavPageIds.size(); ++j) {
            const auto* id = snapshot.bottomNavPageIds[j].data();
            if (snapshot.compactNavigation && !*id) continue;
            for (uint8_t i = 0; i < snapshot.pageCount; ++i) {
                if (strcmp(snapshot.pages[i].id, id)) continue;
                append(i);
                if (snapshot.compactNavigation) break;
            }
        }
        if (!snapshot.compactNavigation)
            for (uint8_t i = 0; i < snapshot.pageCount; ++i) append(i);
        if (tabs.count < snapshot.pageCount) {
            if (tabs.count == tabs.page.size()) --tabs.count;
            tabs.page[tabs.count++] = -2;
        }
        for (uint8_t i = 0; i < tabs.count; ++i) {
            if (tabs.page[i] == -2) {
                if (_navigationOpen || (snapshot.compactNavigation && tabs.selected < 0)) tabs.selected = i;
            } else if (!_navigationOpen && tabs.page[i] == snapshot.activePageIndex) tabs.selected = i;
        }
        return tabs;
    }

    PixelRect mapRect(const ScreenPanelRect& input,
                      const ScreenPanelPageSnapshot& page) const {
        return mapScreenRect(
            input.x, input.y, input.w, input.h,
            page.logicalWidth ? page.logicalWidth : _width,
            page.logicalHeight ? page.logicalHeight : _height,
            _width, contentHeight(), page.rotation);
    }

    PixelRect confirmationRect() const {
        const int16_t width = std::min<int16_t>(380, _width - 24);
        const int16_t height = std::min<int16_t>(212, _height - 24);
        return {static_cast<int16_t>((_width - width) / 2),
                static_cast<int16_t>((_height - height) / 2), width, height};
    }
    PixelRect confirmationButton(unsigned index, unsigned count) const {
        const auto dialog = confirmationRect();
        const int width = (dialog.w - 24 - (count - 1) * 10) / count;
        return {static_cast<int16_t>(dialog.x + 12 + index * (width + 10)),
                static_cast<int16_t>(dialog.y + dialog.h - 56), static_cast<int16_t>(width), 44};
    }

    static uint16_t qualityColor(ScreenValueQuality quality,
                                 const Palette& palette) {
        switch (quality) {
            case ScreenValueQuality::GOOD: return palette.success;
            case ScreenValueQuality::STALE: return palette.warning;
            case ScreenValueQuality::ERROR: return palette.danger;
            case ScreenValueQuality::OFFLINE: return palette.muted;
            default: return palette.muted;
        }
    }

    static const char* qualityText(ScreenValueQuality quality) {
        switch (quality) {
            case ScreenValueQuality::GOOD: return "";
            case ScreenValueQuality::STALE: return "数据已过期";
            case ScreenValueQuality::OFFLINE: return "离线";
            case ScreenValueQuality::ERROR: return "读取失败";
            default: return "等待数据";
        }
    }

    bool drawCardIcon(StripeCanvas& canvas, const char* iconId,
                      int16_t centerX, int16_t centerY,
                      const Palette& palette) const {
        if (!iconId || !iconId[0]) return false;
        String id(iconId);
        id.toLowerCase();
        const uint16_t color = palette.accent;

        if (id == "temperature") {
            canvas.circle(centerX, centerY + 4, 3, color, true);
            canvas.line(centerX, centerY - 6, centerX, centerY + 3, color);
            canvas.line(centerX + 1, centerY - 6, centerX + 1,
                        centerY + 3, color);
        } else if (id == "humidity") {
            canvas.line(centerX, centerY - 7, centerX - 5, centerY + 1, color);
            canvas.line(centerX - 5, centerY + 1, centerX, centerY + 7, color);
            canvas.line(centerX, centerY + 7, centerX + 5, centerY + 1, color);
            canvas.line(centerX + 5, centerY + 1, centerX, centerY - 7, color);
        } else if (id == "light") {
            canvas.circle(centerX, centerY - 1, 4, color, false);
            canvas.line(centerX - 3, centerY + 5, centerX + 3,
                        centerY + 5, color);
            canvas.line(centerX, centerY - 8, centerX, centerY - 6, color);
        } else if (id == "power") {
            canvas.circle(centerX, centerY, 7, color, false);
            canvas.line(centerX, centerY - 8, centerX, centerY + 1, color);
        } else if (id == "sound") {
            canvas.rect(centerX - 7, centerY - 3, 4, 7, color);
            canvas.line(centerX - 3, centerY - 3, centerX + 1, centerY - 7, color);
            canvas.line(centerX + 1, centerY - 7, centerX + 1, centerY + 7, color);
            canvas.line(centerX + 1, centerY + 7, centerX - 3, centerY + 3, color);
            canvas.line(centerX + 5, centerY - 4, centerX + 7, centerY, color);
            canvas.line(centerX + 7, centerY, centerX + 5, centerY + 4, color);
        } else if (id == "sleep") {
            canvas.circle(centerX, centerY, 7, color, false);
            canvas.circle(centerX + 4, centerY - 3, 6, palette.card, true);
        } else if (id == "switch") {
            canvas.roundedRect(centerX - 7, centerY - 4, 14, 8, 3,
                               palette.backgroundAlt, color);
            canvas.circle(centerX + 3, centerY, 3, color, true);
        } else if (id == "wifi") {
            canvas.line(centerX - 7, centerY - 2, centerX, centerY - 6, color);
            canvas.line(centerX, centerY - 6, centerX + 7, centerY - 2, color);
            canvas.line(centerX - 4, centerY + 1, centerX, centerY - 1, color);
            canvas.line(centerX, centerY - 1, centerX + 4, centerY + 1, color);
            canvas.circle(centerX, centerY + 5, 2, color, true);
        } else if (id == "home") {
            canvas.line(centerX - 7, centerY, centerX, centerY - 6, color);
            canvas.line(centerX, centerY - 6, centerX + 7, centerY, color);
            canvas.rect(centerX - 5, centerY, 10, 7, color);
        } else if (id == "chart") {
            canvas.rect(centerX - 7, centerY + 2, 3, 5, color);
            canvas.rect(centerX - 2, centerY - 2, 3, 9, color);
            canvas.rect(centerX + 3, centerY - 6, 3, 13, color);
        } else if (id == "clock") {
            canvas.circle(centerX, centerY, 7, color, false);
            canvas.line(centerX, centerY, centerX, centerY - 4, color);
            canvas.line(centerX, centerY, centerX + 4, centerY + 2, color);
        } else if (id == "warning") {
            canvas.line(centerX, centerY - 7, centerX - 7, centerY + 6, color);
            canvas.line(centerX - 7, centerY + 6, centerX + 7,
                        centerY + 6, color);
            canvas.line(centerX + 7, centerY + 6, centerX, centerY - 7, color);
            canvas.line(centerX, centerY - 2, centerX, centerY + 2, color);
            canvas.pixel(centerX, centerY + 4, color);
        } else {
            // A configured but unknown icon remains visible instead of being
            // silently discarded, which also exposes Web/firmware drift.
            canvas.line(centerX, centerY - 7, centerX + 7, centerY, color);
            canvas.line(centerX + 7, centerY, centerX, centerY + 7, color);
            canvas.line(centerX, centerY + 7, centerX - 7, centerY, color);
            canvas.line(centerX - 7, centerY, centerX, centerY - 7, color);
            canvas.text(centerX - 3, centerY - 5, "?", color, 7, 1);
        }
        return true;
    }

    void drawBackgroundDecoration(StripeCanvas& canvas, const char* preset,
                                  const Palette& palette) const {
        if (!preset || strcmp(preset, kScreenBackgroundGrid) != 0) return;
        const uint16_t color = blend565(palette.cardBorder, palette.background, 96);
        for (int16_t x = 0; x < _width; x += 28)
            canvas.line(x, 0, x, _height - 1, color);
        for (int16_t y = 0; y < _height; y += 28)
            canvas.line(0, y, _width - 1, y, color);
    }

    void drawEmpty(StripeCanvas& canvas, const Palette& palette) const {
        canvas.text(18, _height / 2 - 28, "暂无面板内容", palette.muted,
                    _width - 36, 2);
        canvas.text(18, _height / 2 + 4, "请在 Web 端「屏幕面板」添加页面与卡片",
                    palette.muted, _width - 36, 1);
    }

    void drawFaultIndicator(StripeCanvas& canvas, const Palette& palette,
                            uint8_t faultFlags) const {
        const char* labels[2];
        uint8_t count = 0;
        if (faultFlags & SCREEN_FAULT_RENDER_RETRY) labels[count++] = "渲染异常";
        if (faultFlags & SCREEN_FAULT_TOUCH) labels[count++] = "触摸异常";
        if (!count) return;
        int labelWidth = (count - 1) * 6;
        for (uint8_t i = 0; i < count; ++i)
            for (const unsigned char* p = reinterpret_cast<const unsigned char*>(labels[i]); *p; ++p)
                if ((*p & 0xc0) != 0x80) labelWidth += *p < 0x80 ? 6 : 12;
        const int16_t x = static_cast<int16_t>(_width - 8 - labelWidth);
        canvas.fillRect(x - 4, 2, labelWidth + 8, 16,
                        blend565(palette.warning, palette.background, 40));
        canvas.text(x, 4, labels[0], palette.warning, labelWidth, 1);
        if (count > 1) {
            int firstWidth = 0;
            for (const unsigned char* p = reinterpret_cast<const unsigned char*>(labels[0]); *p; ++p)
                if ((*p & 0xc0) != 0x80) firstWidth += *p < 0x80 ? 6 : 12;
            canvas.text(x + firstWidth + 6, 4, labels[1], palette.warning,
                        labelWidth - firstWidth - 6, 1);
        }
    }

    enum class Symbol : uint8_t { Home, Voice, Motor, Trend, Settings, Page, More, Value, Audio };

    static Symbol navigationSymbol(const ScreenPanelSnapshot& snapshot, int index) {
        if (index == -2) return Symbol::More;
        const auto& page = snapshot.pages[index];
        const bool home = snapshot.homePageId[0] ? !strcmp(snapshot.homePageId, page.id) : index == 0;
        Symbol result = Symbol::Page;
        bool brightness = false;
        for (unsigned i = page.firstCard; i < page.firstCard + page.cardCount && i < snapshot.cardCount; ++i) {
            const auto& card = snapshot.cards[i];
            if (!strcmp(card.systemActionId, "brightness")) brightness = true;
            if (!strcmp(card.systemActionId, "voice-chat")) return Symbol::Voice;
            if (card.visualType == ScreenVisualType::MOTOR_CONTROL) result = Symbol::Motor;
            else if (result != Symbol::Motor && !strcmp(card.systemActionId, "local-audio")) result = Symbol::Audio;
            else if (card.visualType == ScreenVisualType::LINE && result != Symbol::Motor && result != Symbol::Audio)
                result = Symbol::Trend;
            else if (card.kind == ScreenCardKind::SYSTEM && result == Symbol::Page) result = Symbol::Settings;
        }
        if (home && result != Symbol::Motor && result != Symbol::Audio) return Symbol::Home;
        if (brightness && result == Symbol::Audio) return Symbol::Settings;
        return result;
    }

    // 17 × 17 line icons use the same ink as their associated tab. No font
    // dependency or dynamic strings in the per-stripe navigation loop.
    static void drawSymbol(StripeCanvas& canvas, Symbol symbol, int x, int y, uint16_t ink) {
        if (!canvas.intersectsRows(y - 8, y + 9)) return;
        auto line = [&](int a, int b, int c, int d) { canvas.line(x+a, y+b, x+c, y+d, ink); };
        switch (symbol) {
            case Symbol::Home:
                line(-8,-1,0,-8); line(0,-8,8,-1);
                line(-7,-1,-7,7); line(7,-1,7,7); line(-7,7,-2,7); line(2,7,7,7);
                line(-2,7,-2,1); line(-2,1,2,1); line(2,1,2,7);
                break;
            case Symbol::Voice:
                line(-3,-5,-3,0); line(3,-5,3,0);
                for (int side : {-1, 1}) {
                    line(side*3,-5,side,-7); line(side,-7,0,-7);
                    line(side*3,0,side,2); line(side,2,0,2);
                    line(side*6,-2,side*6,1); line(side*6,1,side*3,4); line(side*3,4,0,4);
                }
                line(0,4,0,7); line(-3,7,3,7);
                break;
            case Symbol::Motor:
                canvas.rect(x-7,y-4,13,10,ink);
                line(-4,-4,-4,-7); line(-4,-7,2,-7); line(2,-7,2,-4);
                canvas.rect(x+5,y-1,4,5,ink);
                for (int d : {-4, 0}) { line(d,0,d,2); line(d,5,d,7); }
                break;
            case Symbol::Trend:
                line(-7,-7,-7,7); line(-7,7,8,7); line(-4,2,0,-3);
                line(0,-3,3,0); line(3,0,8,-6);
                break;
            case Symbol::Settings:
                for (int i = -1; i <= 1; ++i) {
                    line(-7,i*6,7,i*6);
                    canvas.circle(x + (i == 0 ? 3 : -3), y + i*6, 2, ink, true);
                }
                break;
            case Symbol::More:
                for (int dot : {-6, 0, 6}) canvas.circle(x+dot, y, 2, ink, true);
                break;
            case Symbol::Page:
                canvas.rect(x-6, y-7, 13, 15, ink);
                line(-3,-2,3,-2); line(-3,2,1,2);
                break;
            case Symbol::Audio:
                for (int i = -2; i <= 2; ++i) {
                    const int h = i == -1 ? 6 : i == 1 ? 7 : i == 0 ? 4 : 2;
                    canvas.fillRect(x + i * 3 - 1, y - h, 2, h * 2 + 1, ink);
                }
                break;
            case Symbol::Value:
                for (int d : {-4, 2}) line(d+1,-7,d-1,7);
                line(-6,-3,7,-3); line(-7,3,6,3);
                break;
        }
    }

    // Scale by cell boundaries, clipping rows before any fill. No image buffer
    // or untrusted decoder runs on the screen worker.
    static void drawPixelArt(StripeCanvas& canvas, const ScreenPanelPixelArt& art,
                             int x, int y, int width, int height, uint16_t color) {
        for (int row = 0; row < 16; ++row) {
            const int top = y + row * height / 16;
            const int bottom = y + (row + 1) * height / 16;
            if (!art.rows[row] || !canvas.intersectsRows(top, bottom)) continue;
            for (int col = 0; col < 16; ++col) {
                if (!(art.rows[row] & (0x8000U >> col))) continue;
                const int left = col * width / 16;
                canvas.fillRect(x + left, top, (col + 1) * width / 16 - left, bottom - top, color);
            }
        }
    }

#if FASTBEE_SCREEN_DESKTOP_EDIT
    static void drawEditCorners(StripeCanvas& canvas, const PixelRect& rect, uint16_t ink) {
        const int span = std::min(rect.w, rect.h);
        if (span < 12 || !canvas.intersectsRows(rect.y, rect.y + rect.h)) return;
        const int arm = std::min(20, std::max(4, span / 6));
        const int stroke = span >= 72 ? 4 : 2;
        // Short, round-ended brackets keep the wallpaper visible. Chamfer
        // the inside bend without allocating a mask or an offscreen surface.
        for (int row = 0; row < 2; ++row) {
            const int y = row ? rect.y + rect.h - stroke : rect.y;
            if (!canvas.intersectsRows(y - arm, y + arm + stroke)) continue;
            for (int col = 0; col < 2; ++col) {
                const int x = col ? rect.x + rect.w - stroke : rect.x;
                const int insetX = x + (col ? -stroke : stroke);
                const int insetY = y + (row ? -stroke : stroke);
                canvas.roundedRect(col ? insetX - arm + stroke : insetX, y, arm, stroke,
                                   stroke / 2, ink, ink);
                canvas.roundedRect(x, row ? insetY - arm + stroke : insetY, stroke, arm,
                                   stroke / 2, ink, ink);
                for (int d = 1; d < stroke; ++d)
                    canvas.fillRect(x + (col ? -d : d), insetY + (row ? d : -d), stroke, stroke, ink);
            }
        }
    }

    void drawEditBar(StripeCanvas& canvas, const Palette& p) const {
        const int y = contentHeight(), w = _width / 4;
        if (!canvas.intersectsRows(y, _height)) return;
        canvas.fillRect(0, y, _width, _height - y, p.card);
        canvas.line(0, y, _width - 1, y, p.cardBorder);
        const auto saveInk = editor.canSave() && !editor.dragging ? p.accent : p.muted;
        auto label = [&](int center, int width, const char* text, uint16_t color) {
            if (width == w)
                canvas.roundedRect(center - w/2 + 6, y + 11, w - 12, 50, 14,
                                   blend565(color, p.card, 32), blend565(color, p.card, 96));
#if FASTBEE_JC_V3_APP
            if (_tablet && canvas.tabletLabel(center, y + 24, text, width - 24, color, true)) return;
#endif
            const char* cursor = text;
            const uint8_t tier = width >= 110 ? 4 : 1;
            const int len = canvas.lineWidth(cursor, width, tier);
            canvas.text(center - len / 2, y + (tier == 4 ? 25 : 29), text, color, width, tier);
        };
        label(w / 2, w, "取消", editor.pending() ? p.muted : p.text);
        label(_width - w / 2, w, "保存", saveInk);
        const bool wide = _width >= 640;
        const char* hint = editor.conflict() ? (wide ? "布局已变更，请点取消" : "布局已变更") :
            editor.pending() ? "保存中" :
            editor.result == EditResult::Failed ? (wide ? "保存失败，可重新保存" : "保存失败") :
            editor.blocked ? (wide ? "无法放在这里，请拖到空白处" : "空间不足") :
            editor.target >= 0 ? (wide && !editor.dragging ? "点保存交换位置" : "交换位置") :
            editor.positioned ? (wide && !editor.dragging ? "点保存确认移动" : "移动位置") :
            wide ? "拖到空白处或另一个图标上" : "拖动图标";
        label(_width / 2, _width / 2, hint, editor.blocked || editor.conflict() || editor.result == EditResult::Failed ? p.warning : p.text);
    }
#endif

    void drawPage(StripeCanvas& canvas, const ScreenPanelSnapshot& snapshot,
                  const ScreenPanelPageSnapshot& page,
                  const Palette& palette, const Palette& safety) const {
        if (page.pixelArt.visible)
            drawPixelArt(canvas, page.pixelArt, 0, 0, _width, contentHeight(), palette.accent);
        for (uint8_t offset = 0; offset < page.cardCount; ++offset) {
            const size_t index = page.firstCard + offset;
            if (index >= snapshot.cardCount) break;
            size_t slot = index;
#if FASTBEE_SCREEN_DESKTOP_EDIT
            const bool draft = editing() && !editor.conflict() &&
                editor.current(snapshot.revision, snapshot.activePageIndex);
            if (draft && editor.target >= 0 && editor.target < page.cardCount && editor.source < page.cardCount) {
                if (offset == editor.source) slot = page.firstCard + editor.target;
                if (offset == editor.target) slot = page.firstCard + editor.source;
            }
#endif
            auto rect = mapRect(snapshot.cards[slot].rect, page);
#if FASTBEE_SCREEN_DESKTOP_EDIT
            if (draft && editor.positioned && editor.target < 0 && offset == editor.source) {
                auto placed = snapshot.cards[index].rect;
                placed.x = editor.x;
                placed.y = editor.y;
                rect = mapRect(placed, page);
            }
#endif
            drawCard(canvas, snapshot.cards[index], rect, palette, safety);
#if FASTBEE_SCREEN_DESKTOP_EDIT
            if (draft && (offset == editor.source || offset == editor.target)) {
                const auto ink = offset == editor.source && !editor.blocked ? safety.accent : safety.warning;
                drawEditCorners(canvas, rect, ink);
            }
#endif
        }
        if (_height > 104) {
#if FASTBEE_JC_V3_APP
            if (_tablet) {
                drawTabletDock(canvas, snapshot, palette);
                return;
            }
#endif
            const int16_t top = contentHeight();
            if (!canvas.intersectsRows(top, _height)) return;
            canvas.fillRect(0, top, _width, _height - top, palette.card);
            canvas.line(0, top, _width - 1, top, palette.cardBorder);
            const auto tabs = navigationTabs(snapshot);
            const uint8_t tabCount = tabs.count;
            for (uint8_t tab = 0; tab < tabCount; ++tab) {
                const int pageIndex = tabs.page[tab];
                // Match pageNavigationHit even when the width is not divisible by tabCount.
                const int left = (tab * _width + tabCount - 1) / tabCount;
                const int right = ((tab + 1) * _width + tabCount - 1) / tabCount;
                const bool selected = tabs.selected == tab;
                const uint16_t ink = selected ? palette.accent : palette.text;
                const int center = (left + right) / 2;
                const int inset = right - left >= 80 ? 5 : 2;
                if (selected) {
                    const auto tint = blend565(ink, palette.card, 32);
                    canvas.roundedRect(left + inset, top + 8, right - left - 2*inset,
                                       _height - top - 16, 11, tint, palette.background == 0 ? ink : tint);
                }
                if (right - left >= 20)
                    drawSymbol(canvas, navigationSymbol(snapshot, pageIndex), center, top + 24, ink);
                if (!canvas.intersectsRows(top + 35, top + 58)) continue;
                const char* label = pageIndex == -2 ? "更多" : snapshot.pages[pageIndex].title;
                const int limit = right - left - 2*inset - 2;
                if (limit <= 0) continue;
                const char* end = label;
                uint8_t tier = limit >= 80 ? 4 : 1;
                int width = canvas.lineWidth(end, limit, tier);
                if (*end && tier == 4) {
                    tier = 1;
                    end = label;
                    width = canvas.lineWidth(end, limit, tier);
                }
                const int offset = StripeCanvas::renderedTier(tier) == 4 ? 8 : 6;
                canvas.text(center - width / 2, top + 46 - offset, label, ink, limit, tier);
            }
        }
    }

    void drawPageMenu(StripeCanvas& canvas, const ScreenPanelSnapshot& snapshot,
                      const Palette& palette) const {
        canvas.fillRect(0, 0, _width, contentHeight(), palette.background);
#if FASTBEE_JC_V3_APP
        if (_tablet && snapshot.compactNavigation) {
            if (canvas.intersectsRows(0, 36))
                tabletLeft(canvas, 24, 6, "切换页面", _width - 48, palette.text);
            for (uint8_t i = 0; i < snapshot.pageCount; ++i) {
                const auto rect = pageMenuRect(i);
                if (!canvas.intersectsRows(rect.y, rect.y + rect.h)) continue;
                const bool selected = i == snapshot.activePageIndex;
                const auto ink = selected ? palette.accent : palette.text;
                const auto fill = selected ? blend565(ink, palette.card, 36) : palette.card;
                const int cy = rect.y + rect.h / 2;
                canvas.roundedRect(rect.x, rect.y, rect.w, rect.h, 16, fill, fill);
                tabletSymbol(canvas, tabletIcon(snapshot.pages[i].id), rect.x + 30, cy, ink, fill, true);
                tabletLeft(canvas, rect.x + 56, cy - 12, snapshot.pages[i].title, rect.w - 72, ink);
            }
            return;
        }
#endif
        canvas.text(14, 12, "切换页面", palette.text, _width - 28, 1);
        for (uint8_t i = 0; i < snapshot.pageCount; ++i) {
            const auto rect = pageMenuRect(i);
            const bool selected = i == snapshot.activePageIndex;
            canvas.roundedRect(rect.x, rect.y, rect.w, rect.h, 8, palette.card,
                               selected ? palette.accent : palette.cardBorder);
            canvas.text(rect.x + 12, rect.y + (rect.h - 12) / 2,
                        snapshot.pages[i].title, selected ? palette.accent : palette.text, rect.w - 24, 1);
        }
    }

    // Compare approximate 8-bit luma directly from the quantized panel color.
    // This is only a visibility guard for custom inks on safety-critical cards.
    static int inkLuma(uint16_t color) {
        return (77 * ((color >> 8) & 248) + 150 * ((color >> 3) & 252) +
                29 * ((color << 3) & 248)) >> 8;
    }

    void drawCard(StripeCanvas& canvas, const ScreenPanelCardSnapshot& card,
                  const PixelRect& rect, const Palette& inherited, const Palette& safety) const {
        if (rect.w < 8 || rect.h < 8) return;
        // Normal cards contain every label/icon within their vertical bounds.
        // Small legacy cards can overflow those bounds, so retain their
        // existing pixel clipping instead of dropping visible overflow.
        if (rect.h >= 96 && !canvas.intersectsRows(rect.y,
                static_cast<int32_t>(rect.y) + rect.h)) return;
        if (card.kind == ScreenCardKind::PAGE_LINK) {
            if (const auto* icon = appIcon(card.iconId)) {
#if FASTBEE_JC_V3_APP
                if (_tablet && rect.w >= 156 && rect.h >= 140 && card.title[0]) {
                    drawTabletApp(canvas, card, rect, inherited);
                    return;
                }
#endif
                drawApp(canvas, card, rect, inherited, *icon);
                return;
            }
        }
#if FASTBEE_JC_V3_APP
        if (card.kind == ScreenCardKind::SYSTEM && !strcmp(card.systemActionId, "jc-snapshot")) {
            using Camera::JcStill::Button;
            const StillLayout layout(rect);
            const auto primary = Camera::JcStill::primary();
            const auto secondary = Camera::JcStill::secondary();
            const bool live = secondary == Button::Stop;
            const bool sharing = primary == Button::Unshare;
            const auto& image = layout.image;
            const auto& shutter = layout.shutter;
            canvas.roundedRect(rect.x, rect.y, rect.w, rect.h, 14, safety.card, safety.cardBorder);
            const auto center = [&](const PixelRect& area, const char* label, int cy,
                                    uint16_t ink, uint8_t scale) {
                const int limit = std::max<int>(0, area.w - 12);
                if (_tablet && scale == 2 &&
                    canvas.tabletLabel(area.x + area.w/2, cy - 12, label, limit, ink, true)) return;
                const char* end = label;
                int width = canvas.lineWidth(end, limit, scale);
                if (*end && scale > 1) {
                    end = label;
                    scale = 1;
                    width = canvas.lineWidth(end, limit, scale);
                }
                canvas.text(area.x + (area.w - width) / 2, cy - 4 * scale, label, ink, limit, scale);
            };
#if FASTBEE_JC_V3_GB
            if (_gb.ticket) {
                center(image, "GB28181", image.y + image.h / 2 - 16, safety.text, 2);
                center(image, _gb.ticket == 1 ? "相机正在关闭" : "共享中", image.y + image.h / 2 + 12,
                       safety.danger, 2);
                const auto& box = layout.other;
                canvas.roundedRect(box.x, box.y, box.w, box.h, 12, safety.card, safety.danger);
                center(box, "停止共享", box.y + box.h / 2, safety.danger, 2);
                return;
            }
#endif
            if (Camera::JcStill::pixels()) {
                const int header = live && !layout.wide ? 20 : 0;
                canvas.snapshotImage(image.x, image.y + header, image.w, image.h - header, live);
            } else if (_tablet && layout.wide && image.w >= 360 && image.h >= 260 &&
                       primary == Button::Capture && secondary == Button::Monitor && !card.error[0]) {
                drawTabletCameraIdle(canvas, image, safety, Camera::JcStill::caption());
            } else {
                const int cy = image.y + image.h / 2;
                const auto bg = blend565(safety.accent, safety.card, 18);
                canvas.roundedRect(image.x, image.y, image.w, image.h, 12, bg, safety.cardBorder);
                const bool icon = image.h >= 150 && image.w >= 170;
                if (icon) {
                    const int cx = image.x + image.w / 2;
                    canvas.roundedRect(cx - 16, cy - 56, 32, 16, 5, safety.accent, safety.accent);
                    canvas.roundedRect(cx - 42, cy - 48, 84, 56, 10, safety.accent, safety.accent);
                    canvas.circle(cx, cy - 20, 19, bg, true);
                    canvas.circle(cx, cy - 20, 13, safety.accent, true);
                    canvas.circle(cx + 29, cy - 35, 3, bg, true);
                }
                center(image, Camera::JcStill::caption(), cy + (icon ? 40 : 0),
                       primary == Button::Retry ? safety.danger : safety.text, 2);
            }
            if (_tablet && layout.wide && shutter.w >= 204 && shutter.y - rect.y >= 96) {
                const int x = shutter.x + shutter.w / 2;
                if (live) {
                    tabletText(canvas, x, shutter.y - 82, Camera::JcStill::caption(), shutter.w,
                               sharing ? safety.danger : safety.accent);
                    tabletText(canvas, x, shutter.y - 46, sharing ? "HTTP 未加密" : "同网登录用户可看",
                               shutter.w, safety.text);
                } else {
                    tabletText(canvas, x, shutter.y - 82, "拍照保留 8 秒", shutter.w, safety.text);
                    tabletText(canvas, x, shutter.y - 46, "监控限时 60 秒", shutter.w, safety.muted);
                }
            } else if (live) {
                auto area = layout.wide ? shutter : image;
                if (!layout.wide) area.w /= 2;
                center(area, Camera::JcStill::caption(), layout.wide ? shutter.y - 48 : image.y + 8,
                       sharing ? safety.danger : safety.accent, 1);
                if (!layout.wide) area.x += area.w;
                center(area, sharing ? "HTTP 未加密" : "同网登录用户可看",
                       layout.wide ? shutter.y - 24 : image.y + 8, safety.text, 1);
            } else if (layout.wide) {
                center(shutter, "拍照保留 8 秒", shutter.y - 48, safety.muted, 1);
                center(shutter, "监控限时 60 秒", shutter.y - 24, safety.muted, 1);
            }
            const auto button = [&](const PixelRect& box, const char* label, bool main) {
                const bool pressed = controlPressed(card, box);
                const auto color = sharing && main ? safety.danger : safety.accent;
                const auto fill = main ? (pressed ? blend565(color, safety.text, 175) : color)
                                       : (pressed ? blend565(color, safety.card, 52) : safety.card);
                const int radius = _tablet && layout.wide ? box.h / 2 : 12;
                canvas.roundedRect(box.x, box.y, box.w, box.h, radius, fill, color);
                center(box, label, box.y + box.h / 2, main ? textOn565(fill) : safety.text, 2);
            };
            if (live)
                button(shutter, sharing ? "关闭共享" : "开启共享", true);
            else if (primary != Button::None)
                button(shutter, primary == Button::Capture ? "拍照" : primary == Button::Retake ? "重拍" :
                       primary == Button::Recover ? "重试关闭" : "重试拍照", true);
            else
                center(shutter, secondary == Button::Cancel ? "准备中" : "关闭中",
                       shutter.y + shutter.h / 2, safety.muted, 1);
            if (secondary != Button::None)
                button(layout.other, live ? "停止监控" : secondary == Button::Monitor ? "监控" :
                       secondary == Button::Clear ? "清除" : "取消", false);
            return;
        }
#endif
        Palette palette = inherited;
        applyPanelPalette(palette, card.palette);
        if ((card.palette.mask & ScreenPanelPalette::BACKGROUND) &&
            !(card.palette.mask & ScreenPanelPalette::CARD)) palette.card = card.palette.background;
        const bool control = card.kind == ScreenCardKind::CONTROL || card.kind == ScreenCardKind::SYSTEM;
        if ((control || card.error[0] || card.quality != ScreenValueQuality::GOOD) &&
            (palette.card != safety.card || palette.text != safety.text || palette.accent != safety.accent)) {
            const int fill = inkLuma(palette.card);
            const auto faint = [fill](uint16_t color) { return std::abs(fill - inkLuma(color)) < 64; };
            if (faint(palette.text) || faint(palette.accent) || faint(palette.muted) ||
                faint(palette.warning) || faint(palette.danger) ||
                (control && std::abs(inkLuma(palette.accent) - inkLuma(palette.backgroundAlt)) < 64))
                palette = safety;
        }
        float reading;
        const bool high = card.hasHighColor && !card.error[0] && card.quality == ScreenValueQuality::GOOD &&
            parseNumber(card.value, reading) && reading >= card.highAt;
        if (high) palette.accent = card.highColor;
#if FASTBEE_JC_V3_APP
        if (_tablet && rect.w >= 260 && rect.h >= 118 && !card.pixelArt.visible) {
            if (card.kind == ScreenCardKind::CLOCK && rect.h >= 190 && !strcmp(card.title, "本地时间")) {
                drawTabletClock(canvas, rect, palette);
                return;
            }
            if (drawTabletWidget(canvas, card, rect, palette)) return;
        }
#endif
        const uint8_t cardRadius =
#if FASTBEE_JC_V3_APP
            _tablet && rect.w >= 260 && rect.h >= 118 ? 26 :
#endif
            _width >= 360 ? 15 : 8;
        const auto border = palette.background == 0 ? palette.cardBorder :
            blend565(palette.cardBorder, palette.card, 140);
        canvas.roundedRect(rect.x, rect.y, rect.w, rect.h, cardRadius, palette.card, border);
#if FASTBEE_ENABLE_VOICE_CHAT
        if (card.kind == ScreenCardKind::SYSTEM && card.visualType == ScreenVisualType::ACTION &&
            !strcmp(card.systemActionId, "voice-chat") && wideVoiceCard(rect)) {
            drawVoice(canvas, card, rect, palette);
            return;
        }
#endif
        const bool spacious = rect.w >= 144 && rect.h >= 120;
        const int16_t left = rect.x + (spacious ? 15 : 9);
        const int16_t top = rect.y + (spacious ? 11 : 8);
        const int16_t iconX = left + 7, iconY = top + (spacious ? 8 : 6);
        const char* icon = card.iconId;
        bool hasIcon = false;
        if (!icon[0] && rect.w >= 140) {
            if (card.kind == ScreenCardKind::CLOCK) icon = "clock";
            else if (card.kind == ScreenCardKind::PAGE_LINK) icon = "home";
            else if (card.visualType == ScreenVisualType::MOTOR_CONTROL ||
                     card.visualType == ScreenVisualType::LINE || !strcmp(card.systemActionId, "local-audio")) {
                drawSymbol(canvas, card.visualType == ScreenVisualType::MOTOR_CONTROL ? Symbol::Motor :
                           card.visualType == ScreenVisualType::LINE ? Symbol::Trend : Symbol::Audio,
                           iconX, iconY, palette.accent);
                hasIcon = true;
            } else if (card.kind == ScreenCardKind::SYSTEM) {
                icon = !strcmp(card.systemActionId, "brightness") ? "light" :
                       (!strcmp(card.systemActionId, "touch-beep") || !strcmp(card.systemActionId, "volume")) ? "sound" :
                       !strcmp(card.systemActionId, "sleep") ? "sleep" :
                       !strcmp(card.systemActionId, "sleep-time") || !strcmp(card.systemActionId, "confirm-idle")
                            ? "clock" : "power";
            } else if (card.kind == ScreenCardKind::CONTROL) icon = "switch";
            else if (card.kind == ScreenCardKind::CHART) icon = "chart";
            else if (!strcmp(card.sourceRef, "system.network") || !strcmp(card.sourceRef, "system.wifiRssi"))
                icon = "wifi";
            else if (card.kind == ScreenCardKind::DATA) {
                drawSymbol(canvas, Symbol::Value, iconX, iconY, palette.accent);
                hasIcon = true;
            }
        }
        hasIcon = hasIcon || drawCardIcon(canvas, icon, iconX, iconY, palette);
        const int16_t titleX = left + (hasIcon ? 22 : 0);
        int16_t titleRight = rect.x + rect.w - (card.pending ? 30 : 18);
        if (card.pixelArt.visible && !card.interactive && rect.w >= 88 && rect.h >= 44) {
            drawPixelArt(canvas, card.pixelArt, titleRight - 16, top, 16, 16, palette.accent);
            titleRight -= 20;
        }
        const uint16_t titleWidth = static_cast<uint16_t>(std::max<int16_t>(1, titleRight - titleX));
        canvas.text(titleX, top, card.title[0] ? card.title : "未命名",
                    palette.text, titleWidth, rect.h >= 120 ? 4 : 1);
        if (card.kind == ScreenCardKind::DATA || card.kind == ScreenCardKind::CHART || card.kind == ScreenCardKind::WEATHER)
            canvas.circle(rect.x + rect.w - 11, iconY, 3,
                          qualityColor(card.quality, palette), true);

        if (high) palette.text = card.highColor;
        switch (card.visualType) {
            case ScreenVisualType::WEATHER:
                drawWeather(canvas, card, rect, palette);
                break;
            case ScreenVisualType::CLOCK:
                drawClock(canvas, rect, palette);
                break;
            case ScreenVisualType::GAUGE:
                drawGauge(canvas, card, rect, palette);
                break;
            case ScreenVisualType::BAR:
                drawBar(canvas, card, rect, palette);
                break;
            case ScreenVisualType::LINE:
                drawLineChart(canvas, card, rect, palette);
                break;
            case ScreenVisualType::SWITCH:
                drawSwitch(canvas, card, rect, palette);
                break;
            case ScreenVisualType::ACTION:
                drawAction(canvas, card, rect, palette);
                break;
            case ScreenVisualType::MOTOR_CONTROL:
                drawMotor(canvas, card, rect, palette);
                break;
            case ScreenVisualType::SLIDER:
                drawSlider(canvas, card, rect, palette);
                break;
            case ScreenVisualType::SELECT:
                drawSleepSelect(canvas, card, rect, palette);
                break;
            case ScreenVisualType::NUMBER_CONTROL:
                drawNumberControl(canvas, card, rect, palette);
                break;
            case ScreenVisualType::NAVIGATION:
                drawNavigation(canvas, card, rect, palette);
                break;
            case ScreenVisualType::STATUS:
                drawStatus(canvas, card, rect, palette);
                break;
            default:
                drawValue(canvas, card, rect, palette);
                break;
        }
        if (card.pending) {
            canvas.circle(rect.x + rect.w - 22, iconY, 4,
                          palette.accent, false);
        }
    }

    void drawValue(StripeCanvas& canvas, const ScreenPanelCardSnapshot& card,
                   const PixelRect& rect, const Palette& palette) const {
        const int inset = rect.w >= 144 && rect.h >= 120 ? 15 : 9;
        const int16_t y = rect.y + std::max<int16_t>(27, rect.h / 2 - (rect.h >= 120 ? 14 : 8));
        const char* value = card.value[0] ? card.value : "--";
        if (card.value[0] && strcmp(card.sourceRef, "system.network") == 0)
            value = panelNetworkStatusText(card.value);
        // Stale/offline/error values must not read like live data: keep the
        // big number in its quality color so it cannot be mistaken for a
        // current reading, while "waiting for data" (UNKNOWN) stays neutral.
        const bool pendingData = card.quality == ScreenValueQuality::UNKNOWN;
        const uint16_t valueColor = pendingData || card.quality == ScreenValueQuality::GOOD
            ? palette.text : qualityColor(card.quality, palette);
        const uint8_t tier = rect.h >= 120 ? 3 : rect.h >= 74 ? 2 : 1;
        const int width = std::max<int>(1, rect.w - inset * 2);
        const uint16_t used = canvas.text(rect.x + inset, y, value, valueColor, width, tier);
        if (card.unit[0] && used + 16 <= width) {
            const uint8_t rendered = StripeCanvas::renderedTier(tier);
            canvas.text(rect.x + inset + 5 + used, y + (rendered == 3 ? 16 : rendered == 2 ? 10 : 0),
                        card.unit, palette.muted, width - used - 5, rendered == 3 ? 4 : 1);
        }
        const char* status = card.error[0] ? panelErrorText(card.error) : qualityText(card.quality);
        if (status[0] && rect.h >= 62) {
            canvas.text(rect.x + inset, rect.y + rect.h - (rect.h >= 120 ? 26 : 18), status,
                        qualityColor(card.quality, palette), width, 1);
        }
    }

    void drawStatus(StripeCanvas& canvas, const ScreenPanelCardSnapshot& card,
                    const PixelRect& rect, const Palette& palette) const {
        const uint16_t color = qualityColor(card.quality, palette);
        const bool pendingData = card.quality == ScreenValueQuality::UNKNOWN;
        const uint16_t textColor = pendingData || card.quality == ScreenValueQuality::GOOD
            ? palette.text : color;
        const char* value = card.value[0] ? card.value : qualityText(card.quality);
        if (card.value[0] && strcmp(card.sourceRef, "system.network") == 0)
            value = panelNetworkStatusText(card.value);
        if (rect.w >= 280 && rect.h >= 48 && rect.h < 94) {
            const int x = rect.x + 18, y = rect.y + rect.h - 17;
            canvas.circle(x, y, 5, color, true);
            canvas.text(x + 14, y - 8, value, textColor, rect.w - 48, 4);
            return;
        }
        const int16_t dotX = rect.x + 19;
        const int16_t dotY = rect.y + rect.h / 2 + 6;
        // Glow dot: two faint halos around the solid status core.
        canvas.circle(dotX, dotY, 9, blend565(color, palette.card, 25), true);
        canvas.circle(dotX, dotY, 7, blend565(color, palette.card, 50), true);
        canvas.circle(dotX, dotY, 5, color, true);
        canvas.text(rect.x + 34, rect.y + rect.h / 2,
                    value, textColor, rect.w - 44, 1);
    }

    static bool parseNumber(const char* value, float& output) {
        if (!value || !value[0]) return false;
        char* end = nullptr;
        output = strtof(value, &end);
        return end != value && *end == '\0' && isfinite(output);
    }

    static float normalizedValue(const ScreenPanelCardSnapshot& card) {
        float value = 0.0f;
        if (!parseNumber(card.value, value)) return 0.0f;
        const float minimum = card.hasRange ? card.rangeMin : 0.0f;
        const float maximum = card.hasRange && card.rangeMax > minimum
            ? card.rangeMax : 100.0f;
        return std::max(0.0f, std::min(1.0f, (value - minimum) / (maximum - minimum)));
    }

    void drawBar(StripeCanvas& canvas, const ScreenPanelCardSnapshot& card,
                 const PixelRect& rect, const Palette& palette) const {
        if (card.seriesCount) {
            const uint8_t count = std::min<size_t>(card.seriesCount, card.series.size());
            const int16_t rowHeight = (rect.h - 36) / count;
            if (rowHeight < 40 || rect.w < 100) {
                canvas.text(rect.x + 9, rect.y + 29, "卡片过小",
                            palette.warning, rect.w - 18, 1);
                return;
            }
            const float minimum = card.hasRange ? card.rangeMin : 0.0f;
            const float maximum = card.hasRange && card.rangeMax > minimum
                ? card.rangeMax : 100.0f;
            for (uint8_t i = 0; i < count; ++i) {
                const auto& source = card.series[i];
                const int16_t top = rect.y + 28 + i * rowHeight;
                const int16_t width = rect.w - 20;
                const bool matchingUnit = strcmp(source.unit, card.series[0].unit) == 0;
                float numeric = 0.0f;
                const bool valid = matchingUnit &&
                    source.quality != ScreenValueQuality::UNKNOWN &&
                    parseNumber(source.value, numeric);
                char value[64];
                if (valid) snprintf(value, sizeof(value), "%.*f %s",
                                    std::min<unsigned>(card.precision, 6), numeric, source.unit);
                else snprintf(value, sizeof(value), "--");
                canvas.text(rect.x + 10, top, source.label[0] ? source.label : source.sourceRef,
                            palette.text, width / 2 - 4, 1);
                canvas.text(rect.x + 10 + width / 2, top, value,
                            palette.text, width / 2, 1);
                const uint16_t color = matchingUnit
                    ? qualityColor(source.quality, palette) : palette.danger;
                canvas.fillRect(rect.x + 10, top + 17, width, 5, palette.backgroundAlt);
                if (valid) {
                    const float ratio = std::max(0.0f, std::min(1.0f,
                        (numeric - minimum) / (maximum - minimum)));
                    canvas.fillRect(rect.x + 10, top + 17,
                                    static_cast<int16_t>(width * ratio), 5, color);
                }
                char status[72];
                if (!matchingUnit) snprintf(status, sizeof(status), "单位不一致");
                else if (source.updatedMs) snprintf(status, sizeof(status), "%s T+%lus",
                    qualityText(source.quality), static_cast<unsigned long>(source.updatedMs / 1000U));
                else snprintf(status, sizeof(status), "%s", qualityText(source.quality));
                canvas.text(rect.x + 10, top + 24, status, color, width, 1);
            }
            return;
        }
        const int16_t barX = rect.x + 10;
        const int16_t barY = rect.y + rect.h - 25;
        const int16_t barWidth = rect.w - 20;
        canvas.roundedRect(barX, barY, barWidth, 10, 4,
                           palette.backgroundAlt, palette.cardBorder);
        const int16_t filled = static_cast<int16_t>((barWidth - 2) * normalizedValue(card));
        if (filled > 0) canvas.fillRect(barX + 1, barY + 1, filled, 8, palette.accent);
        drawValue(canvas, card, {rect.x, rect.y, rect.w,
                                 static_cast<int16_t>(rect.h - 18)}, palette);
    }

    void drawGauge(StripeCanvas& canvas, const ScreenPanelCardSnapshot& card,
                   const PixelRect& rect, const Palette& palette) const {
        const int16_t radius = std::max<int16_t>(12,
            std::min<int16_t>(rect.w, rect.h) / 4);
        const int16_t cx = rect.x + rect.w / 2;
        const int16_t cy = rect.y + rect.h / 2 + 7;
        canvas.circle(cx, cy, radius, palette.cardBorder, false);
        for (int tick = 0; tick <= 6; ++tick) {
            const float tickAngle = -2.35f + tick * (4.70f / 6.0f);
            const int16_t outerX = cx + static_cast<int16_t>(cosf(tickAngle) * (radius - 1));
            const int16_t outerY = cy + static_cast<int16_t>(sinf(tickAngle) * (radius - 1));
            canvas.line(outerX, outerY,
                        cx + static_cast<int16_t>(cosf(tickAngle) * (radius - 6)),
                        cy + static_cast<int16_t>(sinf(tickAngle) * (radius - 6)),
                        blend565(palette.cardBorder, palette.card, 40));
        }
        float reading;
        if (card.quality != ScreenValueQuality::GOOD || !parseNumber(card.value, reading)) {
            const char* status = card.error[0] ? panelErrorText(card.error) : qualityText(card.quality);
            canvas.text(rect.x + 8, rect.y + rect.h - 19, status[0] ? status : "--",
                        qualityColor(card.quality, palette), rect.w - 16, 1);
            return;
        }
        const float angle = -2.35f + normalizedValue(card) * 4.70f;
        const int16_t tipX = cx + static_cast<int16_t>(cosf(angle) * (radius - 4));
        const int16_t tipY = cy + static_cast<int16_t>(sinf(angle) * (radius - 4));
        canvas.line(cx, cy, tipX, tipY, palette.accent);
        // A second stroke offset one pixel perpendicular thickens the needle.
        const int16_t offX = static_cast<int16_t>(lroundf(-sinf(angle)));
        const int16_t offY = static_cast<int16_t>(lroundf(cosf(angle)));
        if (offX || offY)
            canvas.line(cx + offX, cy + offY, tipX + offX, tipY + offY, palette.accent);
        canvas.circle(cx, cy, 3, palette.accent, true);
        if (card.hasRange && rect.w >= 150 && rect.h >= 104) {
            const unsigned precision = std::min<unsigned>(card.precision, 6);
            char limit[24];
            snprintf(limit, sizeof(limit), "%.*f", precision, static_cast<double>(card.rangeMin));
            canvas.text(rect.x + 8, rect.y + rect.h - 32, limit, palette.muted, rect.w / 2 - 12, 1);
            snprintf(limit, sizeof(limit), "%.*f", precision, static_cast<double>(card.rangeMax));
            const int16_t limitWidth = static_cast<int16_t>(strlen(limit)) * 6;
            canvas.text(rect.x + rect.w - 8 - limitWidth, rect.y + rect.h - 32,
                        limit, palette.muted, rect.w / 2 - 12, 1);
        }
        const uint16_t used = canvas.text(rect.x + 8, rect.y + rect.h - 19,
                                          card.value, palette.text, rect.w - 16, 1);
        if (card.unit[0] && used + 32 <= rect.w)
            canvas.text(rect.x + 12 + used, rect.y + rect.h - 19, card.unit,
                        palette.muted, rect.w - 20 - used, 1);
    }

    static void historyTime(const ScreenPanelHistoryPoint& point, char* text, size_t size, bool withDate = false) {
        if (point.epochMs >= 1609459200000ULL) {
            const time_t epoch = point.epochMs / 1000;
            struct tm info{};
            if (localtime_r(&epoch, &info)) { strftime(text, size, withDate ? "%m/%d %H:%M" : "%H:%M", &info); return; }
        }
        if (point.restored) snprintf(text, size, "重启前 #%lu", static_cast<unsigned long>(point.sequence));
        else snprintf(text, size, "+%lu:%02lu", static_cast<unsigned long>(point.uptimeMs / 60000), static_cast<unsigned long>(point.uptimeMs / 1000 % 60));
    }

    static bool sameHistoryBoot(const ScreenPanelHistoryPoint& a,
                                const ScreenPanelHistoryPoint& b) {
        if (a.bootId[0] || b.bootId[0])
            return a.bootId[0] && b.bootId[0] && !strcmp(a.bootId, b.bootId);
        return !a.restored && !b.restored;
    }

    static uint64_t historyElapsed(const ScreenPanelHistoryPoint& a,
                                   const ScreenPanelHistoryPoint& b) {
        // Persisted boot identity makes uptime comparable after restoration.
        // Prefer monotonic uptime so wall-clock corrections cannot remove lines.
        if (sameHistoryBoot(a, b) && b.uptimeMs > a.uptimeMs)
            return b.uptimeMs - a.uptimeMs;
        if (a.bootId[0] && b.bootId[0] && strcmp(a.bootId, b.bootId)) return 0;
        return a.epochMs && b.epochMs > a.epochMs ? b.epochMs - a.epochMs : 0;
    }

    struct HistoryAxis {
        bool epoch = false;
        bool uptime = false;
    };

    // The plot and tap selection share one axis decision so a tap lands on
    // the sample the user actually sees under the finger.
    static HistoryAxis historyAxis(const ScreenPanelCardSnapshot& card) {
        const auto& first = card.history[0];
        HistoryAxis axis{first.epochMs != 0, first.bootId[0] || !first.restored};
        for (uint8_t i = 1; i < card.historyCount; ++i) {
            axis.epoch = axis.epoch && card.history[i].epochMs >= card.history[i - 1].epochMs;
            axis.uptime = axis.uptime && sameHistoryBoot(card.history[i - 1], card.history[i]) &&
                          card.history[i].uptimeMs >= card.history[i - 1].uptimeMs;
        }
        return axis;
    }

    static double historyFraction(const ScreenPanelCardSnapshot& card, uint8_t index,
                                  HistoryAxis axis) {
        const auto& first = card.history[0];
        const auto& last = card.history[card.historyCount - 1];
        double fraction = card.historyCount > 1
            ? static_cast<double>(index) / (card.historyCount - 1) : 0.5;
        if (axis.uptime && last.uptimeMs > first.uptimeMs)
            fraction = static_cast<double>(card.history[index].uptimeMs - first.uptimeMs) /
                       (last.uptimeMs - first.uptimeMs);
        else if (axis.epoch && last.epochMs > first.epochMs)
            fraction = static_cast<double>(card.history[index].epochMs - first.epochMs) /
                       (last.epochMs - first.epochMs);
        return fraction;
    }

    void drawLineChart(StripeCanvas& canvas, const ScreenPanelCardSnapshot& card,
                       const PixelRect& rect, const Palette& palette) const {
        const int16_t x0 = rect.x + 48, y0 = rect.y + 35;
        const int16_t width = rect.w - 62, height = rect.h - 91;
        if (width < 20 || height < 15 || !card.historyCount) {
            canvas.text(rect.x + 10, rect.y + 35, "等待真实采样", palette.muted, rect.w - 20, 1); return;
        }
        double minimum = card.history[0].value, maximum = minimum;
        for (uint8_t i = 1; i < card.historyCount; ++i) {
            minimum = std::min(minimum, card.history[i].value); maximum = std::max(maximum, card.history[i].value);
        }
        if (maximum <= minimum) { maximum += 1; minimum -= 1; }
        for (int tick = 0; tick < 3; ++tick) {
            const int16_t y = y0 + tick * height / 2;
            // Tick precision follows the card; the top tick also carries the
            // unit so the axis reads without scrolling to the detail row.
            char label[40];
            if (tick == 0 && card.unit[0])
                snprintf(label, sizeof(label), "%.*f%s", std::min<int>(card.precision, 6),
                         maximum - tick * (maximum - minimum) / 2, card.unit);
            else
                snprintf(label, sizeof(label), "%.*f", std::min<int>(card.precision, 6),
                         maximum - tick * (maximum - minimum) / 2);
            canvas.text(rect.x + 5, y - 5, label, palette.muted, 44, 1);
            for (int x = x0; x < x0 + width; x += 9)
                canvas.fillRect(x, y, std::min<int>(5, x0 + width - x), 1, palette.cardBorder);
        }
        const auto& first = card.history[0]; const auto& last = card.history[card.historyCount - 1];
        const HistoryAxis axis = historyAxis(card);
        // Sequences are global across sources, not consecutive within a chart.
        // Use elapsed sample time; incompatible clock domains remain disconnected.
        std::array<uint64_t, 10> intervals{};
        size_t intervalCount = 0;
        for (uint8_t i = 1; i < card.historyCount; ++i) {
            const auto& a = card.history[i - 1]; const auto& b = card.history[i];
            const uint64_t elapsed = historyElapsed(a, b);
            if (elapsed) intervals[intervalCount++] = elapsed;
        }
        std::sort(intervals.begin(), intervals.begin() + intervalCount);
        const uint64_t cadence = intervalCount ? intervals[(intervalCount - 1) / 2] : 0;
        int selected = card.historyCount - 1;
        for (uint8_t i = 0; i < card.historyCount; ++i) if (card.history[i].sequence == card.selectedHistorySequence) selected = i;
        int16_t previousX = 0, previousY = 0;
        for (uint8_t i = 0; i < card.historyCount; ++i) {
            const double fraction = historyFraction(card, i, axis);
            const int16_t x = x0 + fraction * width;
            const int16_t y = y0 + height - (card.history[i].value - minimum) * height / (maximum - minimum);
            if (i) {
                const auto& a = card.history[i - 1]; const auto& b = card.history[i];
                const uint64_t elapsed = historyElapsed(a, b);
                if (elapsed && cadence && elapsed <= cadence * 3U) {
                    canvas.line(previousX, previousY, x, y, palette.accent);
                    if (rect.w >= 280)
                        canvas.line(previousX, previousY + 1, x, y + 1, palette.accent);
                }
            }
            if (i == selected) canvas.circle(x, y, 6, blend565(palette.accent, palette.card, 60), true);
            canvas.circle(x, y, i == selected ? 4 : 2, palette.accent, true);
            if (i == selected) canvas.circle(x, y, 2, palette.card, true);
            previousX = x; previousY = y;
        }
        char start[40], end[40], selectedTime[40], detail[96];
        char firstDate[40], lastDate[40];
        historyTime(first, firstDate, sizeof(firstDate), true); historyTime(last, lastDate, sizeof(lastDate), true);
        const bool acrossDays = axis.epoch && strncmp(firstDate, lastDate, 5) != 0;
        historyTime(first, start, sizeof(start), acrossDays); historyTime(last, end, sizeof(end), acrossDays);
        canvas.text(x0, y0 + height + 6, start, palette.muted, width / 2, 1);
        canvas.text(x0 + width / 2, y0 + height + 6, end, palette.muted, width / 2, 1);
        historyTime(card.history[selected], selectedTime, sizeof(selectedTime), acrossDays);
        snprintf(detail, sizeof(detail), "%s  %.*f%s%s", selectedTime, card.precision, card.history[selected].value, card.unit, card.historyStale ? " · 历史记录" : "");
        canvas.text(rect.x + 10, rect.y + rect.h - 22, detail, palette.text, rect.w - 20, 1);
    }

    void drawMotor(StripeCanvas& canvas, const ScreenPanelCardSnapshot& card, const PixelRect& rect, const Palette& palette) const {
        if (!card.controlRef[0]) {
            const int x = rect.x + 18, y = rect.y + rect.h / 2;
            canvas.text(x, y - 55, "尚未绑定电机", palette.text, rect.w - 36, 2);
            canvas.text(x, y, "请在网页配置 Modbus 电机", palette.muted, rect.w - 36, 1);
            canvas.text(x, y + 30, "再到设备屏幕选择电机并保存", palette.muted, rect.w - 36, 1);
            return;
        }
        const ScreenMotorLayout layout{rect};
        if (!layout.valid()) {
            canvas.text(rect.x + 10, rect.y + 34, "请在网页放大电机卡片", palette.muted, rect.w - 20, 1);
            return;
        }
        char commandStatus[80];
        const char* actionName = !strcmp(card.value, "forward") ? "正转" : !strcmp(card.value, "reverse") ? "反转" :
            !strcmp(card.value, "stop") ? "停止" : !strcmp(card.value, "setSpeed") ? "设速" : "设脉冲";
        if (card.pending) snprintf(commandStatus, sizeof(commandStatus), "正在发送指令");
        else if (card.motorCommandKnown) snprintf(commandStatus, sizeof(commandStatus), "%s%s", actionName,
            card.motorCommandSuccess ? "指令已应答" : "指令失败");
        else snprintf(commandStatus, sizeof(commandStatus), "就绪");
        const bool spacious = rect.w >= 320 && rect.h >= 320;
        const uint16_t statusColor = card.pending ? palette.muted :
            card.motorCommandKnown && !card.motorCommandSuccess ? palette.danger : palette.muted;
        canvas.text(rect.x + (spacious ? 15 : 12), rect.y + 34, commandStatus, statusColor, rect.w - 30,
                    spacious ? 4 : 1);
        const uint8_t precision = std::min<uint8_t>(card.motorPrecision, 6);
        const double speedScale = std::pow(10.0, precision);
        for (int row = 0; row < 2; ++row) {
            const auto parameter = layout.parameter(row);
            const auto first = layout.adjust(row, 0);
            // Preserve all nine hit areas. The readback and staged input live
            // in the left column; neither may be mistaken for a button.
            const int x = parameter.x + (spacious ? 9 : 4);
            const int valueWidth = std::max(12, first.x - x - 4);
            const bool dirty = row ? card.motorPulseDirty : card.motorSpeedDirty;
            const uint16_t tile = blend565(palette.background, palette.card, 172);
            canvas.roundedRect(parameter.x - 2, parameter.y, parameter.w + 4, parameter.h, 11,
                               tile, palette.background == 0 ? palette.cardBorder : tile);
            const int inset = std::max(3, (parameter.h - (spacious ? 82 : 67)) / 2);
            canvas.text(x, parameter.y + inset, row ? "单次脉冲" : "设定速度", palette.muted,
                        valueWidth, spacious ? 4 : 1);
            char value[32];
            if (row) snprintf(value, sizeof(value), "%u", card.motorPulseInput);
            else snprintf(value, sizeof(value), "%.*f", precision, card.motorSpeedInput / speedScale);
            const uint8_t scale = parameter.h >= 54 && static_cast<int>(strlen(value)) * 14 <= valueWidth ? 2 : 1;
            const int valueY = parameter.y + inset + (spacious ? 24 : 18);
            canvas.text(x, valueY, value, dirty ? palette.warning : palette.text, valueWidth, scale);
            if (parameter.h >= 78) {
                char feedback[32];
                if (dirty) snprintf(feedback, sizeof(feedback), "待应用");
                else if (!card.motorKnown) snprintf(feedback, sizeof(feedback), "尚无读回");
                else if (row) snprintf(feedback, sizeof(feedback), "读回 %u", card.motorPulse);
                else snprintf(feedback, sizeof(feedback), "读回 %.*f", precision, card.motorSpeed / speedScale);
                canvas.text(x, valueY + (spacious ? 33 : 27), feedback,
                            dirty ? palette.warning : palette.muted, valueWidth, 1);
            }
            for (int col = 0; col < 3; ++col) {
                const auto button = layout.adjust(row, col);
                const uint16_t color = card.pending ? palette.muted : col == 2 ? palette.accent : palette.text;
                const auto fill = controlPressed(card, button) ? blend565(palette.accent, palette.card, 70) :
                    col == 2 ? blend565(color, palette.card, 28) : palette.card;
                canvas.roundedRect(button.x, button.y, button.w, button.h, 10, fill,
                                   col == 2 ? color : palette.cardBorder);
                const int cx = button.x + button.w / 2, cy = button.y + button.h / 2;
                if (col == 2) {
                    const int h = StripeCanvas::renderedTier(4) == 4 ? 16 : 12;
                    canvas.text(cx - h, cy - h / 2, "应用", color, button.w - 4, 4);
                } else {
                    canvas.fillRect(cx - 7, cy - 1, 14, 2, color);
                    if (col) canvas.fillRect(cx - 1, cy - 7, 2, 14, color);
                }
            }
        }
        for (int col = 0; col < 2; ++col) {
            const auto button = layout.direction(col);
            const uint16_t color = col ? palette.accent : palette.success;
            const bool pressed = controlPressed(card, button);
            canvas.roundedRect(button.x, button.y, button.w, button.h, 12,
                pressed ? color : blend565(color, palette.card, 22), color);
            canvas.text(button.x + (button.w - 48) / 2, button.y + (button.h - 24) / 2, col ? "反转" : "正转",
                        pressed ? textOn565(color) : color, button.w - 12, 2);
        }
        const auto stop = layout.stop();
        const uint16_t stopColor = palette.danger;
        const bool stopPressed = controlPressed(card, stop);
        canvas.roundedRect(stop.x, stop.y, stop.w, stop.h, 12,
            stopPressed ? stopColor : blend565(stopColor, palette.card, 22), stopColor);
        canvas.text(stop.x + (stop.w - 48) / 2, stop.y + (stop.h - 24) / 2, "停止",
                    stopPressed ? textOn565(stopColor) : stopColor, stop.w - 12, 2);
        const char* safety = !strcmp(card.error, "TRAVEL_RANGE_EXCEEDED") ? "已到软件限位，请反向或核对位置" :
            card.motorUiFeedback[0] ? panelMotorErrorText(card.motorUiFeedback) : card.error[0] ? panelMotorErrorText(card.error) :
            card.motorReadError[0] ? panelMotorErrorText(card.motorReadError, true) :
            !card.motorReferenceKnown ? "软限位已配置，参考位置未确认" :
            !card.motorKnown ? "启动前自动读取参数；停止仍可请求" :
            !card.motorPulse ? "启动时自动设置默认点动参数" :
            !card.motorStationaryConfirmed ? "换向时自动先停止，再启动" :
            !card.motorForwardReady && !card.motorReverseReady ? "行程或脉冲读回不满足启动条件" :
            "软限位已启用；无实际位置反馈";
        if (safety[0]) {
            const bool roomy = layout.footerHeight() >= 30;
            canvas.text(rect.x + 14, rect.y + rect.h - (roomy ? 23 : 16), safety,
                        palette.warning, rect.w - 28, roomy ? 4 : 1);
        }
    }

    void drawSlider(StripeCanvas& canvas, const ScreenPanelCardSnapshot& card, const PixelRect& rect, const Palette& palette) const {
        if (card.error[0]) { canvas.text(rect.x + 10, rect.y + 35, panelErrorText(card.error), palette.muted, rect.w - 20, 1); return; }
        char value[16]; snprintf(value, sizeof(value), "%u%%", static_cast<unsigned>(card.numericValue));
        canvas.text(rect.x + rect.w - 60, rect.y + 29, value, palette.text, 50, 1);
        if (card.numericValue == 0 && !strcmp(card.systemActionId, "brightness"))
            canvas.text(rect.x + 12, rect.y + 31, "最低亮度", palette.muted, rect.w - 88, 1);
        const int y = rect.y + rect.h - 26, w = rect.w - 40;
        canvas.roundedRect(rect.x + 20, y - 3, w, 6, 3, palette.cardBorder, palette.cardBorder);
        const int filled = std::max(0, std::min(w, static_cast<int>(card.numericValue * w / 100)));
        if (filled > 0) canvas.roundedRect(rect.x + 20, y - 3, filled, 6, 3, palette.accent, palette.accent);
        for (int i = 0; i < 5; ++i) canvas.circle(rect.x + 20 + i * w / 4, y + 12, 1, palette.muted, true);
        canvas.circle(rect.x + 20 + filled, y, 11, palette.accent, true);
        canvas.circle(rect.x + 20 + filled, y, 5, palette.card, true);
    }

    void drawSleepSelect(StripeCanvas& canvas, const ScreenPanelCardSnapshot& card, const PixelRect& rect, const Palette& palette) const {
        if (card.error[0]) { canvas.text(rect.x + 12, rect.y + 40, panelErrorText(card.error), palette.muted, rect.w - 24, 1); return; }
        char label[32];
        if (card.numericValue > 0 && static_cast<unsigned>(card.numericValue) % 60 == 0)
            snprintf(label, sizeof(label), "%u 分钟", static_cast<unsigned>(card.numericValue) / 60);
        else if (card.numericValue > 0) snprintf(label, sizeof(label), "%u 秒", static_cast<unsigned>(card.numericValue));
        else snprintf(label, sizeof(label), "永不");
        const auto left = screenSelectButton(rect, false), right = screenSelectButton(rect, true);
        for (bool next : {false, true}) {
            const auto b = screenSelectButton(rect, next);
            canvas.roundedRect(b.x, b.y, b.w, b.h, 6,
                controlPressed(card, b) ? blend565(palette.accent, palette.card, 50) : palette.backgroundAlt, palette.cardBorder);
            canvas.text(b.x + (b.w - 12) / 2, b.y + (b.h - 12) / 2, next ? "+" : "-", palette.text, b.w - 4, 1);
        }
        canvas.text(left.x + left.w + 12, left.y + (left.h - 12) / 2, label,
                    palette.text, std::max(1, right.x - left.x - left.w - 24), 1);
    }

    static bool booleanValue(const char* value) {
        return value && (strcasecmp(value, "true") == 0 ||
                         strcasecmp(value, "on") == 0 ||
                         strcmp(value, "1") == 0 ||
                         strcasecmp(value, "open") == 0);
    }

    void drawSwitch(StripeCanvas& canvas, const ScreenPanelCardSnapshot& card,
                    const PixelRect& rect, const Palette& palette) const {
        if (card.error[0]) { canvas.text(rect.x + 12, rect.y + 40, panelErrorText(card.error), palette.muted, rect.w - 24, 1); return; }
        const bool unconfigured = card.kind == ScreenCardKind::CONTROL && !card.controlRef[0];
        const bool on = booleanValue(card.value);
        const int16_t width = std::min<int16_t>(54, rect.w - 18);
        const int16_t height = 26;
        const int16_t x = rect.x + rect.w - width - 10;
        const int16_t y = rect.y + rect.h / 2 - 4;
        const uint16_t track = !unconfigured && card.quality == ScreenValueQuality::GOOD
            ? (on ? palette.success : palette.muted) : palette.cardBorder;
        canvas.roundedRect(x, y, width, height, height / 2, track,
            controlPressed(card, {x, y, width, height}) ? palette.accent : track);
        canvas.circle(on ? x + width - 13 : x + 13, y + 13, 9,
                      unconfigured ? palette.muted : textOn565(track), true);
        const bool spacious = rect.h >= 120 && rect.w >= 180;
        canvas.text(rect.x + (spacious ? 15 : 9), y + (spacious ? 5 : 7),
                    unconfigured ? "待配置" : card.pending ? "执行中" :
                    card.quality == ScreenValueQuality::GOOD ?
                        (on ? "已开启" : "已关闭") : "状态未知",
                    palette.text, std::max<int16_t>(1, x - rect.x - 19), spacious ? 4 : 1);
    }

#if FASTBEE_ENABLE_VOICE_CHAT
    static bool wideVoiceCard(const PixelRect& r) { return r.w >= 180 && r.h >= 148; }

    bool showHandsFree(const PixelRect& r) const {
        return *_wakeWord && r.w >= 320 && r.h >= 230 && r.x >= 0 && r.y >= 0 &&
               r.x + r.w <= _width && r.y + r.h <= contentHeight() &&
               (_voicePhase == VoicePhase::Bound || _voicePhase == VoicePhase::Ready ||
                _voicePhase == VoicePhase::Retry || _voicePhase == VoicePhase::TimedOut ||
                _voicePhase == VoicePhase::Cancelled);
    }

    static PixelRect handsFreeButton(const PixelRect& r) {
        return {static_cast<int16_t>(r.x + r.w - 192), static_cast<int16_t>(r.y + 1), 104, 44};
    }

    static constexpr const char* handsFreePrompt() {
        return "唤醒后自动收音并上传\n相似声音可能误触发\n每轮消耗一次语音额度\n每次提问需重新唤醒";
    }

    bool voiceCanPress() const {
        return _voicePhase == VoicePhase::Bound || _voicePhase == VoicePhase::Ready ||
               _voicePhase == VoicePhase::Retry || _voicePhase == VoicePhase::Starting ||
               _voicePhase == VoicePhase::Recording || _voicePhase == VoicePhase::TimedOut ||
               _voicePhase == VoicePhase::Cancelled;
    }

    bool showVoiceNotice() const {
        // Manual capture can fail even when no wake word has been learned.
        // Never cover a pending choice or a specific worker failure.
        return *_handsFreeNotice && (_voicePhase == VoicePhase::Ready || _voicePhase == VoicePhase::Bound);
    }

    static PixelRect voiceButton(const PixelRect& r) {
        const int16_t height = r.h >= 320 ? 80 : r.h >= 260 ? 60 : 44;
        return {static_cast<int16_t>(r.x + 12), static_cast<int16_t>(r.y + r.h - height - 12),
                static_cast<int16_t>(r.w - 24), height};
    }

    static PixelRect voiceChoiceButton(const PixelRect& r, bool confirm) {
        auto button = voiceButton(r);
        const int width = (button.w - 16) / 2;
        if (confirm) button.x += button.w - width;
        button.w = width;
        return button;
    }

    static PixelRect voiceBody(const PixelRect& r) {
        const int top = r.y + (r.w >= 300 && r.h >= 230 ? 46 : 32) + 6;
        return {static_cast<int16_t>(r.x + 16), static_cast<int16_t>(top),
                static_cast<int16_t>(r.w - 32), static_cast<int16_t>(voiceButton(r).y - top - 6)};
    }

    // A clipped or unrenderable label could identify a different device. Keep cancel available.
    bool voicePromptFits(StripeCanvas& canvas, const PixelRect& r, bool local = false) const {
        if ((!local && (!_voiceTicket || !_voiceAnswer[0])) || r.x < 0 || r.y < 0 ||
            r.x + r.w > _width || r.y + r.h > contentHeight()) return false;
        const auto body = voiceBody(r);
        const bool large = body.w >= 300 && body.h >= 150;
        bool readable = true;
        const char* next = local ? handsFreePrompt() : _voiceAnswer;
        for (int n = body.h / (large ? 31 : 21); n > 0 && *next; --n) {
            if (!canvas.voiceLine(next, body.w, large ? 2 : 4, &readable) || !readable) return false;
            while (*next == ' ' || *next == '\r' || *next == '\n') ++next;
        }
        return !*next;
    }

    void voiceCentered(StripeCanvas& canvas, int cx, int cy, const char* text,
                       int width, uint16_t color, uint8_t scale) const {
        if (!canvas.intersectsRows(cy - 20, cy + 21)) return;
#if FASTBEE_JC_V3_APP
        if (_tablet && scale == 2 && canvas.tabletLabel(cx, cy - 12, text, width, color, true)) return;
#endif
        const char* end = text;
        int used = canvas.voiceLine(end, width, scale);
        if (*end) {
            scale = 1;
            end = text;
            used = canvas.voiceLine(end, width, scale);
        }
        const int height = scale == 2 ? 24 : StripeCanvas::renderedTier(scale) == 4 ? 16 : 12;
        canvas.text(cx - used / 2, cy - height / 2, text, color, width, scale);
    }

    static void drawMicrophone(StripeCanvas& canvas, int cx, int cy, uint16_t ink) {
        constexpr int u = 3;
        canvas.roundedRect(cx - 2*u, cy - 5*u, 4*u + 1, 7*u, 2*u, ink, ink);
        canvas.fillRect(cx - 1, cy + 3*u, 3, 2*u, ink);
        canvas.fillRect(cx - 2*u, cy + 5*u, 4*u + 1, 2, ink);
        for (int side : {-1, 1}) {
            for (int d = 0; d < 2; ++d) {
                canvas.line(cx + side*(3*u + d), cy - u, cx + side*(3*u + d), cy + u, ink);
                canvas.line(cx + side*(3*u + d), cy + u, cx + side*u, cy + 3*u + d, ink);
                canvas.line(cx + side*u, cy + 3*u + d, cx, cy + 3*u + d, ink);
            }
        }
    }

    // Decorative waveform, never presented as a live audio level.
    static void voiceWave(StripeCanvas& canvas, int cx, int cy, uint16_t ink, uint16_t paper) {
        if (!canvas.intersectsRows(cy - 24, cy + 25)) return;
        constexpr int heights[] = {5, 13, 18, 8, 22, 15, 8, 13, 5};
        for (int i = 0; i < 9; ++i) {
            const int h = heights[i];
            const auto color = blend565(ink, paper, 255 - (i < 4 ? 4-i : i-4) * 12);
            canvas.roundedRect(cx + (i - 4)*12 - 4, cy - h, 8, 2*h, 4, color, color);
        }
    }

    void voiceSetup(StripeCanvas& canvas, const PixelRect& r, const Palette& p) const {
        const int cx = r.x + r.w/2, cy = r.y + (r.h + 46)/2;
        if (!_voiceAddress[0]) {
            voiceCentered(canvas, cx, cy - 20, "请先连接无线网络", r.w - 24, p.text, 2);
            voiceCentered(canvas, cx, cy + 22, "联网后会显示绑定地址", r.w - 24, p.muted, 4);
            return;
        }
        voiceCentered(canvas, cx, cy - 98, "用同一网络的手机打开", r.w - 20, p.text, 2);
        const auto back = blend565(p.accent, p.card, 26);
        canvas.roundedRect(r.x + 22, cy - 70, r.w - 44, 54, 12, back, back);
        voiceCentered(canvas, cx, cy - 43, _voiceAddress, r.w - 54, p.accent, 2);
#if FASTBEE_JC_V3_APP
        if (_voicePhase == VoicePhase::Disabled) {
            voiceCentered(canvas, cx, cy + 20, "在功能配置中开启音频和 AI 语音助手", r.w - 20, p.text, 2);
            voiceCentered(canvas, cx, cy + 62, "保存后在 MCP 配置中绑定语音", r.w - 20, p.text, 2);
            voiceCentered(canvas, cx, cy + 106, "按住说话，松开上传，移出取消", r.w - 20, p.muted, 4);
            return;
        }
#endif
        voiceCentered(canvas, cx, cy + 20, "设备配置 / MCP配置", r.w - 20, p.text, 2);
        voiceCentered(canvas, cx, cy + 62, "选择「绑定独立语音」", r.w - 20, p.text, 2);
        voiceCentered(canvas, cx, cy + 106, "绑定一次，以后直接按住说话", r.w - 20, p.muted, 4);
    }

    size_t voicePageEnd(StripeCanvas& canvas, const PixelRect& r) const {
        const bool large = r.w >= 300 && r.h >= 150 && strlen(_voiceAnswer) <= 255;
        const char* next = _voiceAnswer;
        for (int n = r.h / (large ? 31 : 21); n > 0 && *next; --n) {
            canvas.voiceLine(next, r.w, large ? 2 : 4);
            while (*next == ' ' || *next == '\r' || *next == '\n') ++next;
        }
        return _voiceOffset + (next - _voiceAnswer);
    }

    void drawVoiceAnswer(StripeCanvas& canvas, const PixelRect& r, const Palette& p,
                         bool local = false) const {
        // Keep the original confirmation measurement and size. Longer replies
        // use the native 16px font to fit more complete sentences.
        const bool center = local || _voicePhase == VoicePhase::Confirm;
        const char* answer = local ? handsFreePrompt() : _voiceAnswer;
        const bool large = r.w >= 300 && r.h >= 150 && (center || strlen(answer) <= 255);
        const int step = large ? 31 : 21;
        const int lines = r.h / step;
        const uint8_t scale = large ? 2 : 4;
        const char* next = answer;
        int visible = lines;
        if (center) {
            visible = 0;
            while (*next && visible < lines) {
                canvas.voiceLine(next, r.w, scale);
                while (*next == ' ' || *next == '\r' || *next == '\n') ++next;
                ++visible;
            }
            next = answer;
        }
        const int top = r.y + (r.h - visible * step) / 2;
        for (int i = 0; *next && i < lines; ++i) {
            const int y = top + i * step;
            const char* start = next;
            const int used = canvas.voiceLine(next, r.w, scale);
            // FontPosTop uses the reference ascent, not the actual glyph's
            // bounding box. GB2312 strokes can start above y, also at X2.
            // Leave the final pixel clip to U8g2 on both neighbouring stripes.
            if (canvas.intersectsRows(y - 6, y + step + 6)) {
                if (i + 1 == lines && *next) {
                    canvas.text(r.x, y, start, p.text, r.w, scale);
                    break;
                }
                char line[sizeof(_voiceAnswer)];
                memcpy(line, start, next - start);
                line[next - start] = 0;
                const int offset = center ? (r.w - used) / 2 : 0;
                canvas.text(r.x + offset, y, line, p.text, r.w - offset, scale);
            }
            while (*next == ' ' || *next == '\r' || *next == '\n') ++next;
        }
    }

    void drawVoice(StripeCanvas& canvas, const ScreenPanelCardSnapshot& card,
                   const PixelRect& r, const Palette& p) const {
        const auto button = voiceButton(r);
        const bool ready = _voicePhase == VoicePhase::Ready;
        const bool recording = _voicePhase == VoicePhase::Recording || handsFreeActive();
        const bool pressed = controlPressed(card, button);
        const char* state = "未启用";
        const char* hint = "请开启音频与语音助手";
        const char* action = "语音未启用";
        switch (_voicePhase) {
            case VoicePhase::Disabled: break;
#if FASTBEE_JC_V3_APP
            case VoicePhase::CameraBusy:
                state = "已暂停"; hint = "请先停止相机"; action = "收音已暂停"; break;
            case VoicePhase::Stopped:
                state = "已停止"; hint = "录音可能已上传"; action = "已停止等待"; break;
#endif
            case VoicePhase::Unpaired:
                state = "待绑定"; hint = "请在 MCP 配置中绑定"; action = "等待绑定"; break;
            case VoicePhase::Pair:
                state = "待确认"; hint = "请在设备管理页确认"; action = "等待确认"; break;
            case VoicePhase::Opening:
                state = "连接中"; hint = "正在验证语音授权"; action = "请稍候"; break;
            case VoicePhase::Ready:
                state = _voiceTextOnly ? "仅文字" : *_voiceAnswer ? "可追问" : "已就绪";
                if (!strcmp(_voiceAnswer, "正在处理")) state = "执行中";
                hint = "松开上传，移出取消";
                action = *_voiceAnswer ? "按住说话，松开上传" : "按住说话"; break;
            case VoicePhase::Starting:
                state = "准备中"; hint = "看到录音中再说话"; action = "保持按住"; break;
            case VoicePhase::Recording:
                state = "录音中"; hint = "移出按钮可取消"; action = "松开上传"; break;
            case VoicePhase::Listening:
                state = "请说话"; hint = "说完停顿，自动发送";
                action = "轻触取消"; break;
            case VoicePhase::HandsFreeRecording:
                state = "录音中"; hint = "说完停顿，自动发送"; action = "轻触取消"; break;
            case VoicePhase::Sending:
#if FASTBEE_JC_V3_APP
                state = "处理中"; hint = "正在等待回答"; action = "轻触停止等待"; break;
#else
                state = "处理中"; hint = "识别、思考与生成语音"; action = "请稍候"; break;
#endif
            case VoicePhase::Speaking:
                state = "播报中"; hint = "正在播放回答"; action = "轻触停止播报"; break;
            case VoicePhase::Closing:
                state = "结束中"; hint = "正在结束会话"; action = "请稍候"; break;
            case VoicePhase::Muted:
                state = "已静音"; hint = "请开启音量"; action = "当前静音"; break;
            case VoicePhase::Failed:
                state = "连接失败"; hint = "请检查网络并重新授权"; action = "等待授权"; break;
            case VoicePhase::Bound:
                state = _wakeWord[0] ? "待唤醒" : "已绑定"; hint = "松开上传，移出取消"; action = "按住说话"; break;
            case VoicePhase::Offline:
                state = "未就绪"; hint = "等待联网和校时"; action = "请稍候"; break;
            case VoicePhase::Retry:
                state = "未完成"; hint = *_voiceAnswer ? _voiceAnswer : "请稍后重试"; action = "按住重试"; break;
            case VoicePhase::TimedOut:
                state = "已超时"; hint = "未发送，请在五秒内松开"; action = "按住重试"; break;
            case VoicePhase::Cancelled:
                state = "已取消"; hint = "录音未发送"; action = "按住说话"; break;
            case VoicePhase::Confirm:
                state = "待确认"; hint = "请取消并重试"; break;
        }
        const bool canPress = voiceCanPress();
        const bool toggle = showHandsFree(r);
        const bool local = toggle && _handsFreeConfirm;
        if (toggle && _handsFreeEnabled && (ready || _voicePhase == VoicePhase::Bound))
            action = "也可按住说话";
        const bool confirming = local || _voicePhase == VoicePhase::Confirm;
        if (local) state = "待确认";
        const uint16_t accent = recording ? p.danger : (confirming || _voicePhase == VoicePhase::Failed) ? p.warning : p.accent;
        const int cx = r.x + r.w/2;
        const bool roomy = r.w >= 300 && r.h >= 230;
        const int header = roomy ? 46 : 32;
        if (canvas.intersectsRows(r.y, r.y + header + 1)) {
#if FASTBEE_JC_V3_APP
            const bool expanded = _tablet && roomy && r.w >= 480 && !toggle && !confirming;
#else
            constexpr bool expanded = false;
#endif
            const int badge = r.x + r.w - (expanded ? 154 : 80), cy = r.y + header/2;
            const char* title = local ? "开启免提？" : card.title[0] ? card.title : "AI 语音";
            const bool timed = !local && confirming && roomy && _voiceSeconds;
            if (roomy) drawSymbol(canvas, Symbol::Voice, r.x + 23, cy, p.accent);
            const int titleX = r.x + (roomy ? 40 : 12);
            const int titleRight = toggle && !local ? handsFreeButton(r).x : badge - (timed ? 68 : 0);
#if FASTBEE_JC_V3_APP
            if (expanded) tabletLeft(canvas, titleX, cy - 12, title, titleRight - titleX - 6, p.text);
            else
#endif
                canvas.text(titleX, cy - (roomy ? 8 : 6), title, p.text,
                            titleRight - titleX - 6, roomy ? 4 : 1);
            if (toggle && !local) {
                const auto area = handsFreeButton(r);
                const auto color = _handsFreeEnabled ? p.success : p.accent;
                const auto fill = blend565(color, p.card, controlPressed(card, area) ? 65 : 26);
                // Inset the fill without reducing the 44 px touch target.
                canvas.roundedRect(area.x, area.y + 6, area.w, area.h - 12, 12, fill, p.background == 0 ? color : fill);
                voiceCentered(canvas, area.x + area.w/2, cy, _handsFreeEnabled ? "关闭免提" : "开启免提",
                              area.w - 6, color, 4);
            }
            if (timed) {
                char countdown[16];
                snprintf(countdown, sizeof(countdown), "%u 秒", unsigned(_voiceSeconds));
                voiceCentered(canvas, badge - 35, cy, countdown, 62, p.text, 4);
            }
            const int half = expanded ? 18 : 10;
            canvas.roundedRect(badge, cy - half, expanded ? 140 : 70, half * 2 + 1, half,
                               blend565(accent, p.card, 24), p.card);
            canvas.circle(badge + (expanded ? 17 : 10), cy, expanded ? 5 : 3,
                          ready || _voicePhase == VoicePhase::Bound ? p.success : accent, true);
#if FASTBEE_JC_V3_APP
            if (expanded) tabletText(canvas, badge + 79, cy - 12, state, 110, p.text);
            else
#endif
                voiceCentered(canvas, badge + 41, cy, state, 52, p.text, 1);
        }
        if (r.w >= 300 && r.h >= 310 && needsVoiceAddress()) {
            voiceSetup(canvas, r, p);
            return;
        }
        const auto body = voiceBody(r);
        const int top = body.y;
        const int space = body.h;
        const bool large = r.w >= 300 && space >= 150;
        if (canvas.intersectsRows(top - 6, top + space + 6)) {
            if (local) {
                drawVoiceAnswer(canvas, body, p, true);
            } else if (showVoiceNotice()) {
                voiceCentered(canvas, cx, top + space/2, _handsFreeNotice, body.w, p.warning, 2);
            } else if (*_voiceAnswer && (ready || confirming || _voicePhase == VoicePhase::Speaking ||
                                  _voicePhase == VoicePhase::Listening)) {
                drawVoiceAnswer(canvas, body, p);
            } else if (recording) {
                char countdown[32];
                snprintf(countdown, sizeof(countdown), "还剩 %d 秒", _voiceSeconds);
                const int cy = top + space/2;
                voiceCentered(canvas, cx, cy - (large ? 50 : 0), countdown, r.w - 20, p.text, roomy ? 2 : 1);
                if (large) {
                    for (int i = 0; i < 5; ++i) {
                        const auto color = i < _voiceSeconds ? accent : p.cardBorder;
                        canvas.roundedRect(cx - 122 + i*50, cy - 5, 44, 10, 5, color, color);
                    }
                    voiceCentered(canvas, cx, cy + 50, hint, r.w - 20, p.text, 2);
                }
            }
#if FASTBEE_JC_V3_APP
            else if (_tablet && (ready || _voicePhase == VoicePhase::Bound) &&
                     !*_voiceAnswer && body.w >= 360 && body.h >= 250) {
                drawTabletVoiceIdle(canvas, body, p);
            }
#endif
            else {
                const int cy = top + space / 2;
                const bool learned = toggle && (ready || _voicePhase == VoicePhase::Bound);
                if (learned && _handsFreeEnabled) hint = "听到「我在」后提问";
                const bool idle = large && (ready || _voicePhase == VoicePhase::Bound);
                if (large) voiceWave(canvas, cx, cy - (idle ? 34 : 22), accent, p.card);
                if (idle) {
                    voiceCentered(canvas, cx, cy + 12, learned ? _wakeWord : "在触屏说话", body.w, p.text, 2);
                    if (learned && !_handsFreeEnabled) hint = "开启免提后，听到「我在」即可提问";
                } else if (learned && _handsFreeEnabled) {
                    hint = _wakeWord;
                }
                voiceCentered(canvas, cx, cy + (idle ? 48 : large ? 32 : 0), hint,
                              body.w, idle ? p.muted : p.text, idle ? 4 : roomy ? 2 : 1);
            }
        }
        if (!canvas.intersectsRows(button.y, button.y + button.h)) return;
        if (confirming) {
            const bool allowed = voicePromptFits(canvas, r, local);
            for (bool confirm : {false, true}) {
                const auto area = voiceChoiceButton(r, confirm);
                const bool enabled = confirm ? allowed : local || _voiceTicket != 0;
                const auto color = confirm && allowed ? p.warning : p.cardBorder;
                const auto fill = enabled && controlPressed(card, area) ? blend565(color, p.text, 50) : color;
                canvas.roundedRect(area.x, area.y, area.w, area.h, 10, fill, fill);
                voiceCentered(canvas, area.x + area.w / 2, area.y + area.h / 2,
                              !confirm ? "取消" : !allowed ? "不可确认" : local ? "按住2秒开启" : "确认",
                              area.w - 8, enabled ? textOn565(fill) : p.muted, roomy ? 2 : 4);
            }
            return;
        }
        if (ready && _voiceTextOnly && large) action = "仅文字，按住继续提问";
        if (ready && *_voiceAnswer && large) {
            if (voicePageEnd(canvas, body) < _voiceTotal) action = "点正文翻页，按住说话";
            else if (_voiceOffset) action = "点正文回首页，按住说话";
        }
#if FASTBEE_JC_V3_APP
        if (_tablet && canPress && (ready || _voicePhase == VoicePhase::Bound) &&
            button.w >= 360 && button.h >= 60) {
            drawTabletVoiceButton(canvas, button, p, action, pressed);
            return;
        }
#endif
        const auto fill = (canPress || handsFreeActive() || voiceCanStop()) ? (pressed ? blend565(accent, p.text, 50) : accent) :
                                    blend565(p.muted, p.card, 32);
        canvas.roundedRect(button.x, button.y, button.w, button.h, button.h/2, fill, fill);
        const bool icon = large && canPress && strlen(action) <= 15;
        const auto ink = canPress || handsFreeActive() || voiceCanStop() ? textOn565(fill) : p.text;
        if (icon) drawMicrophone(canvas, cx - 66, button.y + button.h/2, ink);
        voiceCentered(canvas, cx + (icon ? 18 : 0), button.y + button.h/2, action,
                      button.w - (icon ? 60 : 14), ink, roomy ? 2 : 4);
    }
#endif

    void drawAction(StripeCanvas& canvas, const ScreenPanelCardSnapshot& card,
                    const PixelRect& rect, const Palette& palette) const {
        if (card.error[0] && !card.interactive) { canvas.text(rect.x + 12, rect.y + 40, panelErrorText(card.error), palette.muted, rect.w - 24, 1); return; }
        const bool unconfigured = card.kind == ScreenCardKind::CONTROL && !card.controlRef[0];
        const int16_t buttonX = rect.x + 10;
        const int16_t buttonY = rect.y + std::max<int16_t>(34, rect.h / 2 - 1);
        const int16_t buttonW = rect.w - 20;
        const int16_t buttonH = std::min<int16_t>(44, rect.h - (buttonY - rect.y) - 6);
        const bool pressed = controlPressed(card, {buttonX, buttonY, buttonW, buttonH});
        const bool spacious = rect.w >= 180 && rect.h >= 120;
        const bool local = card.kind == ScreenCardKind::SYSTEM && !strcmp(card.systemActionId, "local-audio");
        const bool filled = !unconfigured && !card.pending && (pressed || (local && spacious));
        const auto fill = unconfigured || card.pending ? palette.cardBorder :
            filled ? local && pressed ? blend565(palette.accent, palette.text, 55) : palette.accent :
            blend565(palette.accent, palette.card, 20);
        canvas.roundedRect(buttonX, buttonY, buttonW, buttonH, spacious ? 14 : 5, fill,
                           unconfigured ? palette.cardBorder : palette.accent);
        const char* label = unconfigured ? "待配置" : card.pending ? "执行中" :
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && (FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY)
            card.kind == ScreenCardKind::CONTROL && !strcmp(card.controlRef, "robot.hold") ? "松开即停" :
#endif
            card.kind != ScreenCardKind::SYSTEM ? "执行一次" :
            !strcmp(card.systemActionId, "sleep") ? "轻触息屏 / 触摸唤醒" :
#if FASTBEE_ENABLE_VOICE_CHAT
            !strcmp(card.systemActionId, "voice-chat") && showVoiceNotice() ? _handsFreeNotice :
#endif
            local || !strcmp(card.systemActionId, "voice-chat") ? card.value : card.title;
        const int width = std::max<int>(1, buttonW - 16);
        const char* end = label;
        const auto tier = spacious ? 4 : 1;
        const int used = canvas.lineWidth(end, width, tier);
        const int height = StripeCanvas::renderedTier(tier) == 4 ? 16 : 12;
        canvas.text(buttonX + (buttonW - used) / 2, buttonY + (buttonH - height) / 2,
                    label, unconfigured || card.pending ? palette.muted :
                        filled ? textOn565(fill) : palette.accent, width, tier);
    }

    void drawNumberControl(StripeCanvas& canvas,
                           const ScreenPanelCardSnapshot& card,
                           const PixelRect& rect,
                           const Palette& palette) const {
        const bool unconfigured = !card.controlRef[0];
        const int16_t stepTop = rect.y + 31;
        const int16_t buttonSize = 44;
        const int16_t minusX = rect.x + 10;
        const int16_t plusX = rect.x + rect.w - 10 - buttonSize;
        const uint16_t buttonColor = unconfigured ? palette.cardBorder : palette.backgroundAlt;
        canvas.roundedRect(minusX, stepTop, buttonSize, buttonSize, 5,
                           controlPressed(card, {minusX, stepTop, buttonSize, buttonSize}) ? palette.accent : buttonColor, palette.cardBorder);
        canvas.roundedRect(plusX, stepTop, buttonSize, buttonSize, 5,
                           controlPressed(card, {plusX, stepTop, buttonSize, buttonSize}) ? palette.accent : buttonColor, palette.cardBorder);
        canvas.text(minusX + (buttonSize - 12) / 2, stepTop + (buttonSize - 12) / 2,
                    "-", palette.text, buttonSize - 12, 1);
        canvas.text(plusX + (buttonSize - 12) / 2, stepTop + (buttonSize - 12) / 2,
                    "+", palette.text, buttonSize - 12, 1);
        char numeric[40];
        snprintf(numeric, sizeof(numeric), "%.*f", card.precision,
                 static_cast<double>(card.numericValue));
        String valueText(numeric);
        if (card.unit[0]) valueText += String(" ") + card.unit;
        canvas.text(minusX + buttonSize + 6, stepTop + 11,
                    valueText.c_str(), palette.text,
                    std::max<int16_t>(1, plusX - minusX - buttonSize - 12), 1);
        const int16_t executeY = rect.y + rect.h - 38;
        const int16_t executeW = rect.w - 20;
        canvas.roundedRect(rect.x + 10, executeY, executeW, 29, 5,
                           unconfigured || card.pending ? palette.cardBorder :
                               controlPressed(card, {static_cast<int16_t>(rect.x + 10), executeY, executeW, 29}) ? blend565(palette.accent, palette.text, 65) : palette.accent,
                           unconfigured ? palette.cardBorder : palette.accent);
        canvas.text(rect.x + 18, executeY + 8,
                    unconfigured ? "待配置" : card.pending ? "执行中" : "执行",
                    unconfigured ? palette.muted : palette.text,
                    executeW - 16, 1);
    }

    struct AppIcon {
        const char* id;
        uint16_t color;
    };

    // Same closed set as the designer. Unrecognised icons retain the old
    // navigation button. Never enlarge the hit area of an output control.
    static const AppIcon* appIcon(const char* id) {
        static constexpr AppIcon icons[] = {
            {"app-home", rgb565(19, 126, 214)}, {"app-line", rgb565(0, 142, 133)},
            {"app-control", rgb565(115, 85, 202)}, {"app-settings", rgb565(70, 98, 128)},
            {"app-brightness", rgb565(214, 106, 34)}, {"app-clock", rgb565(189, 70, 110)},
            {"app-local-audio", rgb565(8, 123, 158)}
        };
        for (const auto& icon : icons) if (!strcmp(id, icon.id)) return &icon;
        return nullptr;
    }

    void drawApp(StripeCanvas& canvas, const ScreenPanelCardSnapshot& card,
                 const PixelRect& rect, const Palette& palette, const AppIcon& icon) const {
        if (!canvas.intersectsRows(rect.y, rect.y + rect.h)) return;
        const uint8_t tier = rect.h >= 120 && rect.w >= 140 ? 2 : rect.h >= 66 ? 4 : 1;
        const int label = tier == 2 ? 24 : StripeCanvas::renderedTier(tier) == 4 ? 16 : 12;
        const int gap = rect.h < 80 ? 4 : 10;
        int side = std::min({96, rect.w - 4, rect.h - label - gap - 2, std::min(rect.w, rect.h) * 2 / 3});
        const int cx = rect.x + rect.w / 2;
        int y = rect.y + (rect.h - side - gap - label) / 2;
        if (rect.h < label || rect.w < 8) return;
        const int textY = side >= 16 ? y + side + gap : rect.y + (rect.h - label) / 2;
        // U8g2 glyph bearings can extend beyond the nominal line height.
        if (canvas.intersectsRows(textY - 4, textY + label + 4)) {
            const char* title = card.title[0] ? card.title : "页面";
            const char* end = title;
            const int width = canvas.lineWidth(end, rect.w - 4, tier);
            const auto ink = card.palette.mask & ScreenPanelPalette::TEXT ? card.palette.text : palette.text;
            if (inkLuma(ink) > 155 && palette.background != 0)
                canvas.text(cx - width / 2, textY + 1, title, rgb565(6, 20, 32), rect.w - 4, tier);
            canvas.text(cx - width / 2, textY, title, ink, rect.w - 4, tier);
        }
        if (side < 16 || !canvas.intersectsRows(y, y + side)) return;
        uint16_t fill = card.palette.mask & ScreenPanelPalette::ACCENT ? card.palette.accent : icon.color;
        const uint16_t ink = textOn565(fill);
        if (controlPressed(card, rect)) fill = blend565(0, fill, 70);
#if FASTBEE_SCREEN_LVGL
        const int inset = std::min<int>(_desktop.inset(), (side - 16) / 2);
        side -= 2 * inset;
        y += inset;
        if (!_desktop.tile(cx - side / 2, y - canvas.stripeY(), side, fill))
#endif
        {
            canvas.roundedRect(cx - side / 2, y, side, side, side / 4, fill, blend565(0xffff, fill, 65));
        }

        // All coordinates are relative to a 24-unit tile. Clip the work to
        // the current stripe, with no icon bitmap or full-screen allocation.
        const int cy = y + side / 2;
        const auto px = [side](int n) { return n * side / 24; };
        const int pen = std::max(1, side / 46);
        auto stroke = [&](int x0, int y0, int x1, int y1) {
            const int x = cx + px(x0), top = cy + px(y0);
            const int dx = px(x1) - px(x0), dy = px(y1) - px(y0);
            const int steps = std::max({1, std::abs(dx), std::abs(dy)});
            for (int i = 0; i <= steps; ++i)
                canvas.circle(x + dx * i / steps, top + dy * i / steps, pen, ink, true);
        };
        auto ring = [&](int x, int yOffset, int radius) {
            canvas.circle(cx + px(x), cy + px(yOffset), px(radius) + pen, ink, true);
            canvas.circle(cx + px(x), cy + px(yOffset), std::max(1, px(radius) - pen), fill, true);
        };
        if (!strcmp(icon.id, "app-home")) {
            stroke(-7, -1, 0, -7); stroke(0, -7, 7, -1);
            stroke(-5, -2, -5, 6); stroke(5, -2, 5, 6);
            stroke(-5, 6, 5, 6); stroke(0, 6, 0, 1);
        } else if (!strcmp(icon.id, "app-line")) {
            stroke(-7, -6, -7, 6); stroke(-7, 6, 7, 6);
            stroke(-4, 2, -1, -2); stroke(-1, -2, 2, 0); stroke(2, 0, 7, -6);
        } else if (!strcmp(icon.id, "app-control")) {
            canvas.roundedRect(cx - px(8), cy - px(5), px(16), px(10), px(5), ink, ink);
            canvas.circle(cx - px(3), cy, px(3), fill, true);
        } else if (!strcmp(icon.id, "app-settings")) {
            for (int i : {-1, 1}) {
                stroke(-7, 4*i, 7, 4*i);
                ring(-3*i, 4*i, 2);
            }
        } else if (!strcmp(icon.id, "app-brightness")) {
            ring(0, 0, 3);
            for (int i : {-1, 1}) {
                stroke(0, 6*i, 0, 8*i); stroke(6*i, 0, 8*i, 0);
                stroke(4*i, 4, 5*i, 5); stroke(4*i, -4, 5*i, -5);
            }
        } else if (!strcmp(icon.id, "app-clock")) {
            ring(0, 0, 7);
            stroke(0, -4, 0, 0); stroke(0, 0, 3, 2);
        } else {
            for (int i = -2; i <= 2; ++i) {
                const int h = 7 - std::abs(i) * 3;
                stroke(i*3, -h, i*3, h);
            }
        }
    }

    static PixelRect navigationButton(const PixelRect& bounds) {
        const int top = std::max(34, static_cast<int>(bounds.h) - 50);
        return {static_cast<int16_t>(bounds.x + 10), static_cast<int16_t>(bounds.y + top),
                static_cast<int16_t>(bounds.w - 20), static_cast<int16_t>(std::max(0, std::min(40, bounds.h - top - 6)))};
    }

    void drawNavigation(StripeCanvas& canvas, const ScreenPanelCardSnapshot& card,
                        const PixelRect& rect, const Palette& palette) const {
        const auto button = navigationButton(rect);
        canvas.roundedRect(button.x, button.y, button.w, button.h, 4,
            controlPressed(card, button) ? blend565(palette.accent, palette.card, 50) : blend565(palette.accent, palette.card, 20), palette.accent);
        const int16_t cx = button.x + button.w - 18;
        const int16_t cy = button.y + button.h / 2;
        canvas.line(cx - 5, cy - 7, cx + 3, cy, palette.accent);
        canvas.line(cx + 3, cy, cx - 5, cy + 7, palette.accent);
        canvas.text(button.x + 9, button.y + (button.h - 12) / 2,
                    card.value[0] ? card.value : "打开页面",
                    palette.text, button.w - 42, 1);
    }

    void drawClock(StripeCanvas& canvas, const PixelRect& rect,
                   const Palette& palette) const {
        time_t now = time(nullptr);
        struct tm timeInfo {};
        if (now < 1609459200 || !localtime_r(&now, &timeInfo)) {
            canvas.text(rect.x + 9, rect.y + rect.h / 2,
                        "时间未同步", palette.warning, rect.w - 18, 1);
            return;
        }
        char clockText[8];
        char dateText[16];
        strftime(clockText, sizeof(clockText), "%H:%M", &timeInfo);
        strftime(dateText, sizeof(dateText), "%Y-%m-%d", &timeInfo);
        if (rect.w >= 168 && rect.h >= 224) {
            const int x = rect.x + rect.w / 2, y = rect.y + rect.h / 3;
            const int radius = std::min<int>(44, rect.h / 6);
            canvas.circle(x, y, radius, blend565(palette.accent, palette.card, 25), true);
            for (int i = 0; i < 12; ++i) {
                const float angle = i * 0.523599f;
                canvas.circle(x + sinf(angle) * (radius - 6), y - cosf(angle) * (radius - 6),
                              i % 3 ? 1 : 2, palette.muted, true);
            }
            auto hand = [&](float angle, int length, uint16_t color) {
                const int dx = sinf(angle) * length, dy = -cosf(angle) * length;
                canvas.line(x, y, x + dx, y + dy, color);
                canvas.line(x + 1, y, x + 1 + dx, y + dy, color);
            };
            hand((timeInfo.tm_hour % 12 + timeInfo.tm_min / 60.0f) * 0.523599f, radius / 2, palette.text);
            hand(timeInfo.tm_min * 0.10472f, radius - 11, palette.accent);
            canvas.circle(x, y, 3, palette.accent, true);
            const char* end = clockText;
            const int clockWidth = canvas.lineWidth(end, rect.w - 16, 3);
            canvas.text(x - clockWidth / 2, rect.y + rect.h * 3 / 5 - 8, clockText, palette.text, rect.w - 16, 3);
            end = dateText;
            const int dateWidth = canvas.lineWidth(end, rect.w - 16, 4);
            canvas.text(x - dateWidth / 2, rect.y + rect.h * 4 / 5, dateText, palette.muted, rect.w - 16, 4);
            return;
        }
        const bool spacious = rect.w >= 144 && rect.h >= 120;
        const int left = spacious ? 15 : 9;
        const int width = std::max<int>(1, rect.w - left * 2);
        canvas.text(rect.x + left, rect.y + (spacious ? rect.h/2 - 16 : rect.h >= 80 ? 34 : 28),
                    clockText, palette.text, width, spacious ? 3 : 2);
        canvas.text(rect.x + left, rect.y + rect.h - (spacious ? 29 : 20), dateText,
                    palette.muted, width, spacious ? 4 : 1);
    }

    void drawWeatherIcon(StripeCanvas& canvas, const char* condition,
                         int16_t x, int16_t y, uint16_t color,
                         const Palette& palette) const {
        String normalized(condition ? condition : "");
        normalized.toLowerCase();
        const bool rain = normalized.indexOf("rain") >= 0 ||
                          normalized.indexOf("雨") >= 0;
        const bool snow = normalized.indexOf("snow") >= 0 ||
                          normalized.indexOf("雪") >= 0;
        const bool cloud = normalized.indexOf("cloud") >= 0 ||
                           normalized.indexOf("overcast") >= 0 ||
                           normalized.indexOf("云") >= 0 ||
                           normalized.indexOf("阴") >= 0;
        const bool sun = normalized.indexOf("sun") >= 0 ||
                          normalized.indexOf("clear") >= 0 ||
                          normalized.indexOf("晴") >= 0;
        const bool night = normalized == "clear-night" ||
                           normalized.indexOf("night") >= 0;
        const bool thunder = normalized.indexOf("thunder") >= 0;
        const bool fog = normalized.indexOf("fog") >= 0 ||
                         normalized.indexOf("雾") >= 0;
        const bool wind = normalized.indexOf("wind") >= 0;
        const bool cold = normalized.indexOf("cold") >= 0;
        const bool hot = normalized.indexOf("hot") >= 0;
        if (night) {
            canvas.circle(x, y, 12, palette.muted, true);
            canvas.circle(x + 6, y - 4, 10, palette.card, true);
            return;
        }
        if (fog || wind) {
            for (int16_t offset = -8; offset <= 8; offset += 8) {
                canvas.line(x - 17 + (wind ? abs(offset) / 2 : 0), y + offset,
                            x + 17, y + offset, color);
            }
            return;
        }
        if (cold) {
            canvas.line(x - 11, y, x + 11, y, palette.text);
            canvas.line(x, y - 11, x, y + 11, palette.text);
            canvas.line(x - 8, y - 8, x + 8, y + 8, palette.text);
            canvas.line(x - 8, y + 8, x + 8, y - 8, palette.text);
            return;
        }
        if ((sun || hot) && !cloud && !rain && !snow) {
            canvas.circle(x, y, 10, palette.warning, true);
            for (int i = 0; i < 8; ++i) {
                const float angle = static_cast<float>(i) * 0.785398f;
                canvas.line(x + static_cast<int16_t>(cosf(angle) * 14),
                            y + static_cast<int16_t>(sinf(angle) * 14),
                            x + static_cast<int16_t>(cosf(angle) * 19),
                            y + static_cast<int16_t>(sinf(angle) * 19),
                            palette.warning);
            }
            return;
        }
        if (cloud || rain || snow || thunder) {
            canvas.circle(x - 11, y + 1, 9, color, true);
            canvas.circle(x + 1, y - 4, 13, color, true);
            canvas.circle(x + 12, y + 2, 8, color, true);
            canvas.fillRect(x - 11, y + 1, 23, 9, color);
            if (thunder) {
                canvas.line(x + 2, y + 12, x - 4, y + 20, palette.warning);
                canvas.line(x - 4, y + 20, x + 2, y + 19, palette.warning);
                canvas.line(x + 2, y + 19, x - 3, y + 27, palette.warning);
            } else if (rain) {
                for (int16_t dx = -10; dx <= 10; dx += 10) {
                    canvas.line(x + dx, y + 14, x + dx - 3, y + 21,
                                palette.accent);
                }
            } else if (snow) {
                for (int16_t dx = -10; dx <= 10; dx += 10) {
                    canvas.line(x + dx - 3, y + 18, x + dx + 3, y + 18,
                                palette.text);
                    canvas.line(x + dx, y + 15, x + dx, y + 21,
                                palette.text);
                }
            }
            return;
        }
        canvas.circle(x, y, 15, color, false);
        canvas.text(x - 4, y - 5, "?", color, 10, 1);
    }

    void drawWeather(StripeCanvas& canvas, const ScreenPanelCardSnapshot& card,
                     const PixelRect& rect, const Palette& palette) const {
        if (rect.w < 52 || rect.h < 48) return;
        const bool unconfigured = !card.sourceRef[0] || !strcmp(card.error, "binding_unconfigured");
        const char* reason = card.weatherReason[0] ? card.weatherReason : card.error[0] ? "unknown" : "none";
        const bool current = !unconfigured && card.quality == ScreenValueQuality::GOOD &&
            card.hasWeatherTemperature && std::isfinite(card.weatherTemperature) && !card.error[0] &&
            !strcmp(reason, "none");
        const int x = rect.x + rect.w / 2, width = rect.w - 16;
        auto center = [&](const char* text, int y, uint16_t color, uint8_t tier) {
            const char* end = text;
            int used = canvas.lineWidth(end, width, tier);
            if (*end && tier != 1) {
                tier = 1; end = text;
                used = canvas.lineWidth(end, width, tier);
            }
            canvas.text(x - used / 2, rect.y + y, text, color, width, tier);
        };
        if (!current) {
            const char* status = unconfigured ? "待配置" :
                weatherStatusText(reason, false, card.quality == ScreenValueQuality::STALE);
            center(status, std::max<int>(27, rect.h / 2 - 8), palette.muted, rect.h >= 72 ? 4 : 1);
            if (unconfigured && rect.h >= 104)
                center("请在设备屏幕绑定天气", rect.h - 27, palette.muted, 1);
            return;
        }
        char temperature[20];
        snprintf(temperature, sizeof(temperature), "%.1f °C", static_cast<double>(card.weatherTemperature));
        if (rect.w >= 168 && rect.h >= 224) {
            const int y = rect.y + rect.h / 3;
            canvas.circle(x, y, 40, blend565(palette.accent, palette.card, 25), true);
            drawWeatherIcon(canvas, card.weatherCondition, x, y, palette.accent, palette);
            center(temperature, rect.h * 3 / 5 - 8, palette.text, 3);
            char detail[96];
            snprintf(detail, sizeof(detail), "%s%s%s", card.weatherCity,
                     card.weatherCity[0] && card.weatherDescription[0] ? "  " : "", card.weatherDescription);
            center(detail, rect.h * 4 / 5, palette.muted, 4);
        } else {
            const bool icon = rect.w >= 176 && rect.h >= 112;
            if (icon) drawWeatherIcon(canvas, card.weatherCondition, rect.x + 32,
                                      rect.y + rect.h / 2 + 3, palette.accent, palette);
            const int left = icon ? 62 : 8, available = rect.w - left - 8;
            canvas.text(rect.x + left, rect.y + 30, temperature, palette.text, available,
                        rect.h >= 84 && available >= 110 ? 2 : 1);
            if (rect.h >= 82) canvas.text(rect.x + left, rect.y + 60, card.weatherCity, palette.muted, available, 1);
            if (rect.h >= 106) canvas.text(rect.x + left, rect.y + 81, card.weatherDescription, palette.muted, available, 1);
        }
#if FASTBEE_RGB_SCAN_TELEMETRY == 1 && (FASTBEE_BOARD_OSPTEK_4PRO || FASTBEE_RGB_REQUIRE_BOUNCE)
        if (rect.w >= 168 && rect.h >= 224 && rect.x >= 0 && rect.y >= 0 &&
            rect.x + rect.w <= _width && rect.y + rect.h <= contentHeight() &&
            card.weatherCity[0] && card.weatherDescription[0]) {
            _weatherVisible = true;
            _weather10 = static_cast<int>(std::lround(static_cast<double>(card.weatherTemperature) * 10));
        }
#endif
    }

    void drawConfirmation(StripeCanvas& canvas,
                          const ScreenPanelSnapshot& snapshot,
                          const char* cardId,
                          const Palette& palette) const {
        const ScreenPanelCardSnapshot* card = nullptr;
        for (uint8_t index = 0; index < snapshot.cardCount; ++index) {
            if (strcmp(snapshot.cards[index].id, cardId) == 0) {
                card = &snapshot.cards[index];
                break;
            }
        }
        const bool restart = card && card->kind == ScreenCardKind::SYSTEM && !strcmp(card->systemActionId, "restart");
        const bool motor = card && card->visualType == ScreenVisualType::MOTOR_CONTROL;
        const bool historySaveFailed = restart &&
            strcmp(card->error, "history_save_failed") == 0;
        canvas.dim(155);
        const PixelRect dialog = confirmationRect();
        canvas.roundedRect(dialog.x, dialog.y, dialog.w, dialog.h, 7,
                           palette.card, palette.accent);
        const char* title = historySaveFailed ? "历史保存失败" : restart ? "确认重启设备?" :
                            motor ? (card->motorConfirmAction == 2 ? "确认开始反转?" : "确认开始正转?") : "确认执行此操作?";
        const char* detail = historySaveFailed ? "仍不保存并重启?" :
                             restart ? "重启前将保存配置和历史" :
                             motor ? "本次操作后可直接连续控制" : "触摸确认后才会发送命令";
        const char* confirmLabel = historySaveFailed ? "仍重启" :
                                   restart ? "重启" : motor ? "开始" : "确认";
        canvas.text(dialog.x + 14, dialog.y + 16, title,
                    palette.text, dialog.w - 28, 1);
        canvas.text(dialog.x + 14, dialog.y + 44, detail, palette.muted,
                    dialog.w - 28, 1);
        if (motor) {
            char idle[64];
            snprintf(idle, sizeof(idle), "闲置 %u 秒后再次确认", static_cast<unsigned>(snapshot.controlConfirmIdleSeconds));
            canvas.text(dialog.x + 14, dialog.y + 68, idle, palette.muted, dialog.w - 28, 1);
            char values[64]; snprintf(values, sizeof(values), "速度 %.*f   脉冲 %u", card->motorPrecision,
                card->motorSpeedInput / std::pow(10.0, std::min<uint8_t>(card->motorPrecision, 6)), card->motorPulseInput);
            canvas.text(dialog.x + 14, dialog.y + 98, values, palette.text, dialog.w - 28, 1);
        }
        const unsigned count = motor ? 3 : 2;
        for (unsigned i = 0; i < count; ++i) {
            const auto button = confirmationButton(i, count);
            const bool stop = motor && i == 1;
            const char* label = !i ? "取消" : stop ? "停止" : confirmLabel;
            const uint16_t color = !i ? palette.muted : stop ? palette.warning : palette.accent;
            canvas.roundedRect(button.x, button.y, button.w, button.h, 6, palette.backgroundAlt, color);
            canvas.text(button.x + (button.w - 24) / 2, button.y + 16, label, color, button.w - 12, 1);
        }
    }

#if FASTBEE_JC_V3_APP
    bool _tablet = false;
    bool _tabletPhoto = false;
    bool _tabletTimeValid = false;
    struct tm _tabletLocal {};
#include "screen/JcTabletHome.inc"
#include "screen/JcTabletMedia.inc"
#include "screen/JcTabletWidgets.inc"
#endif
#if FASTBEE_SCREEN_LVGL
    LvglDesktop _desktop;
#endif
    IDisplayBackend* _display = nullptr;
#if FASTBEE_ENABLE_SD_BACKGROUND
    SdBackground _background;
#endif
#if FASTBEE_ENABLE_VOICE_CHAT
    VoicePhase _voicePhase = VoicePhase::Disabled;
    uint32_t _voiceTicket = 0;
    bool _voiceTextOnly = false;
    uint8_t _voiceSeconds = 0;
    char _voiceAddress[16]{};
    size_t _voiceOffset = 0, _voiceTotal = 0;
    char _voiceAnswer[1025]{};
    char _wakeWord[19]{};
    char _handsFreeNotice[64]{};
    bool _handsFreeEnabled = false;
    bool _handsFreeConfirm = false;
#endif
    char _pressedCard[41]{};
    uint16_t _pressedX = 0, _pressedY = 0;
    bool _navigationOpen = false;
#if FASTBEE_JC_V3_GB
    struct GbIndicator {
        uint32_t ticket = 0, moved = 0;
        PixelRect box{};
    } _gb, _gbShown;
#endif
#if FASTBEE_BOARD_OSPTEK_4PRO
    uint8_t _pictureBrightness = 100;
#endif
#if FASTBEE_RGB_SCAN_TELEMETRY == 1 && (FASTBEE_BOARD_OSPTEK_4PRO || FASTBEE_RGB_REQUIRE_BOUNCE)
    mutable bool _weatherVisible = false;
    mutable int _weather10 = 0;
#endif
    uint16_t* _buffer = nullptr;
    StripeChangeCache _stripeCache;
    StripeChangeCache::Entry* _stripeEntries = nullptr;
    uint16_t _width = 0;
    uint16_t _height = 0;
    uint16_t _lines = 0;
    size_t _bufferBytes = 0;
};

} // namespace Screen
} // namespace FastBee

#endif // FASTBEE_ENABLE_SCREEN_UI && defined(ARDUINO_ARCH_ESP32)
#endif // STRIPE_RENDERER_H
