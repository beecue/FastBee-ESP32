#pragma once

#if FASTBEE_ENABLE_CAMERA
#include "camera/Slot.h"
#include "core/PeripheralExecution.h"

namespace FastBee::Camera {

// Zero is reserved for an unconditional event. Field numbers are local to
// this boot; only the existing compareValue/operatorType pair is persisted.
inline constexpr std::string_view ConditionFields[] = {
    "", "active", "registered", "streaming", "detecting", "presence", "presenceSeconds", "count"
};
inline constexpr uint8_t FirstPersonField = 5;
inline constexpr uint8_t FirstQuantityField = 6;
inline constexpr uint8_t FieldLimit = sizeof(ConditionFields) / sizeof(ConditionFields[0]);

inline bool validCondition(uint8_t field, uint8_t op, uint32_t expected, bool requireAvailable) {
    if (!field || field >= FieldLimit || op > static_cast<uint8_t>(ExecOperator::LTE)) return false;
#if !FASTBEE_ENABLE_CAMERA_PERSON
    if (requireAvailable && field >= FirstPersonField) return false;
#else
    (void)requireAvailable;
#endif
    return field >= FirstQuantityField || (op <= static_cast<uint8_t>(ExecOperator::NEQ) && expected <= 1);
}

inline bool captureCondition(UartEventOrigin& origin, std::string_view filter, uint8_t op,
                             bool requireAvailable = true) {
    // A child cannot overwrite the predicate inherited from its parent.
    if (origin.hasCameraCondition()) return false;
    if (filter.empty()) return true;
    const size_t colon = filter.find(':');
    if (colon == filter.npos) return false;
    const auto digits = filter.substr(colon + 1);
    if (digits.empty() || digits.size() > 10 || (digits.size() > 1 && digits[0] == '0')) return false;
    uint32_t expected = 0;
    for (const char c : digits) {
        if (c < '0' || c > '9') return false;
        const auto digit = static_cast<uint32_t>(c - '0');
        if (expected > (UINT32_MAX - digit) / 10) return false;
        expected = expected * 10 + digit;
    }
    uint8_t field = 1;
    while (field < FieldLimit && ConditionFields[field] != filter.substr(0, colon)) ++field;
    if (!validCondition(field, op, expected, requireAvailable)) return false;
    origin.cameraField = field;
    origin.cameraOperator = op;
    origin.cameraExpected = expected;
    return true;
}

// Only a captured local event can authorize a condition read. Pass current
// monotonic milliseconds, never the event timestamp or wall time. A false
// return means unknown: skip the entire comparison (including != and NOT).
// Do not cache this observation across queued actions or delays.
namespace detail {
inline bool readCurrentField(const SlotOwner& owner, std::string_view peripheral,
                                    std::string_view field, const UartEventOrigin& origin,
                                    uint64_t nowMs, uint32_t& out) {
    if (!origin.required || !origin.configEpoch ||
        !origin.receiveGeneration || !origin.cameraSource ||
        !eventSupported(static_cast<Event>(origin.cameraSource - 1)) ||
        !owner.eventCurrent(origin, peripheral)) return false;

    ChannelStatus status;
    if (!owner.snapshot(status) || !status.eventRevision) return false;
    if (status.networkStale && (field == "registered" || field == "streaming")) return false;
    uint32_t value;
    if (field == "active") value = status.active;
    else if (field == "registered") value = status.registered;
    else if (field == "streaming") value = status.streaming;
    else if (field == "detecting") value = status.detecting;
    else {
#if FASTBEE_ENABLE_CAMERA_PERSON
        if (!status.detecting || status.presence < 0 || status.presence > 1 ||
            nowMs >= status.presenceValidUntil) return false;
        if (field == "presence") value = static_cast<uint32_t>(status.presence);
        else if (field == "presenceSeconds") value = status.presenceSeconds;
        else if (field == "count") value = status.count;
        else return false;
#else
        (void)nowMs;
        return false;
#endif
    }
    // Snapshot and provenance checks take independent, nonblocking guards.
    // Reject a detach, rebind or settings change between those operations.
    if (!owner.eventCurrent(origin, peripheral)) return false;
    out = value;
    return true;
}
}  // namespace detail

[[nodiscard]] inline bool readField(const SlotOwner& owner, std::string_view peripheral,
                                    std::string_view field, const UartEventOrigin& origin,
                                    uint64_t nowMs, uint32_t& out) {
    return eventPeripheral(peripheral) &&
           detail::readCurrentField(owner, peripheral, field, origin, nowMs, out);
}

// After dispatch the unique receiveGeneration identifies the binding. Never
// fall back to a global data-source ID, cached value or string conversion.
[[nodiscard]] inline bool conditionCurrent(const SlotOwner& owner, const UartEventOrigin& origin,
                                           uint64_t nowMs) {
    if (!origin.cameraField) return !origin.hasCameraCondition() && owner.eventCurrent(origin);
    const uint32_t expected = origin.cameraExpected;
    if (!validCondition(origin.cameraField, origin.cameraOperator, expected, true)) return false;
    uint32_t observed;
    if (!detail::readCurrentField(owner, {}, ConditionFields[origin.cameraField], origin, nowMs, observed))
        return false;
    switch (static_cast<ExecOperator>(origin.cameraOperator)) {
        case ExecOperator::EQ: return observed == expected;
        case ExecOperator::NEQ: return observed != expected;
        case ExecOperator::GT: return observed > expected;
        case ExecOperator::LT: return observed < expected;
        case ExecOperator::GTE: return observed >= expected;
        case ExecOperator::LTE: return observed <= expected;
        default: return false;
    }
}

}  // namespace FastBee::Camera
#endif
