#pragma once
#include <cstdint>
namespace FastBee::MemoryBudget {
inline uint32_t freeBytes = 80000;
inline uint32_t dram8Free() { return freeBytes; }
inline uint32_t dram8Largest() { return freeBytes / 2; }
inline bool hasWebStreamingHeadroom(uint32_t free, uint32_t largest) {
    return free >= 24000 && largest >= 8192;
}
} // namespace FastBee::MemoryBudget
