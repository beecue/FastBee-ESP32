#include "lcd.inc"

bool stuckPad = false;
void usb_serial_jtag_ll_phy_enable_pad(bool enabled) { assert(!enabled); }
bool usb_serial_jtag_ll_phy_is_pad_enabled() { return stuckPad; }

struct TwoWire {
    uint8_t expander[4] = {0x04, 0xFF, 0, 0xFF};
    uint8_t touch[256]{};
    uint8_t address = 0, reg = 0;
    int remaining = 0;
    bool fail = false, shortRead = false, failCs = false;
    unsigned transactions = 0;
    std::vector<uint8_t> tx;
    bool begin(int8_t sda, int8_t scl) { return sda == 5 && scl == 4; }
    void end() {}
    void setClock(uint32_t hz) { assert(hz == 100000); }
    void setTimeOut(uint16_t) {}
    void beginTransmission(uint8_t addr) { address = addr; tx.clear(); }
    size_t write(uint8_t value) { tx.push_back(value); return 1; }
    size_t write(const uint8_t*, size_t) { return 0; }
    int endTransmission(bool = true) {
        ++transactions;
        if (fail || tx.empty()) return 2;
        reg = tx[0];
        if (address == 0x38) return tx.size() == 1 ? 0 : 2;
        if (address != 0x19 || reg >= 4) return 2;
        if (tx.size() == 2) {
            if (failCs && reg == 1 && !(tx[1] & 0x80)) return 2;
            expander[reg] = tx[1];
        }
        return 0;
    }
    uint8_t requestFrom(uint8_t addr, uint8_t n) {
        assert(addr == address);
        remaining = n - (shortRead ? 1 : 0);
        return remaining;
    }
    int available() { return remaining; }
    int read() {
        if (remaining <= 0) return -1;
        --remaining;
        return address == 0x19 ? expander[reg++] : touch[reg++];
    }
} Wire;

unsigned clocks = 0;
uint32_t initDigest = 2166136261U;
void digitalWrite(int pin, int value) {
    static int mosi = 0;
    assert(pin >= 0);
    if (pin == 39) mosi = value;
    if (pin == 38 && value && !(Wire.expander[1] & 0x80)) {
        ++clocks;
        initDigest = (initDigest ^ mosi) * 16777619U;
    }
}

#include "core/I2CBusManager.cpp"
#include "peripherals/OsptekPca9557.cpp"
#include "screen/RgbDisplayBackend.cpp"
#include "screen/ScreenInteraction.h"
#undef String
#include "screen/Ft6336TouchBackend.cpp"
#include "screen/Gt911TouchBackend.cpp"

using namespace FastBee;
using namespace FastBee::Screen;

#include "osptek_display_fixture.h"

void testTouch() {
    assert(board().matchesOsptekBoard());
    auto c = board();
    String error;
    auto touch = createTouchBackend(c, error);
    auto& bus = I2CBusManager::instance();
    assert(touch && !touch->begin(c, error) && bus.clientCount() == 0);
    Wire.touch[0xA3] = 0x64;
    const uint16_t expected[][2] = {{11, 17}, {17, 468}, {468, 462}, {462, 11}};
    for (c.rotation = 0; c.rotation < 4; ++c.rotation) {
        assert(touch->begin(c, error) && bus.ownsAddress(touch.get(), 0x38));
        TouchPoint p;
        Wire.touch[2] = 1;
        assert(!touch->poll(p)); // stale contact during startup
        Wire.touch[2] = 0;
        assert(touch->poll(p) && !p.pressed && !p.cancelled);
        Wire.touch[2] = 1; Wire.touch[3] = 0; Wire.touch[4] = 11;
        Wire.touch[5] = 0x10; Wire.touch[6] = 17;
        assert(touch->poll(p) && p.pressed && p.contactId == 1);
        assert(p.x == expected[c.rotation][0] && p.y == expected[c.rotation][1]);
        Wire.touch[2] = 0;
        assert(touch->poll(p) && !p.pressed && !p.cancelled);
        assert(!touch->poll(p));
        for (uint8_t mode = 0; mode < 4; ++mode) {
            Wire.touch[2] = 1;
            assert(touch->poll(p) && p.pressed);
            if (mode == 0) Wire.touch[2] = 2;
            if (mode == 1) Wire.touch[3] = 0x0F;
            if (mode == 2) Wire.touch[5] = 0x20;
            if (mode == 3) Wire.shortRead = true;
            assert(touch->poll(p) && p.cancelled && !p.pressed);
            Wire.shortRead = false;
            Wire.touch[3] = 0; Wire.touch[5] = 0x10; Wire.touch[2] = 1;
            assert(!touch->poll(p));
            Wire.touch[2] = 0;
            assert(touch->poll(p) && !p.pressed && !p.cancelled);
        }
        elapsedMs = UINT32_MAX - 600;
        Wire.fail = true;
        assert(!touch->poll(p) && touch->ready());
        elapsedMs += 2100;
        assert(!touch->poll(p) && !touch->ready());
        Wire.fail = false;
        touch->end();
        assert(bus.clientCount() == 0);
    }
}

