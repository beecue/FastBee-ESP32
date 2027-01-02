#include "robot/MicroRosClient.h"

#if FASTBEE_ENABLE_MICRO_ROS
#include "MicroRosTransport.h"

#include <cstdio>
#include <cstring>
#include <new>

#if !defined(FASTBEE_ROS_STANDALONE_RAM_MB)
#include <esp_arduino_version.h>
// The pinned precompiled Arduino S3 SDK uses a 16 MB sdkconfig even for
// smaller modules. The PIO image header and runtime slot checks enforce F4.
#if ESP_ARDUINO_VERSION != ESP_ARDUINO_VERSION_VAL(3, 3, 8) || !CONFIG_ESPTOOLPY_FLASHSIZE_16MB
#error "Expected the pinned Arduino 3.3.8 S3 SDK"
#endif
#if (FASTBEE_ROBOT_PROFILE == 5 || FASTBEE_ROBOT_PROFILE == 6) && !CONFIG_SPIRAM_MODE_QUAD
#error "F4 control requires the S3 Quad SPI SDK"
#endif
#endif
#include <esp_idf_version.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <rcutils/allocator.h>
#include <rmw/init.h>
#include <rmw/qos_profiles.h>
#include <rmw_microros/rmw_microros.h>
#include <rosidl_runtime_c/message_type_support_struct.h>
#if ESP_IDF_VERSION != ESP_IDF_VERSION_VAL(5, 5, 4) || \
    __GNUC__ != 14 || __GNUC_MINOR__ != 2 || !CHIP_HAS_EXPLICIT_TARGET || !CHIP_IS_ESP32S3 || \
    CONFIG_FREERTOS_HZ != 1000 || CONFIG_LWIP_MAX_SOCKETS != 16 || !CONFIG_LWIP_IPV4 || !CONFIG_LWIP_IPV6
#error "Review micro-ROS ABI and SDK configuration before changing target or toolchain"
#endif
#if FASTBEE_ENABLE_MICRO_ROS_SCALAR
#include <std_msgs/msg/bool.h>
#include <std_msgs/msg/float32.h>
#include <std_msgs/msg/int32.h>
#include <std_msgs/msg/u_int16.h>
#endif
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
#include <geometry_msgs/msg/twist.h>
#endif
#if FASTBEE_ENABLE_MICRO_ROS_SENSORS
#include <sensor_msgs/msg/imu.h>
#endif
#if FASTBEE_ENABLE_MICRO_ROS_ODOMETRY
#include <nav_msgs/msg/odometry.h>
#endif
#if FASTBEE_ENABLE_MICRO_ROS_SCAN
#include <sensor_msgs/msg/laser_scan.h>
#endif

#if FASTBEE_ENABLE_MICRO_ROS_UDP && (!defined(RMW_UXRCE_TRANSPORT_UDP) || !defined(RMW_UXRCE_TRANSPORT_IPV4) || \
    !defined(UCLIENT_PROFILE_UDP) || defined(RMW_UXRCE_TRANSPORT_CUSTOM))
#error "Expected the IPv4 UDP Jazzy package"
#endif
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL && (!defined(RMW_UXRCE_TRANSPORT_CUSTOM) || !defined(UCLIENT_PROFILE_STREAM_FRAMING) || \
    !defined(UCLIENT_PROFILE_CUSTOM_TRANSPORT) || defined(RMW_UXRCE_TRANSPORT_UDP))
#error "Expected the framed custom transport Jazzy package"
#endif
#if defined(RMW_UXRCE_ALLOW_DYNAMIC_ALLOCATIONS) || defined(RMW_UXRCE_GRAPH)
#error "Unexpected dynamic or graph resources in micro-ROS package"
#endif

