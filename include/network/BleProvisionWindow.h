#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace FastBee {
// All operations are called under the owner's short critical section.
// A disconnect cancels unclaimed data. A committed WiFi change is never replayed.
class BleProvisionWindow {
public:
    static constexpr uint32_t windowMs = 120000;
    static constexpr uint32_t joinMs = 45000;
    static constexpr size_t limit = 512;
    static constexpr uint16_t none = 0xffff;
    enum class State : uint8_t { Idle, Starting, Advertising, Connected, Received, Applying, Joining, Result, Closing };
    State state = State::Idle;
    uint16_t peer = none;
    bool persisted = false, joined = false, committing = false;
    uint32_t since = 0;

    bool open(uint32_t now) {
        if (state != State::Idle || committing) return false;
        persisted = joined = false;
        peer = none;
        state = State::Starting;
        since = now;
        return true;
    }
    bool expired(uint32_t now) const { return now - since >= windowMs; }
    bool connect(uint16_t id, uint32_t now) {
        if (state != State::Advertising || id == none || expired(now)) return false;
        peer = id;
        state = State::Connected;
        return true;
    }
    void disconnect(uint16_t id) {
        if (id != peer || id == none) return;
        peer = none;
        if (state >= State::Connected && state <= State::Joining) close();
    }
    bool receive(uint16_t id, bool secure, const uint8_t* p, size_t n, uint32_t now) {
        if (state != State::Connected || peer != id || !secure || expired(now) ||
            !p || !n || n > limit || memchr(p, 0, n)) return false;
        memcpy(buffer, p, n);
        buffer[n] = 0;
        used = n;
        state = State::Received;
        return true;
    }
    size_t take(char (&dest)[limit + 1], uint32_t now) {
        if (state != State::Received || peer == none || expired(now)) return 0;
        state = State::Applying;
        const size_t count = used;
        memcpy(dest, buffer, count + 1);
        clear();
        return count;
    }
    void submitted(bool ok, uint32_t now) {
        if (state != State::Applying) return;
        state = ok ? State::Joining : State::Result;
        since = now;
    }
    bool claimCommit(uint32_t now) {
        if (state != State::Joining || peer == none || committing || persisted || now - since >= joinMs)
            return false;
        committing = true;
        return true;
    }
    void committed(bool ok) {
        if (!committing) return;
        committing = false;
        persisted = ok;
    }
    void observe(bool savedAndConnected, uint32_t now, bool failed = false) {
        if (state != State::Joining) return;
        if (!savedAndConnected && !failed && now - since < joinMs) return;
        joined = persisted && savedAndConnected && !failed;
        state = State::Result;
        since = now;
    }
    void close() {
        clear();
        if (state != State::Idle) state = State::Closing;
    }
    void released() {
        clear();
        peer = none;
        state = State::Idle;
    }
private:
    char buffer[limit + 1]{};
    size_t used = 0;
    void clear() {
        volatile char* s = buffer;
        for (size_t i = 0; i < used; ++i) s[i] = 0;
        used = 0;
    }
};
} // namespace FastBee
