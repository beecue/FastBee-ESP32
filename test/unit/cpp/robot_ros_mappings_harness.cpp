#include "robot/RobotRosMappings.h"

#if FASTBEE_ENABLE_MICRO_ROS
#include "systems/ConfigStorage.h"
#include <cassert>
#include <cstring>
#include <limits>
#include <map>
#include <string>

using namespace FastBee::Robot;
using Tier = RobotRosTier;
using Type = MicroRosType;
using Unit = RobotRosUnit;

namespace {

JsonDocument json(const char* text) {
    JsonDocument doc;
    const auto error = deserializeJson(doc, text);
    assert(!error);
    return doc;
}

RobotRosBinding fact(Type type, Unit unit, uint32_t targetId = 0) {
    RobotRosBinding binding;
    binding.type = type;
    binding.unit = unit;
    binding.subscribe = targetId != 0;
    binding.available = binding.permitted = true;
    binding.maxHz = 20;
    binding.ageMs = 50;
    binding.maxAgeMs = 100;
    binding.targetId = targetId;
    return binding;
}

using Registry = std::map<std::string, RobotRosBinding>;
bool lookup(const void* context, const MicroRosMapping& mapping, RobotRosBinding& binding) {
    const auto& registry = *static_cast<const Registry*>(context);
    auto it = registry.find(mapping.source);
    if (it == registry.end()) return false;
    binding = it->second;
    return true;
}

struct Fixture {
    RobotRosConfig endpoint;
    RobotRosMappingPreview preview;
    Registry registry{
        {"battery", fact(Type::Float32, Unit::Volts)},
        {"switch", fact(Type::Bool, Unit::Boolean)},
        {"imu0", fact(Type::Imu, Unit::ImuSI)},
        {"base", fact(Type::Odometry, Unit::OdometrySI)},
        {"lidar", fact(Type::LaserScan, Unit::ScanSI)},
        {"drive", fact(Type::Twist, Unit::TwistSI, 1)},
        {"alarm", fact(Type::UInt16, Unit::BeepCode, 2)},
        {"s1", fact(Type::Int32, Unit::SignedDegrees, 3)},
        {"s2", fact(Type::Int32, Unit::SignedDegrees, 4)}
    };

    Fixture() {
#if FASTBEE_ENABLE_MICRO_ROS_UDP
        std::strcpy(endpoint.host, "192.168.1.11");
#endif
        std::strcpy(endpoint.nameSpace, "/robot");
        endpoint.domain = 42;
        registry["drive"].maxSpeedMps = 0.3f;
        registry["drive"].maxYawRadps = 1.5f;
    }

