#pragma once
#include <cstdlib>
constexpr int MALLOC_CAP_INTERNAL = 1, MALLOC_CAP_DMA = 2, MALLOC_CAP_SPIRAM = 4, MALLOC_CAP_8BIT = 8;
inline size_t mediaFree = 2000000, mediaLargest = 1000000, mediaAllocations = 0;
inline size_t heap_caps_get_free_size(int) { return mediaFree; }
inline size_t heap_caps_get_largest_free_block(int) { return mediaLargest; }
inline void (*mediaAllocationHook)() = nullptr;
inline void* heap_caps_malloc(size_t n, int) {
    ++mediaAllocations;
    if (mediaAllocationHook) mediaAllocationHook();
    return malloc(n);
}
inline void heap_caps_free(void* p) { --mediaAllocations; free(p); }
