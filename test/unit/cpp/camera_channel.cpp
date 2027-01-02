#include "core/CameraChannel.h"
#include "camera_fixture.h"
#include <cassert>
#include <cstring>

using namespace FastBee::Camera;

struct Network {
    ChannelNetwork value{1, "192.0.2.10", true};
    uint32_t free = 90000;
    bool references = false, valid = true, post = true;
    ChannelNetwork snapshot() const { return value; }
    bool current(uint32_t rev) const { return valid && rev == 3; }
    bool canRemove(const char*) const { return !references; }
    bool admit(size_t bytes, bool allocated) const { return bytes && (!allocated || post); }
    Resources resources() const { return {free, 60000, 16384, 3000000, 500000, 4096}; }
    uint32_t clock() const { return 0; }
    bool frameDue(uint64_t&) const { return false; }
    uint8_t person(uint64_t, ChannelStatus& out) {
        out.count = 2;
        out.remaining = 60;
        return 1;
    }
};

struct Socket {
    static inline unsigned opens = 0, closes = 0, writes = 0;
    static inline bool ready = true;
    static inline Network* revokeOnRead = nullptr;
    bool live = false;
    bool open(const char*, uint16_t, const char*, uint16_t) {
        ++opens;
        live = ready;
        return ready;
    }
    void stop() { if (live) ++closes; live = false; }
    bool write(const void* data, size_t bytes) {
        assert(live && std::string_view(static_cast<const char*>(data), bytes).substr(0, 9) == "REGISTER ");
        ++writes;
        return true;
    }
    template<size_t N> std::string_view read(char (&)[N]) const {
        if (revokeOnRead) revokeOnRead->value.authorized = false;
        return {};
    }
};

struct Crypto {
    bool valid = true;
    bool random(unsigned char* bytes, size_t length) {
        std::memset(bytes, valid ? 42 : 0, length);
        return valid;
    }
    bool hash(bool, std::string_view, unsigned char (&)[32]) { return false; }
};

struct Sensor : CameraFixture::Driver {
    bool fail = false;
    bool start(Stage stage) { return !fail && Driver::start(stage); }
};

int main() {
    using Service = CameraService<Sensor, CameraFixture::Features>;
    static Sensor driver;
    static CameraFixture::Features features;
    auto& service = Service::instance(driver, features);
    assert(service.observe() && service.bind(42));
    Network network;
    Crypto crypto;
    ChannelSettings settings;
    auto& cfg = settings.config;
    settings.revision = 3;
    settings.password[0] = char(33 + settings.revision);
    std::strcpy(cfg.peripheralId, "front");
    std::strcpy(cfg.name, "Front");
    std::strcpy(cfg.device, "01234567890123456788");
    std::strcpy(cfg.channel, "01234567890123456789");
    std::strcpy(cfg.server, "12345678901234567890");
    std::strcpy(cfg.domain, "1234567890");
    std::strcpy(cfg.realm, cfg.domain);
    std::strcpy(cfg.sipIp, "192.0.2.1");
    std::strcpy(cfg.mediaIp, "192.0.2.5");
    cfg.firstMediaPort = 30000;
    cfg.lastMediaPort = 30100;
    cfg.video = true;
    using Channel = CameraChannel<Service, Network, Crypto, Socket>;
    {
        Channel channel(service, network, crypto, settings);
        auto poll = [&](uint32_t now) { return channel.poll("front", 42, now); };
        assert(!channel.canRemove("front") && channel.canRemove("back"));
        network.references = true;
        assert(!channel.canRemove("back"));
        assert(!channel.poll("back", 42, 1).active);
        network.value.authorized = false;
        assert(!poll(2).active && !Socket::opens);
        network.value.authorized = true;
        network.free = 1;
        assert(!poll(3).active && !Socket::opens);
        network.free = 90000;
        network.post = false;
        assert(!poll(1003).active && !Socket::opens);
        network.post = true;
        crypto.valid = false;
        assert(!poll(3003).active && !Socket::opens);
        crypto.valid = true;
        const auto status = poll(7003);
        assert(status.active && !status.registered && !status.streaming && !status.catalogSent);
        assert(!status.firstFrameSent && !status.session && Socket::writes == 1);
        network.value.generation = 2;
        assert(poll(7004).active && Socket::opens == 2 && Socket::closes == 1);
        network.value.generation = 1;
        assert(!poll(7005).active && Socket::closes == 2);
        network.value.generation = 2;
        std::strcpy(network.value.localIp, "192.0.2.11");
        assert(!poll(7006).active && Socket::opens == 2);
        network.value.generation = 3;
        assert(poll(7007).active);
        network.valid = false;
        assert(!poll(7008).active && Socket::closes == 3);
        network.valid = true;
        network.value.generation = 4;
        Socket::ready = false;
        const auto before = Socket::opens;
        uint32_t t = UINT32_MAX - 500;
        for (unsigned n = 0; n < 5; ++n) {
            assert(!poll(t).active && Socket::opens == before + n + 1);
            t += 1000U << n;
            assert(!poll(t - 1).active && Socket::opens == before + n + 1);
        }
        Socket::ready = true;
        assert(!poll(t).active && Socket::opens == before + 5);
        network.value.generation = 5;
        assert(poll(t).active);
        assert(!poll(t + 180000).active && !poll(t + 360000).active);
        network.value.generation = 6;
        Socket::revokeOnRead = &network;
        const auto closed = Socket::closes;
        const auto revoked = poll(t + 360001);
        assert(!revoked.active && !revoked.networkGeneration && Socket::closes == closed + 1);
        assert(!std::strcmp(revoked.reason, "CAMERA_NETWORK_CHANGED"));
        Socket::revokeOnRead = nullptr;
        network.value.authorized = true;
        network.value.generation = 7;
        assert(poll(t + 360002).networkGeneration == 7);
        channel.close(t + 360003);
    }
    assert(driver.trace.empty());
    {
        network.value = {};
        Channel health(service, network, crypto, settings);
        driver.fail = true;
        const auto session = service.nextSessionId();
        assert(service.invite(42, session, 10) == Uplink::Result::Accepted);
        assert(service.answer(session, 11) && !service.ack(session, 12, 12345, 96, 100, 0));
        assert(health.poll("front", 42, 13).events == (1U << unsigned(Event::InitFailed)));
        assert(!health.poll("front", 42, 14).events);
        driver.fail = false;
    }
#if FASTBEE_ENABLE_CAMERA_PERSON
    cfg.video = false;
    cfg.person = true;
    network.value = {};
    Channel events(service, network, crypto, settings);
    const auto observations = events.poll("front", 42, 20);
    assert(observations.detecting && observations.count == 2 && observations.remaining == 60);
    assert(observations.events == 1 && observations.eventRevision == 3);
    service.disable(21);
    assert(!service.detecting());
    events.endWorker();
    driver.fail = true;
    assert(!events.poll("front", 42, 22).detecting);
    driver.fail = false;
    const auto paused = events.poll("front", 42, 23);
    assert(!paused.detecting && !std::strcmp(paused.reason, "CAMERA_PERSON_UNAVAILABLE"));
    assert(events.poll("front", 42, 30022).detecting);
    service.disable(30023);
#endif
}
