#pragma once

#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_DC_MOTOR || FASTBEE_ENABLE_PCNT
#include "core/InternalAtomicWord.h"
#include "core/RuntimeFeatureManager.h"
#include "robot/DriveResources.h"
#include "robot/RobotAxisRuntime.h"
#if FASTBEE_ENABLE_PID_CONTROL
#include "core/RuleOutputIdentity.h"
#endif
#include <atomic>
#include <esp_timer.h>

namespace FastBee::Robot {

// Supply this same boot-lifetime object to the IDF adapters and to
// bindRobotAxis / submitRobotAxisTarget / resetRobotAxisEmergency. The
// underlying board owns the physical watchdog, dominant trip and pin mux.
// As in RobotAxisRuntime, only trip() can race the serialized PM calls.
class DriveAxisGuard final : public RobotAxisAuthority, public DrivePinGuard {
public:
    DriveAxisGuard(RobotAxisAuthority& authority, DrivePinGuard& pins)
        : authority_(authority), pins_(pins) {}

    RobotAxisSafety observe(const RobotAxisBoard& board) const override {
        return authority_.observe(board);
    }

    bool claim(const RobotAxisBoard& board) override {
        // A PSRAM-backed atomic can wait in the emergency path on Xtensa.
        if (board_ || !atomicStorageDoesNotWait(tripped_) || !board.leaseTimeoutUs ||
            (board.kind != RobotAxisKind::Duty && board.kind != RobotAxisKind::Speed &&
             board.kind != RobotAxisKind::Counter)) return false;
        // Only a new, explicitly reviewed claim can clear a prior cancellation.
        // Never clear one racing the board claim or a later gate write.
        tripped_.store(false);
        if (!authority_.claim(board)) {
            tripped_.store(true);
            return false;
        }
        // Start no later than the service's session clock. Repeated commands
        // and observations cannot extend this absolute lease.
        started_ = uint64_t(esp_timer_get_time());
        board_ = &board;
        return true;
    }

    bool current(const RobotAxisBoard& board) const override {
        if (board_ != &board || tripped_.load() || !authority_.current(board)) return false;
#if FASTBEE_ENABLE_PID_CONTROL
        if (board.ruleEpoch && !RuleOutputIdentity::matches(board.ruleEpoch)) return false;
#endif
        return uint64_t(esp_timer_get_time()) - started_ < board.leaseTimeoutUs && !tripped_.load();
    }

    void trip() override {
        tripped_.store(true);
        authority_.trip();
    }

    bool release(const RobotAxisBoard& board) override {
        if (board_ != &board || held_ || !authority_.release(board)) return false;
        board_ = nullptr;
        tripped_.store(true);
        return true;
    }

    bool physicalResetConfirmed(const RobotAxisBoard& board) const override {
        return !board_ && authority_.physicalResetConfirmed(board);
    }

#if FASTBEE_ENABLE_PID_CONTROL
    RobotAxisRuleRead readPidRule(const RobotAxisBoard& board, RobotAxisRuleTarget& input) override {
        if (board.kind != RobotAxisKind::Speed || !board.ruleEpoch || !current(board))
            return RobotAxisRuleRead::Revoked;
        return authority_.readPidRule(board, input);
    }
#endif

    bool reserve(const Handle& h, const ResourceClaim& claim) override {
        if (!board_ || !current(*board_) || h.slot >= RobotResourceLeases::capacity ||
            (held_ & (1U << h.slot)) || !matches(h, claim) || !pins_.reserve(h, claim)) return false;
        held_ |= 1U << h.slot;
        return true;
    }

    bool current(const Handle& h) const override {
        // Ownership is needed even after emergency, timeout and feature off.
        return board_ && h.slot < RobotResourceLeases::capacity && (held_ & (1U << h.slot)) && pins_.current(h);
    }

    bool operationAllowed(const Handle& h) const override {
        if (!board_ || tripped_.load() || !pins_.operationAllowed(h) ||
            !RuntimeFeatureManager::instance().shouldEnable("robot")) return false;
        const auto safety = observe(*board_);
        if (safety.emergencyLatched) {
            emergencyRobotAxes();
            return false;
        }
        return safety.hardwareVerified && safety.humanAuthorized && safety.interlocksOk &&
            safety.approval == board_->approval && safety.stampUs &&
            uint64_t(esp_timer_get_time()) - safety.stampUs < board_->maxSafetyAgeUs && current(*board_);
    }

    bool release(const Handle& h, bool clean) override {
        if (!board_ || h.slot >= RobotResourceLeases::capacity || !(held_ & (1U << h.slot)) ||
            !pins_.release(h, clean) || !clean) return false;
        held_ &= ~(1U << h.slot);
        return true;
    }

private:
    bool matches(const Handle& h, const ResourceClaim& claim) const {
#if FASTBEE_ENABLE_MOTOR_CLOSED_LOOP
        if (board_->kind == RobotAxisKind::Speed) {
            const auto& wheel = board_->speed.layout.wheel[0];
            const auto owner = claim.kind == ResourceKind::MCPWM_OPERATOR ? wheel.motorId : wheel.feedbackId;
            if (h.owner != owner) return false;
        }
#endif
#if FASTBEE_ENABLE_DC_MOTOR
        if (claim.kind == ResourceKind::MCPWM_OPERATOR)
            return board_->kind != RobotAxisKind::Counter && h.slot == 4 + board_->motorSlot;
#endif
#if FASTBEE_ENABLE_PCNT
        if (claim.kind == ResourceKind::PCNT_UNIT)
            return board_->kind != RobotAxisKind::Duty && h.slot == board_->counterSlot &&
                claim.pins[0] == board_->counter.pinA && claim.pins[1] == board_->counter.pinB;
#endif
        return false;
    }

    RobotAxisAuthority& authority_;
    DrivePinGuard& pins_;
    const RobotAxisBoard* board_ = nullptr;
    uint64_t started_ = 0;
    uint16_t held_ = 0;
    std::atomic<bool> tripped_{true};
};

} // namespace FastBee::Robot
#endif
