#pragma once
#include <cstdlib>
#include <cstdint>
enum { MALLOC_CAP_INTERNAL = 1, MALLOC_CAP_SPIRAM = 2, MALLOC_CAP_8BIT = 4 };
inline bool denyImage = false;
inline int imageCount = 0;
inline size_t heap_caps_get_free_size(uint32_t) { return 24U << 20; }
inline size_t heap_caps_get_largest_free_block(uint32_t) { return 16U << 20; }
inline void* heap_caps_malloc(size_t n, uint32_t) {
    void* p = denyImage ? nullptr : std::malloc(n);
    if (p) ++imageCount;
    return p;
}
inline void heap_caps_free(void* p) {
    if (p) --imageCount;
    std::free(p);
}
