#pragma once
#include <cstdint>
struct AuthManager {
    bool active = true;
    bool isSessionActorActive(uint64_t actor) const { return active && actor && actor != 88; }
};
