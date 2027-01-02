#include "protocols/ModbusReadOnlySlave.h"
#include "protocols/ModbusRoleGate.h"
#include "core/ModbusUartBinding.h"
#include <array>
#include <cassert>
#include <limits>

using namespace FastBee::RtuSlave;

static void checkRoleChange() {
    using State = RoleGate::State;
    RoleGate gate;
    assert(!gate.closed());
    assert(!gate.reserve(true, false) && !gate.reserve(false, true));
    assert(gate.reserve(false, false) && gate.state() == State::Saving);
    assert(!gate.reserve(false, false));
    gate.complete(true);
    assert(gate.state() == State::Saving);
    gate.publish(false, true);
    assert(!gate.closed()); // Failed file save preserves the existing runtime.
    assert(gate.reserve(false, false));
    gate.publish(true, true);
    assert(gate.state() == State::Restart && !gate.reserve(false, false));
    assert(gate.reserve(false, false, true));
    gate.publish(false, false);
    assert(gate.state() == State::Restart && gate.closed());
    gate.complete(false);
    assert(gate.state() == State::Blocked && gate.closed());
    assert(gate.reserve(false, false));
    gate.publish(false, false);
    assert(gate.state() == State::Blocked); // Failed correction cannot expose old controls.
    assert(gate.reserve(false, false));
    gate.publish(true, false);
    assert(gate.state() == State::Stop && gate.closed());
    gate.complete(true);
    assert(!gate.closed() && gate.reserve(false, false));
    gate.publish(true, true);
    assert(gate.reserve(false, false, true));
    gate.publish(true, false);
    assert(gate.state() == State::Stop && gate.closed());
    gate.complete(true);
    assert(!gate.closed());
}

static void checkBindings() {
    using FastBee::ModbusUartBinding;
    int first = 1, second = 2;
    ModbusUartBinding handler, contender;
    assert(!handler.claim(nullptr));
    {
        ModbusUartBinding snapshot;
        assert(snapshot.claim(&first) && ModbusUartBinding::matches(&first));
        assert(!ModbusUartBinding::matches(&second));
        assert(!contender.claim(&first) && !contender.claim(&second));
        assert(snapshot.transferTo(handler) && !snapshot.owns());
    }
    assert(handler.owns() && !contender.claim(&second));
    handler.release();
    assert(!ModbusUartBinding::active());
    {
        ModbusUartBinding rejected;
        assert(rejected.claim(&second)); // Failed begin unwinds its guard.
    }
    assert(contender.claim(&second));
    handler.release(); // No stale release of the later owner.
    assert(contender.owns());
}

static void checkTransport() {
    Reply reply{};
    for (const int written : {-1, 0, 5, 15}) {
        for (const bool ok : {false, true}) {
            unsigned submissions = 0, drains = 0;
            const auto submit = [&](const uint8_t* data, size_t len) {
                ++submissions;
                assert(data == reply.bytes && len == 15);
                return written;
            };
            const auto drain = [&]() { ++drains; return ok; };
            reply.length = 0;
            assert(!transmitOnce(reply, submit, drain) && !submissions);
            reply.length = 15;
            assert(transmitOnce(reply, submit, drain) == (written == 15 && ok));
            assert(submissions == 1 && drains == (written > 0 ? 1u : 0u));
        }
    }
}

