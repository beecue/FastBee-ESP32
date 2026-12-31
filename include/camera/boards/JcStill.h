#pragma once
#include <stdint.h>

namespace FastBee::Camera::JcStill {
// Screen worker only. No serial, HTTP, file or remote control entry point.
void reportIdentity();
enum class Button : uint8_t { None, Capture, Retake, Retry, Cancel, Clear, Recover };
Button primary();
Button secondary();
void tap(Button button, uint32_t revision, uint8_t page, uint32_t now);
void presented(uint32_t revision, uint8_t page, bool visible);
bool service(uint32_t revision, uint8_t page, uint32_t now, bool hidden);
bool close();
const char* caption();
const uint16_t* pixels();
constexpr unsigned width = 1288;
constexpr unsigned height = 728;
} // namespace FastBee::Camera::JcStill
