#pragma once

#include "core/BoardProfile.h"
#include "core/ChipConfig.h"
#include "camera/Slot.h"

#if !CHIP_IS_ESP32P4
#error "Hiwonder P4C5-CAM requires an ESP32-P4 target"
#endif

namespace FastBee::Camera::Boards {

// Documentation only until the installed module, recovery path and resource
// budgets are verified. Never infer these values from the network chip.
struct HiwonderP4C5Cam {
    // Vendor ESP-IDF examples/Image_transmission_function_STA/sdkconfig.
    // These are build inputs, not detected storage capacity or measured clocks.
    static constexpr unsigned flashMiB = 16;
    static constexpr unsigned flashMHz = 80;
    static constexpr unsigned psramMHz = 200;
    static constexpr const char* flashMode = "dio";
    static constexpr const char* sensor = "GC2145";
    static constexpr int sccbPort = 0;
    static constexpr unsigned sccbHz = 100000;
    static constexpr uint8_t sda = 28, scl = 29;
    // SCH_ESP32P4C5-CAM Module_V1.0 p.1: CAM1 CSI, Y2 oscillator,
    // D7/D8 NC. Do not drive GPIO53/54, even though the nets are named.
    static constexpr unsigned externalClockHz = 24000000;
    static constexpr bool externalPhySupply = false; // DONT_INIT_LDO unset in vendor sdkconfig.
    static constexpr int reset = -1, powerDown = -1, xclk = -1;
    // Vendor sdkconfig SDIO mapping. GPIO50 connects to C5_EN via R61
    // (module p.2); reset semantics belong to ESP-Hosted, not GPIO code.
    static constexpr unsigned sdioSlot = 1, sdioKHz = 40000;
    static constexpr uint8_t cmd = 19, clk = 18, data[] = {14, 15, 16, 17};
    static constexpr uint8_t slaveReset = 50;
    static constexpr unsigned resetDelayMs = 700;
    static constexpr bool hostedResetActiveHigh = true;

    static constexpr PinPolicy reserved = PinPolicy::HARD_FORBIDDEN;
    static constexpr uint16_t bus = PIN_CAP_INPUT | PIN_CAP_OUTPUT;
    // Keep undisclosed pads out of the table. No user GPIO allocation on
    // this candidate profile. External P1 is a bus with carrier pull-ups.
    static constexpr BoardPinProfile pins[] = {
        {data[0], bus, reserved}, {data[1], bus, reserved},
        {data[2], bus, reserved}, {data[3], bus, reserved},
        {clk, PIN_CAP_OUTPUT, reserved}, {cmd, bus, reserved},
        {24, 0, reserved, PIN_RISK_USB_SERIAL_JTAG},
        {25, 0, reserved, PIN_RISK_USB_SERIAL_JTAG},
        {sda, bus, reserved}, {scl, bus, reserved},
        {34, 0, reserved, PIN_RISK_STRAPPING}, {35, PIN_CAP_INPUT, reserved, PIN_RISK_STRAPPING},
        {36, 0, reserved, PIN_RISK_STRAPPING},
        {37, PIN_CAP_OUTPUT, reserved, PIN_RISK_STRAPPING | PIN_RISK_UART0_CONSOLE},
        {38, PIN_CAP_INPUT, reserved, PIN_RISK_STRAPPING | PIN_RISK_UART0_CONSOLE},
        {46, bus, reserved}, {47, bus, reserved},
        {slaveReset, PIN_CAP_OUTPUT, reserved},
        {51, 0, reserved, PIN_RISK_NOT_EXPOSED},
        {53, 0, reserved, PIN_RISK_NOT_EXPOSED}, {54, 0, reserved, PIN_RISK_NOT_EXPOSED}
    };

#if FASTBEE_ENABLE_CAMERA
    static constexpr Slot::Pin fixed[] = {{sda, bus}, {scl, bus}};
#ifdef ESP_PLATFORM
    static const Slot slot;
#else
    static constexpr Slot slot{"hiwonder-p4c5-cam/csi", fixed, sizeof(fixed) / sizeof(fixed[0]),
                               false, nullptr};
#endif
#endif
    static constexpr BoardProfile profile{
        BoardProfileId::HIWONDER_P4C5_CAM, "hiwonder-p4c5-cam",
        "Hiwonder ESP32P4C5-CAM (UNVERIFIED)", "module-v1.0-carrier-v1.0",
        "Hiwonder module and carrier schematics, Image_transmission_function_STA sdkconfig",
        pins, sizeof(pins) / sizeof(pins[0]), {},
        {BOARD_PIN_NONE, BOARD_PIN_NONE, BOARD_PIN_NONE, BOARD_PIN_NONE, BOARD_PIN_NONE,
         BOARD_PIN_NONE, 38, 37, BOARD_PIN_NONE}
#if FASTBEE_ENABLE_CAMERA
        , &slot
#endif
    };
};

constexpr bool distinctPins(const BoardProfile& board) {
    for (size_t i = 0; i < board.pinCount; ++i) {
        if (board.pins[i].gpio > 54) return false;
        for (size_t j = 0; j < i; ++j)
            if (board.pins[i].gpio == board.pins[j].gpio) return false;
    }
    return true;
}
static_assert(distinctPins(HiwonderP4C5Cam::profile), "Invalid or conflicting P4C5-CAM GPIO");
}  // namespace FastBee::Camera::Boards
