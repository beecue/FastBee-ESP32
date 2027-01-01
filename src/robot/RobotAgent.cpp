#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_MICRO_ROS
#include "robot/RobotAgent.h"
#include "robot/MicroRosClient.h"
#include "robot/MotionTelemetry.h"
#include <cmath>
#include "core/MemoryBudget.h"
#include "core/RuntimeFeatureManager.h"
#include "core/WorkerPoolBudget.h"
#if FASTBEE_ENABLE_MICRO_ROS_UDP
#include <WiFi.h>
#endif
#include <Arduino.h>
#include <atomic>
#include <cstring>
#include <esp_timer.h>
#include <mutex>

namespace FastBee::Robot {
namespace {
// One owner of all middleware state. Route callbacks exchange only a bounded
// immutable startup request, a cancellation flag and a copy of the counters.
struct AgentState {
    std::mutex mutex;
    RobotRosConfig request;
    MicroRosStatus status;
    bool probe = false;
    bool running = false;
    bool quarantined = false;
    std::atomic<bool> cancel{false};
    uint32_t sequence = 0; // only the transport task writes samples
#if FASTBEE_ENABLE_MICRO_ROS_ODOMETRY
    MicroRosOdometry odometry; // stable until synchronous Wire::publish returns
    uint64_t bindingUs = 0, lastSampleUs = 0;
#endif
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
    MicroRosSerial serial;
    void* context = nullptr;
#endif
};
AgentState worker;

bool admitted() {
    auto& manager = RuntimeFeatureManager::instance();
    return manager.shouldEnable("robot") && manager.isUserEnabled("robot") &&
           manager.shouldEnable("microRos") && manager.isUserEnabled("microRos");
}

#if FASTBEE_ENABLE_MICRO_ROS_UDP
bool staReady(void*) {
    return !worker.cancel.load() && WiFi.status() == WL_CONNECTED;
}
#endif

bool sample(void*, const MicroRosMapping& item, MicroRosSample& out) {
    if (worker.cancel.load()) return false;
#if FASTBEE_ENABLE_MICRO_ROS_ODOMETRY
    if (item.type == MicroRosType::Odometry) {
        MotionOdomFrame frame;
        if (strcmp(item.source, "base") || !readMotionOdometry(frame) ||
            frame.bindingUs != worker.bindingUs || frame.sampledUs <= worker.lastSampleUs ||
            worker.cancel.load()) return false;
        const auto& pose = frame.pose;
        auto& value = worker.odometry;
        memcpy(out.frame, frame.reference.frame, sizeof(out.frame));
        memcpy(value.childFrame, frame.reference.childFrame, sizeof(value.childFrame));
        value.position = {pose.xM, pose.yM, 0};
        value.orientation = {0, 0, std::sin(pose.yawRad * 0.5), std::cos(pose.yawRad * 0.5)};
        value.linearVelocity = {pose.speedMps, 0, 0};
        value.angularVelocity = {0, 0, pose.yawRadps};
        for (uint8_t i = 0; i < 6; ++i) {
            value.poseCov[i * 7] = frame.reference.poseVariance[i];
            value.twistCov[i * 7] = frame.reference.twistVariance[i];
        }
        worker.lastSampleUs = frame.sampledUs;
        out.sampledMs = uint32_t(frame.sampledUs / 1000);
        out.odometry = &value;
    } else
#endif
    {
        if (strcmp(item.source, "uptimeSeconds") || item.type != MicroRosType::Float32) return false;
        out.sampledMs = millis();
        out.scalar.f32 = static_cast<float>(esp_timer_get_time() / 1000000.0);
    }
    auto& sequence = worker.sequence;
    if (!++sequence) ++sequence;
    out.sequence = sequence;
    return true;
}

void runAgent(void*) {
    MicroRosConfig config;
    const auto& draft = worker.request; // immutable while running
    static_assert(sizeof(config.host) >= sizeof(draft.host) && sizeof(config.node) >= sizeof(draft.node) &&
                  sizeof(config.nameSpace) >= sizeof(draft.nameSpace), "ROS endpoint buffer too small");
#if FASTBEE_ENABLE_MICRO_ROS_UDP
    memcpy(config.host, draft.host, sizeof(draft.host));
    config.port = draft.port;
#endif
    memcpy(config.node, draft.node, sizeof(draft.node));
    memcpy(config.nameSpace, draft.nameSpace, sizeof(draft.nameSpace));
    config.domain = draft.domain;
    config.count = 1;
    auto& pub = config.mappings[0];
    static_assert(sizeof(pub.topic) >= sizeof(draft.mappings[0].topic) &&
                  sizeof(pub.source) >= sizeof(draft.mappings[0].source), "ROS mapping buffer too small");
    memcpy(pub.topic, draft.mappings[0].topic, sizeof(draft.mappings[0].topic));
    memcpy(pub.source, draft.mappings[0].source, sizeof(draft.mappings[0].source));
    pub.type = microRosType(draft.mappings[0].type);
    pub.hz = draft.mappings[0].hz;
#if FASTBEE_ENABLE_MICRO_ROS_ODOMETRY
    if (pub.type == MicroRosType::Odometry) pub.maxAgeMs = 59;
#endif
    MicroRosHooks hooks;
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
    hooks.serial = worker.serial;
    hooks.context = worker.context;
#else
    hooks.staReady = staReady;
#endif
    hooks.sample = sample;
    auto& client = microRosClient();
    const bool attempted = !worker.cancel.load() && admitted();
    const bool started = attempted && client.start(config, hooks, worker.probe);
    MicroRosStatus last = client.status();
    const uint32_t begin = millis();
    const auto probeExpired = [begin] { return worker.probe && millis() - begin >= 5000u; };
    const char* failure = nullptr;
    while (started && !worker.cancel.load() && admitted()) {
        if (probeExpired()) { failure = "PROBE_TIMEOUT"; break; }
        if (MemoryBudget::dram8Free() < WorkerPoolBudget::POST_WORKER_FREE ||
            MemoryBudget::dram8Largest() < WorkerPoolBudget::POST_WORKER_LARGEST) {
            failure = "INTERNAL_RAM_LOW";
            break;
        }
        client.tick();
        last = client.status();
        if (!strcmp(last.state, "blocked")) break;
        // A transport operation can finish after the deadline, including on success.
        if (probeExpired()) { failure = "PROBE_TIMEOUT"; break; }
        if (!strcmp(last.state, "reachable") || !strcmp(last.state, "unreachable")) break;
        {
            std::lock_guard<std::mutex> guard(worker.mutex);
            worker.status = last;
        }
        vTaskDelay(pdMS_TO_TICKS(20) + 1);
    }
    const bool closed = client.stop();
    {
        std::lock_guard<std::mutex> guard(worker.mutex);
        worker.quarantined = !closed;
        if (closed && !attempted) {
            // stop() retains the previous session's counters until the next start().
            worker.status = {};
        } else if (closed && (worker.probe || !started) && !worker.cancel.load()) {
            worker.status = last;
        } else {
            worker.status = client.status();
        }
        if (closed && (failure || worker.cancel.load() || !admitted())) {
            worker.status.state = "stopped";
            worker.status.reason = failure ? failure : (admitted() ? "" : "ROS_NOT_ADMITTED");
        }
        worker.request = RobotRosConfig{};
        worker.running = false;
    }
    vTaskDelete(nullptr);
}
}  // namespace

#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
bool bindRobotSerial(const MicroRosSerial* lease, void* context) {
    std::lock_guard<std::mutex> guard(worker.mutex);
    if (worker.running || worker.quarantined) return false;
    if (lease && lease->kind != MicroRosSerial::Kind::UsbCdc &&
        (lease->kind != MicroRosSerial::Kind::Uart || (lease->controller != 1 && lease->controller != 2) ||
         !lease->baud)) return false;
    if (lease && (worker.serial.acquire || !lease->exclusive || lease->sharesLogs || lease->sharesConsole ||
                  !lease->acquire || !lease->release || !lease->owned || !lease->read || !lease->write)) return false;
    worker.serial = lease ? *lease : MicroRosSerial{};
    worker.context = lease ? context : nullptr;
    return true;
}
#endif

const char* startRobotAgent(const RobotRosConfig& draft, bool probe, JsonObject out) {
    if (!admitted()) return "ROS_NOT_ADMITTED";
#if FASTBEE_ENABLE_MICRO_ROS_UDP
    if (!draft.host[0] || !draft.port || WiFi.status() != WL_CONNECTED)
        return "STA_OR_ENDPOINT_REQUIRED";
    IPAddress agent;
    if (!agent.fromString(draft.host) || !agent[0] || agent[0] == 127 || agent[0] >= 224 || agent[3] == 255 ||
        agent.toString() != draft.host) return "UNICAST_IPV4_REQUIRED";
#endif
    const auto& pub = draft.mappings[0];
    if (draft.mappingCount != 1 || pub.topic[63] || pub.direction[3] || pub.type[9] ||
        pub.source[31] || strcmp(pub.direction, "pub")) return "TRIAL_MAPPING_REQUIRED";
    const char* leaf = strrchr(pub.topic, '/');
    const bool scalar = FASTBEE_ENABLE_MICRO_ROS_SCALAR && !strcmp(pub.source, "uptimeSeconds") &&
        !strcmp(pub.type, "Float32") && pub.hz == 1 && leaf && strcmp(leaf, "/odom") &&
        strcmp(leaf, "/odom_raw") && strcmp(leaf, "/tf") && strcmp(leaf, "/tf_static");
#if FASTBEE_ENABLE_MICRO_ROS_ODOMETRY
    MotionOdomFrame initial;
    if (!scalar) {
        if (!rawMotionMapping(pub)) return "TRIAL_MAPPING_REQUIRED";
        if (!probe && !readMotionOdometry(initial)) return "MOTION_ODOMETRY_REQUIRED";
    }
#else
    if (!scalar) return "TRIAL_MAPPING_REQUIRED";
#endif
    std::unique_lock<std::mutex> guard(worker.mutex, std::try_to_lock);
    if (!guard.owns_lock() || worker.running || worker.quarantined) return "AGENT_BUSY";
#if FASTBEE_ENABLE_MICRO_ROS_SERIAL
    if (!worker.serial.acquire) return "SERIAL_LEASE_REQUIRED";
#endif
    constexpr uint32_t stack = 12288;
    const auto free = MemoryBudget::dram8Free();
    const auto largest = MemoryBudget::dram8Largest();
    if (free < 109 * 1024u || !WorkerPoolBudget::canAdd(free, largest, stack, true, 0, 1, false))
        return "ROS_BUDGET";
#if FASTBEE_ROBOT_PROFILE == 5
    // Keep 64 KiB available internally for the whole client (including
    // its worker) plus the separate 44 KiB HTTP/diagnostics reserve.
    if (largest < 64 * 1024u) return "ROS_BUDGET";
#else
    if (heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) < 64 * 1024u) return "ROS_BUDGET";
#endif
    worker.request = draft;
#if FASTBEE_ENABLE_MICRO_ROS_ODOMETRY
    worker.bindingUs = initial.bindingUs;
    worker.lastSampleUs = initial.sampledUs;
#endif
    worker.probe = probe;
    worker.cancel.store(false);
    worker.status = {};
    worker.status.state = "starting";
    worker.running = true;
    if (xTaskCreate(runAgent, "robot-ros", stack, nullptr, 1, nullptr) != pdPASS) {
        worker.running = false;
        worker.request = RobotRosConfig{};
        worker.status.state = "stopped";
        worker.status.reason = "TASK_UNAVAILABLE";
        return "TASK_UNAVAILABLE";
    }
    out["accepted"] = true;
    return nullptr;
}

