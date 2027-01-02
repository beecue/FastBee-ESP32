#pragma once
#include <cstdint>
constexpr int IPv4 = 4, WL_CONNECTED = 3, WIFI_MODE_STA = 1;
struct LocalIp {
    uint8_t octets[4];
    int type() const { return IPv4; }
    uint8_t operator[](int index) const { return octets[index]; }
};
struct Station {
    bool online = true;
    int mode = WIFI_MODE_STA;
    LocalIp host{{192, 168, 20, 2}}, gateway{{192, 168, 20, 1}}, mask{{255, 255, 255, 0}};
    LocalIp localIP() const { return host; }
    LocalIp subnetMask() const { return mask; }
    LocalIp gatewayIP() const { return gateway; }
    int status() const { return online ? WL_CONNECTED : 0; }
    int getMode() const { return mode; }
};
inline Station WiFi;
