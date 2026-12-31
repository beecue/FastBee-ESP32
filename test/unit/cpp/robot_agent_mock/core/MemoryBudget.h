#pragma once
#include <cassert>
#include <cstdint>

namespace FastBee::MemoryBudget {
inline uint32_t freeBytes = 109 * 1024, largest = 36 * 1024, psramLargest = 64 * 1024;
inline uint32_t dram8Free() { return freeBytes; }
inline uint32_t dram8Largest() { return largest; }
}  // namespace FastBee::MemoryBudget

constexpr int MALLOC_CAP_SPIRAM = 1;
inline uint32_t heap_caps_get_largest_free_block(int caps) {
    assert(caps == MALLOC_CAP_SPIRAM);
    return FastBee::MemoryBudget::psramLargest;
}
