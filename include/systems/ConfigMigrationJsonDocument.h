#pragma once
#include <ArduinoJson.h>
#include <esp_heap_caps.h>
#include <algorithm>
#include <cstdio>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace FastBee { namespace ConfigMigration {
class MigrationJsonAllocator final : public ArduinoJson::Allocator {
    struct alignas(std::max_align_t) Header { size_t bytes; };
    static bool admitted(size_t bytes) {
        constexpr size_t reserve = 32768;
        if (bytes > std::numeric_limits<size_t>::max() - sizeof(Header) ||
            bytes + sizeof(Header) > std::numeric_limits<size_t>::max() - reserve) return false;
        const size_t required = bytes + sizeof(Header);
        const bool ok = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= required + reserve &&
               heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= required;
        if (!ok) std::printf("[Migration] JSON allocation rejected: required=%u free=%u largest=%u\n",
            (unsigned)(required + reserve), (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
            (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        return ok;
    }
public:
    void* allocate(size_t size) override {
        if (!admitted(size)) return nullptr;
        auto* block = static_cast<Header*>(heap_caps_malloc(size + sizeof(Header), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));

        if (block) block->bytes = size;
        return block ? block + 1 : nullptr;
    }
    void deallocate(void* pointer) override {
        if (pointer) heap_caps_free(static_cast<Header*>(pointer) - 1);
    }
    void* reallocate(void* pointer, size_t size) override {
        if (!pointer) return allocate(size);
        auto* block = static_cast<Header*>(pointer) - 1;
        if (size <= block->bytes) {
            block->bytes = size;
            return pointer;
        }
        if (!admitted(size)) return nullptr;
        block = static_cast<Header*>(heap_caps_realloc(block, size + sizeof(Header), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));

        if (block) block->bytes = size;
        return block ? block + 1 : nullptr;
    }
};

class MigrationJsonDocument : public ArduinoJson::JsonDocument {
    static ArduinoJson::Allocator& allocator() {
        static MigrationJsonAllocator instance;
        return instance;
    }
public:
    MigrationJsonDocument() : ArduinoJson::JsonDocument(&allocator()) {}
    MigrationJsonDocument(const MigrationJsonDocument&) = delete;
    MigrationJsonDocument& operator=(const MigrationJsonDocument&) = delete;
};

}} // namespace FastBee::ConfigMigration
