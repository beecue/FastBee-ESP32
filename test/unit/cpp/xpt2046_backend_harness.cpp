// Shared SPI simulation includes both production drivers.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>
#include "core/RuntimeResourceSnapshot.h"
#include "config.inc"

#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #c); std::exit(86); } } while (false)
class String : public std::string {
public:
    using std::string::string;
    using std::string::operator=;
    bool isEmpty() const { return empty(); }
};
enum { INPUT, OUTPUT, LOW = 0, HIGH = 1, MSBFIRST = 1, SPI_MODE0 = 0 };
static uint32_t clockMs;
static bool busy, rejectTouch, failRelease;
static int pins[16];
static int adc[8] = {0, 4095, 0, 0, 0, 0, 0, 0};

void pinMode(uint8_t, int) {}
void digitalWrite(uint8_t pin, int value) { pins[pin] = value; }
int digitalRead(uint8_t pin) { return pins[pin]; }
uint32_t millis() { return clockMs; }
void delay(uint32_t ms) { clockMs += ms; }
bool ledcAttachChannel(int, int, int, int) { return true; }
bool ledcWrite(int, int) { return true; }
bool ledcDetach(int) { return true; }
struct SPISettings {
    SPISettings(int hz, int order, int mode) : frequency(hz) { CHECK(order == MSBFIRST && mode == SPI_MODE0); }
    int frequency;
};
struct SPIClass {
    int hz = 0, n = 0;
    bool bus() const { return true; }
    void beginTransaction(SPISettings settings) {
        CHECK(!hz && pins[2] && pins[5]);
        hz = settings.frequency;
        n = 0;
    }
    void endTransaction() {
        CHECK(hz && pins[2] && pins[5] && (hz != 1000000 || n == 24));
        hz = 0;
    }
    void write(uint8_t) { CHECK(hz == 40000000 && pins[2] && !pins[5]); }
    void writeBytes(uint8_t*, size_t) { write(0); }
    uint8_t transfer(uint8_t data) {
        CHECK(hz == 1000000 && !pins[2] && pins[5] && n < 24);
        const int cmd[] = {0xb1, 0xc1, 0xd1, 0x91, 0xd1, 0x91, 0xd1, 0x90};
        const int index = n / 3, byte = n++ % 3;
        CHECK(data == (byte ? 0 : cmd[index]));
        return byte == 1 ? adc[index] >> 5 : (adc[index] << 3) & 255;
    }
} SPI;
namespace FastBee {
struct SpiBusOperation {
    explicit SpiBusOperation(uint32_t = 0) {}
    bool locked() const { return !busy; }
};
struct SpiBusInitializer {
    const void *display = nullptr, *touch = nullptr;
    static SpiBusInitializer& instance() { static SpiBusInitializer value; return value; }
    bool acquire(const void* owner, int sclk, int miso, int mosi, int cs, String&, ResourceConsumerRole role) {
        CHECK(sclk == 6 && miso == 3 && mosi == 7);
        if (role == ResourceConsumerRole::Touch) {
            if (rejectTouch || cs == 5) return false;
            CHECK(!touch && display && display != owner && cs == 2);
            touch = owner;
        } else {
            CHECK(role == ResourceConsumerRole::Display && !display && cs == 5);
            display = owner;
        }
        return true;
    }
    bool isAcquired(const void* owner, unsigned = 1000) { return owner == display || owner == touch; }
    bool release(const void* owner, String&) {
        if (failRelease) return false;
        if (owner == touch) touch = nullptr;
        else { CHECK(owner == display && !touch); display = nullptr; }
        return true;
    }
};
}
#include "SpiTftDisplayBackend.cpp"
#include "Xpt2046TouchBackend.cpp"
namespace FastBee::Screen {
std::unique_ptr<IDisplayBackend> createRgbDisplayBackend(const DisplayConfigParams&, String&) { return nullptr; }
}
static void sample(bool down, int x = 3800, int y = 200) {
    pins[4] = down ? LOW : HIGH;
    adc[0] = down ? 800 : 0;
    adc[1] = down ? 3500 : 4095;
    for (int i = 2; i < 8; i += 2) { adc[i] = x; adc[i + 1] = y; }
    clockMs += 10;
}
int main() {
    using namespace FastBee::Screen;
    auto& spi = FastBee::SpiBusInitializer::instance();
    DisplayConfigParams c{};
    strcpy(c.backend, "spi_tft"); strcpy(c.driver, "st7789");
    strcpy(c.touchBackend, "xpt2046"); strcpy(c.controlBackend, "none");
    c.width = 240; c.height = 320; c.spiFrequency = 40000000;
    c.cs = 5; c.sclk = 6; c.mosi = 7; c.dc = 8;
    c.rst = c.backlight = c.touchSda = c.touchScl = c.touchRst = -1;
    c.touchCs = 2; c.touchMiso = 3; c.touchInt = 4;
    c.touchXMin = 3800; c.touchXMax = 200; c.touchYMin = 200; c.touchYMax = 3800;
    String error;
    auto d = createDisplayBackend(c, error);
    c.touchSwapXY = 2;
    CHECK(!d->begin(c, error) && !spi.display && !spi.touch);
    c.touchSwapXY = 0;
    rejectTouch = true;
    CHECK(!d->begin(c, error) && !spi.display && !spi.touch);
    rejectTouch = false;
    const int expectX[] = {0, 0, 239, 319}, expectY[] = {0, 239, 319, 0};
    for (unsigned i = 0; i < 100; ++i) {
        c.rotation = i % 4; c.touchSwapXY = (i / 4) % 2; c.touchInt = (i / 8) % 2 ? -1 : 4;
        CHECK(d->begin(c, error));
        CHECK(spi.touch && spi.touch == d->touchSpiOwner());
        auto t = createXpt2046TouchBackend(d->touchSpiOwner(), error);
        sample(false);
        adc[0] = 4095;
        CHECK(!t->begin(c, error) && !t->ready());
        sample(false);
        CHECK(t->begin(c, error) && t->ready());
        TouchPoint p{};
        CHECK(t->poll(p) && !p.pressed);
        for (unsigned j = 0; j < 10; ++j) {
            sample(true, c.touchSwapXY ? 200 : 3800, c.touchSwapXY ? 3800 : 200);
            CHECK(t->poll(p) && p.pressed && !p.cancelled);
            CHECK(p.x == expectX[c.rotation] && p.y == expectY[c.rotation]);
            uint16_t color = 0;
            CHECK(d->pushPixels(0, 0, 1, 1, &color, 1));
            sample(false);
            CHECK(t->poll(p) && !p.pressed && !p.cancelled);
        }
        for (int fault = 0; fault < (c.touchInt < 0 ? 5 : 6); ++fault) {
            sample(true); CHECK(t->poll(p) && p.pressed);
            if (fault == 0) busy = true;
            if (fault == 1) clockMs += 500;
            if (fault == 2) adc[4] = 3000;
            if (fault == 3) adc[0] = adc[1] = 0;
            if (fault == 4) sample(true, 4000, 4000);
            if (fault == 5) pins[4] = HIGH;
            CHECK(t->poll(p) && !p.pressed && p.cancelled);
            busy = false;
            sample(true); CHECK(!t->poll(p));
            sample(false); CHECK(t->poll(p) && !p.pressed);
        }
        busy = true;
        for (int n = 0; n < 5; ++n) CHECK(!t->poll(p));
        CHECK(!t->ready() && !d->stop(error) && spi.touch && spi.display);
        busy = false;
        CHECK(t->begin(c, error));
        t->end();
        failRelease = true;
        CHECK(!d->stop(error) && !d->ready() && spi.touch && spi.display);
        failRelease = false;
        CHECK(d->stop(error) && !spi.display && !spi.touch);
    }
}
