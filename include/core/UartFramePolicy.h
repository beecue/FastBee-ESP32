#pragma once
#include "core/UartFrameCodec.h"
#include "core/MemoryBudget.h"

namespace FastBee { namespace UartFrames {
// Recheck the registered startup floor when the user actually acquires the
// driver, and retain the scheduler's operating floors afterwards.
inline bool hasHeadroom(uint32_t freeBytes, uint32_t largest, uint32_t startupFloor = 0) {
    return freeBytes >= MemoryBudget::PERIPH_EXEC_MIN_DRAM && freeBytes >= startupFloor &&
           largest >= (startupFloor ? MemoryBudget::GUARD_WARN_LARGEST_BLOCK :
                                      MemoryBudget::PERIPH_EXEC_MIN_LARGEST);
}

// A full-document import cannot rebind a protected ID, start a receiver, or
// convert it into a text UART. A new dedicated ID can only be staged disabled.
template<class Config>
bool unchangedBinding(const Config& a, const Config& b) {
    const auto& x = a.params.uart;
    const auto& y = b.params.uart;
    const auto& s = x.frame;
    const auto& t = y.frame;
    return a.enabled == b.enabled && a.pinCount == 2 && b.pinCount == 2 &&
           a.pins[0] == b.pins[0] && a.pins[1] == b.pins[1] &&
           x.baudRate == y.baudRate && x.dataBits == y.dataBits &&
           x.stopBits == y.stopBits && x.parity == y.parity &&
           s.mode == t.mode && s.periodSec == t.periodSec && s.head == t.head &&
           s.fixedLength == t.fixedLength && s.offset == t.offset &&
           s.littleEndian == t.littleEndian && s.node == t.node && s.batch == t.batch;
}

template<class Map, class Candidates, class Type>
bool importAllowed(const Map& existing, const Candidates& proposed, Type uart) {
    size_t retained = 0, protectedCount = 0;
    bool active = false;
    for (const auto& item : existing)
        if (item.second.type == uart && item.second.params.uart.frame.mode) ++protectedCount;
    for (const auto& next : proposed) {
        if (next.type != uart || !next.params.uart.frame.mode) continue;
        if (next.enabled && active) return false;
        active = active || next.enabled;
        const auto old = existing.find(next.id);
        if (old == existing.end()) {
            if (next.enabled) return false;
        } else {
            if (old->second.type != uart || !unchangedBinding(old->second, next)) return false;
            ++retained;
        }
    }
    // The caller has already rejected duplicate IDs.
    return retained == protectedCount;
}
} }
