#pragma once

#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_ROBOT_CONSOLE

#include <ArduinoJson.h>
#include <cstddef>
#include <cstdint>

namespace FastBee::Robot {

// Compact builds keep their single mapping and smaller configuration budget.
#if FASTBEE_ENABLE_MICRO_ROS && (FASTBEE_ROBOT_PROFILE == 4 || FASTBEE_ROBOT_PROFILE == 6) && \
    (FASTBEE_ENABLE_MICRO_ROS_MOTION || FASTBEE_ENABLE_MICRO_ROS_SENSORS || FASTBEE_ENABLE_MICRO_ROS_SCAN)
#define FASTBEE_ROS_MULTI 1
#else
#define FASTBEE_ROS_MULTI 0
#endif
constexpr size_t kRobotAxesMaxBytes = 2048;
constexpr size_t kRobotConfigMaxBytes = FASTBEE_ROS_MULTI ? 3072 : 2048;

#if FASTBEE_ENABLE_CHASSIS
struct RobotWheelConfig {
    char motor[32]{};
    char encoder[32]{};
    bool reversed = false;
};

struct RobotDriveConfig {
    char model[6] = "none";
    uint8_t wheelCount = 0;
    RobotWheelConfig wheels[4]{};
    float diameterMm = 0;
    float trackMm = 0;
    float maxSpeedMps = 0;
};
#endif

#if FASTBEE_ENABLE_MICRO_ROS
struct RobotMappingConfig {
    char direction[4]{};
    char topic[64]{};
    char type[10]{};
    char source[FASTBEE_ROS_MULTI ? 38 : 32]{}; // cache. + a 31-byte stable ID
    uint8_t hz = 0;
};

struct RobotRosConfig {
#if FASTBEE_ENABLE_MICRO_ROS_UDP
    char transport[7] = "udp";
#elif FASTBEE_ENABLE_MICRO_ROS_SERIAL
    char transport[7] = "serial";
#else
#error "A robot ROS draft requires a compiled transport"
#endif
    char host[64]{};
    uint16_t port = 8888;
    char node[32] = "fastbee";
    char nameSpace[32] = "/";
    uint8_t domain = 0;
    uint8_t mappingCount = 0;
    static constexpr uint8_t capacity = FASTBEE_ROS_MULTI ? 8 : 1;
    RobotMappingConfig mappings[capacity]{};
};

enum class RobotRosTier : uint8_t { Trial, Light, Standard, Full };
// Check the planned budgets independently. Higher tiers never grant admission.
const char* preflightRobotMappings(JsonArrayConst mappings, RobotRosTier tier);
#endif

// A draft contains no runtime enable bits, hardware authorization or control state.
struct RobotConfig {
    uint32_t revision = 0;
#if FASTBEE_ENABLE_CHASSIS
    RobotDriveConfig drive;
#endif
#if FASTBEE_ENABLE_MICRO_ROS
    RobotRosConfig ros;
#endif
};
static_assert(sizeof(RobotConfig) <= (FASTBEE_ROS_MULTI ? 1408 : 576), "Review robot draft memory budget");

// The caller owns the synchronization of active and bounds the raw request body.
// Null means success. A dry run and every failure leave active untouched.
const char* loadRobotConfig(RobotConfig& active);
const char* updateRobotConfig(JsonVariantConst body, RobotConfig& active);
bool writeRobotConfig(const RobotConfig& config, JsonObject out);

}  // namespace FastBee::Robot

#endif
