#pragma once

// Isolated host double for the subset of the Jazzy RMW API called by MicroRosTransport.
// No sockets, driver calls or Agent. The target build separately checks the real headers.
#include <cassert>
#include <cstdint>
#include <cstring>
#include <string>

#define ESP_IDF_VERSION_VAL(a, b, c) ((a) * 10000 + (b) * 100 + (c))
#define ESP_IDF_VERSION 50504
#define CONFIG_FREERTOS_HZ 1000
#define CONFIG_LWIP_MAX_SOCKETS 16
#define CONFIG_LWIP_IPV4 1
#define CONFIG_LWIP_IPV6 1
#define RMW_UXRCE_MAX_SESSIONS 1
#define RMW_UXRCE_MAX_WAIT_SETS 1
#define RMW_UXRCE_MAX_NODES 1
#define RMW_UXRCE_MAX_TRANSPORT_MTU 512
#define RMW_UXRCE_STREAM_HISTORY_INPUT 2
#define RMW_UXRCE_STREAM_HISTORY_OUTPUT 4
#define RMW_UXRCE_NODE_NAME_MAX_LENGTH 96
#define RMW_UXRCE_TOPIC_NAME_MAX_LENGTH 128
#define RMW_UXRCE_ENTITY_CREATION_TIMEOUT 100
#define RMW_UXRCE_ENTITY_DESTROY_TIMEOUT 0
#define RMW_UXRCE_PUBLISH_RELIABLE_TIMEOUT 40
#define UXR_CONFIG_MAX_SESSION_CONNECTION_ATTEMPTS 2
#define UXR_CONFIG_MIN_SESSION_CONNECTION_INTERVAL 100

#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
#define RMW_UXRCE_TRANSPORT_CUSTOM
#define UCLIENT_PROFILE_CUSTOM_TRANSPORT
#ifndef UNFRAMED
#define UCLIENT_PROFILE_STREAM_FRAMING
#endif
#define RMW_UXRCE_MAX_PUBLISHERS 2
#define RMW_UXRCE_MAX_SUBSCRIPTIONS 2
#define RMW_UXRCE_MAX_HISTORY 2
#else
#define RMW_UXRCE_TRANSPORT_UDP
#define RMW_UXRCE_TRANSPORT_IPV4
#define UCLIENT_PROFILE_UDP
#define RMW_UXRCE_MAX_PUBLISHERS 3
#define RMW_UXRCE_MAX_SUBSCRIPTIONS 4
#define RMW_UXRCE_MAX_HISTORY 4
#endif

