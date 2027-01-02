// Exercise the real boot-time resolver with the JC profile. Like the board
// archive, this host fixture offers no GPIO for general-purpose use.
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>

using String = std::string;
struct RecursiveMutexGuard { explicit RecursiveMutexGuard(int) {} };
#include "jc_display.inc"

// IDF 5.5.4 handles DMA alignment on allocation. No heap region has
// MALLOC_CAP_SPIRAM and MALLOC_CAP_DMA simultaneously in its statistics.
constexpr int MALLOC_CAP_SPIRAM = 1, MALLOC_CAP_DMA = 2, MALLOC_CAP_8BIT = 4, MALLOC_CAP_INTERNAL = 8;
constexpr size_t TASK_STACK_BYTES = 8192, SCREEN_INTERNAL_RESERVE_PSRAM = 20480;
constexpr size_t SCREEN_INTERNAL_RESERVE_NO_PSRAM = 16384, SCREEN_PSRAM_RESERVE = 8192;
struct ScreenPanelSnapshot {};
struct ScreenPanelManager {
    static ScreenPanelManager instance() { return {}; }
    size_t snapshotPayloadBytes() const { return 4096; }
};
static size_t largest = 1024 * 600 * 2 + 4096;
size_t heap_caps_get_total_size(int) { return 32UL << 20; }
size_t heap_caps_get_free_size(int caps) { return caps & MALLOC_CAP_DMA ? 0 : 4UL << 20; }
size_t heap_caps_get_largest_free_block(int caps) {
    if (caps & MALLOC_CAP_DMA) return 0;
    return caps & MALLOC_CAP_SPIRAM ? largest : 65536;
}
#include "jc_memory.inc"

enum class PeripheralType { IO_EXPANDER, PCA9685_PWM, SENSOR_GENERIC, I2C, SCREEN_DISPLAY };
struct PeripheralConfig {
    PeripheralType type = PeripheralType::SCREEN_DISPLAY;
    bool enabled = true;
    uint8_t pinCount = 0, pins[2] = {7, 8};
    struct {
        struct { const char* busPeripheralId = ""; } ioExpander, pca9685;
        struct { const char* busPeripheralId = ""; uint32_t frequency = 100000; } sensor;
        struct { bool isMaster = true; int address = 0; uint32_t frequency = 100000; } i2c;
        DisplayConfigParams display = jc();
    } params;
#include "jc_pin_access.inc"
};
struct State {
    struct { bool startsWith(const char*) const { return false; } } lastError;
};
struct PeripheralManager {
    int _mutex = 0;
    std::map<String, PeripheralConfig> peripherals;
    std::map<String, State> runtimeStates;
    bool isValidPin(uint8_t) const { return false; }
    bool isReservedPin(uint8_t p) const { return p == 24 || p == 25 || (p >= 34 && p <= 38); }
    bool isInputOnlyPin(uint8_t) const { return false; }
    bool isMcp23017(const PeripheralConfig&) const { return false; }
    bool setupPins(const PeripheralConfig&) const;
    bool resolveI2cConfig(const PeripheralConfig&, uint8_t&, uint8_t&, uint32_t&, String&) const;
};
#include "jc_resolve.inc"

#define LOG_ERRORF(...) ((void)0)
bool PeripheralManager::setupPins(const PeripheralConfig& config) const {
#include "jc_pin_guard.inc"
    return true;
}

int main() {
    PeripheralManager manager;
    const auto resolve = [&](const PeripheralConfig& c) {
        uint8_t sda = 0xff, scl = 0xff;
        uint32_t frequency = 0;
        String error;
        bool ok = manager.resolveI2cConfig(c, sda, scl, frequency, error);
        if (c.type == PeripheralType::SCREEN_DISPLAY || c.type == PeripheralType::I2C)
            assert(manager.setupPins(c) == ok);
        if (ok) assert(error.empty() && sda == 7 && scl == 8 && frequency == 100000);
        else assert(!error.empty());
        return ok;
    };
    PeripheralConfig panel;
    assert(!resolve(panel)); // Older reset wiring.
    panel.params.display.rst = -1;
    assert(resolve(panel) == bool(FASTBEE_JC_V3_APP));
    String error;
    assert(screenMemoryAvailable(&panel.params.display, error));
    --largest;
    assert(!screenMemoryAvailable(&panel.params.display, error));
    ++largest;
    auto bad = panel;
    bad.params.display.touchSda = 4;
    assert(!resolve(bad));
    bad = panel;
    bad.params.display.i2cFrequency = 400000;
    assert(!resolve(bad));
    bad = panel;
    bad.params.display.rotation = 1;
    assert(!resolve(bad));
    bad = panel;
    bad.pinCount = 2;
    assert(!resolve(bad));
    bad.type = PeripheralType::I2C;
    assert(!resolve(bad)); // Even the same pair is unavailable to a generic bus.
    manager.peripherals.emplace("bus", bad);
    bad.type = PeripheralType::IO_EXPANDER;
    bad.pinCount = 0;
    bad.params.ioExpander.busPeripheralId = "bus";
    assert(!resolve(bad));
    assert(resolve(panel) == bool(FASTBEE_JC_V3_APP));
}
