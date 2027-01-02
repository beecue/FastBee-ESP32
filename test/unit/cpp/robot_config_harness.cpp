#include "robot/RobotConfig.h"

#if FASTBEE_ENABLE_ROBOT_CONSOLE
#include "systems/ConfigStorage.h"
#include "utils/PsramJsonDocument.h"
#include <cassert>
#include <cstring>
#include <limits>
#include <thread>

using namespace FastBee::Robot;
using Load = ConfigStorage::JsonLoad;
static auto& disk = ConfigStorage::getInstance();

static JsonDocument json(const char* input) {
    JsonDocument doc;
    const auto error = deserializeJson(doc, input);
    assert(!error);
    return doc;
}

static JsonDocument encode(const RobotConfig& config) {
    JsonDocument doc;
    assert(writeRobotConfig(config, doc.to<JsonObject>()) && !doc.overflowed());
    assert(measureJson(doc) <= kRobotConfigMaxBytes);
    return doc;
}

static String dump(const RobotConfig& config) {
    String out;
    serializeJson(encode(config), out);
    return out;
}

static void reject(RobotConfig& active, const JsonDocument& body, const char* expected = nullptr) {
    const auto previous = dump(active);
    const auto raw = disk.primary;
    const unsigned attempts = disk.attempts;
    const auto reason = updateRobotConfig(body.as<JsonVariantConst>(), active);
    assert(reason && (!expected || !std::strcmp(reason, expected)));
    assert(raw == disk.primary && attempts == disk.attempts && dump(active) == previous);
}

#if FASTBEE_ENABLE_CHASSIS
static void checkDrive(RobotConfig& active, JsonDocument& body) {
    const auto drive = json(R"({"model":"diff2","diameterMm":65,"trackMm":180,"maxSpeedMps":0.3,
        "wheels":[{"motor":"m0","encoder":"e0","reversed":true},
                  {"motor":"m1","encoder":"e1","reversed":false}]})");
    body["drive"].set(drive);
    for (const char* bad : {
        R"({"model":"diff2","wheels":[],"diameterMm":65,"trackMm":180,"maxSpeedMps":1})",
        R"({"model":"none","wheels":[],"extra":1})",
        R"({"model":"none","wheels":[{}]})",
        R"({"model":"diff3","wheels":[]})"}) {
        auto copy = body;
        copy["drive"].set(json(bad));
        reject(active, copy);
    }
    for (const char* key : {"diameterMm", "trackMm", "maxSpeedMps"}) {
        auto copy = body;
        copy["drive"][key] = 0;
        reject(active, copy);
        copy["drive"][key] = "10";
        reject(active, copy);
        copy["drive"][key] = std::numeric_limits<float>::infinity();
        reject(active, copy);
    }
    for (const char* id : {"", "m0", "m1", "e0", "m 2", "../m", "12345678901234567890123456789012"}) {
        auto copy = body;
        copy["drive"]["wheels"][1]["encoder"] = id;
        reject(active, copy);
    }
    auto copy = body;
    copy["drive"]["wheels"][0]["reversed"] = 1;
    reject(active, copy);
    copy = body;
    copy["drive"]["model"] = "diff4";
    auto wheels = copy["drive"]["wheels"].as<JsonArray>();
    wheels.add(json(R"({"motor":"m2","encoder":"e2","reversed":false})"));
    wheels.add(json(R"({"motor":"m3","encoder":"e3","reversed":true})"));
    copy["dryRun"] = true;
#if FASTBEE_ROBOT_PROFILE == 1 || FASTBEE_ROBOT_PROFILE == 5
    reject(active, copy, "WHEEL_COUNT_INVALID");
    copy["dryRun"] = false;
    reject(active, copy, "WHEEL_COUNT_INVALID");
    copy.remove("dryRun");
    copy["revision"] = 1;
    disk.state = Load::Ok;
    serializeJson(copy, disk.primary);
    assert(!std::strcmp(loadRobotConfig(active), "WHEEL_COUNT_INVALID"));
    assert(!active.revision && !disk.attempts);
    disk = ConfigStorage{};
#else
    assert(!updateRobotConfig(copy.as<JsonVariantConst>(), active));
    wheels.add(json(R"({"motor":"m4","encoder":"e4","reversed":true})"));
    reject(active, copy, "WHEEL_COUNT_INVALID");
#endif
}
#endif

