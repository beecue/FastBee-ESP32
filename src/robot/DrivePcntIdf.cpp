#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_PCNT
#include "robot/DrivePcntIdf.h"

#if !SOC_PCNT_SUPPORTED
#error "PCNT is unavailable on this target"
#endif

namespace FastBee::Robot {

bool DrivePcntIdf::open(const DrivePcntConfig& config) {
    if (quarantined_ || !DrivePcnt::valid(config) ||
        !reservation_.acquire(owner_, ResourceKind::PCNT_UNIT, slot_, 0, config.pinA, config.pinB)) return false;
    if (reservation_.current() && setup(config)) return true;
    close();
    return false;
}

bool DrivePcntIdf::addChannel(const DrivePcntConfig& c, bool phaseB) {
    const bool quadrature = DrivePcnt::quadrature(c.mode);
    pcnt_chan_config_t cfg{};
    cfg.edge_gpio_num = phaseB ? c.pinB : c.pinA;
    cfg.level_gpio_num = quadrature ? int(phaseB ? c.pinA : c.pinB) : -1;
    auto& channel = channels_[phaseB ? 1 : 0];
    if (pcnt_new_channel(unit_, &cfg, &channel) != ESP_OK) return false;
    constexpr auto up = PCNT_CHANNEL_EDGE_ACTION_INCREASE;
    constexpr auto down = PCNT_CHANNEL_EDGE_ACTION_DECREASE;
    constexpr auto keep = PCNT_CHANNEL_LEVEL_ACTION_KEEP;
    if (!quadrature) {
        const auto falling = c.mode == DriveCountMode::SingleX1 ? PCNT_CHANNEL_EDGE_ACTION_HOLD : up;
        return pcnt_channel_set_edge_action(channel, up, falling) == ESP_OK &&
            pcnt_channel_set_level_action(channel, keep, keep) == ESP_OK;
    }
    // GPIO encoder compatibility: positive A edges when A == B after the
    // transition. B edges in x4 mode use the complementary relationship.
    return pcnt_channel_set_edge_action(channel, phaseB ? down : up, phaseB ? up : down) == ESP_OK &&
        pcnt_channel_set_level_action(channel, keep, PCNT_CHANNEL_LEVEL_ACTION_INVERSE) == ESP_OK;
}

bool DrivePcntIdf::setup(const DrivePcntConfig& c) {
    pcnt_unit_config_t unitConfig{};
    unitConfig.low_limit = -30000;
    unitConfig.high_limit = 30000;
    unitConfig.flags.accum_count = 1;
    // IDF 5.5 installs its own overflow ISR. It needs both limit watches
    // and a clear before start. No user callback can outlive this session.
    if (pcnt_new_unit(&unitConfig, &unit_) != ESP_OK ||
        pcnt_unit_add_watch_point(unit_, unitConfig.low_limit) != ESP_OK ||
        pcnt_unit_add_watch_point(unit_, unitConfig.high_limit) != ESP_OK) return false;
    if (c.glitchNs) {
        pcnt_glitch_filter_config_t filter{};
        filter.max_glitch_ns = c.glitchNs;
        if (pcnt_unit_set_glitch_filter(unit_, &filter) != ESP_OK) return false;
    }
    if (!addChannel(c, false) || (c.mode == DriveCountMode::QuadratureX4 && !addChannel(c, true))) return false;
    if (pcnt_unit_enable(unit_) != ESP_OK) return false;
    enabled_ = true;
    if (pcnt_unit_clear_count(unit_) != ESP_OK || pcnt_unit_start(unit_) != ESP_OK) return false;
    started_ = true;
    return true;
}

bool DrivePcntIdf::read(uint32_t& raw) {
    int count = 0;
    // Do not publish counts from a session revoked while reading the SDK.
    if (!started_ || !reservation_.operationAllowed() || pcnt_unit_get_count(unit_, &count) != ESP_OK ||
        !reservation_.operationAllowed()) return false;
    raw = static_cast<uint32_t>(count);
    return true;
}

bool DrivePcntIdf::close() {
    if (quarantined_) return false;
    if (!reservation_.held()) return true;
    if (!reservation_.beginRelease()) {
        quarantined_ = true;
        return false;
    }
    bool clean = true;
    if (started_) clean = pcnt_unit_stop(unit_) == ESP_OK;
    started_ = false;
    if (enabled_ && pcnt_unit_disable(unit_) != ESP_OK) clean = false;
    enabled_ = false;
    if (clean) {
        for (auto& channel : channels_) {
            if (channel && pcnt_del_channel(channel) != ESP_OK) clean = false;
            else channel = nullptr;
        }
    }
    // The watches belong to the unit and disappear with its interrupt service.
    if (clean && unit_ && pcnt_del_unit(unit_) != ESP_OK) clean = false;
    if (clean) unit_ = nullptr;
    quarantined_ = !reservation_.finishRelease(clean);
    return !quarantined_;
}

} // namespace FastBee::Robot
#endif
