#include "camera/PsRtp.h"
#include "camera/Uplink.h"
#include <cassert>
#include <fstream>
#include <vector>

using namespace FastBee::Camera;
using R = PsRtp::Result;

int main(int argc, char** argv) {
    PsRtp mux;
    constexpr uint8_t delta[] = {0,0,1,0x41,0x80};
    constexpr uint8_t key[] = {0,0,1,0x67,1,0,0,1,0x68,1,0,0,1,0x65,0x80};
    auto ok = [](const uint8_t*, size_t) { return true; };
    assert(!mux.start(0, 96, 0, 0) && !mux.start(1, 95, 0, 0));
    assert(mux.start(1, 96, 0, 0) && !mux.start(2, 96, 0, 0));
    assert(mux.send(delta, sizeof(delta), 1, ok) == R::NeedKeyframe);
    assert(mux.send(key, sizeof(key), 2, ok) == R::Sent);
    assert(mux.send(delta, sizeof(delta), 3, ok) == R::Sent);
    assert(mux.send(delta, sizeof(delta), 3, ok) == R::Invalid);
    assert(mux.send(key, PsRtp::MaxAccessUnit + 1, 4, ok) == R::Invalid);
    auto noWrite = [](const uint8_t*, size_t) { assert(false); return false; };
    assert(mux.send(key, sizeof(key) - 1, 4, noWrite) == R::Invalid);
    constexpr uint8_t emptySps[] = {0,0,1,0x67,0,0,1,0x68,1,0,0,1,0x65,0x80};
    assert(mux.send(emptySps, sizeof(emptySps), 4, noWrite) == R::Invalid);
    std::vector<uint8_t> mixed(key, key + sizeof(key));
    mixed.insert(mixed.end(), delta, delta + sizeof(delta));
    assert(mux.send(mixed.data(), mixed.size(), 4, noWrite) == R::Invalid);
    assert(mux.send(delta, sizeof(delta), 4, noWrite) == R::NeedKeyframe);
    std::vector<uint8_t> large(key, key + sizeof(key));
    large.resize(PsRtp::MaxAccessUnit, 0x55);
    unsigned packets = 0;
    auto blocked = [&](const uint8_t*, size_t) { return ++packets < 2; };
    assert(mux.send(large.data(), large.size(), 5, blocked) == R::Interrupted && packets == 2);
    assert(mux.send(delta, sizeof(delta), 6, ok) == R::NeedKeyframe);
    auto cancelled = [&](const uint8_t*, size_t) { mux.stop(); return true; };
    assert(mux.send(key, sizeof(key), 7, cancelled) == R::Interrupted);
    assert(mux.send(key, sizeof(key), 8, ok) == R::Invalid);

    // Reassemble a multi-PES access unit independently of FFmpeg availability.
    assert(mux.start(1, 96, 0, 0));
    std::vector<uint8_t> ps;
    auto collect = [&](const uint8_t* data, size_t n) {
        assert(n > 12 && n <= 1212);
        ps.insert(ps.end(), data + 12, data + n);
        return true;
    };
    assert(mux.send(large.data(), large.size(), 9, collect) == R::Sent);
    size_t offset = 49, copied = 0;
    while (offset < ps.size()) {
        assert(offset + 9 <= ps.size() && ps[offset + 3] == 0xe0);
        const size_t end = offset + 6 + 256 * ps[offset + 4] + ps[offset + 5];
        offset += 9 + ps[offset + 8];
        assert(end > offset && end <= ps.size() && copied + end - offset <= large.size());
        assert(!std::memcmp(ps.data() + offset, large.data() + copied, end - offset));
        copied += end - offset;
        offset = end;
    }
    assert(copied == large.size());
    mux.stop();

    // Wrap both RTP sequence and timestamp and the 33-bit PES clock.
    assert(mux.start(1, 127, UINT16_MAX, UINT32_MAX));
    unsigned index = 0;
    auto wrap = [&](const uint8_t* data, size_t n) {
        assert(n > 26 && data[0] == 0x80 && data[1] == 0xff);
        assert(data[2] == (index ? 0 : 255) && data[3] == data[2]);
        for (int i = 4; i < 8; ++i) assert(data[i] == (index ? 0 : 255));
        const auto* pts = data + 12 + (index ? 14 : 49) + 9;
        assert(pts + 5 <= data + n);
        const uint8_t before[] = {0x2f, 0xff, 0xff, 0xff, 0xff};
        const uint8_t after[] = {0x21, 0, 1, 0, 1};
        assert(!std::memcmp(pts, index ? after : before, 5));
        ++index;
        return true;
    };
    assert(mux.send(key, sizeof(key), 0x1ffffffffULL, wrap) == R::Sent);
    assert(mux.send(delta, sizeof(delta), 0x200000000ULL, wrap) == R::Sent && index == 2);
    mux.stop();

    assert(mux.start(1, 96, 0, 0));
    // Keep AUD and SEI compatibility with the independent encoder fixture.
    std::vector<uint8_t> annotated = {0,0,0,1,9,0xf0,0,0,1,6,0x80};
    annotated.insert(annotated.end(), key, key + sizeof(key));
    assert(mux.send(annotated.data(), annotated.size(), 1, ok) == R::Sent);
    // A malformed final NAL must prevent even the first RTP datagram.
    std::vector<uint8_t> invalid(key, key + sizeof(key));
    invalid.resize(PsRtp::PacketBytes * 2, 0x55);
    invalid.insert(invalid.end(), {0,0,1,0x7f,0x80});
    for (unsigned type = 0; type <= 31; ++type) {
        if (type == 1 || (type >= 5 && type <= 12)) continue;
        for (unsigned priority : {0U, 0x60U}) {
            invalid[invalid.size() - 2] = static_cast<uint8_t>(priority | type);
            assert(mux.send(invalid.data(), invalid.size(), 2, noWrite) == R::Invalid);
        }
    }
    for (uint8_t header : {0x66, 0x69, 0x6a, 0x6b, 0x6c, 0xe5}) {
        invalid[invalid.size() - 2] = header;
        assert(mux.send(invalid.data(), invalid.size(), 2, noWrite) == R::Invalid);
    }
    for (unsigned offset : {3U, 8U, 13U}) {
        std::vector<uint8_t> missingReference(key, key + sizeof(key));
        missingReference[offset] &= 31;
        assert(mux.send(missingReference.data(), missingReference.size(), 2, noWrite) == R::Invalid);
    }
    assert(mux.send(delta, sizeof(delta), 3, noWrite) == R::NeedKeyframe);
    assert(mux.send(key, sizeof(key), 4, ok) == R::Sent);
    mux.stop();

    // Distinguish a rejected fragment (the rest of this frame is aborted)
    // from gaps observed after every fragment was accepted by the sink.
    // Sequence values here are synthetic and do not identify a field packet.
    std::vector<uint8_t> burst(key, key + sizeof(key));
    burst.resize(6000, 0x55);
    assert(mux.start(1, 98, 204, 90000));
    unsigned offered = 0;
    auto rejectSecond = [&](const uint8_t* p, size_t n) {
        assert(n == PsRtp::PacketBytes && !(p[1] & 128));
        assert(256u * p[2] + p[3] == 204 + offered);
        return ++offered != 2;
    };
    assert(mux.send(burst.data(), burst.size(), 1, rejectSecond) == R::Interrupted && offered == 2);
    assert(mux.send(delta, sizeof(delta), 2, noWrite) == R::NeedKeyframe);
    assert(mux.send(key, sizeof(key), 3, ok) == R::Sent);
    mux.stop();
    assert(mux.start(1, 98, 204, 90000));
    std::vector<unsigned> observed;
    offered = 0;
    auto accepted = [&](const uint8_t* p, size_t n) {
        assert(n > 12 && n <= PsRtp::PacketBytes);
        const unsigned seq = 256u * p[2] + p[3];
        assert(seq == 204 + offered && bool(p[1] & 128) == (seq == 209));
        assert(p[4] == 0 && p[5] == 1 && p[6] == 0x5f && p[7] == 0x90);
        ++offered;
        if (seq != 205 && seq != 207) observed.push_back(seq);
        return true;
    };
    assert(mux.send(burst.data(), burst.size(), 1, accepted) == R::Sent && offered == 6);
    assert(observed == std::vector<unsigned>({204, 206, 208, 209}));
    mux.stop();

    Uplink link;
    const uint32_t start = UINT32_MAX - 1000;
    assert(link.invite(1, start, true) == Uplink::Result::Accepted);
    assert(!link.cancel(1, start + 5000) && link.released(1));
    if (argc == 1) return 0;
    assert(argc == 3);
    std::ifstream input(argv[1], std::ios::binary);
    std::ofstream output(argv[2], std::ios::binary);
    assert(input && output);
    assert(mux.start(0x12345678, 98, 65534, 0xfffffff0));
    uint32_t length;
    uint64_t pts = 0;
    while (input.read(reinterpret_cast<char*>(&length), sizeof(length))) {
        assert(length && length <= large.size());
        assert(input.read(reinterpret_cast<char*>(large.data()), length));
        auto write = [&](const uint8_t* data, size_t n) {
            const uint16_t bytes = n;
            output.write(reinterpret_cast<const char*>(&bytes), 2);
            output.write(reinterpret_cast<const char*>(data), n);
            return output.good();
        };
        assert(mux.send(large.data(), length, pts, write) == R::Sent);
        pts += 6000;
    }
    assert(input.eof() && pts);
}
