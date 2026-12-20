#pragma once
#include <cstdint>

namespace FastBee {
// Zero means unarmed. If a real deadline wraps exactly to zero, round up
// by one tick instead of accidentally permitting an immediate retry.
inline uint32_t mqttMemoryDeadline(uint32_t now, uint32_t delayMs) {
    const uint32_t deadline = now + delayMs;
    return deadline ? deadline : 1U;
}

// Memory retry/cooldown intervals are below INT32_MAX milliseconds. Compare
// elapsed uint32 ticks so a NORMAL sample after millis wrap still recovers.
inline bool mqttMemoryDeadlineReached(uint32_t now, uint32_t deadline) {
    return !deadline || static_cast<int32_t>(now - deadline) >= 0;
}
} // namespace FastBee
