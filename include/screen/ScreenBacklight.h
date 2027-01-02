#pragma once

#include <cstdint>
#include <cstddef>

namespace FastBee {
namespace Screen {

// Zero is retained as the persisted "minimum" setting for compatibility,
// but it must never turn a live screen completely black.  Explicit sleep is
// the only operation that is allowed to remove the backlight.
constexpr uint8_t MIN_VISIBLE_BRIGHTNESS_PERCENT = 10;

inline uint8_t normalizeBrightnessPercent(uint8_t percent) {
    if (percent > 100) return 100;
    return percent;
}

// The fixed OSPTEK display has a binary backlight. Scale the final RGB565
// stripe, including overlays, without an extra framebuffer or I2C traffic.
// Preserve 40% of each channel at the minimum so controls remain legible.
inline void scalePictureBrightness(uint16_t* pixels, size_t count, uint8_t percent) {
    if (percent >= 100) return;
    const uint32_t gain = 102U + (154U * percent + 50U) / 100U;
    for (size_t i = 0; i < count; ++i) {
        const uint32_t pixel = pixels[i];
        const uint32_t red = ((pixel >> 11U) * gain + 128U) >> 8U;
        const uint32_t green = (((pixel >> 5U) & 63U) * gain + 128U) >> 8U;
        const uint32_t blue = ((pixel & 31U) * gain + 128U) >> 8U;
        pixels[i] = static_cast<uint16_t>((red << 11U) | (green << 5U) | blue);
    }
}

// User brightness always remains visible (10..100% electrical brightness).
// Only explicit sleep/shutdown requests extinguish the backlight. Polarity is
// board configuration, including CH32 PWM; never infer it from panel model.
inline uint8_t backlightDuty(uint8_t percent, bool sleeping, bool activeHigh) {
    const uint32_t level = normalizeBrightnessPercent(percent);
    const uint8_t duty = sleeping ? 0 : static_cast<uint8_t>(
        ((MIN_VISIBLE_BRIGHTNESS_PERCENT * 100U +
          level * (100U - MIN_VISIBLE_BRIGHTNESS_PERCENT)) * 255U + 5000U) / 10000U);
    return activeHigh ? duty : static_cast<uint8_t>(255U - duty);
}

}  // namespace Screen
}  // namespace FastBee