namespace FastBee::Robot::MicroRosTransport {
namespace {
using Type = MicroRosType;
constexpr int kTimeout = 40;
constexpr bool kStandard = FASTBEE_ENABLE_MICRO_ROS_MOTION || FASTBEE_ENABLE_MICRO_ROS_SENSORS ||
                           FASTBEE_ENABLE_MICRO_ROS_ODOMETRY || FASTBEE_ENABLE_MICRO_ROS_SCAN;
// The lock identifies Jazzy. Also reject a stale three-pointer rosidl header on the include path.
static_assert(offsetof(rosidl_message_type_support_t, get_type_hash_func) == 3 * sizeof(void*) &&
              sizeof(rosidl_message_type_support_t) == 6 * sizeof(void*), "Expected Jazzy rosidl type support");
static_assert(RMW_UXRCE_MAX_SESSIONS == 1 && RMW_UXRCE_MAX_WAIT_SETS == 1 && RMW_UXRCE_MAX_NODES == 1);
static_assert(RMW_UXRCE_MAX_PUBLISHERS == (kCompactF4 ? 1 : FASTBEE_ENABLE_MICRO_ROS_SCAN ? 4 : kStandard ? 3 : 2));
static_assert(RMW_UXRCE_MAX_SUBSCRIPTIONS == (kCompactF4 ? 1 : kStandard ? 4 : 2));
static_assert(RMW_UXRCE_MAX_HISTORY == (kCompactF4 ? 1 : kStandard ? 4 : 2));
static_assert(RMW_UXRCE_MAX_TRANSPORT_MTU == 512 && RMW_UXRCE_STREAM_HISTORY_INPUT == 2);
static_assert(RMW_UXRCE_STREAM_HISTORY_OUTPUT == (FASTBEE_ENABLE_MICRO_ROS_SCAN ? 8 : 4));
static_assert(RMW_UXRCE_NODE_NAME_MAX_LENGTH >= 80 && RMW_UXRCE_TOPIC_NAME_MAX_LENGTH >= 114);
static_assert(RMW_UXRCE_ENTITY_CREATION_TIMEOUT == 100 && RMW_UXRCE_ENTITY_DESTROY_TIMEOUT == 0 &&
              RMW_UXRCE_PUBLISH_RELIABLE_TIMEOUT == kTimeout);
static_assert(UXR_CONFIG_MAX_SESSION_CONNECTION_ATTEMPTS == 2 && UXR_CONFIG_MIN_SESSION_CONNECTION_INTERVAL == 100);

struct Entity {
    rmw_publisher_t* pub = nullptr;
#if !FASTBEE_ROS_PUBLISH_ONLY
    rmw_subscription_t* sub = nullptr;
    bool ready = false;
#endif
};

struct Runtime {
    rmw_init_options_t options = rmw_get_zero_initialized_init_options();
    rmw_context_t context = rmw_get_zero_initialized_context();
    rmw_node_t* node = nullptr;
#if !FASTBEE_ROS_PUBLISH_ONLY
    rmw_wait_set_t* wait = nullptr;
#endif
    Entity entities[MicroRosConfig::capacity];
    bool initialized = false;
    bool connected = false;
#if FASTBEE_ENABLE_MICRO_ROS_SENSORS || FASTBEE_ENABLE_MICRO_ROS_ODOMETRY || FASTBEE_ENABLE_MICRO_ROS_SCAN
    int64_t epochNs = 0;
    uint32_t syncMs = 0;
#endif
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
    const MicroRosHooks* hooks = nullptr;
    bool leased = false;
    bool ioFault = false;
#endif
};

Runtime* active = nullptr;

bool transportReady() {
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
    if (!active || !active->leased || active->ioFault) return false;
    const auto& h = *active->hooks;
    if (!h.serial.owned(h.context)) active->ioFault = true;
    return !active->ioFault;
#else
    return true;
#endif
}

#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
bool serialOpen(uxrCustomTransport* transport) {
    return transport && transport->args == active && transportReady();
}

// The lease spans both the short probe and the actual session. Release only after rmw_shutdown.
bool serialClose(uxrCustomTransport*) { return true; }

size_t serialWrite(uxrCustomTransport* t, const uint8_t* bytes, size_t length, uint8_t* error) {
    *error = 1;
    if (!serialOpen(t)) return 0;
    const auto& h = *active->hooks;
    const size_t count = h.serial.write(h.context, bytes, length, kTimeout);
    if (count != length) {
        active->ioFault = true;  // Partial frames are not retried as new commands.
        return 0;
    }
    *error = 0;
    return count;
}

size_t serialRead(uxrCustomTransport* t, uint8_t* bytes, size_t length, int timeout, uint8_t* error) {
    *error = 1;
    if (!serialOpen(t)) return 0;
    const auto& h = *active->hooks;
    const uint32_t limit = timeout <= 0 ? 0 : timeout > kTimeout ? kTimeout : timeout;
    const size_t count = h.serial.read(h.context, bytes, length, limit);
    if (count > length) {
        active->ioFault = true;
        return 0;
    }
    *error = 0;
    return count;
}
#endif

const rosidl_message_type_support_t* support(Type t) {
    switch (t) {
#if FASTBEE_ENABLE_MICRO_ROS_SCALAR
        case Type::Bool: return ROSIDL_GET_MSG_TYPE_SUPPORT(std_msgs, msg, Bool);
        case Type::Int32: return ROSIDL_GET_MSG_TYPE_SUPPORT(std_msgs, msg, Int32);
        case Type::UInt16: return ROSIDL_GET_MSG_TYPE_SUPPORT(std_msgs, msg, UInt16);
        case Type::Float32: return ROSIDL_GET_MSG_TYPE_SUPPORT(std_msgs, msg, Float32);
#endif
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
        case Type::Twist: return ROSIDL_GET_MSG_TYPE_SUPPORT(geometry_msgs, msg, Twist);
#endif
#if FASTBEE_ENABLE_MICRO_ROS_SENSORS
        case Type::Imu: return ROSIDL_GET_MSG_TYPE_SUPPORT(sensor_msgs, msg, Imu);
#endif
#if FASTBEE_ENABLE_MICRO_ROS_ODOMETRY
        case Type::Odometry: return ROSIDL_GET_MSG_TYPE_SUPPORT(nav_msgs, msg, Odometry);
#endif
#if FASTBEE_ENABLE_MICRO_ROS_SCAN
        case Type::LaserScan: return ROSIDL_GET_MSG_TYPE_SUPPORT(sensor_msgs, msg, LaserScan);
#endif
        default: return nullptr;
    }
}

#if FASTBEE_ENABLE_MICRO_ROS_SENSORS || FASTBEE_ENABLE_MICRO_ROS_ODOMETRY || FASTBEE_ENABLE_MICRO_ROS_SCAN
// Serialized synchronously by rmw_publish. Borrow read-only buffers only until it returns.
rosidl_runtime_c__String view(const char* data) {
    const size_t n = strlen(data);
    return {const_cast<char*>(data), n, n + 1};
}

bool validEpoch(int64_t ns) {
    return ns > 0 && ns / 1000000000 <= INT32_MAX;
}

bool header(std_msgs__msg__Header& h, const MicroRosSample& sample, uint32_t at) {
    if (!active->epochNs || !rmw_uros_epoch_synchronized()) return false;
    // XRCE's POSIX clock follows CLOCK_REALTIME. Use the last Agent sync and monotonic
    // sample ticks between updates so an unrelated SNTP step cannot move a ROS stamp.
    const int64_t offsetMs = int64_t(at - active->syncMs) - int64_t(at - sample.sampledMs);
    const int64_t stamp = active->epochNs + offsetMs * 1000000;
    if (!validEpoch(stamp)) return false;
    h.stamp.sec = int32_t(stamp / 1000000000);
    h.stamp.nanosec = uint32_t(stamp % 1000000000);
    h.frame_id = view(sample.frame);
    return true;
}
#endif
}  // namespace

uint32_t now() { return uint32_t(esp_timer_get_time() / 1000); }
uint32_t jitter() { return esp_random(); }

bool probe(const MicroRosConfig& c, const MicroRosHooks& h, const char* ipv4) {
    if (active) return false;
    active = new (std::nothrow) Runtime;
    if (!active) return false;
    auto& r = *active;
    if (rmw_init_options_init(&r.options, rcutils_get_default_allocator()) != RMW_RET_OK) return false;
    r.initialized = true;
    r.options.domain_id = c.domain;
#if FASTBEE_ENABLE_MICRO_ROS_UDP
    (void)h;
    char port[6];
    snprintf(port, sizeof(port), "%u", unsigned(c.port));
    if (rmw_uros_options_set_udp_address(ipv4, port, &r.options) != RMW_RET_OK) return false;
#else
    (void)ipv4;
    r.hooks = &h;
    if (!h.serial.acquire(h.context)) return false;
    r.leased = true;
    if (!h.serial.owned(h.context) ||
        rmw_uros_options_set_custom_transport(true, &r, serialOpen, serialClose, serialWrite, serialRead,
                                              &r.options) != RMW_RET_OK) return false;
#endif
    return rmw_uros_ping_agent_options(kTimeout, 1, &r.options) == RMW_RET_OK && transportReady();
}

bool connect(const MicroRosConfig& c) {
    auto& r = *active;
    if (rmw_init(&r.options, &r.context) != RMW_RET_OK) return false;
    r.connected = true;
    // Use best effort for teardown so a disappeared Agent cannot hold the local worker.
    if (rmw_uros_set_context_entity_destroy_session_timeout(&r.context, 0) != RMW_RET_OK ||
        rmw_uros_set_context_entity_creation_session_timeout(&r.context, 100) != RMW_RET_OK) return false;
    r.node = rmw_create_node(&r.context, c.node, c.nameSpace);
    if (!r.node || !transportReady()) return false;
#if !FASTBEE_ROS_PUBLISH_ONLY
    for (uint8_t i = 0; i < c.count; ++i) {
        if (!c.mappings[i].subscribe) continue;
        r.wait = rmw_create_wait_set(&r.context, 4);
        return r.wait != nullptr;
    }
#endif
    return true;
}

bool add(uint8_t i, const MicroRosMapping& m, const char* topic) {
    auto& e = active->entities[i];
    const auto* type = support(m.type);
    if (!type) return false;
    rmw_qos_profile_t qos = rmw_qos_profile_sensor_data;
    qos.depth = 1;
    qos.history = RMW_QOS_POLICY_HISTORY_KEEP_LAST;
    qos.durability = RMW_QOS_POLICY_DURABILITY_VOLATILE;
    if (m.subscribe) {
#if FASTBEE_ROS_PUBLISH_ONLY
        return false;
#else
        // Bound the time a sample may sit in the Jazzy RMW input pool before rmw_take.
        qos.lifespan = {uint64_t(m.maxAgeMs / 1000), uint64_t(m.maxAgeMs % 1000) * 1000000};
        const rmw_subscription_options_t options{};
        e.sub = rmw_create_subscription(active->node, type, topic, &qos, &options);
        return e.sub && transportReady();
#endif
    }
    if (m.type == Type::LaserScan || m.type == Type::Odometry) {
        qos.reliability = RMW_QOS_POLICY_RELIABILITY_RELIABLE;
    }
    const rmw_publisher_options_t options{};
    e.pub = rmw_create_publisher(active->node, type, topic, &qos, &options);
    return e.pub && transportReady() && (qos.reliability != RMW_QOS_POLICY_RELIABILITY_RELIABLE ||
                     rmw_uros_set_publisher_session_timeout(e.pub, kTimeout) == RMW_RET_OK);
}

bool synchronize() {
    if (rmw_uros_sync_session(kTimeout) != RMW_RET_OK || !rmw_uros_epoch_synchronized() || !transportReady())
        return false;
#if FASTBEE_ENABLE_MICRO_ROS_SENSORS || FASTBEE_ENABLE_MICRO_ROS_ODOMETRY || FASTBEE_ENABLE_MICRO_ROS_SCAN
    const int64_t epoch = rmw_uros_epoch_nanos();
    if (!validEpoch(epoch)) return false;
    active->epochNs = epoch;
    active->syncMs = now();
#endif
    return true;
}

bool ping() { return rmw_uros_ping_agent(kTimeout, 1) == RMW_RET_OK && transportReady(); }

bool poll() {
    if (!transportReady()) return false;
#if !FASTBEE_ROS_PUBLISH_ONLY
    if (!active->wait) return true;
    void* handles[4];
    size_t n = 0;
    for (auto& e : active->entities) {
        if (e.sub) {
            if (n >= 4) return false;
            handles[n++] = e.sub->data;
        }
    }
    rmw_subscriptions_t subs{n, handles};
    const rmw_time_t timeout{0, 0};
    const auto ret = rmw_wait(&subs, nullptr, nullptr, nullptr, nullptr, active->wait, &timeout);
    if ((ret != RMW_RET_OK && ret != RMW_RET_TIMEOUT) || !transportReady()) return false;
    n = 0;
    for (auto& e : active->entities) {
        if (e.sub) e.ready = ret == RMW_RET_OK && handles[n++] != nullptr;
    }
#endif
    return true;
}

#if !FASTBEE_ROS_PUBLISH_ONLY
bool take(uint8_t index, Type type, MicroRosInput& out, bool& taken) {
    auto& e = active->entities[index];
    taken = false;
    if (!e.ready) return true;
    e.ready = false;
    auto read = [&](auto& msg) { return rmw_take(e.sub, &msg, &taken, nullptr) == RMW_RET_OK; };
    switch (type) {
#if FASTBEE_ENABLE_MICRO_ROS_SCALAR
        case Type::Bool: {
            std_msgs__msg__Bool msg{};
            if (!read(msg)) return false;
            out.scalar.boolean = msg.data;
            break;
        }
        case Type::Int32: {
            std_msgs__msg__Int32 msg{};
            if (!read(msg)) return false;
            out.scalar.i32 = msg.data;
            break;
        }
        case Type::UInt16: {
            std_msgs__msg__UInt16 msg{};
            if (!read(msg)) return false;
            out.scalar.u16 = msg.data;
            break;
        }
        case Type::Float32: {
            std_msgs__msg__Float32 msg{};
            if (!read(msg)) return false;
            out.scalar.f32 = msg.data;
            break;
        }
#endif
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
        case Type::Twist: {
            geometry_msgs__msg__Twist msg{};
            if (!read(msg)) return false;
            // Differential drive cannot interpret lateral/vertical or roll/pitch components.
            if (msg.linear.y != 0 || msg.linear.z != 0 || msg.angular.x != 0 || msg.angular.y != 0) return false;
            out.speedMps = msg.linear.x;
            out.yawRadps = msg.angular.z;
            break;
        }
#endif
        default: return false;
    }
    return true;
}
#endif

bool publish(uint8_t i, const MicroRosMapping& m, const MicroRosSample& s, uint32_t age) {
    auto write = [i](const auto& msg) {
        // Best-effort RMW reports serialization success even when the framed writer failed.
        return rmw_publish(active->entities[i].pub, &msg, nullptr) == RMW_RET_OK && transportReady();
    };
    const uint32_t at = now();
    if (age > m.maxAgeMs || at - s.sampledMs > m.maxAgeMs || !transportReady()) return false;
    switch (m.type) {
#if FASTBEE_ENABLE_MICRO_ROS_SCALAR
        case Type::Bool: return write(std_msgs__msg__Bool{s.scalar.boolean});
        case Type::Int32: return write(std_msgs__msg__Int32{s.scalar.i32});
        case Type::UInt16: return write(std_msgs__msg__UInt16{s.scalar.u16});
        case Type::Float32: return write(std_msgs__msg__Float32{s.scalar.f32});
#endif
#if FASTBEE_ENABLE_MICRO_ROS_SENSORS
        case Type::Imu: {
            sensor_msgs__msg__Imu msg{};
            if (!header(msg.header, s, at)) return false;
            const auto& v = *s.imu;
            const auto& a = v.angularVelocity;
            const auto& l = v.linearAcceleration;
            msg.angular_velocity = {a.x, a.y, a.z};
            msg.linear_acceleration = {l.x, l.y, l.z};
            memcpy(msg.angular_velocity_covariance, v.angularCov, sizeof(v.angularCov));
            memcpy(msg.linear_acceleration_covariance, v.linearCov, sizeof(v.linearCov));
            if (v.hasOrientation) {
                const auto& q = v.orientation;
                msg.orientation = {q.x, q.y, q.z, q.w};
                memcpy(msg.orientation_covariance, v.orientationCov, sizeof(v.orientationCov));
            } else {
                msg.orientation_covariance[0] = -1;
            }
            return write(msg);
        }
#endif
#if FASTBEE_ENABLE_MICRO_ROS_ODOMETRY
        case Type::Odometry: {
            nav_msgs__msg__Odometry msg{};
            if (!header(msg.header, s, at)) return false;
            const auto& v = *s.odometry;
            msg.child_frame_id = view(v.childFrame);
            const auto& a = v.angularVelocity;
            const auto& l = v.linearVelocity;
            const auto& p = v.position;
            const auto& q = v.orientation;
            msg.pose.pose.position = {p.x, p.y, p.z};
            msg.pose.pose.orientation = {q.x, q.y, q.z, q.w};
            msg.twist.twist.linear = {l.x, l.y, l.z};
            msg.twist.twist.angular = {a.x, a.y, a.z};
            memcpy(msg.pose.covariance, v.poseCov, sizeof(v.poseCov));
            memcpy(msg.twist.covariance, v.twistCov, sizeof(v.twistCov));
            return write(msg);
        }
#endif
#if FASTBEE_ENABLE_MICRO_ROS_SCAN
        case Type::LaserScan: {
            sensor_msgs__msg__LaserScan msg{};
            if (!header(msg.header, s, at)) return false;
            const auto& v = *s.scan;
            msg.angle_min = v.angleMin;
            msg.angle_increment = v.angleIncrement;
            msg.angle_max = v.angleMin + (v.count - 1) * v.angleIncrement;
            msg.time_increment = v.timeIncrement;
            msg.scan_time = v.scanTime;
            msg.range_min = v.rangeMin;
            msg.range_max = v.rangeMax;
            msg.ranges = {const_cast<float*>(v.ranges), v.count, v.count};
            if (v.intensities) msg.intensities = {const_cast<float*>(v.intensities), v.count, v.count};
            return write(msg);
        }
#endif
        default: return false;
    }
}

bool close() {
    if (!active) return true;
    auto& r = *active;
    bool ok = true;
    for (int i = MicroRosConfig::capacity - 1; i >= 0; --i) {
        auto& e = r.entities[i];
        if (e.pub && rmw_destroy_publisher(r.node, e.pub) != RMW_RET_OK) ok = false;
#if !FASTBEE_ROS_PUBLISH_ONLY
        if (e.sub && rmw_destroy_subscription(r.node, e.sub) != RMW_RET_OK) ok = false;
#endif
    }
#if !FASTBEE_ROS_PUBLISH_ONLY
    if (r.wait && rmw_destroy_wait_set(r.wait) != RMW_RET_OK) ok = false;
#endif
    if (r.node && rmw_destroy_node(r.node) != RMW_RET_OK) ok = false;
    // Jazzy rmw_microxrcedds already calls rmw_context_fini from rmw_shutdown.
    if (r.connected && rmw_shutdown(&r.context) != RMW_RET_OK) ok = false;
    if (r.initialized && rmw_init_options_fini(&r.options) != RMW_RET_OK) ok = false;
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
    if (r.leased && !r.hooks->serial.release(r.hooks->context)) ok = false;
#endif
    if (ok) {
        delete active;
        active = nullptr;
    }
    return ok;
}
}  // namespace FastBee::Robot::MicroRosTransport
#endif