#if FASTBEE_ENABLE_MICRO_ROS
static void checkRos(RobotConfig& active, JsonDocument& body) {
    auto ros = body["ros"].as<JsonObject>();
    assert(ros["host"] == "" && ros["port"] == 8888 && ros["domain"] == 0);
    auto mappings = ros["mappings"].as<JsonArray>();
    mappings.add(json(R"({"direction":"pub","type":"Float32","topic":"/uptime","source":"uptimeSeconds","hz":1})"));
    for (const char* host : {"255.255.255.255", "0.0.0.0", "224.0.0.1", "127.0.0.1", "001.2.3.4",
                             "192.168.1", "agent..local", "-agent", "a-", "host:8888", "a/b", "user@agent"}) {
        auto copy = body;
        copy["ros"]["host"] = host;
        reject(active, copy);
    }
    for (const char* host : {"", "192.168.1.1", "agent-01.example", "agent"}) {
        auto copy = body;
        copy["ros"]["host"] = host;
        copy["ros"]["domain"] = 101;
        copy["ros"]["port"] = 65535;
        copy["dryRun"] = true;
        assert(!updateRobotConfig(copy.as<JsonVariantConst>(), active));
    }
    auto copy = body;
    copy["ros"]["transport"] = FASTBEE_ENABLE_MICRO_ROS_UDP ? "serial" : "udp";
    reject(active, copy, "ROS_TRANSPORT_UNAVAILABLE");
    for (const char* key : {"node", "namespace"}) {
        copy = body;
        copy["ros"][key] = "/9";
        reject(active, copy);
        copy["ros"][key] = "foo//bar";
        reject(active, copy);
    }
    for (int port : {-1, 0, 65536}) {
        copy = body;
        copy["ros"]["port"] = port;
        reject(active, copy);
    }
    copy = body;
    copy["ros"]["domain"] = 102;
    reject(active, copy);
    copy = body;
    copy["ros"]["password"] = "rejected";
    reject(active, copy);
    for (const char* topic : {"/", "/9", "/a/", "/a//b", "/a b", "/a#b"}) {
        copy = body;
        copy["ros"]["mappings"][0]["topic"] = topic;
        reject(active, copy);
    }
    copy = body;
    copy["ros"]["mappings"][0]["source"].set(JsonString("ab\0cd", 5));
    reject(active, copy);
    copy = body;
    copy["ros"]["mappings"][0]["source"] = "unbound";
    reject(active, copy, "ROS_SOURCE_UNAVAILABLE");
    copy = body;
    copy["ros"]["mappings"][0]["direction"] = "sub";
    reject(active, copy, "ROS_MAPPING_CAPACITY");
    copy = body;
    copy["ros"]["mappings"][0]["type"] = "Bool";
    reject(active, copy, "ROS_TYPE_UNAVAILABLE");
    copy = body;
    copy["ros"]["mappings"][0]["hz"] = 2;
    reject(active, copy, "ROS_RATE_INVALID");
    copy = body;
    auto pair = copy["ros"]["mappings"].as<JsonArray>();
    pair.add(mappings[0]);
    reject(active, copy, "ROS_MAPPING_CAPACITY");
    assert(!std::strcmp(preflightRobotMappings(pair, RobotRosTier::Light), "ROS_TOPIC_CONFLICT"));
    pair[1]["topic"] = "/other";
    pair[1]["hz"] = 10;
    assert(!std::strcmp(preflightRobotMappings(pair, RobotRosTier::Light), "ROS_RATE_INVALID"));
    pair[1]["hz"] = 9;
    for (auto tier : {RobotRosTier::Light, RobotRosTier::Standard, RobotRosTier::Full})
        assert(!std::strcmp(preflightRobotMappings(pair, tier), "ROS_TIER_NOT_ADMITTED"));
    pair[1]["type"] = "LaserScan";
    assert(!std::strcmp(preflightRobotMappings(pair, RobotRosTier::Standard), "ROS_SCAN_UNAVAILABLE"));
    assert(!std::strcmp(preflightRobotMappings(pair, RobotRosTier::Full), "ROS_TIER_NOT_ADMITTED"));
    copy = body;
    copy["ros"]["mappings"][0]["topic"] = "/odom_raw";
    reject(active, copy, "ROS_TOPIC_CONFLICT");
    copy["ros"]["mappings"][0]["source"] = "base";
    copy["ros"]["mappings"][0]["type"] = "Odometry";
#if FASTBEE_ENABLE_MICRO_ROS_ODOMETRY
    body = copy; // exercise preflight, commit and persisted readback below
    for (const auto* topic : {"/odom", "/tf", "/tf_static", "/wrong"}) {
        copy["ros"]["mappings"][0]["topic"] = topic;
        reject(active, copy);
    }
    copy = body;
    copy["ros"]["mappings"][0]["hz"] = 20;
    reject(active, copy);
    copy = body;
    copy["ros"]["mappings"][0]["source"] = "uptimeSeconds";
    reject(active, copy);
#else
    reject(active, copy);
#endif
}
#endif

