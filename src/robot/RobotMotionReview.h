#pragma once

#include "robot/RobotMotionBoard.h"
#include "core/BoardProfile.h"
#include "core/CheckedAdc.h"
#include "core/PeripheralManager.h"
#include <cstring>

// One implementation for both group binding and single-wheel commissioning.
// These checks never take ownership or initialize a driver.
namespace FastBee::Robot::MotionService {

inline uint8_t pwmSlot(const DriveMcpwmBinding& pwm) {
    return 4 + pwm.group * 3 + pwm.slot;
}

inline bool addPin(uint64_t& mask, uint8_t pin, uint16_t caps) {
    const auto* row = findBoardPin(getCompiledBoardProfile(), pin);
    // The ADC2/WiFi restriction concerns analog conversions, never requested
    // here. Do not waive strapping, console, debug, memory or board risks.
    if (!row || pin >= 64 || row->policy == PinPolicy::HARD_FORBIDDEN ||
        (row->policy == PinPolicy::CONDITIONAL && row->risks != PIN_RISK_ADC2_WIFI) ||
        !boardPinHasCapabilities(*row, caps) || (mask & (1ULL << pin))) return false;
    mask |= 1ULL << pin;
    return true;
}

inline bool approved(const RobotMotionBoard& b, const RobotMotionSafety& s, uint64_t now) {
    return s.hardwareVerified && s.humanAuthorized && s.approval && s.approval == b.approval &&
        s.stampUs && now >= s.stampUs && now - s.stampUs < b.motion.maxSampleAgeUs;
}

inline const char* review(const RobotMotionBoard& b, const RobotConfig& config) {
    const auto& d = config.drive;
    const auto& layout = b.motion.layout;
    if (b.capacityProfile != FASTBEE_ROBOT_PROFILE ||
        getCompiledBoardProfile().id != BoardProfileId::ESP32_S3_GENERIC ||
        !b.approval || !b.configRevision || config.revision != b.configRevision || !b.peripheralVersion ||
        !b.outputDeadlineUs || !b.stoppingTimeUs || !b.stoppingDistanceMm)
        return "MOTION_REVIEW_REQUIRED";
    if (!MotionControl::valid(b.motion) || !MotionChassis::valid(layout) || !b.motion.maxSampleAgeUs ||
        d.wheelCount != layout.count || d.model[5] || std::strcmp(d.model, layout.count == 2 ? "diff2" : "diff4") ||
        d.diameterMm / 1000.0f != layout.diameterM || d.trackMm / 1000.0f != layout.trackM ||
        d.maxSpeedMps != layout.maxSpeedMps) return "MOTION_LAYOUT_MISMATCH";
    uint64_t pins = 0;
    uint16_t slots = 0;
    for (uint8_t i = 0; i < layout.count; ++i) {
        const auto& w = b.wheels[i];
        const auto& p = w.pwm;
        const auto& m = layout.wheel[i];
        const auto& c = w.counter;
        const auto& draft = d.wheels[i];
        if (!p.consumerId[0] || p.consumerId[40] || !w.encoderId[0] || w.encoderId[31] ||
            !p.gateId[0] || p.gateId[40] || draft.motor[31] || draft.encoder[31] ||
            std::strcmp(p.consumerId, draft.motor) || std::strcmp(w.encoderId, draft.encoder) ||
            !std::strcmp(p.consumerId, w.encoderId) || draft.reversed != ((m.driveSign < 0) != w.motor.reversed) ||
            p.owner != m.motorId || !m.feedbackId || p.bridge != w.motor.bridge ||
            !DriveMotor::valid(w.motor) || w.motor.maxPermille < b.motion.maxPermille ||
            w.motor.maxIntervalUs < MotionPeriodUs || !DrivePcnt::valid(c) ||
            !DrivePcnt::quadrature(c.mode) || c.maxIntervalUs < MotionPeriodUs || c.gearRatio != m.gearRatio ||
            uint64_t(c.pulsesPerRev) * DrivePcnt::multiplier(c.mode) != m.countsPerRev)
            return "MOTION_BINDING_MISMATCH";
        for (uint8_t j = 0; j < i; ++j) {
            const auto& other = b.wheels[j];
            if (!std::strcmp(p.consumerId, other.pwm.consumerId) || !std::strcmp(p.gateId, other.pwm.gateId) ||
                !std::strcmp(w.encoderId, other.encoderId) || !std::strcmp(p.consumerId, other.encoderId) ||
                !std::strcmp(w.encoderId, other.pwm.consumerId)) return "MOTION_DUPLICATE_ID";
        }
        if (p.group >= 2 || p.slot >= 3 || w.counterSlot >= 4) return "MOTION_SLOT_INVALID";
        const uint16_t pair = (1U << pwmSlot(p)) | (1U << w.counterSlot);
        if (slots & pair) return "MOTION_SLOT_CONFLICT";
        slots |= pair;
        constexpr uint16_t input = PIN_CAP_INPUT | PIN_CAP_PULL_UP;
        if (!addPin(pins, p.first, PIN_CAP_OUTPUT) || !addPin(pins, p.second, PIN_CAP_OUTPUT) ||
            !addPin(pins, p.gatePin, PIN_CAP_OUTPUT | PIN_CAP_INPUT) ||
            !addPin(pins, c.pinA, input) || !addPin(pins, c.pinB, input)) return "MOTION_PIN_INVALID";
    }
    return nullptr;
}

// PM is locked by the caller. Recheck this immediately before each
// reservation, even when startup already inspected the same installation.
inline bool idlePins(PeripheralManager& pm, const RobotMotionBoard& board,
                     const RobotMotionAuthority& authority, uint64_t& mask) {
    if (pm.configurationImportPending() || pm.getConfigurationReviewVersion() != board.peripheralVersion)
        return false;
    mask = 0;
    for (uint8_t i = 0; i < board.motion.layout.count; ++i) {
        const auto& w = board.wheels[i];
        const auto& p = w.pwm;
        const String gate(p.gateId), motor(p.consumerId), encoder(w.encoderId);
        if (gate.length() != std::strlen(p.gateId) || motor.length() != std::strlen(p.consumerId) ||
            encoder.length() != std::strlen(w.encoderId) || pm.getPeripheral(motor) || pm.getPeripheral(encoder))
            return false;
        const auto* cfg = pm.getPeripheral(gate);
        if (!cfg || !cfg->enabled || cfg->type != PeripheralType::GPIO_DIGITAL_OUTPUT ||
            cfg->isExpanderChannel() || cfg->pinCount != 1 || cfg->pins[0] != p.gatePin ||
            cfg->params.gpio.passive || cfg->params.gpio.invertLogic ||
            cfg->params.gpio.initialState != GPIOState::STATE_HIGH || !authority.dedicated(p.gatePin) ||
            pm.controlOutputPinIsClaimed(p.gatePin) || pm.checkPinConflict(p.gatePin, gate)) return false;
        for (uint8_t pin : {p.first, p.second, w.counter.pinA, w.counter.pinB}) {
            if (!authority.dedicated(pin) || pm.checkPinConflict(pin) ||
                !pm.managedPinAvailableForAdc(pin) || adcPinUnavailable(pin)) return false;
            mask |= 1ULL << pin;
        }
        const auto& table = RobotResourceLeases::instance();
        if (table.state(pwmSlot(p)) != RobotResourceLeases::State::Free ||
            table.state(w.counterSlot) != RobotResourceLeases::State::Free) return false;
    }
    return true;
}

}  // namespace FastBee::Robot::MotionService
