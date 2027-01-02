#pragma once
#include <cassert>
#include <cstdlib>

constexpr unsigned MALLOC_CAP_8BIT = 2, MALLOC_CAP_SPIRAM = 4;
inline bool denyScan = false;
inline unsigned scanAllocations = 0;
inline void* heap_caps_malloc(size_t bytes, unsigned capabilities) {
    assert(bytes <= 16 * 1024 && capabilities == (MALLOC_CAP_8BIT | MALLOC_CAP_SPIRAM));
    if (denyScan) return nullptr;
    ++scanAllocations;
    return std::malloc(bytes);
}
inline void heap_caps_free(void* memory) {
    assert(scanAllocations && memory);
    --scanAllocations;
    std::free(memory);
}