    void check(const JsonDocument& doc, Tier tier, const char* reason = nullptr, RobotRosLookup resolve = lookup) {
        unsigned char before[sizeof(preview)];
        std::memcpy(before, &preview, sizeof(preview));
        const auto result = preview.compile(endpoint, doc.as<JsonArrayConst>(), tier, resolve, &registry);
        assert(result.reason && !std::strcmp(result.reason, reason ? reason : "ROS_TIER_NOT_ADMITTED"));
        assert(result.prepared == !reason);
        if (reason) {
            assert(!std::memcmp(before, &preview, sizeof(preview)));
            return;
        }
        assert(preview.count() == doc.size() && !preview.mapping(doc.size()));
        assert(preview.unit(doc.size()) == Unit::Unknown);
        assert(!std::strcmp(preview.node(), "fastbee") && !std::strcmp(preview.nameSpace(), "/robot"));
        assert(preview.domain() == 42);
#if FASTBEE_ENABLE_MICRO_ROS_UDP
        assert(!std::strcmp(preview.host(), endpoint.host) && preview.port() == endpoint.port);
#else
        assert(!*preview.host() && !preview.port());
#endif
    }
};

void trialAndTrimming() {
    Fixture f;
    const auto trial = json(R"([{"direction":"pub","topic":"/up","type":"Float32","source":"uptimeSeconds","hz":1}])");
#if FASTBEE_ENABLE_MICRO_ROS_SCALAR
    assert(!preflightRobotMappings(trial.as<JsonArrayConst>(), Tier::Trial));
    f.check(trial, Tier::Trial, "ROS_PREVIEW_TIER_REQUIRED");
#else
    f.check(trial, Tier::Light, "ROS_TYPE_UNAVAILABLE");
#endif
    f.check(json("[]"), Tier::Light, "mapping-count");
    f.check(json("{}"), Tier::Full, "ROS_MAPPING_INVALID");
    const auto imu = json(R"([{"direction":"pub","topic":"/imu","type":"Imu","source":"imu0","hz":20}])");
    f.check(imu, Tier::Light, "ROS_MAPPING_INVALID");
#if FASTBEE_ENABLE_MICRO_ROS_SENSORS
    f.check(imu, Tier::Standard);
    f.registry["imu0"].unit = Unit::Metres;
    f.check(imu, Tier::Standard, "ROS_BINDING_MISMATCH");
#else
    f.check(imu, Tier::Standard, "ROS_TYPE_UNAVAILABLE");
#endif
    const auto scan = json(R"([{"direction":"pub","topic":"/scan","type":"LaserScan","source":"lidar","hz":10}])");
    f.check(scan, Tier::Standard, "ROS_SCAN_UNAVAILABLE");
#if !FASTBEE_ENABLE_MICRO_ROS_SCAN
    f.check(scan, Tier::Full, "ROS_TYPE_UNAVAILABLE");
#elif FASTBEE_ENABLE_MICRO_ROS_SERIAL
    f.check(scan, Tier::Full, "serial-scan-unverified");
#else
    f.check(scan, Tier::Full);
#endif
}

#if FASTBEE_ENABLE_MICRO_ROS_SCALAR
void light() {
    Fixture f;
    auto doc = json(R"([
        {"direction":"pub","topic":"/voltage","type":"Float32","source":"battery","hz":5},
        {"direction":"pub","topic":"/switch","type":"Bool","source":"switch","hz":5},
        {"direction":"sub","topic":"/beep","type":"UInt16","source":"alarm","hz":2},
        {"direction":"sub","topic":"/servo_s1","type":"Int32","source":"s1","hz":5}
    ])");
    f.check(doc, Tier::Light);
    assert(!f.preview.mapping(0)->subscribe && f.preview.unit(0) == Unit::Volts);
    assert(f.preview.mapping(3)->subscribe && f.preview.unit(3) == Unit::SignedDegrees);
    f.check(doc, Tier::Light, "ROS_LOOKUP_REQUIRED", nullptr);
    auto rejectChange = [&](const char* field, auto value, const char* error) {
        auto bad = doc;
        bad[1][field] = value;
        f.check(bad, Tier::Light, error);
    };
    rejectChange("hz", 6, "ROS_RATE_INVALID");
    rejectChange("topic", "/voltage", "ROS_TOPIC_CONFLICT");
    rejectChange("topic", "/robot/cmd_vel", "ROS_BINDING_MISMATCH");
    rejectChange("source", "missing", "ROS_BINDING_UNAVAILABLE");
    rejectChange("maxAgeMs", 200, "ROS_MAPPING_INVALID");
    rejectChange("permitted", true, "ROS_MAPPING_INVALID");
    rejectChange("direction", "sub", "ROS_MAPPING_CAPACITY");
    f.check(json(R"([{"direction":"pub","topic":"/a\u0000b","type":"Bool","source":"switch","hz":1}])"),
            Tier::Light, "ROS_MAPPING_INVALID");
    auto& output = f.registry["s1"];
    const auto original = output;
    auto rejectOutput = [&](auto field, auto value, const char* error) {
        output.*field = value;
        f.check(doc, Tier::Light, error);
        output = original;
    };
    rejectOutput(&RobotRosBinding::available, false, "ROS_BINDING_UNAVAILABLE");
    rejectOutput(&RobotRosBinding::permitted, false, "ROS_BINDING_DENIED");
    rejectOutput(&RobotRosBinding::unit, Unit::Count, "ROS_BINDING_MISMATCH");
    rejectOutput(&RobotRosBinding::subscribe, false, "ROS_BINDING_MISMATCH");
    rejectOutput(&RobotRosBinding::type, Type::Bool, "ROS_BINDING_MISMATCH");
    rejectOutput(&RobotRosBinding::targetId, 0, "ROS_TARGET_REQUIRED");
    rejectOutput(&RobotRosBinding::targetId, 2, "duplicate-destination");
    rejectOutput(&RobotRosBinding::maxHz, 4, "ROS_RATE_INVALID");
    rejectOutput(&RobotRosBinding::ageMs, 101, "ROS_BINDING_STALE");
    rejectOutput(&RobotRosBinding::maxAgeMs, 0, "ROS_BINDING_STALE");
    rejectOutput(&RobotRosBinding::maxAgeMs, 5001, "invalid-rate-or-age");
    f.endpoint.domain = 102;
    f.check(doc, Tier::Light, "invalid-node");
    f.endpoint.domain = 42;
#if FASTBEE_ENABLE_MICRO_ROS_UDP
    std::strcpy(f.endpoint.host, "127.0.0.1");
    f.check(doc, Tier::Light, "invalid-agent");
#else
    std::strcpy(f.endpoint.host, "localhost");
    f.check(doc, Tier::Light, "unexpected-udp-endpoint");
#endif
    std::memset(f.endpoint.transport, 'x', sizeof(f.endpoint.transport));
    f.check(doc, Tier::Light, "ROS_TRANSPORT_UNAVAILABLE");
    doc.clear();
    assert(!std::strcmp(f.preview.mapping(0)->topic, "/voltage"));
    assert(!std::strcmp(f.preview.mapping(3)->source, "s1"));
}
#endif

