#pragma once

#include <stdint.h>

namespace FastBee::Screen {
// Guition jc1060p470_i_w_y, guition_boards 0.1.4, JD9165 V2.
// The dedicated V3 application owns LCD_RST. The persisted -1 means
// there is no user-supplied reset GPIO. This is unrelated to GT911 RST.
inline constexpr int8_t kJcV3LcdReset = 0;
// Restore the last bootable V3 setting. 40 MHz XTAL / 2 / 1024 = 19531.25 Hz.
// The 625 Hz experiment hit brownout during startup on the field board.
inline constexpr uint32_t kJcV3BacklightHz = 19531;
}  // namespace FastBee::Screen
