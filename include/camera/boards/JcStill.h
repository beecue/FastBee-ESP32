#pragma once
#include <stdint.h>

namespace FastBee::Camera::JcStill {
// Screen worker only. No serial, HTTP, file or remote control entry point.
void tap(uint32_t revision, uint8_t page, uint32_t now);
bool service(uint32_t revision, uint8_t page, uint32_t now, bool hidden);
bool close();
const char* caption();
const uint16_t* pixels();
constexpr unsigned width = 1288;
constexpr unsigned height = 728;
} // namespace FastBee::Camera::JcStill