const char* disconnectRobotAgent(JsonObject out) {
    std::lock_guard<std::mutex> guard(worker.mutex);
    if (worker.quarantined) return "CLEANUP_UNCONFIRMED";
    worker.cancel.store(true);
    if (!worker.running) worker.status = {};
    out["accepted"] = true;
    return nullptr;
}

bool robotAgentBusy() {
    std::lock_guard<std::mutex> guard(worker.mutex);
    return worker.running || worker.quarantined;
}

void robotAgentStatus(JsonObject out) {
    out["rosEnabled"] = RuntimeFeatureManager::instance().isUserEnabled("microRos");
    std::lock_guard<std::mutex> guard(worker.mutex);
    auto agent = out["agent"].to<JsonObject>();
#if FASTBEE_ENABLE_MICRO_ROS_ODOMETRY
    agent["odometryPublisher"] = true;
    agent["scalarPublisher"] = bool(FASTBEE_ENABLE_MICRO_ROS_SCALAR);
    agent["skipped"] = worker.status.skipped;
    agent["synchronized"] = worker.status.synchronized;
#endif
    agent["state"] = worker.running && worker.cancel.load() ? "stopping" : worker.status.state;
    agent["reason"] = worker.status.reason;
    agent["rx"] = worker.status.rx;
    agent["tx"] = worker.status.tx;
}

void pollRobotAgent() {
    if (!admitted()) worker.cancel.store(true);
}
}  // namespace FastBee::Robot
#endif
