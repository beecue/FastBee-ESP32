#pragma once
#include <Arduino.h>
#include <cassert>
#include <cstdint>
#include <cstddef>

// Synthetic ICM42670P and INA226 on one shared test bus.
struct TwoWire {
    uint8_t regs[128]{}, index = 0, availableBytes = 0;
    unsigned writes = 0;
    bool ina = false, overflow = false, failStatus = false;
    uint16_t calibration = 0, rawVoltage = 6200, reply = 0;
    uint32_t triggered = 0, readyAfterMs = 0;
    unsigned triggers = 0, statusReads = 0;
    void (*onTrigger)() = nullptr;
    bool begin(int8_t, int8_t) { return true; }
    void end() {}
    void setClock(uint32_t) {}
    void setTimeOut(uint16_t) {}
    void beginTransmission(uint8_t address) { ina = address == 0x40; }
    size_t write(uint8_t reg) { index = reg; return 1; }
    size_t write(const uint8_t* pair, size_t length) {
        if (ina) {
            assert(length == 3);
            const uint16_t word = static_cast<uint16_t>(pair[1] << 8 | pair[2]);
            if (pair[0] == 5) calibration = word;
            else if (pair[0] == 0 && (word & 7) == 3) {
                triggered = millis();
                ++triggers;
                if (onTrigger) onTrigger();
            } else assert(pair[0] == 0);
            return length;
        }
        assert(length == 2 && pair[0] < sizeof(regs));
        regs[pair[0]] = pair[1];
        ++writes;
        return length;
    }
    uint8_t endTransmission(bool = true) { return 0; }
    size_t requestFrom(uint8_t, uint8_t bytes) {
        if (ina) {
            assert(bytes == 2);
            switch (index) {
                case 0xfe: reply = 0x5449; break;
                case 0xff: reply = 0x2260; break;
                case 1: case 4: reply = 0; break;
                case 2: reply = rawVoltage; break;
                case 5: reply = calibration; break;
                case 6:
                    ++statusReads;
                    if (failStatus) return 0;
                    reply = overflow ? 4 : millis() - triggered >= readyAfterMs ? 8 : 0;
                    break;
                default: assert(false);
            }
            availableBytes = bytes;
            return bytes;
        }
        assert(index + bytes <= sizeof(regs));
        availableBytes = bytes;
        return bytes;
    }
    int available() const { return availableBytes; }
    int read() {
        assert(availableBytes);
        --availableBytes;
        if (ina) return availableBytes ? (reply >> 8) : (reply & 0xff);
        const auto value = regs[index];
        if (index == 0x39) regs[index] = 0;
        ++index;
        return value;
    }
};
inline TwoWire Wire;
