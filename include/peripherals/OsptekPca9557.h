#pragma once

#if FASTBEE_BOARD_OSPTEK_4PRO
#include <Arduino.h>

namespace FastBee {

// Sole I2C owner of the OSPTEK Pro expander. Each client holds one fixed
// group. A successful acquire must be paired with release, even on init
// failure. Retain the client and retry if safe shutdown cannot be verified.
class OsptekPca9557 {
public:
    enum class Role : uint8_t { Display, Audio, Inputs, Outputs };
    static constexpr uint8_t CS = 0x80, BACKLIGHT = 0x40, PA = 0x20;
    static constexpr uint8_t DIN = 0x06, DOUT = 0x18;

    static OsptekPca9557& instance();
    bool acquire(const void* owner, Role role, String& error, uint8_t safeHighMask = 0xFF);
    bool initialize(const void* owner);
    bool write(const void* owner, uint8_t mask, uint8_t highMask);
    bool readInputs(const void* owner, uint8_t& levels);
    bool release(const void* owner);

private:
    OsptekPca9557() = default;
    OsptekPca9557(const OsptekPca9557&) = delete;
    OsptekPca9557& operator=(const OsptekPca9557&) = delete;
    struct Lease {
        const void* owner = nullptr;
        uint8_t mask = 0;
        uint8_t safe = 0;
        bool ready = false;
        bool touched = false;
    };
    Lease _leases[4]{};
    Lease* findLocked(const void* owner);
    bool setSafeLocked(Lease& lease);
};

}  // namespace FastBee
#endif
