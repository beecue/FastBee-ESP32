#pragma once
#include <cassert>
#include <cstring>

namespace FastBee {
struct RuntimeFeatureManager {
    bool robot = true, ros = true, robotReady = true, rosReady = true;
    static RuntimeFeatureManager& instance() {
        static RuntimeFeatureManager flags;
        return flags;
    }
    static bool isRobot(const char* key) {
        assert(!strcmp(key, "robot") || !strcmp(key, "microRos"));
        return !strcmp(key, "robot");
    }
    bool isUserEnabled(const char* key) const { return isRobot(key) ? robot : ros; }
    bool shouldEnable(const char* key) const { return isRobot(key) ? robotReady : rosReady; }
};
}  // namespace FastBee
