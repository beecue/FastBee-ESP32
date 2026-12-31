#pragma once
#include <cstdint>
#include <cstring>
#include <soc/soc_caps.h>

// Synthetic board identity confined to the host fixture.
inline constexpr uint8_t motionTestMac[] = {2, 0, 0, 0, 0, 1};
inline bool motionIdentityReady = true;
inline int esp_efuse_mac_get_default(uint8_t* destination) {
    if (!motionIdentityReady) return -1;
    std::memcpy(destination, motionTestMac, sizeof(motionTestMac));
    return ESP_OK;
}
