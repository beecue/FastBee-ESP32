#include "screen/ScreenBackend.h"
#include "core/SpiBusInitializer.h"
#include <freertos/semphr.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); std::exit(2); } } while (0)

namespace FastBee::Screen {
std::unique_ptr<IDisplayBackend> createRgbDisplayBackend(const DisplayConfigParams&, String&) { return nullptr; }
}
using namespace FastBee;
using namespace FastBee::Screen;

int main() {
    PeripheralConfig p;
    initializeDisplayDefaults(p);
    auto& c = p.params.display;
    std::strcpy(c.backend, "spi_tft");
    std::strcpy(c.driver, "st7796");
    c.width = 320; c.height = 480; c.colorDepth = 16; c.spiFrequency = 10000000;
    c.mosi = 23; c.sclk = 18; c.cs = 5; c.dc = 16; c.rst = 17; c.backlight = 4;
    String error;
    auto display = createDisplayBackend(c, error);
#if FASTBEE_ENABLE_ST7796
    CHECK(display);
    auto& bus = SpiBusInitializer::instance();
    for (auto rate : {999999U, 12000001U, 40000000U}) {
        c.spiFrequency = rate;
        CHECK(!display->begin(c, error) && !bus.isAcquired(display.get()));
    }
    std::strcpy(c.touchBackend, "gt911");
    c.spiFrequency = 7999999;
    CHECK(!display->begin(c, error) && !bus.isAcquired(display.get()));
    c.spiFrequency = 8000000;
    CHECK(c.matchesSt7796());
    std::strcpy(c.touchBackend, "none");
    c.spiFrequency = 10000000;
    c.width = 480; c.height = 320;
    CHECK(!display->begin(c, error));
    c.width = 320; c.height = 480; c.rotation = 4;
    CHECK(!display->begin(c, error) && !SPI.begins);
    c.rotation = 0;
    tftOnDelay = [] { SPI.end(); };
    CHECK(!display->begin(c, error) && !bus.isAcquired(display.get()));
    tftOnDelay = {};
    CHECK(bus.end(error));
    const uint8_t rotations[] = {0x48, 0x28, 0x88, 0xE8};
    for (uint8_t r = 0; r < 4; ++r) {
        c.rotation = r;
        c.spiFrequency = r == 0 ? 1000000 : r == 1 ? 12000000 : 10000000;
        SPI.sent.clear();
        CHECK(display->begin(c, error) && display->ready());
        const std::vector<uint8_t> init = {0x01, 0x11, 0x36, rotations[r], 0x3A, 0x55, 0x20, 0x13, 0x29};
        CHECK(SPI.sent == init && SPI.lastSettings.frequency == c.spiFrequency);
        CHECK(SPI.lastSettings.mode == SPI_MODE0 && SPI.lastSettings.bitOrder == MSBFIRST);
        CHECK(!display->begin(c, error) && bus.isAcquired(display.get()));
        const auto cap = display->capabilities();
        const uint16_t w = (r & 1) ? 480 : 320, h = (r & 1) ? 320 : 480;
        CHECK(cap.width == w && cap.height == h && cap.colorDepth == 16);
        const uint16_t x = w - 1, y = h - 1;
        SPI.sent.clear();
        const uint16_t red = 0xF800;
        CHECK(display->pushPixels(x, y, 1, 1, &red, 1));
        const std::vector<uint8_t> expected = {0x2A, uint8_t(x >> 8), uint8_t(x), uint8_t(x >> 8),
            uint8_t(x), 0x2B, uint8_t(y >> 8), uint8_t(y), uint8_t(y >> 8), uint8_t(y), 0x2C, 0xF8, 0};
        CHECK(SPI.sent == expected);
        SPI.sent.clear();
        std::vector<uint16_t> stripe(w * 16, 0x001F);
        CHECK(!display->pushPixels(0, h - 15, w, 16, stripe.data(), stripe.size()));
        CHECK(!display->pushPixels(0, 0, w, 16, stripe.data(), stripe.size() - 1));
        CHECK(SPI.sent.empty());
        CHECK(display->pushPixels(0, h - 16, w, 16, stripe.data(), stripe.size()));
        CHECK(SPI.sent.size() == 11 + 2 * stripe.size() && SPI.sent.back() == 0x1F);
        tftDetachOk = false;
        CHECK(!display->stop(error) && bus.isAcquired(display.get()) && !display->ready());
        tftDetachOk = true;
        CHECK(display->stop(error) && display->stop(error) && !bus.isAcquired(display.get()));
        CHECK(bus.end(error));
    }
    // The runtime stages the layout brightness before waking the controller.
    c.backlight = -1;
    CHECK(display->begin(c, error) && !display->capabilities().brightness);
    SPI.sent.clear();
    CHECK(display->setSleep(true) && display->setBrightness(70) && display->setSleep(false));
    CHECK(SPI.sent == std::vector<uint8_t>({0x10, 0x11}));
    CHECK(display->stop(error) && !bus.isAcquired(display.get()) && bus.end(error));
#else
    CHECK(!display && error == "SCREEN_DISPLAY_BACKEND_UNSUPPORTED" && !SPI.begins);
#endif
}
