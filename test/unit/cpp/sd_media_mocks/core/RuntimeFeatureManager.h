#pragma once
#include <cstring>
namespace FastBee {
struct RuntimeFeatureManager {
    static RuntimeFeatureManager& instance() { static RuntimeFeatureManager self; return self; }
    bool background = false, audio = false;
    bool shouldEnable(const char* key) const {
        return (!strcmp(key, "sdBackground") && background) || (!strcmp(key, "sdAudio") && audio);
    }
};
} // namespace FastBee
