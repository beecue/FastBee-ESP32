#include "camera/CaptureHealth.h"
#include "camera/Presence.h"
#include "camera/Uplink.h"
#include <cassert>

using namespace FastBee::Camera;

static void presence() {
    Presence p;
    uint64_t now = UINT32_MAX - 4000;
    auto sample = [&](bool person) { return p.sample(now += 500, person); };
    auto clear = [&]() {
        for (int i = 0; i < 10; ++i) assert(!sample(false));
        return sample(false);
    };
    assert(p.configure(24, 10, 1200));
    p.arm();
    assert(!sample(true) && !sample(true));
    assert(p.count() == 0 && p.state() == Presence::State::Occupied);
    assert(clear() == Presence::Leave);
    for (int i = 1; i <= 11; ++i) {
        assert(!sample(true));
        assert(!p.sample(now, true));
        assert(!p.sample(now - 1, false));
        assert(sample(true) == (i == 10 ? Presence::Enter | Presence::CountReached : Presence::Enter));
        assert(p.count() == static_cast<unsigned>(i));
        assert(p.configure(24, 10, 1200));
        assert(!p.configure(0, 1, 1200));
        if (i == 1) {
            for (int j = 1; j <= 1200; ++j) assert(sample(true) == (j == 120 ? Presence::Stay : 0));
            for (int j = 0; j < 9; ++j) assert(!sample(false));
            assert(!sample(true));
        }
        assert(clear() == Presence::Leave);
    }
    for (int i = 1; i <= 130; ++i) assert(sample(false) == (i == 120 ? Presence::Absent : 0));
    now += p.remaining(now) - 6500;
    p.tick(now);
    assert(p.state() == Presence::State::Unknown && p.count() == 11);
    assert(!clear() && !sample(true));
    assert(sample(true) == Presence::Enter && p.count() == 1);
    assert(p.remaining(now) == 86400000);
    p.invalidate();
    assert(!sample(true) && !sample(true) && p.count() == 1);
    p.disarm();
    assert(!sample(true) && p.count() == 0 && p.state() == Presence::State::Unknown);
    assert(p.configure(1, 1, 1200));
    p.arm();
    assert(!clear() && !sample(true));
    assert(sample(true) == (Presence::Enter | Presence::CountReached));
    for (int i = 1; i <= 7200; ++i) assert(sample(true) == (i == 120 ? Presence::Stay : 0));
    assert(p.count() == 0 && p.state() == Presence::State::Occupied);
}

static void uplink() {
    Uplink u;
    using R = Uplink::Result;
    using P = Uplink::Phase;
    uint32_t now = UINT32_MAX - 10;
    assert(u.invite(1, now, false) == R::Rejected);
    assert(u.invite(1, now, true) == R::Accepted);
    assert(u.invite(1, now, true) == R::Duplicate);
    assert(u.invite(2, now, true) == R::Busy);
    assert(!u.ack(1, now) && u.cancel(1, now));
    assert(!u.answer(1, now) && u.released(1));
    assert(u.invite(1, now, true) == R::Rejected);
    assert(u.invite(2, now, true) == R::Accepted && u.answer(2, now));
    assert(!u.cancel(2, now) && !u.canSend(2, now));
    now += 32000;
    assert(!u.ack(2, now) && u.released(2));
    for (uint64_t id = 3; id < 103; ++id) {
        assert(u.invite(id, now, true) == R::Accepted && u.answer(id, now));
        assert(!u.ack(id - 1, now) && u.ack(id, now));
        assert(!u.canSend(id - 1, now) && u.canSend(id, now));
        assert(!u.stop(id - 1, now));
        now += 1800000;
        assert(!u.canSend(id, now) && u.tick(now) == P::Draining);
        assert(!u.released(id - 1) && u.released(id));
    }
    assert(u.invite(103, now, true) == R::Accepted);
    assert(u.tick(now + 5000) == P::Draining);
    assert(u.tick(now + 10000) == P::Stuck);
    assert(!u.released(103) && u.invite(104, now + 11000, true) == R::Busy);
}

static void captureHealth() {
    CaptureHealth h;
    using E = CaptureHealth::Event;
    uint32_t now = UINT32_MAX - 20;
    assert(!h.begin(now, 0, 2));
    const auto first = h.begin(now, 100, 2);
    assert(first && !h.begin(now, 100, 2));
    now += 100;
    assert(!h.initialized(first, now));
    assert(h.tick(now) == E::InitFailed && h.faulted());
    assert(h.fail(first) == E::None);
    auto retry = h.begin(now, 100, 2);
    assert(h.fail(retry) == E::None);
    retry = h.begin(now, 100, 2);
    assert(!h.initialized(first, now) && h.initialized(retry, now));
    assert(h.frame(retry, ++now) == E::None);
    assert(h.missed(retry, ++now) == E::None && h.faulted());
    assert(h.frame(retry, ++now) == E::None && h.faulted());
    assert(h.frame(first, ++now) == E::None && h.faulted());
    assert(h.frame(retry, ++now) == E::Recovered);
    assert(h.frame(retry, ++now) == E::None && !h.faulted());
    now += 100;
    assert(h.frame(retry, now) == E::CaptureError);
    assert(!h.current(retry) && h.tick(now) == E::None);
    h.standby();
    assert(!h.faulted() && h.tick(now + 500) == E::None);
    retry = h.begin(now, 100, 2);
    assert(h.initialized(retry, now));
    h.standby();
    assert(h.fail(retry) == E::None && !h.faulted());
}

int main() {
    captureHealth();
    presence();
    uplink();
}
