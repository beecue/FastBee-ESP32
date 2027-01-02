#pragma once
#include <cstdlib>
#include <cstdint>

constexpr uint32_t MALLOC_CAP_INTERNAL = 1, MALLOC_CAP_8BIT = 2;
inline size_t testFree = 128 * 1024;
inline size_t testLargest = 96 * 1024;
inline size_t heap_caps_get_free_size(uint32_t) { return testFree; }
inline size_t heap_caps_get_largest_free_block(uint32_t) { return testLargest; }
inline void* heap_caps_malloc(size_t n, uint32_t) { return std::malloc(n); }
inline void heap_caps_free(void* p) { std::free(p); }
