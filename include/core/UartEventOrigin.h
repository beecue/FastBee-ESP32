#pragma once
#include <cstdint>

namespace FastBee {
// Boot-local provenance, copied by value through rule queues. Receive generation
// is globally unique until reboot; no peripheral ID allocation is necessary.
// This is an observation token, not a lock or proof of peer identity.
struct UartEventOrigin {
    uint32_t configEpoch = 0;
    uint32_t receiveGeneration = 0;
    bool required = false;
#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_LIDAR_MS200
    // Fits in the existing padding. With a sensor source, receiveGeneration
    // identifies a continuous robot alarm, never a UART lease.
    uint8_t sensorSource = 0;
#endif
#if FASTBEE_ENABLE_CAMERA
    // Reuse the by-value provenance path. Nonzero is a one-based camera
    // event kind; receiveGeneration then belongs to the sole camera owner.
    uint8_t cameraSource = 0;
    // The field and operator occupy alignment padding. Preserve the exact
    // integer threshold across worker queues and child rule dispatch.
    uint8_t cameraField = 0;
    uint8_t cameraOperator = 0;
    uint32_t cameraExpected = 0;
    bool hasCameraCondition() const { return cameraField || cameraOperator || cameraExpected; }
#endif

    static UartEventOrigin captured(uint32_t epoch, uint32_t generation) {
        UartEventOrigin value;
        value.configEpoch = epoch;
        value.receiveGeneration = generation;
        value.required = true; // Unknown capture must not become an unbound event.
        return value;
    }
    bool unbound() const {
#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_LIDAR_MS200
        if (sensorSource) return false;
#endif
#if FASTBEE_ENABLE_CAMERA
        if (cameraSource || hasCameraCondition()) return false;
#endif
        return !required && !configEpoch && !receiveGeneration;
    }
    bool matches(uint32_t epoch, uint32_t generation) const {
#if FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_LIDAR_MS200
        if (sensorSource) return false;
#endif
#if FASTBEE_ENABLE_CAMERA
        if (cameraSource || hasCameraCondition()) return false;
#endif
        return required && configEpoch && receiveGeneration &&
            configEpoch == epoch && receiveGeneration == generation;
    }
};
} // namespace FastBee
