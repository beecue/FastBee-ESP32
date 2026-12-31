#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_DC_MOTOR
#include "robot/DriveMcpwmIdf.h"
#include <cstring>

#if !SOC_MCPWM_SUPPORTED
#error "MCPWM is unavailable on this target"
#endif

namespace FastBee::Robot {

bool DriveMcpwmIdf::acquire(const DriveMotorConfig& c) {
    constexpr uint32_t resolution = 20000000;
    const auto& b = binding_;
    if (quarantined_ || reservation_.held() || !DriveMotor::valid(c) || c.bridge != b.bridge ||
        b.gatePin == BOARD_PIN_NONE || b.gatePin == b.first || b.gatePin == b.second ||
        !b.gateId[0] || b.gateId[40] || !b.consumerId[0] || b.consumerId[40] ||
        !b.frequencyHz || resolution % b.frequencyHz) return false;
    period_ = resolution / b.frequencyHz;
    // Exact permille, no rounded-up nonzero pulse. Allow two complete timer
    // cycles for a safe compare shadow to latch before re-arming.
    if (period_ < 1000 || period_ >= 65535 || period_ % 1000 ||
        uint64_t(c.deadTimeUs) * b.frequencyHz < 2000000) return false;
    const String gateId(b.gateId), consumerId(b.consumerId);
    if (gateId.length() != std::strlen(b.gateId) || consumerId.length() != std::strlen(b.consumerId) ||
        !reservation_.acquire(b.owner, ResourceKind::MCPWM_OPERATOR, b.group, b.slot, b.first, b.second)) return false;
    if (reservation_.current() && gate_.begin(gateId, consumerId, ResourceConsumerRole::Peripheral) &&
        gate_.pin() == b.gatePin && gate_.isHigh() && setup()) return true;
    release();
    return false;
}

bool DriveMcpwmIdf::channel(uint8_t i, uint8_t pin) {
    mcpwm_comparator_config_t cmp{};
    cmp.flags.update_cmp_on_tez = 1;
    mcpwm_generator_config_t gen{};
    gen.gen_gpio_num = pin;
    auto& comparator = comparators_[i];
    auto& generator = generators_[i];
    if (mcpwm_new_comparator(operator_, &cmp, &comparator) != ESP_OK ||
        mcpwm_new_generator(operator_, &gen, &generator) != ESP_OK ||
        mcpwm_generator_set_force_level(generator, 0, true) != ESP_OK ||
        mcpwm_comparator_set_compare_value(comparator, 1) != ESP_OK) return false;
    return mcpwm_generator_set_action_on_timer_event(generator,
               {MCPWM_TIMER_DIRECTION_UP, MCPWM_TIMER_EVENT_EMPTY, MCPWM_GEN_ACTION_HIGH}) == ESP_OK &&
        mcpwm_generator_set_action_on_compare_event(generator,
               {MCPWM_TIMER_DIRECTION_UP, comparator, MCPWM_GEN_ACTION_LOW}) == ESP_OK;
}

bool DriveMcpwmIdf::setup() {
    mcpwm_timer_config_t timer{};
    timer.group_id = binding_.group;
    timer.clk_src = MCPWM_TIMER_CLK_SRC_DEFAULT;
    timer.resolution_hz = period_ * binding_.frequencyHz;
    timer.count_mode = MCPWM_TIMER_COUNT_MODE_UP;
    timer.period_ticks = period_;
    mcpwm_operator_config_t op{};
    op.group_id = binding_.group;
    if (mcpwm_new_timer(&timer, &timer_) != ESP_OK ||
        mcpwm_new_operator(&op, &operator_) != ESP_OK ||
        mcpwm_operator_connect_timer(operator_, timer_) != ESP_OK ||
        !channel(0, binding_.first) || !channel(1, binding_.second) ||
        mcpwm_timer_enable(timer_) != ESP_OK) return false;
    enabled_ = true;
    if (mcpwm_timer_start_stop(timer_, MCPWM_TIMER_START_NO_STOP) != ESP_OK) return false;
    started_ = true;
    return true;
}

bool DriveMcpwmIdf::current() const {
    return started_ && reservation_.operationAllowed() && gate_.owned() && gate_.isHigh() == !armed_;
}

bool DriveMcpwmIdf::setDuty(uint8_t i, uint16_t duty) {
    if (duty == 0 || duty == 1000)
        return mcpwm_generator_set_force_level(generators_[i], duty ? 1 : 0, true) == ESP_OK;
    return mcpwm_comparator_set_compare_value(comparators_[i], period_ * duty / 1000) == ESP_OK &&
        mcpwm_generator_set_force_level(generators_[i], -1, true) == ESP_OK;
}

bool DriveMcpwmIdf::write(DriveFrame frame) {
    if (frame.first > 1000 || frame.second > 1000 || !current()) return false;
    dualBrake_ = binding_.bridge == DriveBridge::Drv8835InIn && frame.first && frame.second;
    if (!setDuty(0, frame.first) || !setDuty(1, frame.second)) return false;
    // The motor state machine only changes direction or enters brake with
    // the external inhibit asserted. Never auto-rearm after a lost gate.
    if (!armed_ && (!gate_.isHigh() || !reservation_.operationAllowed() || !gate_.low())) return false;
    armed_ = true;
    return true;
}

bool DriveMcpwmIdf::disable() {
    // Even on a revoked pin reservation, try to inhibit using our independent
    // managed gate. Never change phase while enable may still be asserted.
    const bool gated = gate_.high();
    if (!reservation_.current()) return false;
    bool safe = gated;
    if (binding_.bridge == DriveBridge::Drv8835PhaseEnable) {
        if (!setDuty(1, 0)) safe = false;
        else if (!setDuty(0, 0)) safe = false;
    } else if (gated || !dualBrake_) {
        // If inhibit fails, dropping the one active drive input still coasts.
        // Never change 11 (brake) to 00 sequentially on a live bridge.
        if (!setDuty(0, 0)) safe = false;
        if (!setDuty(1, 0)) safe = false;
    }
    if (!safe) return false;
    armed_ = false;
    dualBrake_ = false;
    // No previous large compare value may leak into the first PWM cycle.
    return mcpwm_comparator_set_compare_value(comparators_[0], 1) == ESP_OK &&
        mcpwm_comparator_set_compare_value(comparators_[1], 1) == ESP_OK;
}

bool DriveMcpwmIdf::shutdown() {
    bool ok = true;
    if (started_ && mcpwm_timer_start_stop(timer_, MCPWM_TIMER_STOP_EMPTY) != ESP_OK) ok = false;
    started_ = false;
    if (enabled_ && mcpwm_timer_disable(timer_) != ESP_OK) ok = false;
    enabled_ = false;
    if (!ok) return false;
    for (auto& generator : generators_) {
        if (generator && mcpwm_del_generator(generator) != ESP_OK) ok = false;
        else generator = nullptr;
    }
    if (!ok) return false;
    for (auto& comparator : comparators_) {
        if (comparator && mcpwm_del_comparator(comparator) != ESP_OK) ok = false;
        else comparator = nullptr;
    }
    if (!ok || (operator_ && mcpwm_del_operator(operator_) != ESP_OK)) return false;
    operator_ = nullptr;
    if (timer_ && mcpwm_del_timer(timer_) != ESP_OK) return false;
    timer_ = nullptr;
    return true;
}

bool DriveMcpwmIdf::release() {
    if (quarantined_) return false;
    if (!reservation_.held()) return true;
    // A rejected gate claim can still own a faulted slot. end() handles
    // both a partial claim and an empty lease without touching other owners.
    const bool inhibited = !started_ || disable();
    if (!reservation_.beginRelease()) {
        quarantined_ = true;
        return false;
    }
    const bool clean = inhibited && shutdown();
    quarantined_ = !reservation_.finishRelease(clean, [this] { return gate_.end(); });
    return !quarantined_;
}

} // namespace FastBee::Robot
#endif