void testBoardProfile() {
    auto c = board();
    String error;
    auto panel = createRgbDisplayBackend(c, error);
    assert(panel);
    auto reject = [&] {
        assert(!c.matchesOsptekBoard() && !panel->begin(c, error));
        assert(error == "SCREEN_RGB_PROFILE_UNSUPPORTED");
        assert(!pinModes && !newPanelCalls && !I2CBusManager::instance().clientCount());
    };
    for (auto& pin : c.rgbDataPins) {
        ++pin;
        reject();
        --pin;
    }
    for (auto pin : {&c.rgbPclk, &c.rgbDe, &c.rgbHsync, &c.rgbVsync, &c.sclk, &c.mosi,
                     &c.controlSda, &c.controlScl, &c.touchSda, &c.touchScl}) {
        ++*pin;
        reject();
        --*pin;
    }
    for (auto timing : {&c.hsyncFrontPorch, &c.hsyncPulseWidth, &c.hsyncBackPorch,
                        &c.vsyncFrontPorch, &c.vsyncPulseWidth, &c.vsyncBackPorch}) {
        ++*timing;
        reject();
        --*timing;
    }
    for (auto flag : {&c.hsyncIdleLow, &c.vsyncIdleLow, &c.pclkActiveNeg}) {
        *flag = true;
        reject();
        *flag = false;
    }
    c.controlCsMask = c.controlBacklightMask;
    reject();
    c.controlCsMask = 0x80;
    c.rgbFrequency = 20000000;
    reject();
    for (uint32_t hz : {12000000U, 16000000U, 21000000U}) {
        c.rgbFrequency = hz;
        assert(c.matchesOsptekBoard());
    }
    std::strcpy(c.touchBackend, "gt911");
    reject();
    assert(!createTouchBackend(c, error) && error == "SCREEN_TOUCH_BACKEND_UNSUPPORTED");
    std::strcpy(c.touchBackend, "none");
    reject(); // stale touch pin assignments
    c.touchSda = c.touchScl = -1;
    assert(c.matchesOsptekBoard() && !createTouchBackend(c, error) && error.isEmpty());
    assert(!I2CBusManager::instance().clientCount());
}

int main() {
    testBoardProfile();
    testTouch();
    using Role = OsptekPca9557::Role;
    auto& chip = OsptekPca9557::instance();
    auto& bus = I2CBusManager::instance();
    String error;
    auto c = board();
    auto panel = createRgbDisplayBackend(c, error);
    c.cs = 7;
    assert(panel && !panel->begin(c, error) && !pinModes);
    c.cs = -1;
    stuckPad = true;
    assert(!panel->begin(c, error) && error == "SCREEN_RGB_USB_PADS_ACTIVE" && !pinModes);
    stuckPad = false;
    Wire.fail = true;
    assert(!panel->begin(c, error) && !bus.clientCount());
    Wire.fail = false;
    Wire.failCs = true;
    assert(!panel->begin(c, error) && !clocks && !bus.clientCount());
    Wire.failCs = false;

    int audio = 0, outputs = 0, inputs = 0, other = 0;
    assert(!chip.acquire(&outputs, Role::Outputs, error)); // no declared safe level
    assert(chip.acquire(&outputs, Role::Outputs, error, 0x18) && chip.initialize(&outputs));
    assert(chip.write(&outputs, 0x18, 0x08));
    assert(chip.acquire(&inputs, Role::Inputs, error) && chip.initialize(&inputs));
    uint8_t sample = 0;
    assert(chip.readInputs(&inputs, sample) && sample == 0x04);
    Wire.shortRead = true;
    assert(!chip.readInputs(&inputs, sample) && sample == 0x04);
    Wire.shortRead = false;
    assert(chip.acquire(&audio, Role::Audio, error) && chip.initialize(&audio));
    assert(!chip.acquire(&other, Role::Audio, error));
    assert(!chip.write(&audio, 0x40, 0x40));
    assert(chip.write(&audio, 0x20, 0x20));
    assert(panel->begin(c, error) && livePanels == 1 && bus.clientCount() == 1);
    // FNV-1a, one byte per MOSI bit, MSB first, with CS asserted. The 210
    // 9-bit words include reset, RGB666 preamble, OSPTEK ddbedf98's 32
    // commands from BOE3.95_480x480_ST7701S_init.txt, sleep out and display on.
    assert(clocks == 210 * 9 && initDigest == 0x08D38748U);
    assert(lastConfig.timings.pclk_hz == 21000000);
    for (unsigned i = 0; i < 16; ++i) assert(lastConfig.data_gpio_nums[i] == c.rgbDataPins[i]);
    assert(panel->capabilities().sleep && !panel->capabilities().brightnessContinuous);
    assert(screenBrightnessAdjustable(panel->capabilities()));
    assert(!panel->capabilities().buzzer);
    assert((Wire.expander[1] & 0xF8) == 0xE8);
    const auto initialTraffic = Wire.transactions;
    for (unsigned level=0; level<=100; ++level) assert(panel->setBrightness(level));
    assert(Wire.transactions==initialTraffic && (Wire.expander[1] & 0xF8)==0xE8);
    assert(panel->setSleep(true) && (Wire.expander[1] & 0xF8) == 0xA8);
    const auto sleepingTraffic = Wire.transactions;
    assert(panel->setBrightness(33));
    assert(Wire.transactions==sleepingTraffic && (Wire.expander[1] & 0xF8)==0xA8);
    assert(panel->setSleep(false) && (Wire.expander[1] & 0xF8) == 0xE8);
    Wire.fail = true;
    assert(!panel->stop(error) && livePanels == 1);
    assert(!chip.acquire(&other, Role::Display, error));
    Wire.fail = false;
    assert(panel->stop(error) && !livePanels && (Wire.expander[1] & 0xF8) == 0xA8);
    assert(chip.release(&audio) && (Wire.expander[1] & 0xF8) == 0x88);
    assert(chip.release(&inputs) && chip.release(&outputs));
    assert(!bus.clientCount() && (Wire.expander[1] & 0xF8) == 0x98);
    return 0;
}
