#include <ArduinoJson.h>
#include <cassert>
#include <cstdio>
#include <cstring>
#include "core/PeripheralConfig.h"
#include "core/PeripheralResourcePlanner.h"

using namespace FastBee;
#include "osptek_display_fixture.h"

void check(const PeripheralConfig& candidate, bool expected, const PeripheralConfig* existing = nullptr) {
    PreflightContext context;
    context.acknowledgements = ACK_STRAPPING_PIN | ACK_BOARD_SHARED_PIN;
#if FASTBEE_BOARD_OSPTEK_4PRO
    assert(!context.usbSerialJtagActive);
#else
    context.usbSerialJtagActive = false;
#endif
    PreflightResult result;
    preflightPeripheralChange(getEsp32S3Profile(true), existing, existing ? 1 : 0, candidate,
                              PreflightOperation::ADD, "", context, result);
    if (result.allowed != expected) {
        for (size_t i = 0; i < result.issueCount; ++i) {
            const auto& issue = result.issues[i];
            fprintf(stderr, "%s pin=%d: %s\n", candidate.id.c_str(), issue.index, issue.message);
        }
    }
    assert(!result.claimsTruncated && !result.issuesTruncated && result.allowed == expected);
}

int main() {
    PeripheralConfig lcd;
    lcd.type = PeripheralType::SCREEN_DISPLAY;
    lcd.id = "lcd";
    lcd.enabled = true;
    lcd.pinCount = 0;
    auto& d = lcd.params.display;
    d = board();
#if FASTBEE_BOARD_OSPTEK_4PRO
    assert(d.boardWiringValid() && d.claimsTouchAddress(0x38) && !d.claimsTouchAddress(0x14));
    assert(lcd.osptekRgbPin(0) && lcd.osptekRgbPin(19) && lcd.osptekRgbPin(20));
    assert(!lcd.osptekRgbPin(26) && !lcd.osptekRgbPin(35));
    auto invalid = lcd;
    invalid.params.display.rgbDataPins[0] = 26;
    assert(!invalid.osptekRgbPin(19) && !invalid.osptekRgbPin(20));
    invalid.type = PeripheralType::GPIO_DIGITAL_OUTPUT;
    assert(!invalid.osptekRgbPin(20));
    check(lcd, true);
    PeripheralConfig io;
    io.type = PeripheralType::IO_EXPANDER;
    io.id = "onboard";
    io.enabled = true;
    io.pinCount = 2;
    io.pins[0] = 5;
    io.pins[1] = 4;
    io.params.ioExpander = {};
    std::strcpy(io.params.ioExpander.driver, "PCA9557");
    io.params.ioExpander.address = 0x19;
    check(io, true, &lcd);
    check(lcd, true, &io);
    auto duplicate = io;
    duplicate.id = "other";
    check(duplicate, false, &io);
    std::strcpy(d.touchBackend, "none");
    d.touchSda = d.touchScl = -1;
    assert(!d.claimsTouchAddress(0x38));
    check(lcd, true, &io);
    d.controlCsMask = 0x20;
    check(lcd, false);
    d = board();
    d.rgbDataPins[0] = 1;
    check(lcd, false);
    d = board();
    d.i2cFrequency = 400000;
    check(lcd, false);
    PeripheralConfig input;
    input.type = PeripheralType::GPIO_DIGITAL_INPUT;
    input.params.gpio.channel = 2;
    assert(io.osptekIoChannelAllowed(input));
    input.params.gpio.channel = 5;
    assert(!io.osptekIoChannelAllowed(input));
    input.type = PeripheralType::GPIO_DIGITAL_OUTPUT;
    input.params.gpio.channel = 3;
    assert(!io.osptekIoChannelAllowed(input));
    io.type = PeripheralType::I2C;
    io.params.i2c.isMaster = true;
    io.params.i2c.frequency = 100000;
    for (uint8_t addr : {0x18, 0x19, 0x38}) {
        io.params.i2c.address = addr;
        check(io, false);
    }
    io.type = PeripheralType::UART;
    io.params.uart.baudRate = 115200;
    check(io, false);
    io.pins[0] = 45;
    io.pins[1] = 13;
    check(io, true);
#else
    assert(!d.boardWiringValid());
    check(lcd, false);
#endif
}
