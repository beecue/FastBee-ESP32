#pragma once

#if defined(FASTBEE_ROS_STANDALONE_RAM_MB)
// Private ESP-IDF executable. Never select this path in a FastBee product environment.
#include "sdkconfig.h"
#include "core/ChipConfig.h"
#if !defined(ESP_PLATFORM) || defined(ARDUINO) || \
    defined(FASTBEE_ROBOT_PROFILE) || defined(FASTBEE_ENABLE_MICRO_ROS) || \
    !CHIP_HAS_EXPLICIT_TARGET || !CHIP_IS_ESP32S3 || \
    !CONFIG_ESPTOOLPY_FLASHSIZE_4MB || !CONFIG_ESP_CONSOLE_NONE || !CONFIG_ESP_SYSTEM_PANIC_SILENT_REBOOT
#error "Expected a standalone console-free ESP-IDF S3 4 MiB candidate"
#endif
#if FASTBEE_ROS_STANDALONE_RAM_MB == 0
#if defined(CONFIG_SPIRAM)
#error "F4R0 must run without PSRAM"
#endif
#elif FASTBEE_ROS_STANDALONE_RAM_MB != 2 || !CONFIG_SPIRAM_MODE_QUAD || !CONFIG_SPIRAM_BOOT_INIT
#error "Expected F4R0 or F4R2 with initialized quad PSRAM"
#endif
#define FASTBEE_ENABLE_MICRO_ROS 1
#define FASTBEE_ENABLE_MICRO_ROS_SERIAL 1
#define FASTBEE_ENABLE_MICRO_ROS_UDP 0
#define FASTBEE_ENABLE_MICRO_ROS_SCALAR 1
#define FASTBEE_ENABLE_MICRO_ROS_MOTION 0
#define FASTBEE_ENABLE_MICRO_ROS_SENSORS 0
#define FASTBEE_ENABLE_MICRO_ROS_ODOMETRY 0
#define FASTBEE_ENABLE_MICRO_ROS_SCAN 0
#else
#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_MICRO_ROS && (!CHIP_IS_ESP32S3 || !FASTBEE_CUSTOM_FEATURES || !FASTBEE_ROBOT_DEVELOPMENT || \
    (FASTBEE_ROBOT_PROFILE != 4 && FASTBEE_ROBOT_PROFILE != 5 && FASTBEE_ROBOT_PROFILE != 6) || \
    ((FASTBEE_ROBOT_PROFILE != 5) != (FASTBEE_USE_PSRAM != 0)) || !FASTBEE_ENABLE_ROBOT_CONSOLE || \
    (FASTBEE_ENABLE_MICRO_ROS_UDP + FASTBEE_ENABLE_MICRO_ROS_SERIAL != 1))
#error "micro-ROS needs a dedicated S3 console and exactly one transport"
#endif
#endif

#if FASTBEE_ENABLE_MICRO_ROS
#if FASTBEE_ENABLE_MICRO_ROS_SCAN && !FASTBEE_ENABLE_LIDAR_FULL_SCAN
#error "LaserScan requires full frame acquisition"
#endif

#include <cstddef>
#include <cstdint>

