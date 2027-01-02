#pragma once
#include <cstdint>

#if FASTBEE_ENABLE_SD_AUDIO
namespace FastBee::SdAudioPins {
// Generic S3 only. Reserve the default SPI/I2C pins too, so SD and display
// defaults never collide with a selected DAC. No implicit or fallback mapping.
constexpr bool allowed(int gpio) {
    return gpio == 1 || gpio == 2 || (gpio >= 4 && gpio <= 7) ||
           (gpio >= 14 && gpio <= 18) || gpio == 21 || gpio == 47;
}
constexpr int bclk{FASTBEE_SD_I2S_BCLK};
constexpr int ws{FASTBEE_SD_I2S_WS};
constexpr int dout{FASTBEE_SD_I2S_DOUT};
static_assert(allowed(bclk) && allowed(ws) && allowed(dout), "Unsupported SD audio GPIO");
static_assert(bclk != ws && bclk != dout && ws != dout, "SD audio requires three distinct GPIOs");
constexpr bool reserved(int pin) { return pin == bclk || pin == ws || pin == dout; }
} // namespace FastBee::SdAudioPins
#endif
