#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_ROBOT_CONSOLE

#include "robot/RobotConfig.h"
#include "robot/MotionTelemetry.h"
#if FASTBEE_ROS_MULTI
#include "robot/RobotRosMappings.h"
#include <memory>
#include <new>
#endif
#include "systems/ConfigStorage.h"
#include "utils/PsramJsonDocument.h"
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <mutex>

namespace FastBee::Robot {
namespace {

constexpr char kPath[] = "/config/robot.json";

bool only(JsonVariantConst value, std::initializer_list<const char*> names) {
    if (!value.is<JsonObjectConst>()) return false;
    for (JsonPairConst field : value.as<JsonObjectConst>()) {
        bool known = false;
        for (const char* name : names) {
            if (field.key() == JsonString(name)) {
                known = true;
                break;
            }
        }
        if (!known) return false;
    }
    return true;
}

#if FASTBEE_ENABLE_CHASSIS || FASTBEE_ENABLE_MICRO_ROS
template <size_t N>
bool text(JsonVariantConst value, char (&dest)[N]) {
    const JsonString s = value.as<JsonString>();
    if (!s || s.size() >= N || std::memchr(s.c_str(), 0, s.size())) return false;
    std::memcpy(dest, s.c_str(), s.size());
    dest[s.size()] = 0;
    return true;
}

bool digit(char c) { return c >= '0' && c <= '9'; }
bool letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool same(const char* a, const char* b) { return std::strcmp(a, b) == 0; }

bool instanceId(const char* id) {
    if (!*id || same(id, ".") || same(id, "..")) return false;
    for (; *id; ++id) {
        if (!digit(*id) && !letter(*id) && *id != '_' && *id != '-' && *id != '.') return false;
    }
    return true;
}
#endif

#if FASTBEE_ENABLE_CHASSIS
bool number(JsonVariantConst value, float& dest, float low, float high, bool optional) {
    if (optional && value.isUnbound()) {
        dest = 0;
        return true;
    }
    if (!value.is<float>()) return false;
    dest = value.as<float>();
    return std::isfinite(dest) && ((optional && dest == 0) || (dest >= low && dest <= high));
}

const char* parseDrive(JsonVariantConst value, RobotDriveConfig& drive) {
    if (!only(value, {"model", "wheels", "diameterMm", "trackMm", "maxSpeedMps"}) ||
        !text(value["model"], drive.model)) return "DRIVE_INVALID";
    if (same(drive.model, "diff2")) drive.wheelCount = 2;
    else if (same(drive.model, "diff4")) drive.wheelCount = 4;
    else if (same(drive.model, "none")) drive.wheelCount = 0;
    else return "DRIVE_MODEL_INVALID";
#if FASTBEE_ROBOT_PROFILE == 1 || FASTBEE_ROBOT_PROFILE == 5
    if (drive.wheelCount > 2) return "WHEEL_COUNT_INVALID";
#endif
    const bool idle = drive.wheelCount == 0;
    if (!number(value["diameterMm"], drive.diameterMm, 1, 1000, idle) ||
        !number(value["trackMm"], drive.trackMm, 1, 5000, idle) ||
        !number(value["maxSpeedMps"], drive.maxSpeedMps, 0.001f, 10, idle)) return "DRIVE_GEOMETRY_INVALID";
    const auto wheels = value["wheels"].as<JsonArrayConst>();
    if (wheels.isNull() || wheels.size() != drive.wheelCount) return "WHEEL_COUNT_INVALID";
    for (uint8_t i = 0; i < drive.wheelCount; ++i) {
        const auto item = wheels[i];
        auto& wheel = drive.wheels[i];
        if (!only(item, {"motor", "encoder", "reversed"}) ||
            !text(item["motor"], wheel.motor) || !instanceId(wheel.motor) ||
            !text(item["encoder"], wheel.encoder) || !instanceId(wheel.encoder) ||
            !item["reversed"].is<bool>()) return "WHEEL_INVALID";
        wheel.reversed = item["reversed"].as<bool>();
        if (same(wheel.motor, wheel.encoder)) return "WHEEL_BINDING_CONFLICT";
        for (uint8_t j = 0; j < i; ++j) {
            const auto& prior = drive.wheels[j];
            if (same(wheel.motor, prior.motor) || same(wheel.motor, prior.encoder) ||
                same(wheel.encoder, prior.motor) || same(wheel.encoder, prior.encoder))
                return "WHEEL_BINDING_CONFLICT";
        }
    }
    return nullptr;
}
#endif

#if FASTBEE_ENABLE_MICRO_ROS
bool validHost(const char* host) {
    if (!*host) return true;  // An unassigned endpoint is valid only as a draft.
    bool numeric = true;
    for (const char* p = host; *p; ++p) {
        if (!digit(*p) && *p != '.') numeric = false;
    }
    const char* label = host;
    unsigned count = 0;
    for (const char* p = host; ; ++p) {
        if (*p && *p != '.') {
            if (!letter(*p) && !digit(*p) && *p != '-') return false;
            continue;
        }
        if (p == label || *label == '-' || p[-1] == '-') return false;
        if (numeric) {
            if (p - label > 3 || (p - label > 1 && *label == '0')) return false;
            unsigned octet = 0;
            for (const char* n = label; n < p; ++n) octet = octet * 10 + (*n - '0');
            if (octet > 255 || (count == 3 && octet == 255) ||
                (!count && (!octet || octet == 127 || octet >= 224))) return false;
        }
        ++count;
        if (!*p) return !numeric || count == 4;
        label = p + 1;
    }
}

// Absolute topics and namespaces use fully expanded ROS names, without remaps.
bool rosName(const char* p, bool path, bool allowRoot = false) {
    if (path) {
        if (*p != '/') return false;
        if (!*++p) return allowRoot;
    }
    bool start = true;
    for (; *p; ++p) {
        if (*p == '/' && path && !start) {
            start = true;
            continue;
        }
        if (!letter(*p) && *p != '_' && (start || !digit(*p))) return false;
        start = false;
    }
    return !start;
}

const char* parseMapping(JsonVariantConst item, RobotMappingConfig& m) {
    if (!only(item, {"direction", "topic", "type", "source", "hz"}) ||
        !text(item["direction"], m.direction) || (!same(m.direction, "pub") && !same(m.direction, "sub")) ||
        !text(item["topic"], m.topic) || !rosName(m.topic, true) ||
        !text(item["type"], m.type) || !text(item["source"], m.source) || !instanceId(m.source) ||
        !item["hz"].is<uint8_t>()) return "ROS_MAPPING_INVALID";
    m.hz = item["hz"].as<uint8_t>();
    return m.hz ? nullptr : "ROS_RATE_INVALID";
}

const char* parseRos(JsonVariantConst value, RobotRosConfig& ros) {
    if (!only(value, {"transport", "host", "port", "node", "namespace", "domain", "mappings"}))
        return "ROS_INVALID";
    if (value["transport"].as<JsonString>() != JsonString(ros.transport)) return "ROS_TRANSPORT_UNAVAILABLE";
    if (!text(value["host"], ros.host) || !validHost(ros.host) || !value["port"].is<uint16_t>())
        return "ROS_ENDPOINT_INVALID";
    ros.port = value["port"].as<uint16_t>();
    if (!ros.port) return "ROS_ENDPOINT_INVALID";
    if (!text(value["node"], ros.node) || !rosName(ros.node, false) ||
        !text(value["namespace"], ros.nameSpace) || !rosName(ros.nameSpace, true, true) ||
        !value["domain"].is<uint8_t>()) return "ROS_NODE_INVALID";
    ros.domain = value["domain"].as<uint8_t>();
    if (ros.domain > 101) return "ROS_NODE_INVALID";
    const auto mappings = value["mappings"].as<JsonArrayConst>();
#if FASTBEE_ROS_MULTI
    if (mappings.isNull()) return "ROS_MAPPING_INVALID";
    if (mappings.size() > ros.capacity) return "ROS_MAPPING_CAPACITY";
    ros.mappingCount = static_cast<uint8_t>(mappings.size());
    for (size_t i = 0; i < ros.mappingCount; ++i) {
        if (const char* error = parseMapping(mappings[i], ros.mappings[i])) return error;
    }
    // Avoid another 1.3 KiB on the HTTP task's stack while reading a draft.
    std::unique_ptr<MicroRosConfig> check(new (std::nothrow) MicroRosConfig);
    return check ? compileRobotMappings(ros, *check) : "NO_MEMORY";
#else
    if (const char* error = preflightRobotMappings(mappings, RobotRosTier::Trial)) return error;
    ros.mappingCount = static_cast<uint8_t>(mappings.size());
    if (ros.mappingCount) return parseMapping(mappings[0], ros.mappings[0]);
    return nullptr;
#endif
}
#endif

}  // namespace

#if FASTBEE_ENABLE_MICRO_ROS
const char* preflightRobotMappings(JsonArrayConst mappings, RobotRosTier tier) {
    struct Limits { uint8_t publishers, subscribers; };
    constexpr Limits limits[] = {{1, 0}, {2, 2}, {3, 4}, {4, 4}};
    if (mappings.isNull() || tier > RobotRosTier::Full) return "ROS_MAPPING_INVALID";
    const auto limit = limits[static_cast<uint8_t>(tier)];
    if (mappings.size() > size_t(limit.publishers + limit.subscribers)) return "ROS_MAPPING_CAPACITY";
    unsigned pubs = 0, subs = 0, publishRate = 0;
    for (size_t i = 0; i < mappings.size(); ++i) {
        RobotMappingConfig m;
        if (const char* error = parseMapping(mappings[i], m)) return error;
        for (size_t n = 0; n < i; ++n) {
            if (mappings[n]["topic"].as<JsonString>() == JsonString(m.topic)) return "ROS_TOPIC_CONFLICT";
        }
        const bool pub = same(m.direction, "pub");
        if (pub) {
            ++pubs;
            publishRate += m.hz;
        } else {
            ++subs;
        }
        if (pubs > limit.publishers || subs > limit.subscribers) return "ROS_MAPPING_CAPACITY";
        if (tier == RobotRosTier::Trial) {
#if FASTBEE_ENABLE_MICRO_ROS_ODOMETRY
            if (rawMotionMapping(m)) continue;
#endif
            const char* leaf = std::strrchr(m.topic, '/');
            if (leaf && (same(leaf, "/odom_raw") || same(leaf, "/odom") ||
                         same(leaf, "/tf") || same(leaf, "/tf_static"))) return "ROS_TOPIC_CONFLICT";
#if !FASTBEE_ENABLE_MICRO_ROS_SCALAR
            return "ROS_TYPE_UNAVAILABLE";
#endif
            if (!same(m.type, "Float32")) return "ROS_TYPE_UNAVAILABLE";
            if (m.hz != 1) return "ROS_RATE_INVALID";
            if (!same(m.source, "uptimeSeconds")) return "ROS_SOURCE_UNAVAILABLE";
        } else if (same(m.type, "LaserScan")) {
            if (!pub || tier != RobotRosTier::Full || m.hz > 10) return "ROS_SCAN_UNAVAILABLE";
        } else if (same(m.type, "Imu") || same(m.type, "Odometry")) {
            if (tier < RobotRosTier::Standard || !pub || m.hz > 20) return "ROS_MAPPING_INVALID";
        } else if (same(m.type, "Twist")) {
            if (tier < RobotRosTier::Standard || pub) return "ROS_MAPPING_INVALID";
        } else if (!same(m.type, "Bool") && !same(m.type, "UInt16") &&
                   !same(m.type, "Int32") && !same(m.type, "Float32")) return "ROS_TYPE_UNAVAILABLE";
    }
    if (tier == RobotRosTier::Light && publishRate > 10) return "ROS_RATE_INVALID";
    return tier == RobotRosTier::Trial ? nullptr : "ROS_TIER_NOT_ADMITTED";
}
#endif

namespace {

bool sameDraft(const RobotConfig& left, const RobotConfig& right) {
    if (left.revision != right.revision) return false;
#if FASTBEE_ENABLE_CHASSIS
    const auto& a = left.drive;
    const auto& b = right.drive;
    if (!same(a.model, b.model) || a.wheelCount != b.wheelCount || a.diameterMm != b.diameterMm ||
        a.trackMm != b.trackMm || a.maxSpeedMps != b.maxSpeedMps) return false;
    for (uint8_t i = 0; i < a.wheelCount; ++i) {
        if (!same(a.wheels[i].motor, b.wheels[i].motor) || !same(a.wheels[i].encoder, b.wheels[i].encoder) ||
            a.wheels[i].reversed != b.wheels[i].reversed) return false;
    }
#endif
#if FASTBEE_ENABLE_MICRO_ROS
    const auto& x = left.ros;
    const auto& y = right.ros;
    if (!same(x.transport, y.transport) || !same(x.host, y.host) || x.port != y.port ||
        !same(x.node, y.node) || !same(x.nameSpace, y.nameSpace) || x.domain != y.domain ||
        x.mappingCount != y.mappingCount) return false;
    for (uint8_t i = 0; i < x.mappingCount; ++i) {
        const auto& m = x.mappings[i];
        const auto& n = y.mappings[i];
        if (!same(m.direction, n.direction) || !same(m.topic, n.topic) || !same(m.type, n.type) ||
            !same(m.source, n.source) || m.hz != n.hz) return false;
    }
#endif
    return true;
}

const char* parseDraft(JsonVariantConst body, RobotConfig& draft, bool stored) {
    if (!only(body, {"revision", "drive", "ros", "dryRun"}) ||
        !body["revision"].is<uint32_t>() ||
        (!body["dryRun"].isUnbound() && (stored || !body["dryRun"].is<bool>()))) return "CONFIG_INVALID";
    if (measureJson(body) > kRobotConfigMaxBytes) return "CONFIG_TOO_LARGE";
    const uint32_t revision = body["revision"].as<uint32_t>();
    if (!stored && revision != draft.revision) return "REVISION_CONFLICT";
    if (stored && !revision) return "CONFIG_INVALID";
    draft.revision = revision;
    // An omitted branch preserves its previous value. An unsupported branch
    // protects the original file across a firmware downgrade.
    if (!body["drive"].isUnbound()) {
#if FASTBEE_ENABLE_CHASSIS
        if (const char* error = parseDrive(body["drive"], draft.drive)) return error;
#else
        return "CHASSIS_UNAVAILABLE";
#endif
    }
    if (!body["ros"].isUnbound()) {
#if FASTBEE_ENABLE_MICRO_ROS
        if (const char* error = parseRos(body["ros"], draft.ros)) return error;
#else
        return "MICRO_ROS_UNAVAILABLE";
#endif
    }
    return nullptr;
}

// ConfigStorage checks the primary and backup generations. Only absence of
// both permits a fresh draft. Never replace an unreadable file with defaults.
const char* readDraft(const String& path, JsonDocument& file, RobotConfig& draft) {
    using Load = ConfigStorage::JsonLoad;
    if (path.length() != sizeof(kPath) - 1) return "NO_MEMORY";
    const auto loaded = ConfigStorage::getInstance().loadJSONConfigChecked(path, file);
    if (loaded == Load::Missing) return nullptr;
    if (loaded == Load::Invalid) return "CONFIG_INVALID";
    if (loaded != Load::Ok || file.overflowed()) return "STORAGE_UNAVAILABLE";
    return parseDraft(file.as<JsonVariantConst>(), draft, true);
}

}  // namespace

bool writeRobotConfig(const RobotConfig& config, JsonObject out) {
    if (out.isNull() || !out["revision"].set(config.revision)) return false;
#if FASTBEE_ENABLE_CHASSIS
    const auto& d = config.drive;
    auto drive = out["drive"].to<JsonObject>();
    if (d.wheelCount > 4 || !drive["model"].set(JsonString(d.model)) ||
        !drive["diameterMm"].set(d.diameterMm) || !drive["trackMm"].set(d.trackMm) ||
        !drive["maxSpeedMps"].set(d.maxSpeedMps)) return false;
    auto wheels = drive["wheels"].to<JsonArray>();
    if (wheels.isNull()) return false;
    for (uint8_t i = 0; i < d.wheelCount; ++i) {
        const auto& w = d.wheels[i];
        auto wheel = wheels.add<JsonObject>();
        if (!wheel["motor"].set(JsonString(w.motor)) || !wheel["encoder"].set(JsonString(w.encoder)) ||
            !wheel["reversed"].set(w.reversed)) return false;
    }
#endif
#if FASTBEE_ENABLE_MICRO_ROS
    const auto& r = config.ros;
    auto ros = out["ros"].to<JsonObject>();
    if (r.mappingCount > r.capacity || !ros["transport"].set(JsonString(r.transport)) ||
        !ros["host"].set(JsonString(r.host)) || !ros["port"].set(r.port) ||
        !ros["node"].set(JsonString(r.node)) || !ros["namespace"].set(JsonString(r.nameSpace)) ||
        !ros["domain"].set(r.domain)) return false;
    auto mappings = ros["mappings"].to<JsonArray>();
    if (mappings.isNull()) return false;
    for (uint8_t i = 0; i < r.mappingCount; ++i) {
        const auto& m = r.mappings[i];
        auto item = mappings.add<JsonObject>();
        if (!item["direction"].set(JsonString(m.direction)) || !item["topic"].set(JsonString(m.topic)) ||
            !item["type"].set(JsonString(m.type)) || !item["source"].set(JsonString(m.source)) ||
            !item["hz"].set(m.hz)) return false;
    }
#endif
    return true;
}

const char* loadRobotConfig(RobotConfig& active) {
    std::unique_lock<std::recursive_mutex> lock(ConfigStorage::transactionMutex(), std::try_to_lock);
    if (!lock) return "CONFIG_BUSY";
    auto file = makeJsonDocument();
    RobotConfig candidate;
    if (const char* error = readDraft(kPath, file, candidate)) return error;
    if (!candidate.revision && active.revision) return "CONFIG_MISSING";
    active = candidate;
    return nullptr;
}

const char* updateRobotConfig(JsonVariantConst body, RobotConfig& active) {
    std::unique_lock<std::recursive_mutex> lock(ConfigStorage::transactionMutex(), std::try_to_lock);
    if (!lock) return "CONFIG_BUSY";
    RobotConfig candidate;
    if (body["dryRun"].is<bool>() && body["dryRun"].as<bool>()) {
        candidate = active;
        if (const char* error = parseDraft(body, candidate, false)) return error;
        if (candidate.revision == UINT32_MAX && !sameDraft(candidate, active)) return "REVISION_EXHAUSTED";
        return nullptr;
    }
    // Hold the existing configuration transaction across compare and commit.
    // A stale in-memory copy must not overwrite a separately imported draft.
    auto file = makeJsonDocument();
    const String path(kPath);
    if (const char* error = readDraft(path, file, candidate)) return error;
    if (!sameDraft(candidate, active)) return "REVISION_CONFLICT";
    if (const char* error = parseDraft(body, candidate, false)) return error;
    if (sameDraft(candidate, active)) return nullptr;
    if (candidate.revision == UINT32_MAX) return "REVISION_EXHAUSTED";
    ++candidate.revision;
    if (!writeRobotConfig(candidate, file.to<JsonObject>()) || file.overflowed()) return "NO_MEMORY";
    if (measureJson(file) > kRobotConfigMaxBytes) return "CONFIG_TOO_LARGE";
    // The normal small-file cache may debounce a save. Only acknowledge a
    // completed atomic replacement of the primary file with backup rotation.
    if (!ConfigStorage::getInstance().saveImportedJSONConfig(path, file)) return "STORAGE_UNAVAILABLE";
    active = candidate;
    return nullptr;
}

}  // namespace FastBee::Robot

#endif
