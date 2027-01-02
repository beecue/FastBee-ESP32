#pragma once

#include <stdint.h>

namespace FastBee::WifiCsiService {

// 仅由会话所有者串行访问。租期完全使用设备单调时钟，续期不移动总截止时间。
struct Lease {
    static constexpr uint32_t TotalMs = 300000;
    static constexpr uint32_t SilenceMs = 15000;
    uint64_t actor = 0;
    uint32_t id = 0;
    uint32_t epoch = 0;
    uint32_t started = 0;
    uint32_t renewed = 0;

    bool owns(uint64_t caller, uint32_t ticket) const {
        return actor && caller == actor && ticket && ticket == id;
    }

    uint32_t remaining(uint32_t now) const {
        const uint32_t elapsed = now - started;
        return id && elapsed < TotalMs ? TotalMs - elapsed : 0;
    }

    uint32_t validFor(uint32_t now, uint32_t currentEpoch) const {
        const uint32_t silent = now - renewed;
        if (epoch != currentEpoch || silent >= SilenceMs) return 0;
        const uint32_t left = remaining(now);
        return left < SilenceMs - silent ? left : SilenceMs - silent;
    }
};

} // namespace FastBee::WifiCsiService