int main() {
    checkRoleChange();
    checkBindings();
    checkTransport();
    // Reference request: address 1, FC03, first register, one word.
    const uint8_t known[] = {1, 3, 0, 0, 0, 1, 0x84, 0x0a};
    assert(crc16(known, 6) == 0x0a84 && !crc16(known, 8));
    Reply out;
    unsigned reads = 0;
    Sample sample{Quality::Good, 0x12345, -12.5f};
    const auto read = [&]() { ++reads; return sample; };
    const auto query = [&](uint8_t fn, uint16_t start, uint16_t quantity, uint8_t station = 1) {
        uint8_t request[] = {station, fn, uint8_t(start >> 8), uint8_t(start),
                             uint8_t(quantity >> 8), uint8_t(quantity), 0, 0};
        const uint16_t crc = crc16(request, 6);
        request[6] = uint8_t(crc);
        request[7] = uint8_t(crc >> 8);
        const auto result = respond(request, 8, 1, read, out);
        if (station == 1 && fn < 0x80) {
            assert(result == Result::ReplyReady && out.length >= 5 && out.length <= 15);
            assert(!crc16(out.bytes, out.length) && out.bytes[0] == station);
        } else assert(result == Result::Silent && !out.length);
    };
    for (auto fn : {1, 2, 3, 4, 5, 6, 15, 16, 22, 23, 43, 0x83}) {
        query(fn, 0, 1, 0);
        query(fn, 0, 1, 2);
        if (fn > 4 && fn < 128) {
            query(fn, 0, 1);
            assert(out.length == 5 && out.bytes[1] == (0x80 | fn) && out.bytes[2] == 1);
        }
    }
    for (auto fn : {1, 2, 3, 4}) {
        query(fn, 0, 0);
        assert(out.length == 5 && out.bytes[2] == 3);
        query(fn, 0, fn <= 2 ? 2001 : 126);
        assert(out.bytes[2] == 3);
        query(fn, 0xffff, 2);
        assert(out.bytes[2] == 2);
        query(fn, fn <= 2 ? 4 : 5, 1);
        assert(out.bytes[2] == 2);
    }
    std::array<uint8_t, 257> malformed = {};
    malformed[0] = 1;
    malformed[1] = 3;
    assert(respond(nullptr, 0, 1, read, out) == Result::Malformed && !out.length);
    assert(respond(malformed.data(), 8, 1, read, out) == Result::Malformed && !out.length);
    assert(respond(malformed.data(), 257, 1, read, out) == Result::Malformed && !out.length);
    for (size_t size : {4, 5, 6, 7, 9, 255, 256}) {
        auto data = malformed;
        const uint16_t crc = crc16(data.data(), size - 2);
        data[size - 2] = uint8_t(crc);
        data[size - 1] = uint8_t(crc >> 8);
        assert(respond(data.data(), size, 1, read, out) == Result::ReplyReady);
        assert(out.length == 5 && out.bytes[1] == 0x83 && out.bytes[2] == 3);
    }
    assert(!reads);
    for (auto fn : {3, 4}) {
        query(fn, 0, 5);
        const uint8_t words[] = {0, 1, 0, 1, 0x23, 0x45, 0xc1, 0x48, 0, 0};
        assert(out.length == 15 && out.bytes[1] == fn && out.bytes[2] == 10);
        assert(std::memcmp(out.bytes + 3, words, 10) == 0);
    }
    assert(reads == 2);
    for (auto q : {Quality::Unknown, Quality::Good, Quality::Stale, Quality::Offline, Quality::Fault}) {
        sample.quality = q;
        for (auto fn : {1, 2}) {
            query(fn, 0, 4);
            assert(out.length == 6 && out.bytes[3] == (q == Quality::Unknown ? 0 : 1 << (int(q) - 1)));
            query(fn, 2, 1);
            assert(out.bytes[3] == (q == Quality::Offline ? 1 : 0));
        }
        query(3, 0, 3);
        assert(out.length == 11 && out.bytes[4] == int(q));
        query(4, 2, 2);
        if (q == Quality::Good) assert(out.length == 9);
        else assert(out.length == 5 && out.bytes[2] == 4);
    }
    sample = {Quality::Good, 8, std::numeric_limits<float>::quiet_NaN()};
    query(4, 3, 2);
    assert(out.length == 5 && out.bytes[2] == 4);
    sample = {Quality::Good, UINT32_MAX, 0};
    query(4, 3, 2);
    assert(out.length == 5 && out.bytes[2] == 4);
    sample = {Quality::Good, 0, 0};
    query(4, 3, 2);
    assert(out.length == 9 && out.bytes[3] == 0 && out.bytes[6] == 0);

    Receiver rx;
    for (auto b : known) rx.push(b, UINT32_MAX - 200);
    assert(!rx.complete(1000, 115200) && rx.complete(1600, 115200));
    assert(!rx.complete(3300, 9600) && rx.complete(3450, 9600));
    for (unsigned i = 8; i < 256; ++i) rx.push(0, 100);
    assert(rx.length == 256 && !rx.invalid);
    rx.push(0, 101);
    assert(rx.invalid && rx.length == 256);
    rx.reset();
    assert(!rx.invalid && !rx.complete(10000, 9600));
    for (auto b : known) rx.push(b, 0);
    assert(respond(rx.bytes, rx.length, 1, read, out) == Result::ReplyReady && out.length == 7);
    assert(validSource("dht1_temperature", 16) && !validSource("", 0));
    assert(!validSource("a\0b", 3) && !validSource("../", 3));
    return 0;
}
