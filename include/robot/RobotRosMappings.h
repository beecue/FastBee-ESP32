#pragma once

// This optional adapter is selected by an explicit compiler flag. Avoid
// pulling in FeatureFlags.h's JSON types when it is absent.
#if defined(FASTBEE_ENABLE_MICRO_ROS) && FASTBEE_ENABLE_MICRO_ROS
#include "core/FeatureFlags.h"
#include "robot/MicroRosClient.h"
#include "robot/RobotConfig.h"

namespace FastBee::Robot {

#if FASTBEE_ROS_MULTI
// Used by the persisted draft and the actual Agent task. This only selects
// compiled sources and budgets. Live bindings and output permits are separate.
const char* compileRobotMappings(const RobotRosConfig& draft, MicroRosConfig& result);
#endif

enum class RobotRosUnit : uint8_t {
    Unknown, Boolean, Count, Seconds, Volts, Metres, Celsius, BeepCode, SignedDegrees,
    TwistSI, ImuSI, OdometrySI, ScanSI
};

// Read-only facts for the exact (source, topic, direction, type) in a local
// snapshot. Nothing here grants an output lease or authorizes a live session.
struct RobotRosBinding {
    MicroRosType type = MicroRosType::Invalid;
    RobotRosUnit unit = RobotRosUnit::Unknown;
    bool subscribe = false;
    bool available = false;
    bool permitted = false;
    uint8_t maxHz = 0;
    uint32_t ageMs = UINT32_MAX;  // Sample age, or age of the target readiness check.
    uint16_t maxAgeMs = 0;
    uint32_t targetId = 0;  // Same nonzero ID for aliases of a single output.
    float maxSpeedMps = 0;
    float maxYawRadps = 0;
};

using RobotRosLookup = bool (*)(const void*, const MicroRosMapping&, RobotRosBinding&);

struct RobotRosReview {
    bool prepared;
    const char* reason;  // Always non-null, including ROS_TIER_NOT_ADMITTED on a valid preview.
};

// Offline S6b only. Keep the candidate private so it cannot be passed to start().
// The owner serializes reads/updates and supplies immutable inputs for the call.
class RobotRosMappingPreview final {
public:
    // Only connection fields are read from endpoint. Its trial mapping is never merged.
    RobotRosReview compile(const RobotRosConfig& endpoint, JsonArrayConst mappings, RobotRosTier tier,
                           RobotRosLookup lookup, const void* context);

    const char* host() const { return config_.host; }
    uint16_t port() const { return config_.port; }
    const char* node() const { return config_.node; }
    const char* nameSpace() const { return config_.nameSpace; }
    uint16_t domain() const { return config_.domain; }
    uint8_t count() const { return config_.count; }
    const MicroRosMapping* mapping(size_t i) const { return i < count() ? &config_.mappings[i] : nullptr; }
    RobotRosUnit unit(size_t i) const { return i < count() ? units_[i] : RobotRosUnit::Unknown; }

private:
    static constexpr size_t capacity = sizeof(MicroRosConfig::mappings) / sizeof(MicroRosMapping);
    MicroRosConfig config_;
    RobotRosUnit units_[capacity]{};
};
static_assert(sizeof(RobotRosMappingPreview) <= 1280, "Review offline ROS preview storage");

}  // namespace FastBee::Robot
#endif
