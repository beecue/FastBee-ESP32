// Synthetic Annex B input only. Drive the production JC7 sender without a camera or sockets.
#include "camera/boards/JcGbMedia.h"
#include <cassert>
#include <fstream>
#include <vector>

using namespace FastBee::Camera;
namespace FastBee::Camera::JcStill {
static bool active;
static std::vector<uint8_t> frame;
bool gbStart(uint32_t) {
    assert(!active);
    return active = true;
}
bool gbAllowed() { return active; }
bool gbFaulted() { return false; }
bool gbStop() {
    active = false;
    return true;
}
GbResult gbPoll(uint32_t, uint64_t, const uint8_t*& data, size_t& size) {
    assert(active);
    data = frame.data();
    size = frame.size();
    return GbResult::Frame;
}
}  // namespace FastBee::Camera::JcStill

int main(int argc, char** argv) {
    assert(argc == 3);
    std::ifstream input(argv[1], std::ios::binary);
    std::ofstream packets(argv[2], std::ios::binary);
    assert(input && packets);
    JcGbMedia media(42);
    uint32_t now = UINT32_MAX - 99;
    auto clock = [&]() { return now; };
    auto silent = [](const uint8_t*, size_t) { assert(false); return false; };
    auto play = [&](uint64_t id) {
        assert(media.invite(42, id, now) == Uplink::Result::Accepted);
        assert(media.invite(42, id, now) == Uplink::Result::Duplicate);
        assert(media.answer(id, now) && !JcStill::active);
        assert(!media.pump(42, id, 0, clock, silent).offeredToMux);
        assert(media.ack(id, now, 42, 96, 65534, 0xfffffff0));
    };
    play(1);
    uint32_t length, sent = 0;
    while (input.read(reinterpret_cast<char*>(&length), sizeof(length))) {
        assert(length && length <= PsRtp::MaxAccessUnit);
        JcStill::frame.resize(length);
        assert(input.read(reinterpret_cast<char*>(JcStill::frame.data()), length));
        now += 200;
        media.tick(now);
        auto write = [&](const uint8_t* data, size_t n) {
            assert(n > 12 && n <= PsRtp::PacketBytes);
            const uint16_t bytes = n;
            packets.write(reinterpret_cast<const char*>(&bytes), sizeof(bytes));
            packets.write(reinterpret_cast<const char*>(data), n);
            return packets.good();
        };
        assert(media.pump(42, 1, uint64_t(sent) * 18000, clock, write).media == PsRtp::Result::Sent);
        ++sent;
    }
    packets.close();
    assert(input.eof() && packets && sent && media.frames() == sent && !media.dropped());
    media.stop(1, now);
    assert(!JcStill::active && !media.pump(42, 1, 0, clock, silent).offeredToMux);

    // A local rejection and a revoked live grant both stop a fragmented write.
    // Neither is equivalent to a packet lost after the sink returned success.
    JcStill::frame = {0,0,1,0x67,1,0,0,1,0x68,1,0,0,1,0x65,1};
    JcStill::frame.resize(4800, 0x55);
    for (unsigned id : {2U, 3U}) {
        play(id);
        unsigned writes = 0;
        auto interrupt = [&](const uint8_t*, size_t) {
            if (++writes == 2) {
                if (id == 2) return false;
                JcStill::active = false;
            }
            return true;
        };
        assert(media.pump(42, id, 0, clock, interrupt).media == PsRtp::Result::Interrupted);
        assert(writes == 2 && media.frames() == sent && media.dropped() == id - 1);
        if (id == 2) media.halt(now);
        media.tick(now);
        assert(!media.owns(42, id) && !JcStill::active);
        assert(!media.pump(42, id, 18000, clock, silent).offeredToMux);
    }
}