struct rosidl_message_type_support_t {
    const char* name;
    void* data;
    void* func;
#ifndef OLD_ROSIDL
    void* get_type_hash_func;
    void* get_type_description_func;
    void* get_type_description_sources_func;
#endif
};
#define ROSIDL_GET_MSG_TYPE_SUPPORT(pkg, category, type) ([]() { \
    static const rosidl_message_type_support_t support{#pkg "/" #category "/" #type}; return &support; }())
struct std_msgs__msg__Float32 { float data; };
struct std_msgs__msg__Bool { bool data; };
struct std_msgs__msg__UInt16 { uint16_t data; };
struct std_msgs__msg__Int32 { int32_t data; };
struct rosidl_runtime_c__String { char* data; size_t size, capacity; };
struct std_msgs__msg__Header {
    struct { int32_t sec; uint32_t nanosec; } stamp;
    rosidl_runtime_c__String frame_id;
};
struct nav_msgs__msg__Odometry {
    struct Vector { double x, y, z; };
    std_msgs__msg__Header header;
    rosidl_runtime_c__String child_frame_id;
    struct {
        struct { Vector position; struct { double x, y, z, w; } orientation; } pose;
        double covariance[36];
    } pose;
    struct {
        struct { Vector linear, angular; } twist;
        double covariance[36];
    } twist;
};
struct rmw_time_t { uint64_t sec, nsec; };
struct rmw_qos_profile_t {
    int history, durability, reliability;
    size_t depth;
    rmw_time_t lifespan;
};
constexpr int RMW_RET_OK = 0, RMW_RET_TIMEOUT = 2, RMW_QOS_POLICY_HISTORY_KEEP_LAST = 1;
constexpr int RMW_QOS_POLICY_DURABILITY_VOLATILE = 2, RMW_QOS_POLICY_RELIABILITY_RELIABLE = 3;
constexpr rmw_qos_profile_t rmw_qos_profile_sensor_data{};
struct rmw_context_t {};
struct rmw_init_options_t { size_t domain_id; };
struct rmw_node_t {};
struct rmw_publisher_t {};
struct rmw_publisher_options_t {};
struct uxrCustomTransport {
    void* args;
    bool (*open)(uxrCustomTransport*);
    bool (*close)(uxrCustomTransport*);
    size_t (*write)(uxrCustomTransport*, const uint8_t*, size_t, uint8_t*);
    size_t (*read)(uxrCustomTransport*, uint8_t*, size_t, int, uint8_t*);
};
namespace mock {
struct Api {
    std::string log;
    uint32_t ms = 0;
    int64_t epoch = 100003000000LL, stamp = 0;
    bool synced = true, clean = true, nodeReady = true;
    bool leased = false, shortWrite = false, overflow = false, syncWriteFault = false;
    rmw_node_t node;
    rmw_publisher_t pub;
    uxrCustomTransport port{};
};
inline Api api;
}
inline int64_t esp_timer_get_time() { return int64_t(mock::api.ms) * 1000; }
inline uint32_t esp_random() { return 0; }
inline int rcutils_get_default_allocator() { return 1; }
inline rmw_init_options_t rmw_get_zero_initialized_init_options() { return {}; }
inline rmw_context_t rmw_get_zero_initialized_context() { return {}; }
inline int rmw_init_options_init(rmw_init_options_t*, int) { return 0; }
inline int rmw_init_options_fini(rmw_init_options_t*) { mock::api.log += 'F'; return 0; }
inline int rmw_init(const rmw_init_options_t* opt, rmw_context_t*) {
    assert(opt->domain_id == 20);
    mock::api.log += 'I';
    return 0;
}
inline int rmw_shutdown(rmw_context_t*) {
    mock::api.log += 'S';
    return mock::api.clean ? 0 : 1;
}
inline int rmw_uros_set_context_entity_destroy_session_timeout(rmw_context_t*, int ms) { return ms != 0; }
inline int rmw_uros_set_context_entity_creation_session_timeout(rmw_context_t*, int ms) { return ms != 100; }
inline rmw_node_t* rmw_create_node(rmw_context_t*, const char* node, const char* ns) {
    assert(!std::strcmp(node, "demo") && !std::strcmp(ns, "/demo"));
    return mock::api.nodeReady ? &mock::api.node : nullptr;
}
inline int rmw_destroy_node(rmw_node_t*) { mock::api.log += 'N'; return 0; }
inline int rmw_uros_sync_session(int ms) {
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
    if (mock::api.syncWriteFault) {
        auto& a = mock::api;
        a.shortWrite = true;
        uint8_t bytes[4]{}, error = 0;
        assert(a.port.write(&a.port, bytes, 4, &error) == 0 && error == 1);
        return 1;
    }
#endif
    return ms != 40;
}
inline bool rmw_uros_epoch_synchronized() { return mock::api.synced; }
inline int64_t rmw_uros_epoch_nanos() { return mock::api.epoch; }
inline int rmw_uros_ping_agent(int ms, uint8_t attempts) { return ms != 40 || attempts != 1; }
inline int rmw_uros_ping_agent_options(int ms, uint8_t attempts, rmw_init_options_t* opt) {
    auto& a = mock::api;
    assert(opt->domain_id == 20);
    a.log += 'P';
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
    uint8_t bytes[4]{}, error = 0;
    assert(a.port.open(&a.port));
    assert(a.port.read(&a.port, bytes, 4, 100, &error) == 0);
    assert(error == uint8_t(a.overflow));
    assert(a.port.close(&a.port) && a.leased);
#endif
    return rmw_uros_ping_agent(ms, attempts);
}
inline rmw_publisher_t* rmw_create_publisher(const rmw_node_t*, const rosidl_message_type_support_t* type,
                                           const char* topic, const rmw_qos_profile_t* qos,
                                           const rmw_publisher_options_t*) {
    assert(!std::strcmp(topic, "/demo/data") && qos->depth == 1);
    assert(qos->history == RMW_QOS_POLICY_HISTORY_KEEP_LAST && qos->durability == RMW_QOS_POLICY_DURABILITY_VOLATILE);
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
    assert(!std::strcmp(type->name, "std_msgs/msg/Float32"));
    assert(qos->reliability != RMW_QOS_POLICY_RELIABILITY_RELIABLE);
#else
    assert(!std::strcmp(type->name, "nav_msgs/msg/Odometry"));
    assert(qos->reliability == RMW_QOS_POLICY_RELIABILITY_RELIABLE);
#endif
    return &mock::api.pub;
}
inline int rmw_uros_set_publisher_session_timeout(rmw_publisher_t*, int ms) { return ms != 40; }
inline int rmw_destroy_publisher(rmw_node_t*, rmw_publisher_t*) { mock::api.log += 'D'; return 0; }
inline int rmw_publish(const rmw_publisher_t*, const void* msg, void*) {
    auto& a = mock::api;
    a.log += 'M';
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
    uint8_t error = 0;
    assert(static_cast<const std_msgs__msg__Float32*>(msg)->data == 1.25f);
    assert(a.port.write(&a.port, static_cast<const uint8_t*>(msg), 4, &error) == (a.shortWrite ? 0 : 4));
    assert(error == uint8_t(a.shortWrite));
#else
    const auto& odom = *static_cast<const nav_msgs__msg__Odometry*>(msg);
    assert(!std::strcmp(odom.header.frame_id.data, "odom") && odom.header.frame_id.capacity == 5);
    assert(!std::strcmp(odom.child_frame_id.data, "base") && odom.pose.pose.orientation.w == 1);
    assert(odom.twist.twist.linear.x == 0.25 && odom.pose.covariance[35] == 0.5);
    a.stamp = int64_t(odom.header.stamp.sec) * 1000000000 + odom.header.stamp.nanosec;
#endif
    return 0;  // A best-effort serialization may succeed even if serial I/O failed.
}

#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
// No subscription API is provided for either standalone build.
inline int rmw_uros_options_set_custom_transport(bool framed, void* args, decltype(uxrCustomTransport::open) open,
                                                decltype(uxrCustomTransport::close) close,
                                                decltype(uxrCustomTransport::write) write,
                                                decltype(uxrCustomTransport::read) read, rmw_init_options_t*) {
    assert(framed && args && mock::api.leased);
    mock::api.port = {args, open, close, write, read};
    return 0;
}
#else
inline int rmw_uros_options_set_udp_address(const char* host, const char* port, rmw_init_options_t*) {
    return std::strcmp(host, "192.0.2.25") || std::strcmp(port, "65535");
}
struct rmw_subscription_t { void* data; };
struct rmw_subscription_options_t {};
struct rmw_wait_set_t {};
struct rmw_subscriptions_t { size_t subscriber_count; void** subscribers; };
inline rmw_wait_set_t* rmw_create_wait_set(rmw_context_t*, size_t capacity) {
    static rmw_wait_set_t wait;
    return capacity == 4 ? &wait : nullptr;
}
inline rmw_subscription_t* rmw_create_subscription(const rmw_node_t*, const rosidl_message_type_support_t* type,
                                                 const char* topic, const rmw_qos_profile_t* qos,
                                                 const rmw_subscription_options_t*) {
    static rmw_subscription_t sub{&mock::api};
    assert(!std::strcmp(topic, "/demo/event") && !std::strcmp(type->name, "std_msgs/msg/Bool"));
    assert(qos->depth == 1 && qos->lifespan.sec == 1 && qos->lifespan.nsec == 25000000);
    return &sub;
}
inline int rmw_wait(rmw_subscriptions_t* subs, void*, void*, void*, void*, rmw_wait_set_t*, const rmw_time_t* timeout) {
    assert(subs->subscriber_count == 1 && subs->subscribers[0] == &mock::api);
    assert(timeout->sec == 0 && timeout->nsec == 0);
    return RMW_RET_TIMEOUT;
}
inline int rmw_take(const rmw_subscription_t*, void*, bool*, void*) { assert(false); return 1; }
inline int rmw_destroy_subscription(rmw_node_t*, rmw_subscription_t*) { mock::api.log += 'U'; return 0; }
inline int rmw_destroy_wait_set(rmw_wait_set_t*) { mock::api.log += 'W'; return 0; }
#endif
