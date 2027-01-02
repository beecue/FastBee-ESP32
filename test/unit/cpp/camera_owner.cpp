#include "core/CameraSlotOwner.h"
#include <cassert>
#include <string>

using namespace FastBee::Camera;

struct Features {
    bool enabled = false;
    bool shouldEnable(const char* key) const { return enabled && !std::strcmp(key, "camera"); }
};

struct Driver {
    bool verifiedBoard = false, releasable = true;
    int held = 0;
    bool verified(uint64_t revision) const { return verifiedBoard && revision; }
    bool admit(Stage, bool) const { return true; }
    bool tlsUsesPsram() const { return false; }
    Resources resources() const { return {90000, 60000, 16384, 3000000, 500000, 4096}; }
    Resources floor(Stage, bool) const { return {30000, 12000, 16384, 3000000, 500000, 4096}; }
    bool start(Stage) { ++held; return true; }
    bool release(Stage) {
        if (!releasable) return false;
        assert(held > 0);
        --held;
        return true;
    }
};

using Service = CameraService<Driver, Features>;

struct Channel {
    Service& service;
    SlotOwner* owner = nullptr;
    bool referenced = true, play = false;
    uint64_t session = 0, revision = 0;
    int polls = 0;
    uint32_t eventRevision = 7;
    bool eventConfigCurrent(uint32_t rev) const { return rev == eventRevision; }
    bool canRemove(const char*) const { return !referenced; }
    void close(uint32_t) { session = 0; }
    ChannelStatus poll(const char* id, uint64_t token, uint32_t now) {
        ++polls;
        ChannelStatus status;
        status.eventRevision = eventRevision;
        status.events = 1U << unsigned(Event::CaptureError);
        assert(!owner->snapshot(status) && !owner->detach(id)); // nonblocking contention
        assert(owner->eventBound(id) && !owner->eventBound("other")); // preflight during inference
        revision = token;
        if (play) {
            play = false;
            session = service.nextSessionId();
            assert(service.invite(token, session, now) == Uplink::Result::Accepted);
            assert(service.answer(session, now));
            assert(service.ack(session, now, 12345, 96, 100, 0));
        }
        status.streaming = true; // stale status must be filtered after stop
        status.session = session;
        return status;
    }
};

static FastBee::UartEventOrigin observed;
static int delivered;
static void capture(const char* id, uint32_t, const FastBee::UartEventOrigin& origin) {
    assert(!std::strcmp(id, "cam:front:capture_error"));
    observed = origin;
    ++delivered;
}

int main() {
    static Driver driver;
    static Features features;
    auto& service = Service::instance(driver, features);
    Channel channel{service};
    CameraSlotOwner<Service, Channel> owner(service, channel);
    channel.owner = &owner;
    ChannelStatus status;
    assert(!owner.attach(nullptr) && !owner.attach("") && !owner.attach(std::string(65, 'x').c_str()));
    assert(owner.attach("front") && owner.attach("front") && !owner.attach("other"));
    assert(owner.eventBound("front") && !owner.eventBound("other"));
    assert(!owner.tick(1) && !channel.polls && !driver.held);
    driver.verifiedBoard = true;
    assert(owner.tick(2) && !channel.polls && !driver.held);
    assert(!owner.canRemove("front"));
    channel.referenced = false;
    assert(owner.canRemove("front"));
    features.enabled = true;
    channel.play = true;
    assert(owner.tick(3, capture) && driver.held == 2);
    assert(!owner.beginSettingsWrite());
    assert(delivered == 1 && eventMatches(owner, "cam:front:capture_error", observed));
    assert(owner.snapshot(status) && status.eventCount == 1 && !status.events);
    assert(status.eventMask == (1U << unsigned(Event::CaptureError)));
    assert(!eventMatches(owner, "cam:other:capture_error", observed));
    assert(!eventMatches(owner, "cam:front:recovered", observed));
    assert(owner.snapshot(status) && !status.publishSource);
    auto wrong = observed;
    wrong.cameraSource = unsigned(Event::Recovered) + 1;
    owner.recordPublish(wrong, true);
    assert(owner.snapshot(status) && !status.publishSource);
    owner.recordPublish(observed, false);
    assert(owner.snapshot(status) && status.publishSource == observed.cameraSource && !status.published);
    owner.recordPublish(observed, true);
    assert(owner.snapshot(status) && status.publishSource == observed.cameraSource && status.published);
    const auto initial = observed;
    assert(!observed.matches(observed.configEpoch, observed.receiveGeneration));
    FastBee::UartEventOrigin malformed;
    malformed.cameraSource = 1;
    assert(!malformed.unbound() && !owner.eventCurrent(malformed));
    ++channel.eventRevision;
    assert(!owner.eventCurrent(observed));
    assert(owner.snapshot(status) && !status.publishSource);
    assert(owner.tick(3, capture) && owner.eventCurrent(observed));
    assert(owner.snapshot(status) && status.eventCount == 1 && !status.events); // new revision
    owner.recordPublish(initial, true);
    assert(owner.snapshot(status) && !status.publishSource);
    owner.recordPublish(observed, true);
    FastBee::SensorConfigEpoch::advance();
    assert(!owner.eventCurrent(observed));
    assert(owner.snapshot(status) && status.active && status.streaming && !status.publishSource);
    const auto first = status.session;
    assert(!owner.detach("other") && !owner.canRemove("front"));
    assert(!owner.requestStop(0) && !owner.requestStop(first + 1));
    assert(owner.requestStop(first) && !owner.requestStop(first) && driver.held == 2);
    assert(owner.tick(4, capture) && !driver.held && owner.eventCurrent(observed));
    assert(owner.snapshot(status) && !status.streaming && !status.session);
    assert(status.eventCount == 2 && !status.events);
    const auto revision = channel.revision;
    assert(!owner.detach("other") && owner.detach("front") && owner.attach("front"));
    channel.play = true;
    assert(owner.tick(5) && channel.revision > revision && channel.session != first);
    assert(!owner.eventCurrent(observed));
    assert(!owner.requestStop(first) && driver.held == 2);
    driver.releasable = false;
    assert(!owner.detach("front") && !owner.eventBound("front"));
    assert(!owner.requestStop(channel.session) && !owner.attach("front") && !owner.beginSettingsWrite());
    assert(owner.tick(6) && !owner.detach("front") && !owner.canRemove("front"));
    assert(owner.snapshot(status) && status.active && !status.streaming);
    assert(!owner.canExitWorker() && !std::strcmp(status.reason, "CAMERA_CLEANUP_PENDING"));
    driver.releasable = true;
    assert(owner.tick(7) && !driver.held && owner.canExitWorker());
    assert(owner.snapshot(status) && !status.active && !std::strcmp(status.reason, "CAMERA_DETACH_RETRY"));
    assert(owner.tick(7) && !driver.held && !owner.attach("front") && owner.detach("front"));
    assert(owner.tick(8) && !service.available(channel.revision));
    assert(owner.snapshot(status) && !status.active && !status.session);
    assert(owner.beginSettingsWrite());
    assert(!owner.beginSettingsWrite() && !owner.tick(9) && !owner.canRemove("front"));
    owner.finishSettingsWrite(false);
    assert(owner.tick(10) && owner.canRemove("front"));
    assert(owner.beginSettingsWrite());
    owner.finishSettingsWrite(true);
    assert(owner.attach("front") && owner.tick(11) && !owner.canRemove("front"));
    assert(owner.snapshot(status) && !std::strcmp(status.reason, "CAMERA_RESTART_REQUIRED"));
}
