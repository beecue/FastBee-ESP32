#pragma once

#include "core/BoardProfile.h"
#include "core/ChipConfig.h"

#if !CHIP_IS_ESP32P4
#error "Waveshare 7B requires ESP32-P4"
#endif

namespace FastBee::Camera::Boards {

// S06 compile probe only. A populated connector or an address ACK does not
// confirm a sensor, an SoC revision, or permission to drive a signal.
struct WaveshareP4Touch7B {
    static constexpr uint8_t sda = 7, scl = 8;
    static constexpr uint8_t c6Reset = 54, clk = 18, cmd = 19, data[] = {14, 15, 16, 17};
    static constexpr uint8_t lcdReset = 33, backlight = 32, touchReset = 23;
    static constexpr uint8_t rs485Tx = 27, rs485Rx = 26, canTx = 22, canRx = 21;
    static constexpr unsigned width = 1024, height = 600, lanes = 2;
    static constexpr size_t frame565 = width * height * 2, frame888 = width * height * 3;
    static constexpr PinPolicy block = PinPolicy::HARD_FORBIDDEN;
    // No generic resources during verification. SCCB, audio, touch and the
    // external header share I2C0. Do not expose an exclusive Camera::Slot.
    static constexpr BoardPinProfile pins[] = {
        {6, 0, block}, {sda, 0, block}, {scl, 0, block},
        {9, 0, block}, {10, 0, block}, {11, 0, block}, {12, 0, block}, {13, 0, block},
        {data[0], 0, block}, {data[1], 0, block}, {data[2], 0, block}, {data[3], 0, block},
        {clk, 0, block}, {cmd, 0, block}, {canRx, 0, block}, {canTx, 0, block},
        {touchReset, 0, block}, {24, 0, block, PIN_RISK_USB_SERIAL_JTAG},
        {25, 0, block, PIN_RISK_USB_SERIAL_JTAG}, {rs485Rx, 0, block}, {rs485Tx, 0, block},
        {backlight, 0, block}, {lcdReset, 0, block},
        {34, 0, block, PIN_RISK_STRAPPING}, {35, 0, block, PIN_RISK_STRAPPING},
        {36, 0, block, PIN_RISK_STRAPPING}, {37, 0, block, PIN_RISK_STRAPPING | PIN_RISK_UART0_CONSOLE},
        {38, 0, block, PIN_RISK_STRAPPING | PIN_RISK_UART0_CONSOLE},
        {39, 0, block}, {40, 0, block}, {41, 0, block}, {42, 0, block}, {43, 0, block},
        {44, 0, block}, {45, 0, block}, {53, 0, block}, {c6Reset, 0, block}
    };
    static constexpr BoardDefaultPins defaults{
        BOARD_PIN_NONE, BOARD_PIN_NONE, BOARD_PIN_NONE, BOARD_PIN_NONE, BOARD_PIN_NONE,
        BOARD_PIN_NONE, BOARD_PIN_NONE, BOARD_PIN_NONE, BOARD_PIN_NONE};
    static constexpr BoardProfile base{
        BoardProfileId::WAVESHARE_P4_TOUCH_7B, "waveshare-p4-touch-7b",
        "Waveshare ESP32-P4-WIFI6-Touch-LCD-7B (UNVERIFIED)", "unknown",
        "Waveshare 32510, 7B schematic and color panel example",
        pins, sizeof(pins) / sizeof(pins[0]), {}, defaults};
    static constexpr BoardProfile cameraKit{
        BoardProfileId::WAVESHARE_P4_TOUCH_7B_C, "waveshare-p4-touch-7b-c",
        "Waveshare ESP32-P4-WIFI6-Touch-LCD-7B-C (UNVERIFIED)", "unknown",
        "Waveshare 32511, 7B schematic and OV5647 kit",
        pins, sizeof(pins) / sizeof(pins[0]), {}, defaults};
};

}  // namespace FastBee::Camera::Boards
