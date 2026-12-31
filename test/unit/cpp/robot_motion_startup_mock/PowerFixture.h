#pragma once
#include "robot/MotionHardware.h"
#include "robot/MotionStartup.h"
#include "TestGate.h"
#include "security/AuthManager.h"
#include <esp_mac.h>
#include <cassert>
#include <cstring>

inline void testTrace(FastBee::Robot::MotionMeasurementSource& trace,
                      const FastBee::Robot::MotionStopEvidence& stop, char id) {
    std::strcpy(trace.scopeSha256, stop.scopeSha256);
    std::memset(trace.sourceSha256, id, 64);
}

inline FastBee::Robot::MotionStopTrial stopTrials[6]{};
inline void testMeasurements(FastBee::Robot::MotionStopEvidence& record, uint64_t approval,
                             uint32_t revision, uint32_t commandUs) {
    record.approval = approval;
    record.revision = revision;
    record.interlockId = 42;
    std::memcpy(record.factoryMac, motionTestMac, sizeof(motionTestMac));
    std::strcpy(record.pcbRevision, "host-fixture");
    std::memset(record.scopeSha256, 'a', 64);
    std::memset(record.sourceSha256, 'b', 64);
    std::strcpy(record.feedbackMethod, "instrumentedBench");
    record.trials = stopTrials;
    static constexpr const char* names[] = {
        "estop", "commandExpiry", "feedbackLoss", "brownout", "webLoss", "contention"
    };
    record.trialCount = 6;
    for (uint8_t i = 0; i < record.trialCount; ++i) {
        auto& row = stopTrials[i];
        const uint64_t at = 1000 * (i + 1);
        row = {at - (i == 1 ? commandUs / 1000 : 9u), at, at + 10, at + 30, at + 60,
               5, true, true, true};
        std::strcpy(row.fault, names[i]);
        std::strcpy(row.scopeSha256, record.scopeSha256);
        std::memset(row.sourceSha256, '1' + i, 64);
        row.beforeMs = at - 1;
        row.afterMs = at + 65;
        row.replayed = false;
    }
}

inline JsonDocument startupStatus() {
    JsonDocument doc;
    FastBee::Robot::motionStartupStatus(doc.to<JsonObject>());
    return doc;
}

inline void assertNoInstallation() {
    const auto receipt = startupStatus();
    const auto status = receipt["motionStartup"];
    assert(status["controller"].is<const char*>() && status["capacityProfile"] == FASTBEE_ROBOT_PROFILE);
    assert(status["profile"] == "none" && status["reason"] == "MOTION_BOARD_REQUIRED");
    assert(status["boardRegistered"] == false && status["pending"] == false);
    assert(status["calibrationReviewed"] == false && status["interlockObserved"] == false);
    assert(status["reviewAccepted"] == false);
}
