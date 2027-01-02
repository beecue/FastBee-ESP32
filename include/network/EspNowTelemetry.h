#pragma once
#include <stdint.h>
#include <string.h>

namespace FastBee::EspNowTelemetry {
// All supported endpoints use little-endian words. No casts on received buffers.
constexpr uint32_t Period = 10000, Deadline = 2000;
struct Frame {
    uint8_t magic[3] = {'F', 'B', 1};
    uint8_t kind = 0; // 0 = poll, 1 = uptime in seconds
    uint32_t challenge[2]{};
    uint32_t seconds = 0;

    bool valid(bool reply) const {
        return magic[0] == 'F' && magic[1] == 'B' && magic[2] == 1 &&
               kind == (reply ? 1 : 0) && (challenge[0] || challenge[1]) &&
               (reply || !seconds);
    }
};
static_assert(sizeof(Frame) == 16, "Unexpected wire layout");

struct Receiver {
    Frame poll{};
    uint32_t sent = 0, last = 0;
    bool waiting = false, fresh = false;

    bool accept(const Frame& reply, uint32_t now) {
        if (!waiting || now - sent >= Deadline || !reply.valid(true) ||
            memcmp(poll.challenge, reply.challenge, sizeof(poll.challenge))) return false;
        waiting = false;
        last = now;
        fresh = true;
        return true;
    }

    bool expired(uint32_t now) {
        if (!fresh || now - last < 3 * Period) return false;
        fresh = false;
        return true;
    }
};
} // namespace FastBee::EspNowTelemetry
