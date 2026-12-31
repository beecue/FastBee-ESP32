#pragma once

#include <ArduinoJson.h>

namespace FastBee {

class DenyAllocation final : public ArduinoJson::Allocator {
public:
    void* allocate(size_t) override { return nullptr; }
    void deallocate(void*) override {}
    void* reallocate(void*, size_t) override { return nullptr; }
};

inline bool failAllocation = false;
inline JsonDocument makeJsonDocument() {
    static DenyAllocation allocator;
    if (failAllocation) return JsonDocument(&allocator);
    return JsonDocument();
}

}  // namespace FastBee
