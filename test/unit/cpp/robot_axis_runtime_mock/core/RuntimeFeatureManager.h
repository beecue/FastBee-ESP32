#pragma once
#include <cstring>
namespace FastBee {
struct RuntimeFeatureManager {
    static RuntimeFeatureManager& instance() { static RuntimeFeatureManager manager; return manager; }
    bool shouldEnable(const char* id) const { return enabled && std::strcmp(id, "robot") == 0; }
    bool isUserEnabled(const char* id) const { return shouldEnable(id); }
    bool enabled = true;
};
}
