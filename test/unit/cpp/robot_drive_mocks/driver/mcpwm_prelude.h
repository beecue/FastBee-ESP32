#pragma once
#include <cassert>
#include <cstdint>

enum {
    MCPWM_TIMER_CLK_SRC_DEFAULT, MCPWM_TIMER_COUNT_MODE_UP, MCPWM_TIMER_DIRECTION_UP,
    MCPWM_TIMER_EVENT_EMPTY, MCPWM_GEN_ACTION_HIGH, MCPWM_GEN_ACTION_LOW,
    MCPWM_TIMER_START_NO_STOP, MCPWM_TIMER_STOP_EMPTY
};
struct mcpwm_timer_config_t {
    int group_id, clk_src;
    uint32_t resolution_hz;
    int count_mode;
    uint32_t period_ticks;
};
struct mcpwm_operator_config_t { int group_id; };
struct mcpwm_comparator_config_t { struct { bool update_cmp_on_tez; } flags; };
struct mcpwm_generator_config_t { int gen_gpio_num; };
struct TestGenerator { int pin, force; };
struct TestPwm {
    bool gateClaimed, inhibited, failGate, failEnable;
    bool timer, op, enabled, started, failSecond, failRelease, failCompare;
    unsigned generators, comparators, arms;
    uint32_t period, compares[2];
    TestGenerator outputs[2];
    void (*afterCompare)();
};
inline TestPwm drivePwms[4]{};
inline TestPwm& pwm = drivePwms[0];
inline TestPwm& compareOwner(uint32_t* cmp) {
    for (auto& unit : drivePwms)
        if (cmp == &unit.compares[0] || cmp == &unit.compares[1]) return unit;
    assert(false);
    return pwm;
}
using mcpwm_timer_handle_t = TestPwm*;
using mcpwm_oper_handle_t = TestPwm*;
using mcpwm_gen_handle_t = TestGenerator*;
using mcpwm_cmpr_handle_t = uint32_t*;
struct mcpwm_gen_timer_event_action_t { int direction, event, action; };
struct mcpwm_gen_compare_event_action_t { int direction; mcpwm_cmpr_handle_t comparator; int action; };
inline int mcpwm_new_timer(const mcpwm_timer_config_t* c, mcpwm_timer_handle_t* out) {
    for (auto& unit : drivePwms) {
        if (!unit.gateClaimed || unit.timer) continue;
        assert(unit.inhibited && c->resolution_hz == 20000000);
        unit.timer = true;
        unit.period = c->period_ticks;
        *out = &unit;
        return 0;
    }
    return -1;
}
inline int mcpwm_new_operator(const mcpwm_operator_config_t*, mcpwm_oper_handle_t* out) {
    for (auto& unit : drivePwms) {
        if (!unit.timer || unit.op) continue;
        unit.op = true;
        *out = &unit;
        return 0;
    }
    return -1;
}
inline int mcpwm_operator_connect_timer(TestPwm* p, TestPwm* t) { return p == t ? 0 : -1; }
inline int mcpwm_new_comparator(TestPwm* p, const mcpwm_comparator_config_t* c, mcpwm_cmpr_handle_t* out) {
    assert(p->op && p->comparators < 2 && c->flags.update_cmp_on_tez);
    *out = &p->compares[p->comparators++];
    return 0;
}
inline int mcpwm_new_generator(TestPwm* p, const mcpwm_generator_config_t* c, mcpwm_gen_handle_t* out) {
    assert(p->inhibited && p->generators < 2);
    if (p->failSecond && p->generators) return -1;
    *out = &p->outputs[p->generators++];
    (*out)->pin = c->gen_gpio_num;
    return 0;
}
inline int mcpwm_generator_set_force_level(TestGenerator* gen, int level, bool held) {
    assert(held && level >= -1 && level <= 1);
    gen->force = level;
    return 0;
}
inline int mcpwm_comparator_set_compare_value(uint32_t* cmp, uint32_t ticks) {
    auto& unit = compareOwner(cmp);
    assert(ticks && ticks < unit.period);
    if (unit.failCompare) { unit.failCompare = false; return -1; }
    *cmp = ticks;
    if (ticks > 1 && unit.afterCompare) {
        auto event = unit.afterCompare;
        unit.afterCompare = nullptr;
        event();
    }
    return 0;
}
inline int mcpwm_generator_set_action_on_timer_event(TestGenerator*, mcpwm_gen_timer_event_action_t e) {
    return e.event == MCPWM_TIMER_EVENT_EMPTY && e.action == MCPWM_GEN_ACTION_HIGH ? 0 : -1;
}
inline int mcpwm_generator_set_action_on_compare_event(TestGenerator*, mcpwm_gen_compare_event_action_t e) {
    return e.comparator && e.action == MCPWM_GEN_ACTION_LOW ? 0 : -1;
}
inline int mcpwm_timer_enable(TestPwm* p) { p->enabled = true; return 0; }
inline int mcpwm_timer_start_stop(TestPwm* p, int command) {
    assert(p->enabled && p->inhibited);
    p->started = command == MCPWM_TIMER_START_NO_STOP;
    return 0;
}
inline int mcpwm_timer_disable(TestPwm* p) { assert(!p->started); p->enabled = false; return 0; }
inline int mcpwm_del_generator(TestGenerator* gen) {
    for (auto& unit : drivePwms) {
        if (gen != &unit.outputs[0] && gen != &unit.outputs[1]) continue;
        assert(unit.inhibited && !unit.enabled && unit.generators);
        --unit.generators;
        return 0;
    }
    return -1;
}
inline int mcpwm_del_comparator(uint32_t* cmp) {
    auto& unit = compareOwner(cmp);
    assert(!unit.generators && unit.comparators);
    --unit.comparators;
    return 0;
}
inline int mcpwm_del_operator(TestPwm* p) { assert(!p->comparators); p->op = false; return 0; }
inline int mcpwm_del_timer(TestPwm* p) {
    assert(!p->op);
    if (p->failRelease) return -1;
    p->timer = false;
    return 0;
}
