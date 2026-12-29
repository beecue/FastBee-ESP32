#pragma once
#include <atomic>

namespace FastBee {
// One protocol service port. A std::map node keeps its address until erase.
// Take the identity under the PM mutex together with the snapshot, and reject
// mutation/erase while held. Never dereference the identity outside that lock.
class ModbusUartBinding {
public:
    ModbusUartBinding() = default;
    ModbusUartBinding(const ModbusUartBinding&) = delete;
    ModbusUartBinding& operator=(const ModbusUartBinding&) = delete;
    ~ModbusUartBinding() { release(); }

    bool claim(const void* node) {
        const void* empty = nullptr;
        if (!node || mine_ || !bound_.compare_exchange_strong(empty, node)) return false;
        mine_ = node;
        return true;
    }
    bool transferTo(ModbusUartBinding& next) {
        if (next.mine_ || !mine_) return false;
        next.mine_ = mine_;
        mine_ = nullptr;
        return true;
    }
    void release() {
        if (!mine_) return;
        const void* node = mine_;
        mine_ = nullptr;
        bound_.compare_exchange_strong(node, nullptr);
    }
    bool owns() const { return matches(mine_); }
    static bool matches(const void* node) { return node && bound_.load() == node; }
    static bool active() { return bound_.load() != nullptr; }

private:
    inline static std::atomic<const void*> bound_{nullptr};
    const void* mine_ = nullptr;
};
} // namespace FastBee
