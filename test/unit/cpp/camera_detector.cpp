// Host-only acquisition, sampling and presence tests. No model or device.
#include "camera/p4/PersonDetector.h"
#include <cassert>
#include <cstring>

#if FASTBEE_ENABLE_CAMERA_PERSON
using FastBee::Camera::P4::PersonDetector;
using FastBee::Camera::Presence;
alignas(64) static uint8_t frame[640 * 480 * 2];
alignas(64) static uint8_t buffer[PersonDetector::Bytes];

int main() {
    using Fault = PersonDetector::Fault;
    {
        using FastBee::Camera::P4::checkPedestrianResult;
        struct Results {
            bool found = false;
            bool empty() const { return !found; }
        } results;
        int runs = 0;
        bool occupied = true;
        auto infer = [&]() -> const Results& { ++runs; return results; };
        assert(!checkPedestrianResult(infer, occupied, [] { return false; }));
        assert(occupied && runs == 0);
        assert(!checkPedestrianResult(infer, occupied, [&] { return !runs; }));
        assert(occupied && runs == 1);
        assert(checkPedestrianResult(infer, occupied, [] { return true; }));
        assert(!occupied && runs == 2);
        results.found = true;
        assert(checkPedestrianResult(infer, occupied, [] { return true; }));
        assert(occupied && runs == 3);
    }
    PersonDetector detector;
    auto start = [&](bool simultaneous) {
        return detector.start(1, buffer, sizeof(buffer), 24, 2, 1500, simultaneous);
    };
    assert(detector.canStream() && !detector.active());
    assert(!detector.start(0, buffer, sizeof(buffer), 24, 2, 1500));
    assert(!detector.start(1, buffer + 1, sizeof(buffer), 24, 2, 1500));
    assert(!detector.start(1, buffer, sizeof(buffer) - 1, 24, 2, 1500));
    assert(start(false) && !start(false) && !detector.canStream());
    assert(!detector.offer(frame, sizeof(frame) - 1, 0));
    assert(!detector.offer(buffer, sizeof(frame), 0));
    for (unsigned y = 0; y < 480; ++y) for (unsigned x = 0; x < 640; ++x) {
        frame[(y * 640 + x) * 2] = static_cast<uint8_t>(x);
        frame[(y * 640 + x) * 2 + 1] = static_cast<uint8_t>(y);
    }
    assert(detector.offer(frame, sizeof(frame), 0));
    assert(buffer[0] == 1 && buffer[1] == 1);
    assert(buffer[sizeof(buffer) - 2] == uint8_t(638) && buffer[sizeof(buffer) - 1] == uint8_t(478));
    assert(!detector.offer(frame, sizeof(frame), 44999));
    std::memset(frame, 0xa5, sizeof(frame));
    assert(detector.offer(frame, sizeof(frame), 45000));
    uint64_t now = 500;
    auto clock = [&]() { return now; };
    bool person = false, healthy = true;
    unsigned calls = 0;
    auto infer = [&](const uint8_t* sample, bool& occupied) {
        assert(sample == buffer && sample[1] == 0xa5 && !detector.stop());
        assert(!detector.offer(frame, sizeof(frame), (now + 500) * 90));
        ++calls;
        occupied = person;
        return healthy;
    };
    assert(!detector.process(2, infer, clock).valid && !calls);
    assert(detector.process(1, infer, clock).valid && calls == 1);
    const auto idle = detector.process(1, infer, clock);
    assert(!idle.valid && idle.fault == Fault::None && !detector.faultReason() && calls == 1);
    auto step = [&](bool positive) {
        now += 500;
        person = positive;
        assert(detector.offer(frame, sizeof(frame), now * 90));
        const auto result = detector.process(1, infer, clock);
        assert(result.valid == healthy);
        assert(result.fault == (healthy ? Fault::None : Fault::Model));
        return result.events;
    };
    for (int i = 0; i < 10; ++i) assert(!step(false));
    assert(detector.presence().state() == Presence::State::Empty);
    assert(!step(true) && step(true) == Presence::Enter);
    for (int i = 0; i < 8; ++i) assert(!step(true));
    assert(detector.presence().validUntil() > now && detector.presence().seconds(now) == 4);
    assert(!detector.presence().seconds(detector.presence().validUntil()));
    for (int i = 0; i < 10; ++i) assert(!step(false));
    assert(step(false) == Presence::Leave);
    assert(!step(true) && step(true) == (Presence::Enter | Presence::CountReached));
    assert(detector.presence().count() == 2);
    // A budget/capture retry discards the baseline while retaining the
    // current period. Occupied on restart is not a new entrance.
    const auto left = detector.presence().remaining(now);
    assert(detector.stop(true) && start(false));
    assert(detector.presence().count() == 2 && detector.presence().remaining(now) == left);
    assert(detector.presence().state() == Presence::State::Unknown);
    assert(!step(true) && !step(true) && detector.presence().count() == 2);
    for (int i = 0; i < 10; ++i) assert(!step(false));
    assert(step(false) == Presence::Leave && !step(true) && step(true) == Presence::Enter);
    assert(detector.presence().count() == 3);
    healthy = false;
    assert(!step(false) && detector.presence().state() == Presence::State::Unknown);
    assert(!detector.presence().validUntil());
    for (unsigned i = 0; i < 100; ++i) {
        const auto between = detector.process(1, infer, clock);
        assert(!between.valid && between.fault == Fault::None && !between.events);
        assert(!std::strcmp(detector.faultReason(), "CAMERA_PERSON_MODEL_ERROR"));
        assert(!step(false) && detector.presence().count() == 3 && !detector.presence().validUntil());
    }
    healthy = true;
    assert(!step(true) && !detector.faultReason());
    assert(!step(true) && detector.presence().count() == 3);
    // A stale inference cannot change an established state to empty.
    now += 500;
    assert(detector.offer(frame, sizeof(frame), now * 90));
    auto slow = [&](uint8_t*, bool& occupied) { now += 1500; occupied = false; return true; };
    const auto expired = detector.process(1, slow, clock);
    assert(!expired.valid && !expired.events && expired.fault == Fault::Timeout);
    assert(!std::strcmp(detector.faultReason(), "CAMERA_PERSON_TIMEOUT") && !detector.presence().validUntil());
    assert(detector.presence().count() == 3);
    now += 500;
    assert(detector.offer(frame, sizeof(frame), now * 90));
    now += 1500;
    const auto before = calls;
    assert(detector.process(1, infer, clock).fault == Fault::Timeout && calls == before);
    assert(detector.presence().state() == Presence::State::Unknown);
    assert(detector.offer(frame, sizeof(frame), now * 90));
    detector.discard();
    assert(!detector.process(1, infer, clock).valid);
    assert(!std::strcmp(detector.faultReason(), "CAMERA_PERSON_TIMEOUT"));
    assert(!step(false) && !detector.faultReason() && detector.presence().count() == 3);
    now += 500;
    assert(detector.offer(frame, sizeof(frame), now * 90));
    now += 1500;
    detector.tick(now);
    assert(!std::strcmp(detector.faultReason(), "CAMERA_PERSON_TIMEOUT"));
    assert(detector.stop() && detector.stop() && !detector.faultReason());
    for (uint8_t b : buffer) assert(!b);
    assert(start(true) && detector.canStream() && detector.presence().count() == 0);
    for (int i = 0; i < 11; ++i) assert(!step(false));
    assert(!step(true) && step(true) == Presence::Enter);
    // Entry immediately before period end is counted in the old period.
    // Inference finishes at the boundary, so no expired threshold survives.
    now += detector.presence().remaining(now) - 6700;
    detector.tick(now);
    for (int i = 0; i < 11; ++i) assert(!step(false));
    assert(!step(true));
    now += 500;
    assert(detector.offer(frame, sizeof(frame), now * 90));
    now += 200;
    person = true;
    assert(detector.process(1, infer, clock).events == Presence::Enter);
    assert(!detector.presence().count() && detector.presence().state() == Presence::State::Occupied);
    for (int i = 0; i < 10; ++i) assert(!step(false));
    assert(step(false) == Presence::Leave && !step(true) && step(true) == Presence::Enter);
    assert(detector.stop(true));
    assert(detector.start(2, buffer, sizeof(buffer), 24, 2, 1500));
    assert(detector.presence().count() == 0 && !detector.presence().validUntil());
    assert(detector.stop());
}
#else
int main() {}
#endif
