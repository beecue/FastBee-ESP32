#pragma once

#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_PID_CONTROL
#include "core/NativeOutputControl.h"
#include "robot/MotionAdmission.h"
#include "robot/MotionPower.h"
#include <atomic>
#include <cstring>

namespace FastBee::Robot {

// Single-axis reservation, serialized by the existing PM recursive mutex.
// Keep it between samples. An ordinary operation ends after one synchronous
// write and cannot by itself exclude a new producer in that interval.
class MotionPwm {
public:
    // Called only at local board registration before Web startup. Keep this
    // exclusion for the boot, including failed review and idle/off periods.
    // Editable drafts and arbitrary GPIO numbers never reserve a channel.
    static void protect(const char (&id)[32], uint8_t pin) {
        if (!id[0] || id[31] || protectedId_.load()) return;
        registeredPin_ = pin;
        std::memcpy(registeredId_, id, sizeof(registeredId_));
        protectedId_.store(registeredId_);
    }
    static bool protectedPin(uint8_t pin) {
        return pin != 0xff && protectedId_.load() && pin == registeredPin_;
    }
    static bool protectedOutput(const char* id) {
        auto* bound = protectedId_.load();
        return bound && id && !std::strcmp(bound, id);
    }
    // One synchronous PM initialization, under the session and PM locks.
    // General producer and lifecycle checks never waive the reservation.
    static bool initializing(const char* id);
    // PM records a new attachment before the first duty write. Even an
    // initialization that subsequently fails must retire that exact lease.
    static bool attached(const char* id);
    static bool retiring(const char* id) {
        return owner_ && id && owner_->retiring_ == id && owner_->attached_;
    }
    bool initialize();
    bool retire();
    static bool claimed(const char* id) {
        return owner_ && id && !std::strcmp(owner_->id_, id);
    }
    static bool allows(const char* id, const OrdinaryControlContext& operation) {
        if (!claimed(id)) return !protectedOutput(id);
        return owner_->writing_ == &operation && owner_->current();
    }
    static bool allowsCommit(const char* id, const OrdinaryControl::Permit& permit) {
        if (!claimed(id)) return !protectedOutput(id);
        const auto* op = owner_->writing_;
        return op && permit.operation && permit.generation && op->request.operation == permit.operation &&
               OrdinaryControl::sameActor(op->request.actor, permit.actor) && owner_->current();
    }

    bool reserve(const char* id, const RobotAxisBoard& board, RobotAxisAuthority& authority) {
        if (owner_ || !id || !*id) return false;
        board_ = &board;
        authority_ = &authority;
        if (!current(false)) return false;
        id_ = id; // boot-lifetime board binding
        owner_ = this;
        return true;
    }
    void release() {
        if (owner_ == this) owner_ = nullptr;
    }

    template<class Submit>
    bool write(const OrdinaryControlContext& operation, Submit submit) {
        if (owner_ != this || writing_ || !current()) return false;
        writing_ = &operation;
        const bool ok = submit();
        writing_ = nullptr;
        return ok;
    }

private:
    bool current(bool requireArmed = true) const;
    inline static uint8_t registeredPin_ = 0xff;
    inline static char registeredId_[32]{};
    inline static std::atomic<const char*> protectedId_{nullptr};
    inline static MotionPwm* owner_ = nullptr;
    const RobotAxisBoard* board_ = nullptr;
    RobotAxisAuthority* authority_ = nullptr;
    const char* id_ = nullptr;
    const char* initializing_ = nullptr;
    const char* retiring_ = nullptr;
    bool attached_ = false;
    const OrdinaryControlContext* writing_ = nullptr;
};
}  // namespace FastBee::Robot
#endif
