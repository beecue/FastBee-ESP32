#pragma once
#include "core/FeatureFlags.h"

#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && (FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY)
#include "robot/MotionControl.h"
#include <ArduinoJson.h>
#include <cmath>

namespace FastBee::Robot::MotionReport {

// Called after releasing the motion lock. The service owns the age check for
// the wheel frame. The independently published 20 Hz pose has its own clock.
inline void wheels(JsonObject out, const MotionStatus& snapshot, const MotionLayout& layout) {
    if (!snapshot.feedbackValid || (layout.count != 2 && layout.count != 4)) return;
    // Feedback is signed motor-shaft RPM. Wheel RPM is after the gearbox.
    float wheel[MotionMaxWheels];
    for (uint8_t i = 0; i < layout.count; ++i) {
        const float ratio = layout.wheel[i].gearRatio;
        if (!std::isfinite(ratio) || ratio <= 0) return;
        wheel[i] = snapshot.measuredRpm[i] / ratio;
        if (!std::isfinite(wheel[i])) return;
    }
    auto rpm = out["wheelRpm"].to<JsonArray>();
    for (uint8_t i = 0; i < layout.count; ++i) rpm.add(wheel[i]);
}

#if FASTBEE_ENABLE_ODOMETRY
inline bool current(const MotionPose& pose, uint32_t nowUs) {
    return pose.valid && nowUs - pose.stampUs < MotionPeriodUs * 6 &&
        std::isfinite(pose.xM) && std::isfinite(pose.yM) && std::isfinite(pose.yawRad) &&
        std::isfinite(pose.distanceM) && pose.distanceM >= 0 && std::isfinite(pose.signedDistanceM) &&
        std::isfinite(pose.turnRad) && std::isfinite(pose.speedMps) && std::isfinite(pose.yawRadps);
}

inline void odometry(JsonObject out, const MotionPose& pose, uint32_t nowUs) {
    if (!current(pose, nowUs)) return;
    out["distanceM"] = pose.distanceM;
    auto frame = out["odometry"].to<JsonObject>();
    frame["xM"] = pose.xM;
    frame["yM"] = pose.yM;
    frame["yawRad"] = pose.yawRad;
    // Use the same five-sample window as this pose, not the latest wheel tick.
    frame["speedMps"] = pose.speedMps;
    frame["yawRadps"] = pose.yawRadps;
    frame["signedDistanceM"] = pose.signedDistanceM;
    frame["turnRad"] = pose.turnRad;
    frame["stampUs"] = pose.stampUs;
    frame["ageMs"] = (nowUs - pose.stampUs) / 1000;
}

// Exactly two runs per direction for this compact Web preview. The existing
// 256-byte control body limit remains in force. Inputs are [odometer, reference].
inline bool readRuns(JsonArrayConst rows, MotionReference (&runs)[4]) {
    if (rows.size() != 4) return false;
    for (uint8_t i = 0; i < 4; ++i) {
        const auto pair = rows[i].as<JsonArrayConst>();
        if (pair.size() != 2 || !pair[0].is<double>() || !pair[1].is<double>()) return false;
        runs[i] = {pair[0].as<double>(), pair[1].as<double>()};
    }
    return true;
}

inline const char* preview(JsonObjectConst body, JsonObject out, const MotionLayout& layout, uint32_t revision) {
    if (!revision || !body["revision"].is<uint32_t>() ||
        body["revision"].as<uint32_t>() != revision) return "MOTION_CALIBRATION_REVISION";
    if (body.size() != 4 || body["action"] != "estimateGeometry") return "MOTION_CALIBRATION_INVALID";
    MotionReference straight[4], turns[4];
    MotionCalibration result;
    if (!readRuns(body["straight"].as<JsonArrayConst>(), straight) ||
        !readRuns(body["turns"].as<JsonArrayConst>(), turns) ||
        !MotionCalibration::estimate(layout, straight, 4, turns, 4, result))
        return "MOTION_CALIBRATION_INVALID";
    out["revision"] = revision;
    out["preview"] = true;
    out["suggestedDiameterMm"] = result.suggestedDiameterM * 1000.0f;
    out["suggestedTrackMm"] = result.suggestedTrackM * 1000.0f;
    out["worstDistanceErrorM"] = result.worstDistanceErrorM;
    out["worstTurnErrorRad"] = result.worstTurnErrorRad;
    return nullptr;
}
#endif
} // namespace FastBee::Robot::MotionReport
#endif
