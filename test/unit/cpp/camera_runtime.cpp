#include <cassert>
#include <cstdint>

// The board-specific diagnostics harness compiles the trial lease.
// Insert a publication just before acquisition or between the two sections.
#if FASTBEE_HIWONDER_CAMERA_TRIAL
namespace LeaseClock {
static uint64_t us;
static void (*before)();
static void (*after)();
static void invoke(void (*&hook)()) {
    auto callback = hook;
    hook = nullptr;
    if (callback) callback();
}
}
struct portMUX_TYPE { bool locked = false; };
#define portMUX_INITIALIZER_UNLOCKED {}
static void portENTER_CRITICAL(portMUX_TYPE* mux) {
    LeaseClock::invoke(LeaseClock::before);
    assert(!mux->locked);
    mux->locked = true;
}
static void portEXIT_CRITICAL(portMUX_TYPE* mux) {
    assert(mux->locked);
    mux->locked = false;
    LeaseClock::invoke(LeaseClock::after);
}
static uint64_t esp_timer_get_time() { return LeaseClock::us; }
#endif
#include "core/CameraRuntime.h"
#include "camera_fixture.h"

using namespace FastBee::Camera;

static constexpr uint32_t address = 0xc000020a;
static constexpr uint32_t mask = 0xffffff00;
static constexpr auto sip = "192.0.2.1";
static constexpr auto media = "192.0.2.20";

struct TimedLease : NetworkLease {
    ChannelNetwork read(const char* server, const char* receiver, uint64_t now) const {
#if FASTBEE_HIWONDER_CAMERA_TRIAL
        LeaseClock::us = now * 1000;
#endif
        return NetworkLease::read(server, receiver, now);
    }
};

static void checkLease() {
    TimedLease lease;
    assert(!lease.read(sip, media, 100).authorized);
    const auto old = lease.ticket();
    lease.revoke();
    assert(!lease.publish(old, address, mask, 100));
    assert(!lease.publish(lease.ticket(), address, 0xff00ff00, 100));
    assert(lease.publish(lease.ticket(), address, mask, 100));
    auto net = lease.read(sip, media, 101);
    assert(net.authorized && !std::strcmp(net.localIp, "192.0.2.10"));
    assert(!lease.publish(old, address + 1, mask, 101));
    assert(lease.read(sip, media, 101).generation == net.generation);
    assert(!lease.read(sip, media, 99).authorized);
    assert(!lease.read(sip, media, 1600).authorized);
    for (const char* bad : {"", "192.0.2.255", "192.0.2.0", "192.0.2.10", "169.254.1.1",
                            "127.0.0.1", "224.0.0.1", "0.0.0.0", "10.1.2.3."}) {
        assert(!lease.read(bad, media, 101).authorized);
        assert(!lease.read(sip, bad, 101).authorized);
    }
    assert(lease.publish(lease.ticket(), address, mask, 500));
    assert(lease.read(sip, media, 501).generation == net.generation);
    lease.revoke();
    assert(!lease.read(sip, media, 501).authorized);
    assert(lease.publish(lease.ticket(), address, mask, 600));
    auto generation = lease.read(sip, media, 600).generation;
    assert(generation > net.generation);
    assert(lease.publish(lease.ticket(), address + 1, mask, 601));
    assert(lease.read(sip, media, 601).generation > generation);
    assert(lease.publish(lease.ticket(), address + 1, mask, 4000));
    assert(lease.read(sip, media, 4000).generation > generation + 1);
    assert(!lease.publish(lease.ticket(), address, mask, 3999));
    assert(!lease.read(sip, media, 4001).authorized);
#if FASTBEE_HIWONDER_CAMERA_TRIAL
    static TimedLease overlap;
    const auto ticket = overlap.ticket();
    assert(overlap.publish(ticket, address, mask, 100));
    const auto first = overlap.read(sip, media, 100).generation;
    LeaseClock::before = [] {
        LeaseClock::us = 350000;
        assert(overlap.publish(overlap.ticket(), address, mask, 350));
    };
    assert(first && overlap.read(sip, media, 349).generation == first);
    LeaseClock::after = [] {
        LeaseClock::us = 600000;
        assert(overlap.publish(overlap.ticket(), address, mask, 600));
    };
    assert(overlap.read(sip, media, 599).generation == first && overlap.ticket() == ticket);
    // A configured unicast host can be routed. An address supplied by an
    // arbitrary INVITE must still match the configured media destination.
    assert(overlap.read("192.0.3.1", "192.0.3.20", 600).authorized);
    assert(overlap.read(sip, media, 2099).authorized);
    LeaseClock::after = [] { LeaseClock::us = 2100000; };
    assert(!overlap.read(sip, media, 2099).authorized);
    assert(overlap.publish(ticket, address, mask, 2300));
    LeaseClock::after = [] {
        assert(overlap.publish(overlap.ticket(), address + 1, mask, 2300));
    };
    assert(!overlap.read(sip, media, 2300).authorized);
    LeaseClock::after = [] { overlap.revoke(); };
    assert(!overlap.read(sip, media, 2300).authorized);
    assert(!overlap.publish(ticket, address, mask, 2300));
#endif
}

