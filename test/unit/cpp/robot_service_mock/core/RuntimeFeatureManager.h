#pragma once

#include <cassert>
#include <cstring>

namespace FastBee {

class RuntimeFeatureManager {
public:
    static RuntimeFeatureManager& instance() {
        static RuntimeFeatureManager manager;
        return manager;
    }
    bool isUserEnabled(const char* key) const {
        if (!std::strcmp(key, "microRos")) return ros;
        assert(!std::strcmp(key, "robot"));
        return selected;
    }
    bool shouldEnable(const char* key) const {
        if (!std::strcmp(key, "microRos")) return ros && ready;
        assert(!std::strcmp(key, "robot"));
        return ready;
    }
    bool selected = false;
    bool ready = false;
    bool ros = false;
};

}  // namespace FastBee
