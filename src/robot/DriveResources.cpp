#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_DC_MOTOR || FASTBEE_ENABLE_PCNT
#include "robot/DriveResources.h"

namespace FastBee::Robot {

bool DriveReservation::acquire(uint32_t owner, ResourceKind kind, uint8_t unit, uint8_t index,
                               uint8_t first, uint8_t second) {
    const bool pwm = kind == ResourceKind::MCPWM_OPERATOR;
    const bool supported = (pwm && FASTBEE_ENABLE_DC_MOTOR) ||
        (kind == ResourceKind::PCNT_UNIT && FASTBEE_ENABLE_PCNT);
    if (held() || !owner || !supported ||
        first == BOARD_PIN_NONE || first == second || (pwm && second == BOARD_PIN_NONE)) return false;
    const BoardProfile& board = getCompiledBoardProfile();
    ResourceClaim claim;
    claim.kind = kind;
    claim.state = ClaimState::ACTIVE;
    claim.unit = unit;
    claim.index = index;
    claim.pinRole = pwm ? PinRole::PWM_OUTPUT : PinRole::ENCODER_A;
    claim.pins[0] = first;
    claim.pins[1] = second;
    claim.pinCount = second == BOARD_PIN_NONE ? 1 : 2;
    claim.ownerId = pwm ? "robot-mcpwm" : "robot-pcnt";
    const uint16_t caps = pwm ? uint16_t(PIN_CAP_OUTPUT) : uint16_t(PIN_CAP_INPUT | PIN_CAP_PULL_UP);
    for (uint8_t i = 0; i < claim.pinCount; ++i) {
        const auto* pin = findBoardPin(board, claim.pins[i]);
        if (!pin || pin->policy == PinPolicy::HARD_FORBIDDEN || !boardPinHasCapabilities(*pin, caps)) return false;
    }
    auto& leases = RobotResourceLeases::instance();
    if (!leases.acquire(board, claim, owner, handle_)) return false;
    if (pins_.reserve(handle_, claim)) return true;
    if (leases.beginRelease(handle_) && leases.finishRelease(handle_, true)) handle_ = {};
    return false;
}

bool DriveReservation::current() const {
    return RobotResourceLeases::instance().accepts(handle_) && pins_.current(handle_);
}

bool DriveReservation::beginRelease() {
    return RobotResourceLeases::instance().beginRelease(handle_);
}

bool DriveReservation::finishRelease(bool clean) {
    return finishRelease(clean, [] { return true; });
}

} // namespace FastBee::Robot
#endif
