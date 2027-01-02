#include "screen/ScreenBackend.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); std::exit(2); } } while (0)

static uint32_t clockMs;
static bool busy, conflict, failRelease;
static int depth;
struct TwoWire {
    uint8_t reg[256]{}, sent[2]{};
    int written = 0, at = 0, remaining = 0, writes = 0, requests = 0;
    bool shortRead = false, badByte = false, nack = false, dropMode = false, failPointer = false;
    void beginTransmission(uint8_t address) {
        CHECK(depth && address == 0x15);
        written = 0;
    }
    size_t write(uint8_t v) {
        if (failPointer) return 0;
        CHECK(written < 2);
        sent[written++] = v;
        return 1;
    }
    int endTransmission(bool stop = true) {
        CHECK(stop == (written != 1));
        if (nack) return 4;
        if (written == 2) {
            CHECK(sent[0] == 0xFE && reg[0xA7] == 0xB6);
            ++writes;
            if (!dropMode) reg[0xFE] = sent[1];
        }
        return 0;
    }
    int requestFrom(uint8_t address, uint8_t count) {
        CHECK(address == 0x15 && written == 1);
        ++requests;
        at = sent[0];
        CHECK((at == 2 && count == 5) || ((at == 0xFE || at == 0xA7) && count == 1));
        remaining = count - int(shortRead);
        return remaining;
    }
    int available() const { return remaining; }
    int read() {
        CHECK(remaining > 0);
        --remaining;
        return badByte ? -1 : reg[at++];
    }
    void point(uint8_t n, uint16_t x = 0, uint16_t y = 0, uint8_t event = 0) {
        reg[2] = n; reg[3] = (x >> 8) | (event << 6); reg[4] = uint8_t(x);
        reg[5] = y >> 8; reg[6] = uint8_t(y);
    }
} transport;

namespace FastBee {
struct I2CBusLock {
    explicit I2CBusLock(unsigned) { ++depth; }
    ~I2CBusLock() { --depth; }
    bool locked() const { return !busy; }
};
struct I2CBusManager {
    const void* owner = nullptr;
    bool claimed = false;
    int deferred = 0;
    static I2CBusManager& instance() { static I2CBusManager bus; return bus; }
    bool acquire(const void* p, int sda, int scl, uint32_t rate, String&, ResourceConsumerRole role) {
        CHECK(depth && !owner && sda == 8 && scl == 9 && rate == 400000);
        CHECK(role == ResourceConsumerRole::Touch);
        owner = p;
        return true;
    }
    bool claimAddress(const void* p, uint8_t address, String&) {
        CHECK(depth && owner == p && address == 0x15);
        claimed = !conflict;
        return claimed;
    }
    bool ownsAddress(const void* p, uint8_t address) const {
        CHECK(depth && owner == p && address == 0x15);
        return claimed;
    }
    TwoWire* wire(const void* p) {
        CHECK(depth && claimed && owner == p);
        return &transport;
    }
    bool release(const void* p, unsigned) {
        CHECK(p == owner);
        if (failRelease) return false;
        owner = nullptr; claimed = false;
        return true;
    }
    void deferRelease(const void* p) {
        CHECK(p == owner && failRelease);
        ++deferred;
        owner = nullptr; claimed = false;
    }
};
}
#define millis() clockMs
#include "Cst816dTouchBackend.cpp"
#undef millis

