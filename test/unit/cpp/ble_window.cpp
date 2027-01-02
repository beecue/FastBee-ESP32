#include "network/BleProvisionWindow.h"
#include "network/BleWifiPacket.h"
#include <cassert>
#include <cstring>
#include <initializer_list>
using Window = FastBee::BleProvisionWindow;
using State = Window::State;

int main() {
    const uint32_t tick = UINT32_MAX - 300;
    Window w;
    assert(!w.connect(1, tick));
    assert(w.open(tick) && !w.open(tick));
    w.state = State::Advertising;
    assert(!w.connect(Window::none, tick));
    assert(!w.connect(2, tick + Window::windowMs));
    assert(w.connect(7, tick + 1) && !w.connect(8, tick + 2));
    uint8_t bytes[Window::limit + 1];
    memset(bytes, 'x', sizeof(bytes));
    assert(!w.receive(7, false, bytes, 2, tick));
    assert(!w.receive(8, true, bytes, 2, tick));
    assert(!w.receive(7, true, bytes, sizeof(bytes), tick));
    assert(!w.receive(7, true, bytes, 2, tick + Window::windowMs));
    bytes[1] = 0;
    assert(!w.receive(7, true, bytes, 2, tick));
    bytes[1] = 'x';
    assert(w.receive(7, true, bytes, 2, tick));
    w.disconnect(8);
    assert(w.peer == 7);
    w.disconnect(7);
    char packet[Window::limit + 1];
    assert(!w.take(packet, tick) && w.state == State::Closing);
    assert(!w.open(tick));
    w.released();
    for (int scenario = 0; scenario < 5; ++scenario) {
        assert(w.open(tick) && !w.persisted && !w.joined);
        w.state = State::Advertising;
        assert(w.connect(3, tick) && w.receive(3, true, bytes, Window::limit, tick + 1));
        assert(!w.receive(3, true, bytes, 1, tick + 2));
        assert(w.take(packet, tick + 2) == Window::limit && !packet[Window::limit]);
        assert(!w.take(packet, tick + 2));
        if (scenario == 0) w.close();
        w.submitted(scenario != 1, tick + 2);
        assert(!w.persisted && !w.joined);
        w.observe(false, tick + 3);
        if (scenario >= 2) assert(w.state == State::Joining && !w.joined);
        if (scenario == 2) {
            assert(w.claimCommit(tick + 4));
            assert(!w.claimCommit(tick + 5));
            w.committed(true);
        }
        w.observe(scenario == 2, tick + 2 + (scenario == 3 ? Window::joinMs : 4500), scenario == 4);
        assert(w.joined == (scenario == 2) && w.persisted == w.joined);
        assert(w.state == (scenario == 0 ? State::Closing : State::Result));
        w.close();
        w.released();
    }
    for (bool started : {true, false}) {
        assert(w.open(tick));
        w.state = State::Advertising;
        assert(w.connect(1, tick) && w.receive(1, true, bytes, 2, tick));
        assert(w.take(packet, tick) == 2);
        if (started) w.submitted(true, tick);
        w.disconnect(1);
        w.observe(true, tick + 1);
        assert(!w.persisted && !w.joined && w.state == State::Closing);
        w.released();
    }
    for (bool ok : {true, false}) {
        assert(w.open(tick));
        w.state = State::Advertising;
        assert(w.connect(1, tick) && w.receive(1, true, bytes, 2, tick));
        assert(w.take(packet, tick) == 2);
        w.submitted(true, tick);
        assert(!w.claimCommit(tick + Window::joinMs));
        assert(w.claimCommit(tick + 10));
        w.disconnect(1);
        w.released();
        assert(!w.open(tick + 11));
        w.committed(ok);
        assert(w.persisted == ok && !w.joined);
    }
    const auto valid = [](const char* s) { return FastBee::BleWifiPacket::valid(s, strlen(s)); };
    assert(valid("{\"ssid\":\"\xc3\xa9\xe4\xb8\xad\xf0\x9f\x8c\x8d\"}"));
    for (const auto* bad : {"{\"ssid\":\"\x80\"}", "{\"ssid\":\"\xc0\x80\"}",
             "{\"ssid\":\"\xe0\x80\x80\"}", "{\"ssid\":\"\xed\xa0\x80\"}",
             "{\"ssid\":\"\xf4\x90\x80\x80\"}", "{\"ssid\":\"\xe4\xbc\"}",
             "{\"ssid\":\"\xf0\x90"}) assert(!valid(bad));
    assert(valid(R"({"ssid":"\ud83C\uDf0d"})"));
    assert(valid(R"({"ssid":"\uD800\uDC00\uDBFF\uDFFF"})"));
    assert(valid(R"({"ssid":"\\uD800"})"));  // Literal backslash, no escape pair.
    for (const auto* bad : {R"({"ssid":"\uDC00"})", R"({"ssid":"\uDC00\uD800"})",
             R"({"ssid":"\uD800 \uDC00"})", R"({"ssid":"\uD800\uDBFF"})",
             R"({"ssid":"\uD800\uE000"})", R"({"ssid":"\uD800\uDCXY"})",
             R"({"ssid":"\uD800\uDC0)", R"({"ssid":"\uD800\uDC00\uDC00"})",
             R"({"ssid":"\uD800","password":"\uDC00"})"}) assert(!valid(bad));
    assert(valid(R"({"ssid":"demo"})"));
    assert(valid(R"( { "password" : "" , "ssid":"lab\"\\\u4e00" } )"));
    for (const auto* s : {"", "{}", "[]", R"({"ssid":"x" ,})", R"({"ssid":null})",
             R"({"ssid":"a"}{})", R"({"ssid":"a","ssid":"b"})", R"({"ssid":"a\u0000b"})",
             R"({"ssid":"a","password":false})", R"({"ssid":"a","extra":"x"})",
             R"({"ssid":"a","deviceNum":"x"})", R"({"ssid":"a","userId":"x"})",
             R"({"ssid":"a","password":"a","password":"b"})", R"({"ssid":"\uD800"})"})
        assert(!valid(s));
}