#if FASTBEE_ENABLE_MICRO_ROS_MOTION
void full() {
    Fixture f;
    auto doc = json(R"([
        {"direction":"pub","topic":"/voltage","type":"Float32","source":"battery","hz":10},
        {"direction":"pub","topic":"/imu","type":"Imu","source":"imu0","hz":20},
        {"direction":"pub","topic":"/odom_raw","type":"Odometry","source":"base","hz":20},
        {"direction":"sub","topic":"/cmd_vel","type":"Twist","source":"drive","hz":20},
        {"direction":"sub","topic":"/beep","type":"UInt16","source":"alarm","hz":2},
        {"direction":"sub","topic":"/servo_s1","type":"Int32","source":"s1","hz":5},
        {"direction":"sub","topic":"/servo_s2","type":"Int32","source":"s2","hz":5},
        {"direction":"pub","topic":"/scan","type":"LaserScan","source":"lidar","hz":10}
    ])");
    f.check(doc, Tier::Full);
    assert(f.preview.count() == 8 && f.preview.unit(7) == Unit::ScanSI);
    const auto* twist = f.preview.mapping(3);
    assert(twist->maxSpeedMps == 0.3f && twist->maxYawRadps == 1.5f && twist->maxAgeMs == 100);
    f.check(doc, Tier::Standard, "ROS_MAPPING_CAPACITY");
    auto bad = doc;
    bad[2]["topic"] = "/odom";
    f.check(bad, Tier::Full, "ROS_BINDING_MISMATCH");
    bad = doc;
    bad[7]["hz"] = 11;
    f.check(bad, Tier::Full, "ROS_SCAN_UNAVAILABLE");
    bad = doc;
    bad[6]["source"] = "s1";
    f.check(bad, Tier::Full, "duplicate-destination");
    bad = doc;
    bad[0]["type"] = "Odometry";
    bad[0]["source"] = "base";
    // Structural limits alone permit this, but the serialized budget exceeds 60 kB/s.
    f.check(bad, Tier::Full, "mapping-budget");
    auto& drive = f.registry["drive"];
    drive.maxSpeedMps = 0;
    f.check(doc, Tier::Full, "motion-limits-required");
    drive.maxSpeedMps = 0.3f;
    drive.maxYawRadps = std::numeric_limits<float>::infinity();
    f.check(doc, Tier::Full, "motion-limits-required");
    drive.maxYawRadps = 1.5f;
    drive.maxAgeMs = 251;
    f.check(doc, Tier::Full, "motion-limits-required");
    drive.maxAgeMs = 250;
    doc.as<JsonArray>().remove(7);
    f.check(doc, Tier::Standard);
    assert(f.preview.count() == 7 && !f.preview.mapping(7));
}
#endif
}  // namespace

int main() {
    trialAndTrimming();
#if FASTBEE_ENABLE_MICRO_ROS_SCALAR
    light();
#endif
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
    full();
#endif
    const auto& disk = ConfigStorage::getInstance();
    assert(!disk.reads && !disk.attempts && !disk.writes);
}
#else
int main() { return 0; }
#endif
