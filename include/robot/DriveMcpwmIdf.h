#pragma once

#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_DC_MOTOR
#include "core/ControlOutput.h"
#include "robot/DriveMotor.h"
#include "robot/DriveResources.h"
#include <soc/soc_caps.h>
#include <driver/mcpwm_prelude.h>
#include <esp_timer.h>

namespace FastBee::Robot {

// Only a reviewed local hardware profile may supply this binding. The
// independently wired, inactive-HIGH inhibit is EXTERNAL to the DRV8835.
// The two logic inputs alone do not guarantee a safe multi-pin transition.
struct DriveMcpwmBinding {
    uint32_t owner = 0;
    uint8_t group = 0xff;
    uint8_t slot = 0xff;
    uint8_t first = BOARD_PIN_NONE;
    uint8_t second = BOARD_PIN_NONE;
    uint8_t gatePin = BOARD_PIN_NONE;
    char gateId[41]{};
    char consumerId[41]{};
    DriveBridge bridge = DriveBridge::Unknown;
    uint32_t frequencyHz = 0;
};

// One IDF timer/operator and two comparator/generator pairs per motor. Never
// attach LEDC or use the ordinary (unowned) PWM or digital write paths.
class DriveMcpwmIdf final : public DriveOutputs {
public:
    DriveMcpwmIdf(DrivePinGuard& pins, const DriveMcpwmBinding& binding)
        : reservation_(pins), binding_(binding) {}
    ~DriveMcpwmIdf() override { release(); }
    bool quarantined() const override { return quarantined_; }

private:
    uint32_t outputTimeUs(uint32_t) const override { return uint32_t(esp_timer_get_time()); }
    bool acquire(const DriveMotorConfig& config) override;
    bool current() const override;
    bool disable() override;
    bool write(DriveFrame frame) override;
    bool release() override;
    bool setup();
    bool channel(uint8_t index, uint8_t pin);
    bool setDuty(uint8_t index, uint16_t duty);
    bool shutdown();
    DriveReservation reservation_;
    const DriveMcpwmBinding binding_;
    ControlOutput gate_;
    mcpwm_timer_handle_t timer_ = nullptr;
    mcpwm_oper_handle_t operator_ = nullptr;
    mcpwm_cmpr_handle_t comparators_[2]{};
    mcpwm_gen_handle_t generators_[2]{};
    uint32_t period_ = 0;
    bool enabled_ = false;
    bool started_ = false;
    bool armed_ = false;
    bool dualBrake_ = false;
    bool quarantined_ = false;
};

} // namespace FastBee::Robot
#endif
