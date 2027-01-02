#pragma once

#include <cstdint>

namespace FastBee::Camera {

// One owner per instance. Supply monotonic milliseconds, including on missing frames.
class Presence {
public:
    enum class State { Unknown, Empty, Occupied };
    enum Event : uint8_t { Enter = 1, Leave = 2, Stay = 4, Absent = 8, CountReached = 16 };

    bool configure(uint32_t hours, uint32_t threshold, uint32_t staleMs,
                   uint32_t stayMs = 60000, uint32_t absentMs = 60000) {
        if (!hours || !threshold || !staleMs || !stayMs || !absentMs) return false;
        const uint64_t period = hours * 3600000ULL;
        if (period != period_ || threshold != threshold_) count_ = 0;
        period_ = period;
        threshold_ = threshold;
        if (staleMs != staleMs_) invalidate();
        staleMs_ = staleMs;
        stayMs_ = stayMs;
        absentMs_ = absentMs;
        return true;
    }

    void invalidate() {
        state_ = State::Unknown;
        positives_ = 0;
        clearing_ = false;
        notified_ = false;
        sampled_ = false;
    }

    void disarm() {
        invalidate();
        armed_ = false;
        count_ = 0;
    }

    void arm() { armed_ = period_ != 0; }

    void tick(uint64_t now) {
        if (count_ && now >= start_ && now - start_ >= period_) count_ = 0;
        if (sampled_ && now >= last_ && now - last_ >= staleMs_) invalidate();
    }

    uint8_t sample(uint64_t now, bool person) {
        if (!armed_ || (sampled_ && now <= last_) || (count_ && now < start_)) return 0;
        tick(now);
        sampled_ = true;
        last_ = now;
        if (person) {
            clearing_ = false;
            if (state_ != State::Occupied) {
                if (++positives_ < 2) return 0;
                const bool entered = state_ == State::Empty;
                transition(State::Occupied, now);
                if (!entered) return 0;
                if (!count_) start_ = now;
                if (count_ == UINT32_MAX) return Enter;
                ++count_;
                return count_ == threshold_ ? Enter | CountReached : Enter;
            }
        } else {
            positives_ = 0;
            if (state_ != State::Empty) {
                if (!clearing_) {
                    clearing_ = true;
                    emptySince_ = now;
                }
                if (now - emptySince_ < 5000) return 0;
                const bool left = state_ == State::Occupied;
                transition(State::Empty, now);
                return left ? Leave : 0;
            }
        }
        const bool occupied = state_ == State::Occupied;
        if (notified_ || now - since_ < (occupied ? stayMs_ : absentMs_)) return 0;
        notified_ = true;
        return occupied ? Stay : Absent;
    }

    State state() const { return state_; }
    uint64_t validUntil() const { return sampled_ && state_ != State::Unknown ? last_ + staleMs_ : 0; }
    uint32_t seconds(uint64_t now) const {
        if (now < since_ || now >= validUntil()) return 0;
        const auto elapsed = (now - since_) / 1000;
        return elapsed > UINT32_MAX ? UINT32_MAX : uint32_t(elapsed);
    }
    uint32_t count() const { return count_; }
    uint64_t remaining(uint64_t now) const {
        return count_ && now >= start_ && now - start_ < period_ ? period_ - (now - start_) : 0;
    }

private:
    void transition(State next, uint64_t now) {
        state_ = next;
        since_ = now;
        notified_ = clearing_ = false;
        positives_ = 0;
    }

    uint64_t last_ = 0, since_ = 0, emptySince_ = 0, start_ = 0, period_ = 0;
    uint32_t threshold_ = 0, count_ = 0, staleMs_ = 0, stayMs_ = 0, absentMs_ = 0;
    State state_ = State::Unknown;
    uint8_t positives_ = 0;
    bool clearing_ = false, notified_ = false, sampled_ = false, armed_ = false;
};

}  // namespace FastBee::Camera