struct Socket {
    static inline unsigned opens = 0, closes = 0;
    bool live = false;
    bool open(const char*, uint16_t, const char*, uint16_t) {
        ++opens;
        return live = true;
    }
    void markVideo() const { assert(live); }
    void stop() { if (live) ++closes; live = false; }
    bool write(const void*, size_t) const { return live; }
    template<size_t N> std::string_view read(char (&)[N]) const { return {}; }
};

struct Crypto {
    bool random(unsigned char* out, size_t n) { std::memset(out, 1, n); return true; }
    bool hash(bool, std::string_view, unsigned char (&)[32]) { return false; }
};

struct Driver : CameraFixture::Driver {
    bool verified(uint64_t rev) const { return rev != 0; }
    FrameResult next(bool live, bool detect, uint64_t pts, AccessUnit& unit) {
        if (!live && detect) return FrameResult::Ready;
        return CameraFixture::Driver::next(live, detect, pts, unit);
    }
};

struct Port {
    NetworkLease lease;
    SlotOwner* owner = nullptr;
    ChannelSettings* loaded = nullptr;
    bool concurrent = false;
    uint64_t us = 0;
    unsigned launches = 0, turns = 0;
    bool allowed = false, spawn = false, entropy = true, ready = true;
    bool disableNow = false, detachNow = false;
    unsigned resets = 0;
    void (*worker)(void*) = nullptr;
    void* arg = nullptr;
    uint64_t micros() const {
#if FASTBEE_HIWONDER_CAMERA_TRIAL
        LeaseClock::us = us;
#endif
        return us;
    }
    bool entropyReady() const { return entropy; }
    bool supportsConcurrent() const { return concurrent; }
    NetworkLease& network() { return lease; }
    bool rulesAllowRemoval(const char*) const { return true; }
    bool tlsUsesPsram() const { return false; }
    bool workerAllowed(Resources) const { return allowed; }
    bool workerReady(Resources) const { return ready; }
    void resetPerson() { ++resets; }
    unsigned personChanges = 0, videoChanges = 0;
    unsigned hot = 0;
    void requestPersonReset() { ++personChanges; }
    bool updateVideo(bool) { ++videoChanges; return true; }
    Resources resources() const { return {90000, 60000, 16384, 3000000, 500000, 4096}; }
    Resources terminalFloor(bool) const { return resources(); }
    uint8_t person(uint64_t, ChannelStatus&) { return 0; }
    std::nullptr_t sink() { return nullptr; }
    bool load(ChannelSettings& cfg) {
        loaded = &cfg;
        cfg.revision = 17;
        cfg.password[0] = char(33 + cfg.revision);
        auto& c = cfg.config;
        std::strcpy(c.peripheralId, "front");
        std::strcpy(c.name, "Front");
        std::strcpy(c.device, "01234567890123456788");
        std::strcpy(c.channel, "01234567890123456789");
        std::strcpy(c.server, "12345678901234567890");
        std::strcpy(c.domain, "1234567890");
        std::strcpy(c.realm, c.domain);
        std::strcpy(c.sipIp, sip);
        std::strcpy(c.mediaIp, media);
        c.video = true;
        c.firstMediaPort = 30000;
        c.lastMediaPort = 30100;
        return true;
    }
    bool launch(void (*fn)(void*), void* p) {
        ++launches;
        if (!spawn) return false;
        worker = fn;
        arg = p;
        return true;
    }
    void yieldWorker() {
#if FASTBEE_HIWONDER_CAMERA_TRIAL && FASTBEE_ENABLE_CAMERA_PERSON && defined(ESP_PLATFORM)
        if (hot < 3) {
            concurrent = true;
            ChannelStatus status;
            assert(Socket::opens == 1 && !Socket::closes && owner->snapshot(status));
            assert(status.active && status.detecting == (hot == 1));
            assert(owner->appliedRevision() == 17 + hot && personChanges == hot && !videoChanges);
            if (hot++ < 2) {
                auto next = std::make_unique<ChannelSettings>(*loaded);
                ++next->revision;
                std::strcpy(next->config.peripheralId, "other");
                assert(!owner->canStage(*loaded, *next));
                std::strcpy(next->config.peripheralId, "front");
                next->config.person = !loaded->config.person;
                assert(owner->canStage(*loaded, *next));
                owner->stageVerified(std::move(next));
                assert(!owner->canStage(*loaded, *loaded) && !owner->beginSettingsWrite());
                assert(owner->appliedRevision() == loaded->revision);
                us += 100000;
                return;
            }
            concurrent = false;
        }
#endif
        if (disableNow || detachNow) {
            disableNow = false;
            if (detachNow) {
                detachNow = false;
                assert(!owner->detach("front") && !owner->eventBound("front"));
            } else {
                owner->holdForDisable(true);
                assert(!owner->disableComplete());
            }
            return;
        }
        assert(++turns <= 5);
        us += 20000;
        if (turns == 1) {
            ChannelStatus status;
            assert(Socket::opens == 1 && !owner->beginSettingsWrite());
            assert(owner->snapshot(status) && status.active && status.networkGeneration && !status.networkStale);
            assert(FastBee::FeatureInstanceRegistry::instance().observe("camera").state ==
                   FastBee::FeatureInstanceState::Running);
            lease.revoke();
            assert(owner->snapshot(status) && status.networkStale && !status.streaming && !status.session);
        } else if (turns == 2) {
            assert(Socket::closes == 1);
            assert(lease.publish(lease.ticket(), address, mask, us / 1000));
        } else if (turns == 3) {
            assert(Socket::opens == 2);
            owner->supervise(false, true);
            // Re-enabling between worker ticks cannot cancel a pending stop.
            owner->supervise(true, true);
            assert(!owner->disableComplete());
        } else us += 2000000;
    }
};