int main() {
    using namespace FastBee;
    using namespace FastBee::Screen;
    String error;
    PeripheralConfig peripheral;
    initializeDisplayDefaults(peripheral);
    auto& c = peripheral.params.display;
    std::strcpy(c.backend, "spi_tft"); std::strcpy(c.driver, "st7789");
    std::strcpy(c.touchBackend, "cst816d"); std::strcpy(c.controlBackend, "none");
    c.touchSda = 8; c.touchScl = 9; c.touchRst = 5; c.touchInt = 6;
    c.width = 240; c.height = 320; c.i2cFrequency = 400000;
    auto touch = createCst816dTouchBackend(error);
    auto& bus = I2CBusManager::instance();
    auto& w = transport;
    TouchPoint pt;
    c.i2cFrequency = 10000;
    CHECK(!touch->begin(c, error) && !bus.owner);
    c.i2cFrequency = 400000;
    c.touchRst = c.touchSda;
    CHECK(!touch->begin(c, error) && !bus.owner);
    c.touchRst = 5;
    busy = true;
    CHECK(!touch->begin(c, error) && !bus.owner);
    busy = false; conflict = true;
    CHECK(!touch->begin(c, error) && !bus.owner && !spiTestPinModes && !w.requests);
    conflict = false;
    tftOnDelay = [] { CHECK(!depth); };
    w.reg[0xA7] = 0xB5;
    CHECK(!touch->begin(c, error) && !bus.owner && w.writes == 0 && spiTestPinMode[5] == INPUT);
    w.reg[0xA7] = 0xB6;
    w.failPointer = true;
    const int requests = w.requests;
    CHECK(!touch->begin(c, error) && !bus.owner && requests == w.requests);
    w.failPointer = false; w.dropMode = true;
    CHECK(!touch->begin(c, error) && !bus.owner && w.reg[0xFE] == 0);
    w.dropMode = false;
    const int xs[] = {0, 319, 239, 0}, ys[] = {319, 239, 0, 0};
    for (int r = 0; r < 4; ++r) {
        c.rotation = r;
        CHECK(touch->begin(c, error) && touch->ready() && w.reg[0xFE] == 1);
        CHECK(!touch->begin(c, error) && touch->ready());
        w.point(1, 0, 319);
        CHECK(!touch->poll(pt));
        w.point(0);
        CHECK(touch->poll(pt) && !pt.pressed && !pt.cancelled);
        w.point(1, 0, 319);
        CHECK(touch->poll(pt) && pt.pressed && pt.x == xs[r] && pt.y == ys[r]);
        w.point(1, 17, 271, 2);
        CHECK(touch->poll(pt) && pt.pressed);
        const auto last = pt;
        w.point(0);
        CHECK(touch->poll(pt) && !pt.pressed && !pt.cancelled && pt.x == last.x && pt.y == last.y);
        CHECK(!touch->poll(pt));
        for (int fault = 0; fault < 8; ++fault) {
            w.point(1, 2, 3);
            CHECK(touch->poll(pt) && pt.pressed);
            if (fault == 0) w.shortRead = true;
            if (fault == 1) w.badByte = true;
            if (fault == 2) w.point(2);
            if (fault == 3) w.point(1, 240, 319);
            if (fault == 4) clockMs += 500;
            if (fault == 5) busy = true;
            if (fault == 6) w.point(1, 0, 0, 1);
            if (fault == 7) bus.claimed = false;
            CHECK(touch->poll(pt) && pt.cancelled && !pt.pressed);
            busy = w.shortRead = w.badByte = false;
            bus.claimed = true;
            w.point(1, 0, 0);
            CHECK(!touch->poll(pt));
            w.point(0);
            CHECK(touch->poll(pt) && !pt.pressed && !pt.cancelled);
        }
        clockMs = UINT32_MAX - 300;
        w.nack = true;
        CHECK(!touch->poll(pt) && touch->ready());
        clockMs += 1999;
        CHECK(!touch->poll(pt) && touch->ready());
        ++clockMs;
        CHECK(!touch->poll(pt) && !touch->ready());
        w.nack = false; failRelease = r == 1;
        touch->end();
        touch->end();
        CHECK(!bus.owner && !touch->poll(pt) && w.reg[0xFE] == 0 && !depth);
        failRelease = false;
    }
    CHECK(bus.deferred == 1);
    c.touchRst = c.touchInt = -1;
    // A different device may answer at 0x15 before teardown. Do not restore
    // the previous device's sleep register on the replacement.
    CHECK(touch->begin(c, error) && w.reg[0xFE] == 1);
    const int beforeSwap = w.writes;
    w.reg[0xA7] = 0xB5;
    touch->end();
    CHECK(!bus.owner && !touch->ready() && w.writes == beforeSwap);
    w.reg[0xA7] = 0xB6;
    w.reg[0xFE] = 1;
    const int writes = w.writes;
    CHECK(touch->begin(c, error));
    touch.reset();
    CHECK(!bus.owner && w.writes == writes);
}
