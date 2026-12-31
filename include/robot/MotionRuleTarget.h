#pragma once
#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_PID_CONTROL
#include <stddef.h>
#include <stdint.h>

namespace FastBee::Robot {
enum class MotionRuleSource : uint8_t { Disabled, Interval, Button };
constexpr size_t MotionRuleSlots = 3; // MAX_TRIGGERS_PER_RULE in the rule engine

// Presets belong to the immutable reviewed axis binding. A trigger can only
// select its own slot. Neither the event payload nor the action value is used.
struct MotionRulePreset {
    MotionRuleSource source = MotionRuleSource::Disabled;
    uint16_t unit = 0;
    float target = 0;
};

// Called after the engine commits an accepted local trigger and releases its
// rule lock. No reservation, implicit restart, enqueue, or replay on failure.
bool submitAdmittedPidRule(uint64_t actor, uint64_t revision, uint32_t epoch, size_t slot,
                           MotionRuleSource source, uint64_t triggeredUs);
} // namespace FastBee::Robot
#endif