namespace FastBee::Robot {

#if FASTBEE_ROBOT_PROFILE == 5 || (FASTBEE_ROBOT_PROFILE == 6 && !FASTBEE_ENABLE_MICRO_ROS_MOTION)
inline constexpr bool kCompactF4 = true;
#define FASTBEE_ROS_PUBLISH_ONLY 1
#else
inline constexpr bool kCompactF4 = false;
#if defined(FASTBEE_ROS_STANDALONE_RAM_MB)
#define FASTBEE_ROS_PUBLISH_ONLY 1
#else
#define FASTBEE_ROS_PUBLISH_ONLY 0
#endif
#endif

enum class MicroRosType : uint8_t { Invalid, Float32, Bool, Int32, UInt16, Twist, Imu, Odometry, LaserScan };
MicroRosType microRosType(const char* name);

struct MicroRosMapping {
    bool subscribe = false;
    char topic[64] = {};  // Absolute or relative to nameSpace.
    MicroRosType type = MicroRosType::Invalid;
    char source[48] = {};
    uint8_t hz = 1;
    uint16_t maxAgeMs = 1000;
    // A trusted, verified gateway is required even when these limits are set.
    float maxSpeedMps = 0;
    float maxYawRadps = 0;
};

struct MicroRosConfig {
    char host[64] = {};
    uint16_t port = 0;
    char node[32] = {};
    char nameSpace[48] = "/";
    uint16_t domain = 0;
    uint8_t count = 0;
    static constexpr uint8_t capacity = kCompactF4 ? 1 : 8;
    MicroRosMapping mappings[capacity] = {};
};

const char* microRosValidate(const MicroRosConfig& config);

struct MicroRosScalar {
    float f32 = 0;
    int32_t i32 = 0;
    uint16_t u16 = 0;
    bool boolean = false;
};

struct MicroRosVector {
    double x = 0, y = 0, z = 0;
};
struct MicroRosQuaternion {
    double x = 0, y = 0, z = 0, w = 0;
};

#if FASTBEE_ENABLE_MICRO_ROS_SENSORS
struct MicroRosImu {
    MicroRosVector angularVelocity, linearAcceleration;
    bool hasOrientation = false;
    MicroRosQuaternion orientation;
    double orientationCov[9] = {}, angularCov[9] = {}, linearCov[9] = {};
};
#endif
#if FASTBEE_ENABLE_MICRO_ROS_ODOMETRY
struct MicroRosOdometry {
    char childFrame[32] = {};
    MicroRosVector position, linearVelocity, angularVelocity;
    MicroRosQuaternion orientation;
    double poseCov[36] = {}, twistCov[36] = {};
};
#endif
#if FASTBEE_ENABLE_MICRO_ROS_SCAN
struct MicroRosScan {
    float angleMin = 0, angleIncrement = 0, timeIncrement = 0, scanTime = 0;
    float rangeMin = 0, rangeMax = 0;
    // Zero-copy view. A missing return is +infinity, never a synthetic zero.
    const float* ranges = nullptr;
    const float* intensities = nullptr;
    size_t count = 0;
};
#endif

struct MicroRosSample {
    uint32_t sampledMs = 0;
    uint32_t sequence = 0;  // Increasing per source, nonzero, modulo 2^32.
    MicroRosScalar scalar;
    char frame[32] = {};
#if FASTBEE_ENABLE_MICRO_ROS_SENSORS
    const MicroRosImu* imu = nullptr;
#endif
#if FASTBEE_ENABLE_MICRO_ROS_ODOMETRY
    const MicroRosOdometry* odometry = nullptr;
#endif
#if FASTBEE_ENABLE_MICRO_ROS_SCAN
    const MicroRosScan* scan = nullptr;
#endif
};

struct MicroRosInput {
    MicroRosScalar scalar;
    double speedMps = 0, yawRadps = 0;
    uint32_t generation = 0, receivedMs = 0;
};

#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
// Dedicated port leased by the platform. Never open the console or configure pins here.
struct MicroRosSerial {
    enum class Kind : uint8_t { None, Uart, UsbCdc } kind = Kind::None;
    uint8_t controller = 0;
    uint32_t baud = 0;
    bool exclusive = false, sharesLogs = true, sharesConsole = true;
    bool (*acquire)(void*) = nullptr;
    bool (*owned)(void*) = nullptr;
    bool (*release)(void*) = nullptr;
    size_t (*read)(void*, uint8_t*, size_t, uint32_t timeoutMs) = nullptr;
    size_t (*write)(void*, const uint8_t*, size_t, uint32_t timeoutMs) = nullptr;
};
#endif

struct MicroRosHooks {
    void* context = nullptr;
    bool (*staReady)(void*) = nullptr;
    // Optional non-blocking lookup from an existing resolver. No DNS inside XRCE.
    bool (*resolve)(void*, const char*, char (&ipv4)[16]) = nullptr;
    bool (*sample)(void*, const MicroRosMapping&, MicroRosSample&) = nullptr;
    // If sample() lends memory, keep it stable until this callback.
    void (*releaseSample)(void*, const MicroRosSample&) = nullptr;
    // These three callbacks are mandatory for subscriptions. A new session starts unarmed.
    bool (*authorized)(void*, const MicroRosMapping&, uint32_t generation) = nullptr;
    bool (*input)(void*, const MicroRosMapping&, const MicroRosInput&) = nullptr;
    void (*revoke)(void*, uint32_t generation) = nullptr;
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
    void (*denied)(void*, uint32_t generation) = nullptr;
#endif
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
    MicroRosSerial serial;
#endif
};

struct MicroRosStatus {
    const char* state = "stopped";
    const char* reason = "";
    uint32_t generation = 0, tx = 0, rx = 0, rejected = 0, skipped = 0, retries = 0;
    bool synchronized = false;
};

// Single owner. Serialize these calls on a non-realtime worker. Copy status across threads there.
class MicroRosClient final {
public:
    MicroRosClient(const MicroRosClient&) = delete;
    MicroRosClient& operator=(const MicroRosClient&) = delete;
    bool start(const MicroRosConfig& config, const MicroRosHooks& hooks, bool probeOnly = false);
    void tick();
    bool stop();
    MicroRosStatus status() const { return status_; }

private:
    friend MicroRosClient& microRosClient();
    MicroRosClient() = default;
    struct Session;
    Session* session_ = nullptr;
    MicroRosStatus status_;
    uint32_t epoch_ = 0;
    void failed(const char* reason);
    bool close();
    void run();
};

MicroRosClient& microRosClient();

}  // namespace FastBee::Robot
#endif
