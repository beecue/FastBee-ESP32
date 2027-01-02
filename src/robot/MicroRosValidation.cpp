#include "robot/MicroRosClient.h"

#if FASTBEE_ENABLE_MICRO_ROS
#include "MicroRosValidation.h"

#include <cmath>
#include <cstdio>
#include <cstring>

namespace FastBee::Robot {
using Type = MicroRosType;

MicroRosType microRosType(const char* name) {
    if (!name) return Type::Invalid;
#if FASTBEE_ENABLE_MICRO_ROS_SCALAR
    if (!strcmp(name, "Float32")) return Type::Float32;
    if (!strcmp(name, "Bool")) return Type::Bool;
    if (!strcmp(name, "UInt16")) return Type::UInt16;
    if (!strcmp(name, "Int32")) return Type::Int32;
#endif
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
    if (!strcmp(name, "Twist")) return Type::Twist;
#endif
#if FASTBEE_ENABLE_MICRO_ROS_SENSORS
    if (!strcmp(name, "Imu")) return Type::Imu;
#endif
#if FASTBEE_ENABLE_MICRO_ROS_ODOMETRY
    if (!strcmp(name, "Odometry")) return Type::Odometry;
#endif
#if FASTBEE_ENABLE_MICRO_ROS_SCAN
    if (!strcmp(name, "LaserScan")) return Type::LaserScan;
#endif
    return Type::Invalid;
}

namespace MicroRosValidation {
namespace {

bool digit(char c) { return c >= '0' && c <= '9'; }
bool alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

template <size_t N>
bool present(const char (&s)[N]) {
    return s[0] && memchr(s, 0, N);
}

bool path(const char* s, bool compound) {
    if (!*s) return false;
    bool first = true;
    for (; *s; ++s) {
        if (compound && *s == '/' && !first) {
            first = true;
        } else if (alpha(*s) || *s == '_' || (!first && digit(*s))) {
            first = false;
        } else {
            return false;
        }
    }
    return !first;
}

#if FASTBEE_ENABLE_MICRO_ROS_UDP
bool hostname(const char* s) {
    bool hasLetter = false;
    unsigned length = 0;
    for (; *s; ++s) {
        if (*s == '.') {
            if (!length || s[-1] == '-') return false;
            length = 0;
            continue;
        }
        if (!alpha(*s) && !digit(*s) && (*s != '-' || !length)) return false;
        hasLetter |= alpha(*s);
        if (++length > 63) return false;
    }
    return hasLetter && length && s[-1] != '-';
}
#endif

// Conservative CDR bounds including alignment and the largest accepted frame names.
unsigned bytes(Type t, bool sub) {
    switch (t) {
#if FASTBEE_ENABLE_MICRO_ROS_SCALAR
        case Type::Bool:
        case Type::Int32:
        case Type::UInt16:
        case Type::Float32: return 4;
#endif
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
        case Type::Twist: return sub ? 48 : 0;
#endif
#if FASTBEE_ENABLE_MICRO_ROS_SENSORS
        case Type::Imu: return sub ? 0 : 352;
#endif
#if FASTBEE_ENABLE_MICRO_ROS_ODOMETRY
        case Type::Odometry: return sub ? 0 : 800;
#endif
#if FASTBEE_ENABLE_MICRO_ROS_SCAN
        case Type::LaserScan: return sub ? 0 : 3072;
#endif
        default: return 0;
    }
}

#if FASTBEE_ENABLE_MICRO_ROS_ODOMETRY || FASTBEE_ENABLE_MICRO_ROS_SENSORS
bool vector(const MicroRosVector& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

bool quaternion(const MicroRosQuaternion& q) {
    return std::abs(q.x*q.x + q.y*q.y + q.z*q.z + q.w*q.w - 1.0) <= 0.001;
}

template <size_t N>
bool finite(const double (&a)[N]) {
    for (auto v : a) if (!std::isfinite(v)) return false;
    return true;
}
#endif
}  // namespace

bool ipv4(const char* s) {
    for (unsigned n = 0; n < 4; ++n) {
        if (!digit(*s) || (*s == '0' && digit(s[1]))) return false;
        unsigned part = 0;
        while (digit(*s)) {
            part = 10 * part + unsigned(*s++ - '0');
            if (part > 255) return false;
        }
        if (!n && (!part || part == 127 || part >= 224)) return false;
        if (n == 3) return !*s && part != 255;
        if (*s++ != '.') return false;
    }
    return false;
}

bool topic(const MicroRosConfig& c, uint8_t i, char (&absolute)[112]) {
    const char* s = c.mappings[i].topic;
    if (!present(c.mappings[i].topic) || !path(*s == '/' ? s + 1 : s, true)) return false;
    const char* prefix = *s == '/' || !strcmp(c.nameSpace, "/") ? "" : c.nameSpace;
    const int length = snprintf(absolute, sizeof(absolute), "%s%s%s", prefix, *s == '/' ? "" : "/", s);
    return length > 0 && size_t(length) < sizeof(absolute);
}

bool stamped(Type type) {
    return type == Type::Imu || type == Type::Odometry || type == Type::LaserScan;
}

bool validSample(Type t, const MicroRosSample& s) {
    if (stamped(t) && (!present(s.frame) || !path(s.frame, true))) return false;
    switch (t) {
#if FASTBEE_ENABLE_MICRO_ROS_SCALAR
        case Type::Float32: return std::isfinite(s.scalar.f32);
        case Type::Int32:
        case Type::UInt16:
        case Type::Bool: return true;
#endif
#if FASTBEE_ENABLE_MICRO_ROS_SENSORS
        case Type::Imu: {
            const auto* v = s.imu;
            return v && vector(v->angularVelocity) && vector(v->linearAcceleration) && finite(v->angularCov) &&
                   finite(v->linearCov) && (!v->hasOrientation || (quaternion(v->orientation) &&
                   finite(v->orientationCov) && v->orientationCov[0] >= 0));
        }
#endif
#if FASTBEE_ENABLE_MICRO_ROS_ODOMETRY
        case Type::Odometry: {
            const auto* v = s.odometry;
            return v && present(v->childFrame) && path(v->childFrame, true) && strcmp(s.frame, v->childFrame) &&
                   vector(v->position) && quaternion(v->orientation) && vector(v->linearVelocity) &&
                   vector(v->angularVelocity) && finite(v->poseCov) && finite(v->twistCov);
        }
#endif
#if FASTBEE_ENABLE_MICRO_ROS_SCAN
        case Type::LaserScan: {
            const auto* v = s.scan;
            if (!v || !v->ranges || v->count != 360 || !std::isfinite(v->angleMin) ||
                !(std::abs(v->angleIncrement) > 0 && std::abs(v->angleIncrement) * 359 <= 6.284f) ||
                !std::isfinite(v->scanTime) || !(v->scanTime > 0 && v->timeIncrement >= 0 &&
                v->timeIncrement * 359 <= v->scanTime) || !(v->rangeMin >= 0 && v->rangeMax > v->rangeMin) ||
                !std::isfinite(v->rangeMax)) return false;
            for (size_t i = 0; i < v->count; ++i) {
                const float r = v->ranges[i];
                if (!(r == INFINITY || (r >= v->rangeMin && r <= v->rangeMax)) ||
                    (v->intensities && !std::isfinite(v->intensities[i]))) return false;
            }
            return true;
        }
#endif
        default: return false;
    }
}
}  // namespace MicroRosValidation

const char* MicroRosValidation::endpoint(const MicroRosConfig& c) {
#if FASTBEE_ENABLE_MICRO_ROS_UDP
    if (!present(c.host) || !c.port || (!ipv4(c.host) && !hostname(c.host))) return "invalid-agent";
#else
    if (c.host[0] || c.port) return "unexpected-udp-endpoint";
#endif
    if (!present(c.node) || !path(c.node, false) || !present(c.nameSpace) || c.nameSpace[0] != '/' ||
        (c.nameSpace[1] && !path(c.nameSpace + 1, true)) || c.domain > 101) return "invalid-node";
    return nullptr;
}

const char* microRosValidate(const MicroRosConfig& c) {
    if (const char* error = MicroRosValidation::endpoint(c)) return error;
    return MicroRosValidation::mappings(c, false);
}

#if FASTBEE_ROBOT_PROFILE == 6 && FASTBEE_ENABLE_MICRO_ROS_SERIAL
bool MicroRosValidation::serialFits(const MicroRosConfig& c, uint32_t baud) {
    // Full duplex 8N1. Reserve 64 bytes of framing per 448 bytes of CDR,
    // allow worst-case byte stuffing and leave 25% for control / retries.
    if (!baud || !c.count || c.count > MicroRosConfig::capacity) return false;
    uint64_t bits[2]{};
    for (uint8_t i = 0; i < c.count; ++i) {
        const auto& m = c.mappings[i];
        const unsigned size = bytes(m.type, m.subscribe);
        if (!size || !m.hz || m.type == MicroRosType::LaserScan) return false;
        bits[m.subscribe] += (size + ((size + 447) / 448) * 64) * 20ULL * m.hz;
    }
    return bits[0]*4 <= 3ULL*baud && bits[1]*4 <= 3ULL*baud;
}
#endif

const char* MicroRosValidation::mappings(const MicroRosConfig& c, bool draft) {
    if (!c.count || c.count > MicroRosConfig::capacity) return "mapping-count";
    unsigned pubs = 0, subs = 0, rate = 0, bandwidth = 0, scans = 0;
    bool standard = false;
    for (uint8_t i = 0; i < c.count; ++i) {
        const auto& m = c.mappings[i];
#if FASTBEE_ROS_PUBLISH_ONLY
        if (m.subscribe) return "telemetry-only";
#endif
        char a[112], b[112];
        if (!topic(c, i, a) || !present(m.source)) return "invalid-mapping";
        for (const char* p = m.source; *p; ++p) {
            if (!alpha(*p) && !digit(*p) && *p != '_' && *p != '-' && *p != '.') return "invalid-source";
        }
        for (uint8_t j = 0; j < i; ++j) {
            if (!topic(c, j, b) || !strcmp(a, b)) return "duplicate-topic";
            if (m.subscribe && c.mappings[j].subscribe &&
                !strcmp(m.source, c.mappings[j].source)) return "duplicate-destination";
        }
        const unsigned length = bytes(m.type, m.subscribe);
        if (!length) return "unsupported-message";
        const bool scan = m.type == Type::LaserScan;
        standard |= stamped(m.type) || m.type == Type::Twist;
        if (!m.hz || m.hz > (scan || length <= 4 ? 10 : 20) || !m.maxAgeMs || m.maxAgeMs > 5000)
            return "invalid-rate-or-age";
        if (!draft && m.type == Type::Twist && (!(m.maxSpeedMps > 0 && m.maxYawRadps > 0) ||
            !std::isfinite(m.maxSpeedMps) || !std::isfinite(m.maxYawRadps) || m.maxAgeMs > 250))
            return "motion-limits-required";
        if (m.subscribe) {
            ++subs;
        } else {
            ++pubs;
            rate += m.hz;
            bandwidth += (length + 48) * m.hz;
            scans += scan;
        }
    }
    if (scans > 1 || pubs > (scans ? 4u : standard ? 3u : 2u) || subs > (standard ? 4u : 2u) ||
        rate > (scans ? 60u : standard ? 50u : 10u) || bandwidth > 60000) return "mapping-budget";
    return nullptr;
}
}  // namespace FastBee::Robot
#endif