int main() {
    RobotConfig active;
    assert(!loadRobotConfig(active) && !active.revision && !disk.writes);
    auto body = encode(active);
    assert(!updateRobotConfig(body.as<JsonVariantConst>(), active) && !disk.attempts);
    for (const char* bad : {"[]", "null", "{}", R"({"revision":false})", R"({"revision":"0"})",
                            R"({"revision":-1})", R"({"revision":4294967296})", R"({"revision":1})",
                            R"({"revision":0,"dryRun":1})", R"({"revision":0,"enabled":true})",
                            R"({"revision":0,"generation":1})", R"({"revision":0,"ros":null})",
                            R"({"revision":0,"drive":null})"})
        reject(active, json(bad));
    auto large = body;
    large["ros"] = String(2048, 'a');
    reject(active, large, "CONFIG_TOO_LARGE");
    {
        std::lock_guard<std::recursive_mutex> locked(ConfigStorage::transactionMutex());
        std::thread contender([&] {
            assert(!std::strcmp(loadRobotConfig(active), "CONFIG_BUSY"));
            reject(active, body, "CONFIG_BUSY");
        });
        contender.join();
    }
#if FASTBEE_ENABLE_CHASSIS
    checkDrive(active, body);
#else
    assert(body["drive"].isNull());
    reject(active, json(R"({"revision":0,"drive":{"model":"none","wheels":[]}})"), "CHASSIS_UNAVAILABLE");
#endif
#if FASTBEE_ENABLE_MICRO_ROS
    checkRos(active, body);
#else
    assert(body["ros"].isNull());
    reject(active, json(R"({"revision":0,"ros":{}})"), "MICRO_ROS_UNAVAILABLE");
#endif
    const unsigned reads = disk.reads;
    body["dryRun"] = true;
    assert(!updateRobotConfig(body.as<JsonVariantConst>(), active));
    assert(!active.revision && disk.reads == reads && !disk.attempts);
    body["dryRun"] = false;
#if FASTBEE_ENABLE_CHASSIS || FASTBEE_ENABLE_MICRO_ROS
    FastBee::failAllocation = true;
    reject(active, body, "NO_MEMORY");
    FastBee::failAllocation = false;
    disk.failCommit = true;
    assert(!std::strcmp(updateRobotConfig(body.as<JsonVariantConst>(), active), "STORAGE_UNAVAILABLE"));
    assert(!active.revision && disk.primary.empty() && disk.attempts == 1);
    disk.failCommit = false;
    assert(!updateRobotConfig(body.as<JsonVariantConst>(), active));
    assert(active.revision == 1 && disk.writes == 1 && disk.primary == dump(active));
    assert(disk.primary.find("dryRun") == String::npos);
    reject(active, body, "REVISION_CONFLICT");
    RobotConfig restored;
    assert(!loadRobotConfig(restored) && dump(restored) == dump(active));
    auto persisted = encode(restored);
    assert(!updateRobotConfig(persisted.as<JsonVariantConst>(), restored) && disk.writes == 1);
    const auto validFile = disk.primary;
    const auto previous = dump(active);
    for (auto state : {Load::Invalid, Load::Unavailable, Load::Missing}) {
        disk.state = state;
        assert(loadRobotConfig(active) && dump(active) == previous);
        reject(active, persisted);
    }
    disk.state = Load::Ok;
    disk.primary = R"({"revision":1,"secret":1})";
    assert(loadRobotConfig(active) && dump(active) == previous);
    reject(active, persisted);
    disk.primary = R"({"revision":1})";
    reject(active, persisted, "REVISION_CONFLICT");
    disk.primary = validFile;
#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_MICRO_ROS
    auto disableDrive = json(R"({"revision":1,"drive":{"model":"none","wheels":[]}})");
    assert(!updateRobotConfig(disableDrive.as<JsonVariantConst>(), active));
    assert(active.revision == 2 && !active.drive.wheelCount && active.ros.mappingCount == 1);
    assert(!loadRobotConfig(restored) && dump(restored) == dump(active));
#endif
    disk.primary = R"({"revision":4294967295})";
    assert(!loadRobotConfig(active));
    body["revision"] = UINT32_MAX;
    reject(active, body, "REVISION_EXHAUSTED");
    body["dryRun"] = true;
    reject(active, body, "REVISION_EXHAUSTED");
#else
    static_assert(sizeof(RobotConfig) == sizeof(uint32_t));
    assert(dump(active) == R"({"revision":0})");
    disk.primary = R"({"revision":4,"ros":{"transport":"udp"}})";
    disk.state = Load::Ok;
    assert(loadRobotConfig(active) && !active.revision);
    reject(active, body, "MICRO_ROS_UNAVAILABLE");
#endif
}
#else
int main() { return 0; }
#endif
