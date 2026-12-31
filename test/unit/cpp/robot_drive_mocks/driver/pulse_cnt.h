#pragma once
#include <cassert>
#include <cstdint>

enum pcnt_channel_edge_action_t {
    PCNT_CHANNEL_EDGE_ACTION_HOLD, PCNT_CHANNEL_EDGE_ACTION_INCREASE, PCNT_CHANNEL_EDGE_ACTION_DECREASE
};
enum pcnt_channel_level_action_t { PCNT_CHANNEL_LEVEL_ACTION_KEEP, PCNT_CHANNEL_LEVEL_ACTION_INVERSE };
struct pcnt_unit_config_t {
    int low_limit, high_limit;
    struct { unsigned accum_count; } flags;
};
struct pcnt_chan_config_t { int edge_gpio_num, level_gpio_num; };
struct pcnt_glitch_filter_config_t { uint32_t max_glitch_ns; };
struct TestCounter;
struct TestChannel {
    TestCounter* counter;
    pcnt_chan_config_t pins;
    pcnt_channel_edge_action_t up, down;
    pcnt_channel_level_action_t high, low;
};
struct TestCounter {
    bool opened, enabled, started, failRead, failSecond, failDelete;
    int count, high, low, channelCount, clears;
    uint32_t glitch;
    TestChannel channels[2];
    void (*afterRead)();
    // Supply the actual edge and the other input's level. Only the programmed
    // SDK actions determine the sign, independently of the production decoder.
    void edge(int pin, bool rising, bool level, uint32_t widthNs = 10000) {
        assert(started);
        if (widthNs < glitch) return;
        for (int i = 0; i < channelCount; ++i) {
            auto& c = channels[i];
            if (c.pins.edge_gpio_num != pin) continue;
            const auto action = rising ? c.up : c.down;
            const int step = action == PCNT_CHANNEL_EDGE_ACTION_INCREASE ? 1 :
                action == PCNT_CHANNEL_EDGE_ACTION_DECREASE ? -1 : 0;
            count += (level ? c.high : c.low) == PCNT_CHANNEL_LEVEL_ACTION_INVERSE ? -step : step;
        }
    }
};
inline TestCounter driveCounters[4]{};
inline TestCounter& counter = driveCounters[0];
using pcnt_unit_handle_t = TestCounter*;
using pcnt_channel_handle_t = TestChannel*;
inline int pcnt_new_unit(const pcnt_unit_config_t* cfg, pcnt_unit_handle_t* out) {
    assert(cfg->flags.accum_count);
    for (auto& unit : driveCounters) {
        if (unit.opened) continue;
        unit.opened = true;
        unit.high = unit.low = unit.clears = 0;
        unit.glitch = 0;
        *out = &unit;
        return 0;
    }
    return -1;
}
inline int pcnt_unit_add_watch_point(TestCounter* p, int value) {
    (value > 0 ? p->high : p->low) = value;
    return 0;
}
inline int pcnt_unit_set_glitch_filter(TestCounter* p, const pcnt_glitch_filter_config_t* f) {
    p->glitch = f->max_glitch_ns;
    return 0;
}
inline int pcnt_new_channel(TestCounter* p, const pcnt_chan_config_t* cfg, pcnt_channel_handle_t* out) {
    assert(p->channelCount < 2 && !p->enabled);
    if (p->failSecond && p->channelCount) return -1;
    *out = &p->channels[p->channelCount++];
    (*out)->counter = p;
    (*out)->pins = *cfg;
    return 0;
}
inline int pcnt_channel_set_edge_action(TestChannel* c, pcnt_channel_edge_action_t a, pcnt_channel_edge_action_t b) {
    c->up = a;
    c->down = b;
    return 0;
}
inline int pcnt_channel_set_level_action(TestChannel* c, pcnt_channel_level_action_t a, pcnt_channel_level_action_t b) {
    c->high = a;
    c->low = b;
    return 0;
}
inline int pcnt_unit_enable(TestCounter* p) { p->enabled = true; return 0; }
inline int pcnt_unit_clear_count(TestCounter* p) {
    assert(p->enabled && !p->started);
    ++p->clears;
    p->count = 0;
    return 0;
}
inline int pcnt_unit_start(TestCounter* p) {
    assert(p->enabled && p->clears == 1 && p->high == 30000 && p->low == -30000);
    p->started = true;
    return 0;
}
inline int pcnt_unit_get_count(TestCounter* p, int* count) {
    assert(p->started && p->clears == 1);
    *count = p->count;
    if (p->afterRead) {
        auto event = p->afterRead;
        p->afterRead = nullptr;
        event();
    }
    return p->failRead ? -1 : 0;
}
inline int pcnt_unit_stop(TestCounter* p) { p->started = false; return 0; }
inline int pcnt_unit_disable(TestCounter* p) { assert(!p->started); p->enabled = false; return 0; }
inline int pcnt_del_channel(TestChannel* channel) {
    auto* owner = channel->counter;
    assert(owner && !owner->enabled && owner->channelCount > 0);
    --owner->channelCount;
    channel->counter = nullptr;
    return 0;
}
inline int pcnt_del_unit(TestCounter* p) {
    assert(!p->channelCount && !p->enabled);
    if (p->failDelete) return -1;
    p->opened = false;
    return 0;
}
