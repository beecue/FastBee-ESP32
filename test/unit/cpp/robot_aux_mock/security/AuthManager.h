#pragma once
#include <cstdint>
class AuthManager {
public:
    bool active = true;
    bool isSessionActorActive(uint64_t actor) { return active && actor == 7; }
};
