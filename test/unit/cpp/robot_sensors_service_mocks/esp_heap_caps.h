#pragma once
#include "../robot_sense_mocks/esp_heap_caps.h"

constexpr unsigned MALLOC_CAP_INTERNAL = 1;
inline size_t freeInternal = 128 * 1024, largestInternal = 64 * 1024, freeExternal = 512 * 1024;
// Only explicit injections move this historical low. It is independent
// of the current free-heap sample, just like the SDK's per-region minima.
inline size_t minimumInternal = 16 * 1024;
inline size_t heap_caps_get_minimum_free_size(unsigned caps) {
    assert(caps == (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    return minimumInternal;
}
inline size_t heap_caps_get_free_size(unsigned caps) {
    return caps & MALLOC_CAP_INTERNAL ? freeInternal : freeExternal;
}
inline size_t heap_caps_get_largest_free_block(unsigned caps) {
    return caps & MALLOC_CAP_INTERNAL ? largestInternal : freeExternal;
}
