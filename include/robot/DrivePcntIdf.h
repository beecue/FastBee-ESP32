#pragma once

#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_PCNT
#include "robot/DrivePcnt.h"
#include "robot/DriveResources.h"
#include <soc/soc_caps.h>
#include <driver/pulse_cnt.h>

namespace FastBee::Robot {

class DrivePcntIdf final : public DriveCounterBackend {
public:
    DrivePcntIdf(DrivePinGuard& pins, uint32_t owner, uint8_t slot)
        : reservation_(pins), owner_(owner), slot_(slot) {}
    ~DrivePcntIdf() override { close(); }
    bool quarantined() const override { return quarantined_; }

private:
    bool open(const DrivePcntConfig& config) override;
    bool read(uint32_t& raw) override;
    bool close() override;
    bool setup(const DrivePcntConfig& config);
    bool addChannel(const DrivePcntConfig& config, bool phaseB);
    DriveReservation reservation_;
    const uint32_t owner_;
    const uint8_t slot_;
    pcnt_unit_handle_t unit_ = nullptr;
    pcnt_channel_handle_t channels_[2]{};
    bool enabled_ = false;
    bool started_ = false;
    bool quarantined_ = false;
};

} // namespace FastBee::Robot
#endif
