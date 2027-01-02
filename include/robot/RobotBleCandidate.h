#pragma once
#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_ROBOT_CONSOLE && FASTBEE_ROBOT_PROFILE == 6
#include <cstddef>
#include <cstdint>

namespace FastBee::Robot {

// Offline candidate only. A trusted host adapter supplies authenticated link
// observations and a separate local preview permit. No driver, radio, robot
// lease or output API is reachable from this service.
class RobotBleCandidate final {
public:
    enum class Action : uint8_t { Idle, Drive, Aim, Beep, Stop };
    struct Preview {
        Action action = Action::Idle;
        int16_t x = 0, y = 0;
    };
    struct Observation {
        uint64_t peer = 0;          // local, not sent on the wire
        uint32_t generation = 0;    // strictly increasing within this service
        uint32_t sampledMs = 0;
        bool encrypted = false, authenticated = false, permitted = false, exclusive = false;
    };
    struct Link {
        virtual Observation observe() const = 0;
        virtual bool acknowledge(uint32_t generation, uint32_t sequence) = 0;
        virtual bool release(uint32_t generation) = 0;
    protected:
        ~Link() = default;
    };
    enum class State : uint8_t { Idle, Active, Cleanup };
    RobotBleCandidate() = default;
    RobotBleCandidate(const RobotBleCandidate&) = delete;
    RobotBleCandidate& operator=(const RobotBleCandidate&) = delete;
    State state() const { return state_; }
    uint32_t generation() const { return generation_; }
    uint32_t sequence() const { return sequence_; }

    // A single task owns the service and its persistent adapter. Failed release
    // retains this exact generation for explicit retry; it cannot be replaced.
    bool attach(Link& link, uint32_t now) {
        if (state_ != State::Idle) return false;
        const auto o = link.observe();
        if (!valid(o, now) || o.generation <= generation_) return false;
        link_ = &link;
        peer_ = o.peer;
        generation_ = o.generation;
        sequence_ = 0;
        started_ = latest_ = now;
        state_ = State::Active;
        return true;
    }
    bool close() {
        preview_ = {};
        if (!link_) return true;
        state_ = State::Cleanup;
        if (!link_->release(generation_)) return false;
        link_ = nullptr;
        peer_ = 0;
        state_ = State::Idle;
        return true;
    }

    // No buffering or reassembly. One little-endian 14-byte write fits a
    // default ATT payload. Arrival time is sampled locally before dispatch.
    bool receive(const uint8_t* data, size_t length, uint32_t arrival, uint32_t now) {
        if (!current(now)) return false;
        if (!data || length != 14 || data[0] != 1 || word(data + 2) != generation_ ||
            sequence_ == UINT32_MAX || word(data + 6) != sequence_ + 1 ||
            now-arrival > 50 || now-started_ < now-arrival) return reject();
        const auto action = static_cast<Action>(data[1]);
        const int16_t x = value(data + 10), y = value(data + 12);
        if (action == Action::Stop) return !x && !y ? close() : reject();
        if (sequence_ && (arrival-latest_ < 50 || arrival-latest_ > 200)) return reject();
        switch (action) {
            case Action::Drive: // virtual mm/s and mrad/s
                if (x < -250 || x > 250 || y < -1000 || y > 1000) return reject();
                break;
            case Action::Aim: // virtual degrees
                if (x < -90 || x > 90 || y < -90 || y > 20) return reject();
                break;
            case Action::Beep: // visual duration only, milliseconds
                if (x < 1 || x > 100 || y) return reject();
                break;
            default: return reject();
        }
        if (!link_->acknowledge(generation_, ++sequence_)) return reject();
        latest_ = arrival;
        if (!current(now)) return false;
        preview_ = {action, x, y};
        return true;
    }

    Preview poll(uint32_t now) {
        if (!current(now)) return {};
        if (preview_.action == Action::Beep && now-latest_ >= uint32_t(preview_.x)) preview_ = {};
        return preview_;
    }

private:
    Link* link_ = nullptr;
    uint64_t peer_ = 0;
    uint32_t generation_ = 0, sequence_ = 0, started_ = 0, latest_ = 0;
    State state_ = State::Idle;
    Preview preview_{};
    static uint32_t word(const uint8_t* p) {
        return p[0] | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
    }
    static int16_t value(const uint8_t* p) {
        const int n = p[0] | (int(p[1]) << 8);
        return int16_t(n >= 32768 ? n - 65536 : n);
    }
    static bool valid(const Observation& o, uint32_t now) {
        return o.peer && o.generation && now-o.sampledMs <= 50 && o.encrypted &&
               o.authenticated && o.permitted && o.exclusive;
    }
    bool reject() {
        close();
        return false;
    }
    bool current(uint32_t now) {
        if (state_ != State::Active) return false;
        const auto o = link_->observe();
        if (!valid(o, now) || o.peer != peer_ || o.generation != generation_ ||
            now-started_ >= 30000 || now-latest_ >= 200) return reject();
        return true;
    }
};
} // namespace FastBee::Robot
#endif
