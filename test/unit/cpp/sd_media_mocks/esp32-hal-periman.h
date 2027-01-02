#pragma once
constexpr int ESP32_BUS_TYPE_INIT = 0;
inline int busyPin = -1;
inline int perimanGetPinBusType(int pin) { return busyPin == pin ? 1 : 0; }
