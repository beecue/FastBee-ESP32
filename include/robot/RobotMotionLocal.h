#pragma once
#include "core/FeatureFlags.h"

#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && (FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY)
#include <stdint.h>

namespace FastBee::Robot {

// Only a commissioned local input provider can produce a new edge. A held
// input can refresh its current grant, never acquire after a lost grant.
struct RobotMotionRuleSample {
    uint64_t actor = 0, revision = 0, stampUs = 0;
    uint32_t epoch = 0;
    bool begin = false;
    float speedMps = 0, yawRadps = 0;
};

class RobotMotionRulePort {
public:
    using Current = bool (*)(void*, const RobotMotionRuleSample&);
    bool poll(void* context, Current current);
private:
    uint64_t actor_ = 0, generation_ = 0, lastStamp_ = 0, revision_ = 0;
    uint32_t sequence_ = 0;
};

#if FASTBEE_ENABLE_SCREEN_UI
// All strings refer to the visible saved snapshot and expire on return.
struct RobotMotionContact {
    uint32_t revision;
    uint8_t ordinal;
    const char* pageId;
    const char* cardId;
    const char* title;
    const char* controlRef;
};

class RobotMotionTouchPort {
public:
    bool pressed(const RobotMotionContact& contact, uint64_t sampledUs, bool begin);
    void cancel();
    bool active() const { return generation_ != 0; }
    bool current(uint32_t revision) const { return active() && (actor_ >> 32) == revision; }
private:
    uint64_t actor_ = 0, generation_ = 0, lastStamp_ = 0;
    uint32_t sequence_ = 0;
};
#endif
} // namespace FastBee::Robot
#endif
