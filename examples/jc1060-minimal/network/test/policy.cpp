#include "policy.h"
#include <cassert>
#include <cstdio>
#include <string>

using namespace Jc::Net;

int main() {
    assert(versionAllowed(2, 3, 2) && versionAllowed(2, 12, 3));
    assert(!versionAllowed(2, 3, 1) && !versionAllowed(3, 12, 3) && !versionAllowed(0, 0, 0));
    std::string sample(33, '!');
    assert(!apKey(sample.data(), 15) && apKey(sample.data(), 16) && apKey(sample.data(), 32));
    assert(!apKey(sample.data(), 33));
    sample[1] = '\n';
    assert(!apKey(sample.data(), 18));
    assert(apPeer(apIp, apIp + 1) && !apPeer(apIp, apIp) && !apPeer(apIp, apIp + 254));
    assert(!apPeer(apIp, 0x0a000002) && !apPeer(0x0a000002, apIp + 1));
    Route route{0xc0a82311, 0xffffff00};
    assert(route.broker(0xc0a82312));
    assert(!route.broker(route.ip) && !route.broker(0xc0a823ff) && !route.broker(0xc0a82300));
    assert(!route.broker(0xc0a82401) && !route.broker(0x7f000001) && !route.broker(0));
    assert((Route{0xac100101, 0xffffff00}.broker(0xac100102)));
    assert((Route{0x0a010101, 0xffffff00}.broker(0x0a010102)));
    assert(!(Route{0x0b010101, 0xffffff00}.broker(0x0b010102)));
    assert(!(Route{0xc0a80404, 0xffffff80}.valid()));
    assert(!(Route{0xc0a80004, 0xffff0000}.valid()));
    assert(!(Route{0x0a010101, 0xff00ff00}.valid()));
    assert(!Route{}.valid());

    Request req;
    uint8_t b[100];
    for (size_t n = 0; n <= 32; ++n) {
        for (size_t p = 0; p <= 64; ++p) {
            std::memset(b, 'x', sizeof(b));
            b[0] = 'J';
            b[1] = uint8_t(n);
            bool valid = n >= 1 && n <= 31 && p >= 8 && p <= 63;
            assert(decode(b, n + p + 2, true, req) == valid);
            if (valid) {
                assert(req.action == Action::Join && req.ssid[n] == 0 && req.password[p] == 0);
                req.clear();
                assert(!req.password[0] && !req.ssid[0]);
            } else {
                assert(req.action == Action::None && !req.password[0] && !req.ssid[0]);
            }
        }
    }
    b[1] = 2;
    b[2] = 0;
    assert(!decode(b, 12, false, req));
    b[2] = 'x';
    b[5] = '\r';
    assert(!decode(b, 12, true, req));
    b[0] = 'M'; b[1] = 192; b[2] = 168; b[3] = 35; b[4] = 18;
    assert(!decode(b, 5, false, req) && !decode(b, 6, true, req) && !decode(b, 4, true, req));
    assert(decode(b, 5, true, req) && req.address == 0xc0a82312);
    b[0] = 'D';
    assert(!decode(b, 1, false, req) && decode(b, 1, true, req) && req.action == Action::StopMqtt);
    b[0] = 'L';
    assert(decode(b, 1, false, req) && req.action == Action::Leave);
    b[0] = 'X';
    assert(decode(b, 1, true, req) && req.action == Action::End);
    assert(!decode(b, 0, true, req) && !decode(b, 2, true, req));

    Retry retry;
    int64_t now = 9'000'000'000LL;
    for (int i = 0; i < 3; ++i) {
        assert(retry.later(now));
        now += (2 << i) * second;
        assert(!retry.take(now - 1) && retry.take(now) && !retry.take(now));
    }
    assert(!retry.later(now) && !retry.take(now + 60 * second));

    Probe probe;
    probe.subscribeId = 42;
    assert(!probe.suback(41, 1) && !probe.suback(42, 128) && !probe.suback(42, 0));
    assert(probe.suback(42, 1));
    probe.sent(63);
    probe.puback(62);
    assert(!probe.ack);
    probe.puback(63);
    assert(probe.ack && !probe.success());
    auto receive = [&](bool retain, int qos, int offset, int total, const char* t, const char* body) {
        probe.receive(retain, qos, offset, total, t, 3, body, 4, "one", "body");
    };
    receive(true, 1, 0, 4, "one", "body");
    receive(false, 0, 0, 4, "one", "body");
    receive(false, 1, 1, 4, "one", "body");
    receive(false, 1, 0, 8, "one", "body");
    receive(false, 1, 0, 4, "two", "body");
    receive(false, 1, 0, 4, "one", "prev");
    assert(!probe.success());
    receive(false, 1, 0, 4, "one", "body");
    assert(probe.success());
    probe.sent(64);
    assert(!probe.ack && !probe.echoed);
    receive(false, 1, 0, 4, "one", "body");
    assert(!probe.success());
    probe.puback(64);
    assert(probe.success());
    std::puts("PASS policy: versions, AP, subnets, 2145 length pairs, control, retry, SUBACK/PUBACK/echo");
}
