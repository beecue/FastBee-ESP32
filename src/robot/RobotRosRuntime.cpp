#if defined(FASTBEE_ENABLE_MICRO_ROS) && FASTBEE_ENABLE_MICRO_ROS
#include "RobotRosRuntime.h"
#if FASTBEE_ROS_MULTI
#include "MicroRosValidation.h"
#include "core/SensorConfigEpoch.h"
#if FASTBEE_ENABLE_MICRO_ROS_SCALAR
#include "robot/RobotRosCache.h"
#endif
#include "robot/RobotSensors.h"
#include <Arduino.h>
#include <cmath>
#include <cstring>

namespace FastBee::Robot {

const char* RobotRosRuntime::prepare(const RobotRosConfig& draft, bool probe) {
    if (const char* error = compileRobotMappings(draft, config)) return error;
    if (!config.count) return "ROS_MAPPING_REQUIRED";
    if (probe) return nullptr;
#if FASTBEE_ENABLE_MICRO_ROS_MOTION
    if (const char* error = RosControl::review(draft, config, approval)) return error;
#endif
    if (const char* error = microRosValidate(config)) return error;
    // Bind the exact source and skip its initial snapshot. A later reconnect
    // preserves this watermark, so neither event replays a cached sample.
    for (uint8_t i = 0; i < config.count; ++i) {
        const auto& m = config.mappings[i];
        if (m.subscribe || m.type == MicroRosType::Odometry || !std::strcmp(m.source, "uptimeSeconds")) continue;
        MicroRosSample out;
        if (!read(m, out)) return "ROS_BINDING_UNAVAILABLE";
    }
    return nullptr;
}

bool RobotRosRuntime::read(const MicroRosMapping& m, MicroRosSample& out) {
    uint8_t i = 0;
    while (i < config.count && std::strcmp(config.mappings[i].source, m.source)) ++i;
    if (i == config.count || config.mappings[i].type != m.type || config.mappings[i].subscribe) return false;
    auto& cursor = sources_[i];
    uint64_t binding = 0;
#if FASTBEE_ENABLE_MICRO_ROS_SCALAR
    if (!std::strncmp(m.source, "cache.", 6)) {
        if (!readRobotRosCache(m.source + 6, m.type, out, binding)) return false;
    } else
#endif
    {
#if FASTBEE_ENABLE_MICRO_ROS_SENSORS || FASTBEE_ENABLE_MICRO_ROS_SCAN || FASTBEE_ENABLE_ROBOT_BATTERY
        const auto epoch = SensorConfigEpoch::current();
        const auto generation = robotSensorsGeneration();
        if (!generation || !epoch) return false;
        switch (m.type) {
#if FASTBEE_ENABLE_MICRO_ROS_SENSORS
            case MicroRosType::Imu: {
                ImuSample s;
                if (!readRobotImu(s) || !s.valid || !s.calibrated) return false;
                imu_.angularVelocity = {s.gyroRadps[0], s.gyroRadps[1], s.gyroRadps[2]};
                imu_.linearAcceleration = {s.accelMps2[0], s.accelMps2[1], s.accelMps2[2]};
                // Unknown covariances stay zero. The wire adapter explicitly
                // marks orientation unavailable; no inferred mounting rotation.
                std::strcpy(out.frame, "imu_link");
                out.sampledMs = s.sampledMs;
                out.sequence = s.sequence;
                out.imu = &imu_;
                break;
            }
#endif
#if FASTBEE_ENABLE_ROBOT_BATTERY && FASTBEE_ENABLE_MICRO_ROS_SCALAR
            case MicroRosType::Float32: {
                BatterySample s;
                if (std::strcmp(m.source, "battery") || !readRobotBattery(s) || !s.valid) return false;
                out.sampledMs = s.sampledMs;
                out.sequence = s.sequence;
                out.scalar.f32 = s.volts;
                break;
            }
#endif
#if FASTBEE_ENABLE_MICRO_ROS_SCAN && FASTBEE_ENABLE_MICRO_ROS_UDP
            case MicroRosType::LaserScan: {
                if (!readRobotScan(frame_) || !frame_.valid || !frame_.durationMs) return false;
                bool hit = false;
                for (unsigned j = 0; j < 360; ++j) {
                    auto& range = frame_.rangesM[j];
                    auto& intensity = frame_.intensities[j];
                    if (std::isnan(range) && std::isnan(intensity)) {
                        range = INFINITY;
                        intensity = 0;
                    } else {
                        if (!std::isfinite(range) || !(intensity >= 16 && intensity <= 255)) return false;
                        hit = true;
                    }
                }
                if (!hit) return false;
                // Keep acquisition order and first-packet time. Clockwise
                // sensor bins have negative ROS angles. No per-ray timestamps.
                scan_ = {0, -0.01745329252f, 0, frame_.durationMs * 0.001f, 30 * 0.001f, 12000 * 0.001f,
                         frame_.rangesM, frame_.intensities, 360};
                std::strcpy(out.frame, "laser");
                out.sampledMs = frame_.sampledMs;
                out.sequence = frame_.sequence;
                out.scan = &scan_;
                break;
            }
#endif
            default: return false;
        }
        if (generation != robotSensorsGeneration() || !SensorConfigEpoch::matches(epoch)) return false;
        binding = (uint64_t(epoch) << 32) | generation;
#else
        return false;
#endif
    }
    if (!binding || (cursor.binding && binding != cursor.binding) || !out.sequence ||
        (cursor.sequence && (out.sequence == cursor.sequence || out.sequence - cursor.sequence >= 0x80000000U)) ||
        millis() - out.sampledMs > m.maxAgeMs || !MicroRosValidation::validSample(m.type, out)) return false;
    cursor = {binding, out.sequence};
    return true;
}
} // namespace FastBee::Robot
#endif
#endif
