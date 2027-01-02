#pragma once
#include <stddef.h>
#include <stdint.h>

// SHT3x and AHT20: polynomial 0x31, initial value 0xff, MSB first.
namespace FastBee {

inline uint8_t sensorCrc8(const uint8_t* data, size_t len) {
    uint8_t crc = 0xFF;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (uint8_t bit = 0; bit < 8; ++bit) {
            crc = (crc & 0x80) ? static_cast<uint8_t>((crc << 1) ^ 0x31) : static_cast<uint8_t>(crc << 1);
        }
    }
    return crc;
}

} // namespace FastBee
