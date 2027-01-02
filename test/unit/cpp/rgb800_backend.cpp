#include "rgb800_fakes.inc"

int main() {
    using namespace FastBee::Screen;
    DisplayConfigParams c{};
    // IDF v5.5.4 examples/peripherals/lcd/rgb_panel/main/rgb_lcd_example_main.c
    // Timing only. Synthetic GPIOs below are not a board pinout.
    std::strcpy(c.backend, "rgb");
    std::strcpy(c.driver, "rgb565");
    std::strcpy(c.rgbInitProfile, "rgb_800x480");
    std::strcpy(c.controlBackend, "none");
    std::strcpy(c.touchBackend, "none");
    c.width = 800; c.height = 480; c.colorDepth = 16; c.bufferLines = 8;
    c.brightness = 50; c.backlightActiveHigh = true;
    c.rgbFrequency = 18000000; c.pclkActiveNeg = true;
    c.hsyncPulseWidth = 1; c.hsyncBackPorch = 40; c.hsyncFrontPorch = 20;
    c.vsyncPulseWidth = 1; c.vsyncBackPorch = 10; c.vsyncFrontPorch = 5;
    c.mosi = c.sclk = c.cs = c.dc = c.rst = c.backlight = -1;
    c.touchSda = c.touchScl = c.touchRst = c.touchInt = -1;
    c.controlSda = c.controlScl = -1;
    c.i2cFrequency = 100000; c.spiFrequency = 40000000;
    c.rgbDe = 40; c.rgbHsync = 38; c.rgbVsync = 39; c.rgbPclk = 41;
    for (int i = 0; i < 16; ++i) c.rgbDataPins[i] = i + 3;
    String error;
    auto display = createRgbDisplayBackend(c, error);
#if !FASTBEE_ENABLE_RGB_800X480
    assert(!display && !newPanelCalls && !pinModes);
#else
    assert(display && c.matchesRgb800());
    for (int fault = 0; fault < 12; ++fault) {
        auto bad = c;
        switch (fault) {
            case 0: ++bad.width; break;
            case 1: --bad.rgbFrequency; break;
            case 2: ++bad.hsyncBackPorch; break;
            case 3: bad.pclkActiveNeg = false; break;
            case 4: bad.sclk = 2; break;
            case 5: std::strcpy(bad.controlBackend, "ch32v003"); break;
            case 6: std::strcpy(bad.rgbInitProfile, "st7701_type1"); break;
            case 7: bad.rgbDataPins[15] = bad.rgbPclk; break;
            case 8: bad.rgbHsync = -1; break;
            case 9: bad.rgbDataPins[0] = 62; break;
            case 10: bad.backlight = bad.rgbDe; break;
            case 11: std::strcpy(bad.driver, "st7701"); break;
        }
        assert(!display->begin(bad, error));
        assert(!display->ready() && !newPanelCalls && !pinModes && wire.writes.empty());
    }

    constexpr size_t minimum = 800U * 480U * 2U + 4096U;
    psramBytes = minimum - 1;
    assert(!display->begin(c, error) && error == "SCREEN_RGB_PSRAM_REQUIRED");
    assert(!newPanelCalls && !pinModes);
    psramBytes = minimum;
    auto wired = c;
    wired.rst = 1; wired.backlight = 2;
    for (bool fragmented : {false, true}) {
        const size_t freeLimit = fragmented ? normalInternalBytes : 48U * 1024U;
        const size_t blockLimit = fragmented ? 20U * 1024U : 32U * 1024U;
        internalBytes = freeLimit - (fragmented ? 0 : 1);
        internalLargest = blockLimit - (fragmented ? 1 : 0);
        const int before = newPanelCalls;
        assert(!display->begin(wired, error) && error == "SCREEN_RGB_INTERNAL_MEMORY_REQUIRED");
        assert(!pinModes && !backlightDetaches && newPanelCalls == before);
        assert(!display->ready() && !livePanels && !recoveryAttached);

        // Initial admission succeeds, then EDMA descriptors consume the margin.
        internalBytes = freeLimit;
        internalLargest = blockLimit;
        panelOverheadBytes = 64;
        assert(!display->begin(c, error) && error == "SCREEN_RGB_INTERNAL_MEMORY_REQUIRED");
        assert(newPanelCalls == before + 1 && !display->ready() && !livePanels && !recoveryAttached);
        assert(internalBytes == freeLimit && internalLargest == blockLimit);
        panelOverheadBytes = 0;
        assert(display->begin(c, error) && display->stop(error) && !livePanels && !recoveryAttached);
    }
    internalBytes = normalInternalBytes;
    internalLargest = normalInternalLargest;
    for (int rotation = 0; rotation < 4; ++rotation) {
        c.rotation = rotation;
        assert(display->begin(c, error) && livePanels == 1 && display->ready());
        const auto caps = display->capabilities();
        assert(caps.width == ((rotation & 1) ? 480 : 800));
        assert(caps.height == ((rotation & 1) ? 800 : 480));
        assert(!caps.sleep && !caps.brightness && !caps.buzzer);
        assert(lastConfig.num_fbs == 1 && lastConfig.flags.fb_in_psram);
        assert(lastConfig.timings.h_res == 800 && lastConfig.timings.v_res == 480);
        assert(lastConfig.timings.pclk_hz == 18000000 && lastConfig.timings.flags.pclk_active_neg);
        assert(lastConfig.timings.hsync_back_porch == 40 && lastConfig.timings.vsync_front_porch == 5);
        assert(display->fill(0xf800) && activePanel->frame[800 * 480 - 1] == 0xf800);
        const uint16_t green = 0x07e0;
        assert(!display->pushPixels(caps.width, 0, 1, 1, &green, 1));
        assert(!display->pushPixels(0, caps.height, 1, 1, &green, 1));
        assert(display->pushPixels(caps.width - 1, caps.height - 1, 1, 1, &green, 1));
        const size_t corners[] = {800 * 480 - 1, 800 * 479, 0, 799};
        assert(activePanel->frame[corners[rotation]] == green);
        assert(display->stop(error) && !livePanels && !recoveryAttached && !pinModes);
        assert(wire.writes.empty() && !FastBee::I2CBusManager::instance().owner);
    }
    c.rst = 1; c.backlight = 2;
    failDraw = true;
    assert(!display->begin(c, error) && backlightDetaches == 1 && !livePanels && !recoveryAttached);
    failDraw = false;
    assert(display->begin(c, error) && display->setSleep(true) && display->setSleep(false));
    failPanelDelete = true;
    assert(!display->stop(error) && livePanels == 1);
    assert(!display->begin(c, error) && livePanels == 1);
    failPanelDelete = false;
    assert(display->stop(error) && !livePanels && !recoveryAttached);
    assert(display->begin(c, error) && display->stop(error) && !livePanels);
#endif
}
