#pragma once
#include <cstdio>
#include <string>

constexpr int WL_CONNECTED = 3;
struct AgentWiFi {
    bool online = true;
    int status() const { return online ? WL_CONNECTED : 0; }
};
inline AgentWiFi WiFi;

class IPAddress {
    unsigned parts[4]{};

public:
    bool fromString(const char* host) {
        char extra;
        if (std::sscanf(host, "%u.%u.%u.%u%c", &parts[0], &parts[1], &parts[2], &parts[3], &extra) != 4)
            return false;
        for (auto n : parts) if (n > 255) return false;
        return true;
    }
    unsigned operator[](unsigned index) const { return parts[index]; }
    std::string toString() const {
        return std::to_string(parts[0]) + "." + std::to_string(parts[1]) + "." +
               std::to_string(parts[2]) + "." + std::to_string(parts[3]);
    }
};
