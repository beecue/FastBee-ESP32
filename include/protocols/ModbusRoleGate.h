#pragma once

#include <atomic>
#include <cstdint>

namespace FastBee { namespace RtuSlave {
// Only reserve while holding the protocol lifecycle mutex with no live
// handler leases. The one reserving writer releases that mutex for flash I/O.
// A published intent itself is the queue, so a successful save cannot lose
// its stop/restart request to a timed-out second acquisition.
class RoleGate {
public:
    enum class State : uint8_t { Ready, Saving, Restart, Stop, Blocked };

    State state() const { return state_.load(std::memory_order_acquire); }
    bool closed() const { return state() != State::Ready; }
    bool reservable() const {
        const State current = state();
        return current == State::Ready || current == State::Blocked;
    }
    bool reserve(bool leased, bool unresolved, bool stopping = false) {
        // Stop may supersede a queued activation. Restore the pending intent
        // when the stop failed to persist, without reopening the old handler.
        if (leased || unresolved || (!reservable() && !(stopping && state() == State::Restart))) return false;
        previous_ = state();
        state_.store(State::Saving, std::memory_order_release);
        return true;
    }
    void publish(bool saved, bool enabled) {
        state_.store(saved ? (enabled ? State::Restart : State::Stop) : previous_,
                     std::memory_order_release);
    }
    // Called under the lifecycle mutex. Never reopen the old handler after
    // a failed transition, even when the asynchronous restart flags cleared.
    void complete(bool applied) {
        if (state() != State::Saving)
            state_.store(applied ? State::Ready : State::Blocked, std::memory_order_release);
    }

private:
    std::atomic<State> state_{State::Ready};
    State previous_ = State::Ready;
};

}} // namespace FastBee::RtuSlave
