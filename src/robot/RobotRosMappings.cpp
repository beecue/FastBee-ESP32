#include "robot/RobotRosMappings.h"
#if defined(FASTBEE_ENABLE_MICRO_ROS) && FASTBEE_ENABLE_MICRO_ROS
#include "MicroRosValidation.h"
#include <cstring>

namespace FastBee::Robot {
namespace {

using Type = MicroRosType;
using Unit = RobotRosUnit;

bool same(const char* a, const char* b) { return std::strcmp(a, b) == 0; }

template <size_t N, size_t M>
bool copyField(char (&to)[N], const char (&from)[M]) {
    static_assert(M <= N, "ROS draft field exceeds client storage");
    const auto* end = static_cast<const char*>(std::memchr(from, 0, M));
    if (!end) return false;
    std::memcpy(to, from, size_t(end - from) + 1);
    return true;
}

const char* copyEndpoint(const RobotRosConfig& draft, MicroRosConfig& config) {
    if (!std::memchr(draft.transport, 0, sizeof(draft.transport))) return "ROS_TRANSPORT_UNAVAILABLE";
#if FASTBEE_ENABLE_MICRO_ROS_UDP
    if (!same(draft.transport, "udp")) return "ROS_TRANSPORT_UNAVAILABLE";
    if (!copyField(config.host, draft.host)) return "ROS_ENDPOINT_INVALID";
    config.port = draft.port;
#else
    if (!same(draft.transport, "serial")) return "ROS_TRANSPORT_UNAVAILABLE";
    // Serial drafts have a default port, but the client must receive no UDP endpoint.
    if (draft.host[0]) return "unexpected-udp-endpoint";
#endif
    if (!copyField(config.node, draft.node) || !copyField(config.nameSpace, draft.nameSpace))
        return "ROS_NODE_INVALID";
    config.domain = draft.domain;
    return nullptr;
}

bool compatible(const MicroRosMapping& mapping, Unit unit) {
    // Reserved topic names retain their meaning under a robot namespace.
    const char* leaf = std::strrchr(mapping.topic, '/');
    if (!leaf) return false;
    ++leaf;
    const auto type = mapping.type;
    const bool sub = mapping.subscribe;
    if (same(mapping.source, "uptimeSeconds") && (sub || type != Type::Float32 || unit != Unit::Seconds))
        return false;
    if (same(leaf, "tf") || same(leaf, "tf_static") || same(leaf, "odom")) return false;
    if (same(leaf, "cmd_vel") && (!sub || type != Type::Twist)) return false;
    if (same(leaf, "imu") && (sub || type != Type::Imu)) return false;
    if (same(leaf, "odom_raw") && (sub || type != Type::Odometry)) return false;
    if (same(leaf, "scan") && (sub || type != Type::LaserScan)) return false;
    if (same(leaf, "beep")) return sub && type == Type::UInt16 && unit == Unit::BeepCode;
    if (same(leaf, "servo_s1") || same(leaf, "servo_s2"))
        return sub && type == Type::Int32 && unit == Unit::SignedDegrees;
    switch (type) {
#if FASTBEE_ENABLE_MICRO_ROS_SCALAR
        case Type::Bool: return unit == Unit::Boolean;
        case Type::UInt16: return unit == Unit::Count || (sub && unit == Unit::BeepCode);
        case Type::Int32: return unit == Unit::Count || (sub && unit == Unit::SignedDegrees);
        case Type::Float32:
            return unit == Unit::Seconds || unit == Unit::Volts || unit == Unit::Metres || unit == Unit::Celsius;
#endif
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
        case Type::Twist: return sub && unit == Unit::TwistSI;
#endif
#if FASTBEE_ENABLE_MICRO_ROS_SENSORS
        case Type::Imu: return !sub && unit == Unit::ImuSI;
#endif
#if FASTBEE_ENABLE_MICRO_ROS_ODOMETRY
        case Type::Odometry: return !sub && unit == Unit::OdometrySI;
#endif
#if FASTBEE_ENABLE_MICRO_ROS_SCAN && FASTBEE_ENABLE_MICRO_ROS_UDP
        case Type::LaserScan: return !sub && unit == Unit::ScanSI;
#endif
        default: return false;
    }
}

}  // namespace

#if FASTBEE_ROS_MULTI
const char* compileRobotMappings(const RobotRosConfig& draft, MicroRosConfig& result) {
    if (draft.mappingCount > draft.capacity) return "ROS_MAPPING_CAPACITY";
    if (const char* error = copyEndpoint(draft, result)) return error;
    result.count = draft.mappingCount;
    if (!result.count) return nullptr;  // An empty draft never starts a session.
    for (uint8_t i = 0; i < result.count; ++i) {
        const auto& item = draft.mappings[i];
        auto& m = result.mappings[i];
        m = {};
        if (!copyField(m.source, item.source) || !copyField(m.topic, item.topic) ||
            m.topic[0] != '/' || item.direction[3] || item.type[9]) return "ROS_MAPPING_INVALID";
        m.subscribe = same(item.direction, "sub");
        if (!m.subscribe && !same(item.direction, "pub")) return "ROS_MAPPING_INVALID";
        m.type = microRosType(item.type);
        if (m.type == Type::Invalid) return "ROS_TYPE_UNAVAILABLE";
        m.hz = item.hz;
        for (uint8_t n = 0; n < i; ++n) {
            const auto& prior = result.mappings[n];
            if (same(prior.topic, m.topic)) return "ROS_TOPIC_CONFLICT";
            if (m.subscribe == prior.subscribe && same(prior.source, m.source)) return "ROS_SOURCE_CONFLICT";
        }
        const char* leaf = std::strrchr(m.topic, '/') + 1;
        if (m.subscribe) {
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
            if (!same(m.source, leaf)) return "ROS_BINDING_MISMATCH";
            const bool drive = same(leaf, "cmd_vel") && m.type == Type::Twist;
            const bool horn = same(leaf, "beep") && m.type == Type::UInt16;
            const bool servo = (same(leaf, "servo_s1") || same(leaf, "servo_s2")) && m.type == Type::Int32;
            if (!drive && !horn && !servo) return "ROS_BINDING_MISMATCH";
            m.maxAgeMs = 100;
#else
            return "ROS_CONTROL_UNAVAILABLE";
#endif
            continue;
        }
        if (same(leaf, "tf") || same(leaf, "tf_static") || same(leaf, "odom") || same(leaf, "cmd_vel") ||
            same(leaf, "beep") || same(leaf, "servo_s1") || same(leaf, "servo_s2") ||
            (same(leaf, "odom_raw") && !same(m.source, "base")) ||
            (same(leaf, "imu") && !same(m.source, "imu")) ||
            (same(leaf, "battery") && !same(m.source, "battery")) ||
            (same(leaf, "scan") && !same(m.source, "scan"))) return "ROS_TOPIC_CONFLICT";
        switch (m.type) {
            case Type::Imu:
                if (!same(m.source, "imu")) return "ROS_BINDING_MISMATCH";
                m.maxAgeMs = 100;
                break;
            case Type::LaserScan:
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
                return "serial-scan-unverified";
#else
                if (!same(m.source, "scan")) return "ROS_BINDING_MISMATCH";
                m.maxAgeMs = 250;
                break;
#endif
            case Type::Odometry:
                if (!same(m.source, "base")) return "ROS_BINDING_MISMATCH";
                m.maxAgeMs = 59;
                break;
            case Type::Float32:
                if (same(m.source, "uptimeSeconds")) break;
#if FASTBEE_ENABLE_ROBOT_BATTERY
                if (same(m.source, "battery")) break;
#endif
                [[fallthrough]];
            case Type::Int32:
            case Type::UInt16:
            case Type::Bool:
                if (std::strncmp(m.source, "cache.", 6) || !m.source[6] || same(m.source + 6, ".") ||
                    same(m.source + 6, "..")) return "ROS_SOURCE_UNAVAILABLE";
                break;
            default: return "ROS_BINDING_MISMATCH";
        }
    }
    return MicroRosValidation::mappings(result, true);
}
#endif

RobotRosReview RobotRosMappingPreview::compile(const RobotRosConfig& endpoint, JsonArrayConst mappings,
                                               RobotRosTier tier, RobotRosLookup lookup, const void* context) {
    const char* gate = preflightRobotMappings(mappings, tier);
    if (!gate) return {false, "ROS_PREVIEW_TIER_REQUIRED"};
    if (!same(gate, "ROS_TIER_NOT_ADMITTED")) return {false, gate};
    if (!lookup) return {false, "ROS_LOOKUP_REQUIRED"};

    RobotRosMappingPreview next;
    auto& config = next.config_;
    if (const char* error = copyEndpoint(endpoint, config)) return {false, error};
    if (!mappings.size() || mappings.size() > capacity) return {false, "mapping-count"};
    // Preflight validated exact keys, lengths, integer ranges and embedded NULs.
    // Finish copying before the first lookup. No JSON references are retained.
    for (JsonVariantConst item : mappings) {
        auto& m = config.mappings[config.count++];
        m.type = microRosType(item["type"].as<const char*>());
        if (m.type == Type::Invalid) return {false, "ROS_TYPE_UNAVAILABLE"};
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL && FASTBEE_ENABLE_MICRO_ROS_SCAN
        if (m.type == Type::LaserScan) return {false, "serial-scan-unverified"};
#endif
        m.subscribe = item["direction"].as<JsonString>() == JsonString("sub");
        m.hz = item["hz"].as<uint8_t>();
        const auto topic = item["topic"].as<JsonString>();
        const auto source = item["source"].as<JsonString>();
        if (topic.size() >= sizeof(m.topic) || source.size() >= sizeof(m.source))
            return {false, "ROS_MAPPING_INVALID"};
        std::memcpy(m.topic, topic.c_str(), topic.size());
        std::memcpy(m.source, source.c_str(), source.size());
        m.topic[topic.size()] = m.source[source.size()] = 0;
    }

    uint32_t targets[capacity]{};
    for (uint8_t i = 0; i < config.count; ++i) {
        auto& m = config.mappings[i];
        RobotRosBinding binding;
        if (!lookup(context, m, binding) || !binding.available) return {false, "ROS_BINDING_UNAVAILABLE"};
        if (!binding.permitted) return {false, "ROS_BINDING_DENIED"};
        if (binding.type != m.type || binding.subscribe != m.subscribe || !compatible(m, binding.unit))
            return {false, "ROS_BINDING_MISMATCH"};
        if (m.hz > binding.maxHz) return {false, "ROS_RATE_INVALID"};
        if (!binding.maxAgeMs || binding.ageMs > binding.maxAgeMs) return {false, "ROS_BINDING_STALE"};
        if (m.subscribe) {
            if (!binding.targetId) return {false, "ROS_TARGET_REQUIRED"};
            for (uint8_t n = 0; n < i; ++n)
                if (targets[n] == binding.targetId) return {false, "duplicate-destination"};
            targets[i] = binding.targetId;
        }
        m.maxAgeMs = binding.maxAgeMs;
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
        if (m.type == Type::Twist) {
            m.maxSpeedMps = binding.maxSpeedMps;
            m.maxYawRadps = binding.maxYawRadps;
        }
#endif
        next.units_[i] = binding.unit;
    }
    if (const char* error = microRosValidate(config)) return {false, error};
    *this = next;
    return {true, gate};
}

}  // namespace FastBee::Robot
#endif
