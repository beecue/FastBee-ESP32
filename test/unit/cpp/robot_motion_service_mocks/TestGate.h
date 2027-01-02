#pragma once
#include "robot/MotionPower.h"

struct TestGate final : FastBee::Robot::MotionInterlock {
    using Permit = FastBee::OrdinaryControl::Permit;
    FastBee::Robot::MotionGateFeedback state;
    unsigned arms = 0, trips = 0, stops = 0;
    bool wrongGrant = false, lateDeadline = false, stuck = false, stale = false;

    explicit TestGate(uint64_t approval) {
        state.id = 42;
        state.approval = approval;
        state.valid = state.watchdogHealthy = state.emergencyReleased = state.inhibited = true;
        state.idleSignalConfirmed = true;
    }
    FastBee::Robot::MotionGateFeedback read() const override {
        auto s = state;
        s.stampUs = stale ? 1 : testMicros;
        return s;
    }
    bool arm(const Permit& p, uint64_t until) override {
        ++arms;
        if (!state.emergencyReleased || until <= testMicros) return false;
        state.armed = true;
        state.inhibited = false;
        state.deadlineUs = until + lateDeadline;
        state.owner = p;
        if (wrongGrant) ++state.owner.generation;
        return true;
    }
    bool inhibit() override {
        ++stops;
        if (stuck) return false;
        state.armed = false;
        state.inhibited = true;
        state.owner = {};
        state.deadlineUs = 0;
        return true;
    }
    void trip() override {
        ++trips;
        state.emergencyReleased = false;
        inhibit();
    }
};
