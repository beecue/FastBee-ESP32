#include <cassert>
#include "camera/boards/JcGbMedia.h"
#include "camera/ChannelSettings.h"
#include "camera/gb/Endpoint.h"
#include "camera/NetworkLease.h"

using namespace FastBee::Camera;
namespace FastBee::Camera::JcStill {
bool running = false, permit = false, blocked = false;
int starts = 0;
bool gbAllowed() { return permit; }
bool gbFaulted() { return false; }
bool gbStart(uint32_t) {
    if (running) return false;
    ++starts;
    return running = permit = true;
}
bool gbStop() {
    if (blocked) return false;
    permit = running = false;
    return true;
}
GbResult gbPoll(uint32_t, uint64_t, const uint8_t*& v, size_t& n) {
    static const uint8_t key[] = {0,0,1,0x67,1,0,0,1,0x68,1,0,0,1,0x65,1};
    v = key;
    n = sizeof(key);
    return GbResult::Frame;
}
}  // namespace FastBee::Camera::JcStill

struct LocalSocket {
    bool open(const char*, uint16_t, const char*, uint16_t) { return true; }
    bool write(const void*, size_t) { return true; }
    void stop() {}
};

static void reconnect(JcGbMedia& media, NetworkLease& network) {
    ChannelConfig c;
    c.video = true;
    std::strcpy(c.peripheralId, "jc-camera");
    std::strcpy(c.name, "JC7");
    std::strcpy(c.device, "99000000001320000001");
    std::strcpy(c.channel, "99000000001320000002");
    std::strcpy(c.server, "99000000002000000001");
    std::strcpy(c.domain, "9900000000");
    std::strcpy(c.realm, c.domain);
    std::strcpy(c.sipIp, "192.168.1.2");
    std::strcpy(c.mediaIp, c.sipIp);
    c.firstMediaPort = c.lastMediaPort = 36156;
    using Endpoint = Gb::Endpoint<JcGbMedia, LocalSocket>;
    for (const auto* mode : {"md5", "java"}) {
        std::strcpy(c.algorithm, mode);
        Endpoint::Profile p{};
        assert(!media.profile(c, network.read(c.sipIp, c.mediaIp, 509), p));
        assert(network.publish(network.ticket(), 0xc0a8010a, 0xffffff00, 510));
        const auto peer = network.read(c.sipIp, c.mediaIp, 511);
        assert(peer.authorized && peer.generation && peer.generation != 42);
        assert(media.profile(c, peer, p) && p.play.revision == 42);
        Endpoint endpoint(media, p);
        assert(endpoint.start(512, peer.generation, 60, 5, 7));
        network.revoke();
        endpoint.stop(513, false);
        assert(!endpoint.running());
    }
}

int main() {
    assert(ChannelConfig::trustedAddress("172.31.1.2"));
    assert(!ChannelConfig::trustedAddress("172.32.1.2"));
    assert(!ChannelConfig::trustedAddress("127.0.0.1"));
    assert(!ChannelConfig::trustedAddress("192.168.1.5:1000"));
    NetworkLease network;
    assert(network.publish(network.ticket(), 0xc0a8010a, 0xffffff00, 500));
    assert(!network.read("192.168.1.2", "192.168.1.10", 505).authorized);
    assert(network.read("192.168.1.2", "192.168.1.3", 505).authorized);
    network.revoke();
    assert(!network.read("192.168.1.2", "192.168.1.3", 506).authorized);

    JcGbMedia media(42);
    reconnect(media, network);
    uint32_t now = UINT32_MAX-9;
    auto clock = [&]() { return now; };
    auto sink = [](const uint8_t*, size_t size) { return size > 12; };
    assert(media.invite(41, 1, now) == Uplink::Result::Rejected);
    assert(media.invite(42, 1, now) == Uplink::Result::Accepted);
    media.cancel(1, now);
    assert(!JcStill::starts);
    assert(media.invite(42, 2, now) == Uplink::Result::Accepted);
    assert(media.answer(2, now));
    assert(!JcStill::starts);
    assert(media.ack(2, now, 42, 96, 1, 1));
    for (unsigned step = 0; step < 10000; ++step) {
        now += 200;
        media.tick(now);
        assert(media.pump(42, 2, 1 + step * 18000, clock, sink).media == PsRtp::Result::Sent);
    }
    assert(media.frames() == 10000 && media.first());
    media.stop(1, now);
    assert(media.owns(42, 2));
    JcStill::blocked = true;
    JcStill::permit = false;
    assert(!media.canTransmit());
    media.tick(now);
    assert(media.releasing() && !media.owns(42, 2));
    assert(media.invite(42, 3, now) != Uplink::Result::Accepted);
    JcStill::blocked = false;
    media.tick(++now);
    assert(!media.releasing() && !JcStill::running);
    assert(media.invite(42, 3, now) == Uplink::Result::Accepted);
    assert(media.answer(3, now) && media.ack(3, now, 42, 96, 1, 1));
    assert(JcStill::starts == 2 && !media.first() && media.canTransmit());
    now += 8000;
    assert(!media.pump(42, 3, 10, clock, sink).offeredToMux);
    assert(media.failed() && !JcStill::running);
}