int main() {
    checkLease();
    CameraReadback view;
    ChannelStatus sample;
    uint32_t age = 0;
    assert(!view.read(sample, 10, age));
    sample.active = sample.detecting = true;
    sample.presence = -1;
    view.publish(sample, 1000);
    assert(!view.read(sample, 999, age));
    assert(view.read(sample, 1499, age) && age == 499 && sample.detecting && sample.presence == -1);
    assert(!view.read(sample, 1500, age));
    sample.active = false;
    view.publish(sample, 1500);
    assert(!view.read(sample, 1501, age));
    static Driver driver;
    static Port port;
    static Crypto crypto;
    static CameraRuntime<Driver, Port, Crypto, Socket> runtime(driver, port, crypto);
    auto& owner = runtime.owner();
    port.owner = &owner;
    owner.boot();
    owner.supervise(true, false);
    assert(!port.launches && !owner.canRemove("front") && owner.canRemove("other"));
    assert(owner.attach("front"));
    assert(!owner.supportsConcurrent());
    port.loaded->config.person = true;
    port.allowed = true;
    owner.supervise(true, false);
    ChannelStatus restricted;
    assert(!port.launches && owner.snapshot(restricted) && !restricted.active);
    assert(!std::strcmp(restricted.reason, "CAMERA_CONCURRENCY_UNAVAILABLE"));
    assert(port.loaded->config.person && port.loaded->config.video);
    port.concurrent = true;
    assert(owner.supportsConcurrent() == bool(FASTBEE_ENABLE_CAMERA_PERSON));
    port.concurrent = port.loaded->config.person = port.allowed = false;
    owner.supervise(false, false);
    assert(!port.launches);
    owner.supervise(true, true);
    ChannelStatus status;
    assert(owner.snapshot(status) && !std::strcmp(status.reason, "CAMERA_WORKER_BUDGET"));
    port.allowed = true;
    owner.supervise(true, true);
    assert(!port.launches);
    port.us = 30000000;
    owner.supervise(true, true);
    assert(port.launches == 1 && !port.worker);
    port.spawn = true;
    port.us += 30000000;
    assert(port.lease.publish(port.lease.ticket(), address, mask, port.us / 1000));
    owner.supervise(true, true);
    owner.supervise(true, true);
    assert(port.launches == 2);
    port.worker(port.arg);
    assert(Socket::opens == 2 && Socket::closes == 2);
#if FASTBEE_HIWONDER_CAMERA_TRIAL && FASTBEE_ENABLE_CAMERA_PERSON && defined(ESP_PLATFORM)
    // The two live edits above arm and disarm detection without video.
    assert(driver.trace == "CDdc");
#else
    assert(driver.trace.empty());
#endif
    assert(owner.snapshot(status) && !status.active && !status.streaming);
#if FASTBEE_HIWONDER_CAMERA_TRIAL
    assert(status.workerStarts == 1 && status.maxSupervisorMs == 30000);
    assert(status.cameraStackFree == 4096 && status.cameraDmaBlock == 16384);
#endif
    // Supervisor disappears. The worker must also drain on stale state.
#if FASTBEE_ENABLE_CAMERA_PERSON
    const auto previousResets = port.resets;
#endif
    owner.supervise(true, false);
    port.worker(port.arg);
    assert(Socket::opens == 3 && Socket::closes == 3);
#if FASTBEE_ENABLE_CAMERA_PERSON
    assert(port.resets == previousResets);
#endif
    // A worker may lose its reserve between preflight and stack allocation.
    port.ready = false;
    owner.supervise(true, true);
    assert(port.launches == 4);
    port.worker(port.arg);
    assert(owner.disableComplete() && owner.snapshot(status) && !std::strcmp(status.reason, "CAMERA_WORKER_BUDGET"));
    port.ready = true;
    owner.supervise(true, true);
    assert(port.launches == 4);
    port.us += 30000000;
    assert(port.lease.publish(port.lease.ticket(), address, mask, port.us / 1000));
    for (unsigned i = 0; i < 100; ++i) {
        port.disableNow = true;
        owner.supervise(true, true);
        owner.supervise(true, true);
        assert(port.launches == 5 + i && !owner.disableComplete());
        port.worker(port.arg);
        assert(owner.disableComplete() && Socket::opens == 4 + i && Socket::opens == Socket::closes);
        assert(owner.snapshot(status) && !status.active && !std::strcmp(status.reason, "CAMERA_DISABLE_NOT_SAVED"));
        // Storage rollback, a still-enabled supervisor and an unrelated save
        // cannot restart the camera. Only a committed explicit enable can.
        owner.supervise(true, true);
        assert(port.launches == 5 + i);
        owner.featureSaved(false);
        owner.supervise(true, true);
        assert(port.launches == 5 + i);
        owner.featureSaved(true);
    }
    port.detachNow = true;
    owner.supervise(true, true);
    port.worker(port.arg);
    assert(owner.disableComplete() && !owner.eventBound("front"));
    assert(owner.snapshot(status) && !status.active && !std::strcmp(status.reason, "CAMERA_DETACH_RETRY"));
    assert(owner.detach("front") && owner.attach("front"));
    owner.supervise(true, false);
    assert(!owner.shutdown());
    port.worker(port.arg);
    assert(owner.shutdown());
    assert(!owner.beginSettingsWrite());
    owner.featureSaved(true);
    owner.supervise(true, false);
    assert(port.launches == 106 && Socket::opens == Socket::closes && !owner.releaseStuck());
#if FASTBEE_ENABLE_CAMERA_PERSON
    assert(port.resets >= 100);
#endif

    ChannelSettings cfg;
    assert(port.load(cfg));
    CameraContext<Port> ctx(port, cfg);
    port.us = uint64_t(UINT32_MAX) * 1000;
    ctx.refresh(true, false);
    uint64_t pts = 0;
    assert(ctx.frameDue(pts) && pts == uint64_t(UINT32_MAX) * 90);
    port.us += 66666;
    assert(!ctx.frameDue(pts) && ctx.shouldEnable("camera"));
#if FASTBEE_HIWONDER_CAMERA_TRIAL
    port.us += 33333;
    assert(!ctx.frameDue(pts));
#endif
    ++port.us;
    assert(ctx.frameDue(pts));
    port.us += 1500000;
    assert(!ctx.shouldEnable("camera"));
    assert(port.lease.publish(port.lease.ticket(), address, mask, port.us / 1000));
    ctx.refresh(true, false);
    port.entropy = false;
    assert(!ctx.snapshot().authorized);
}
