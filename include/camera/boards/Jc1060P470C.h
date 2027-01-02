#pragma once

#include "core/BoardProfile.h"
#include "core/ChipConfig.h"
#include <array>

#if !CHIP_IS_ESP32P4 || !FASTBEE_BOARD_JC1060P470C || FASTBEE_BOARD_HIWONDER_P4C5_CAM || \
    defined(FASTBEE_PROBE_WAVESHARE_KIT) || FASTBEE_BOARD_OSPTEK_4PRO || FASTBEE_ENABLE_CAMERA
#error "JC1060 requires a dedicated P4 probe without a camera slot or another board"
#endif

namespace FastBee::Camera::Boards {

// The schematic, Arduino v8 and v9 disagree on LCD reset (0, 5 and -1).
// Keep all header pins unavailable for generic use, including while stopped.
inline constexpr auto jcPins = [] {
    std::array<BoardPinProfile, 55> pins{};
    for (uint8_t i = 0; i < pins.size(); ++i) {
        uint32_t risk = PIN_RISK_NONE;
        if (i == 24 || i == 25) risk |= PIN_RISK_USB_SERIAL_JTAG;
        if (i >= 34 && i <= 38) risk |= PIN_RISK_STRAPPING;
        if (i == 37 || i == 38) risk |= PIN_RISK_UART0_CONSOLE;
        pins[i] = BoardPinProfile(i, PIN_CAP_NONE, PinPolicy::HARD_FORBIDDEN, risk);
    }
    return pins;
}();

struct Jc1060P470C {
    static constexpr uint8_t sda = 7, scl = 8, codec = 0x18;
    static constexpr uint8_t mclk = 13, bclk = 12, ws = 10, dout = 9, din = 48, pa = 11;
    static constexpr uint8_t c6Reset = 54, clk = 18, cmd = 19, data[] = {14, 15, 16, 17};
    static constexpr uint8_t lcdReset = 5, backlight = 23;
    static constexpr uint16_t width = 1024, height = 600;
    static constexpr BoardDefaultPins defaults{
        BOARD_PIN_NONE, BOARD_PIN_NONE, BOARD_PIN_NONE, BOARD_PIN_NONE, BOARD_PIN_NONE,
        BOARD_PIN_NONE, BOARD_PIN_NONE, BOARD_PIN_NONE, BOARD_PIN_NONE};
    static constexpr BoardProfile profile{
        BoardProfileId::JC1060P470C, "jc1060p470c-i-w-y-v3", "JC1060P470C_I_W_Y (UNVERIFIED)",
        "unknown", "JC P4V3X New Panel v8 candidate, schematic V1.0",
        jcPins.data(), jcPins.size(), {1, 0, 0, 0, 1, 1, 0, 0, 0, 0, 0, false}, defaults};
};
} // namespace FastBee::Camera::Boards
