#pragma once

DisplayConfigParams board() {
    DisplayConfigParams c{};
    std::strcpy(c.backend, "rgb");
    std::strcpy(c.driver, "st7701");
    std::strcpy(c.touchBackend, "ft6336u");
    std::strcpy(c.controlBackend, "pca9557");
    std::strcpy(c.rgbInitProfile, "osptek_395_st7701s");
    const int8_t data[] = {0,12,11,10,9,46,3,20,19,8,18,17,16,15,7,6};
    std::memcpy(c.rgbDataPins, data, sizeof(data));
    c.rgbPclk = 48; c.rgbDe = 47; c.rgbHsync = 14; c.rgbVsync = 21;
    c.width = c.height = 480; c.colorDepth = 16; c.rgbFrequency = 21000000;
    c.hsyncFrontPorch = 20; c.hsyncPulseWidth = c.hsyncBackPorch = 10;
    c.vsyncBackPorch = c.vsyncFrontPorch = c.vsyncPulseWidth = 10;
    c.touchSda = c.controlSda = 5; c.touchScl = c.controlScl = 4; c.i2cFrequency = 100000;
    c.sclk = 38; c.mosi = 39;
    c.touchInt = c.touchRst = c.cs = c.dc = c.rst = c.backlight = -1;
    c.controlAddress = 0x19; c.controlBacklightMask = 0x40; c.controlCsMask = 0x80;
    c.backlightActiveHigh = true; c.brightness = 60;
    return c;
}
