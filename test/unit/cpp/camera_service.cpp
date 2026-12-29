#include "core/CameraService.h"
#include "camera/gb/PlayOffer.h"
#include "camera/gb/Registration.h"
#include "camera/gb/Messages.h"
#include <iostream>
#include <cassert>
#include <cstring>
#include <string>

using namespace FastBee;
using namespace FastBee::Camera;

struct Features {
    bool on = false;
    bool shouldEnable(const char* name) const {
        return on && (!std::strcmp(name, "camera") || !std::strcmp(name, "mqtts"));
    }
};

struct Driver {
    std::string trace;
    bool enough = true, releaseReady = true, failAfter = false, partial = false;
    Resources available{90000, 60000, 16384, 3000000, 500000, 4096};
    Resources resources() const { return available; }
    bool tlsUsesPsram() const { return true; }
    Resources floor(Stage, bool) const { return {30000, 12000, 16384, 3000000, 500000, 4096}; }
    bool verified(uint64_t revision) const { return revision == 2 || revision == 4; }
    bool admit(Stage stage, bool after) const {
        return enough && !(stage == Stage::Encoder && after && failAfter);
    }
    bool start(Stage stage) {
        trace += "CDE"[static_cast<unsigned>(stage)];
        return !partial;
    }
    bool release(Stage stage) {
        if (!releaseReady) return false;
        trace += "cde"[static_cast<unsigned>(stage)];
        return true;
    }
};

static void offers() {
    const std::string channel = "01234567890123456789";
    const auto subject = channel + ":0,12345678901234567890:0";
    const std::string sdp =
        "v=0\r\no=server 0 0 IN IP4 192.0.2.1\r\ns=Play\r\nc=IN IP4 192.0.2.5\r\nt=0 0\r\n"
        "m=video 30002 RTP/AVP 96 98\r\na=recvonly\r\na=rtpmap:96 H264/90000\r\n"
        "a=rtpmap:98 PS/90000\r\ny=0123456789\r\n";
    Gb::PlayOffer out;
    auto parse = [&](const std::string& text) {
        return Gb::PlayOffer::parse(subject, channel, text, "192.0.2.5", 30000, 30100, out);
    };
    assert(parse(sdp) && out.payload == 98 && out.port == 30002 && out.ssrc == 123456789);
    assert(!Gb::PlayOffer::parse(subject, "11234567890123456789", sdp, "192.0.2.5", 30000, 30100, out));
    assert(!Gb::PlayOffer::parse(subject, channel, sdp, "192.0.2.6", 30000, 30100, out));
    assert(!parse(sdp + "m=video 30004 RTP/AVP 98\r\n"));
    assert(!parse(sdp + "c=IN IP4 192.0.2.7\r\n"));
    assert(!parse(sdp + "y=0011223344\r\n"));
    assert(!parse(sdp + "a=rtpmap:98 PS/90000\r\n"));
    assert(!parse(sdp + std::string(2048, 'a')));
    for (const auto& value : {"Play", "RTP/AVP", "recvonly", "30002", "PS/90000", "y="}) {
        auto invalid = sdp;
        invalid[invalid.find(value)] = 'X';
        assert(!parse(invalid));
    }
    assert(out.port == 30002 && out.payload == 98);
}

static void registration() {
    Gb::Registration r;
    using Q = Gb::Registration::Request;
    uint32_t now = UINT32_MAX - 1000;
    assert(!r.configure(3600, 0) && r.configure(3600, 60));
    assert(r.poll(now, false, true).request == Q::None);
    auto first = r.poll(now, true, true);
    assert(first.request == Q::Register && !r.registered(now));
    assert(r.poll(now += 5000, true, true).request == Q::None);
    auto retry = r.poll(now += 1000, true, true);
    assert(retry.request == Q::Register && !r.complete(first.ticket, now, true, 3600));
    assert(r.complete(retry.ticket, now, true, 3600) && r.registered(now));
    const auto beat = r.poll(now += 60000, true, true);
    assert(beat.request == Q::Keepalive && r.complete(beat.ticket, now, true));
    const auto renew = r.poll(now += 2640000, true, true);
    assert(renew.request == Q::Register && r.complete(renew.ticket, now, true, 3600));
    assert(r.poll(now, false, true).request == Q::Unregister && !r.registered(now));
    assert(r.poll(now, false, true).request == Q::None);
    for (int n = 0; n < 7; ++n) {
        const auto request = r.poll(now += 60000, true, true);
        assert(request.request == Q::Register && r.complete(request.ticket, now, false));
    }
    assert(r.exhausted() && r.poll(now += 60000, true, true).request == Q::None);
    assert(r.poll(now, true, false).request == Q::None);
    assert(r.poll(now, true, true).request == Q::Register);
}

static void messages() {
    Gb::Messages xml;
    Gb::Messages::Channel channel{"01234567890123456789", "01234567890123456780",
                                  "入口<&>摄像头", true};
    auto query = [&](const std::string& cmd) {
        return "<Query>\r\n<CmdType>" + cmd + "</CmdType><SN>00042</SN>"
            "<DeviceID>01234567890123456789</DeviceID></Query>\r\n";
    };
    auto show = [](std::string_view value) {
        assert(!value.empty());
        std::cout << value << "\n";
    };
    show(xml.heartbeat(channel.device, "00042"));
    for (const auto* cmd : {"Catalog", "DeviceStatus", "DeviceInfo"})
        show(xml.respond(query(cmd), channel));
    assert(xml.respond(query("DeviceControl"), channel).empty());
    assert(xml.respond(query("Catalog") + query("Catalog"), channel).empty());
    assert(xml.respond("<!DOCTYPE Query>" + query("Catalog"), channel).empty());
    assert(xml.respond(query("Catalog</CmdType><SN>1</SN><CmdType>Catalog"), channel).empty());
    assert(xml.heartbeat(channel.device, "1<>").empty());
    channel.name = "\xed\xa0\x80";
    assert(xml.respond(query("Catalog"), channel).empty());
    channel.name = "入口";
    channel.device = "01234567890123456788";
    assert(xml.respond(query("Catalog"), channel).empty());
}

int main() {
    messages();
    registration();
    offers();
    static Driver driver;
    static Features features;
    auto& service = CameraService<Driver, Features>::instance(driver, features);
    auto state = [] { return FeatureInstanceRegistry::instance().observe("camera").state; };
    using S = FeatureInstanceState;
    using R = Uplink::Result;
    Resources floor{50000, 24000, 16384, 3000000, 500000, 4096};
    assert(floor.meets(floor) && !floor.meets({}));
    for (auto field : {&Resources::internal, &Resources::largest, &Resources::dmaBlock,
                       &Resources::psram, &Resources::psramBlock, &Resources::stack}) {
        auto sample = floor;
        --(sample.*field);
        assert(!sample.meets(floor));
    }
    assert(service.observe() && service.observe() && state() == S::Stopped);
    assert(!service.bind(1) && service.bind(2));
    uint32_t now = UINT32_MAX - 200;
    assert(service.invite(2, 1, now) == R::Rejected);
    features.on = true;
    driver.enough = false;
    assert(service.invite(2, 1, now) == R::Rejected);
    driver.enough = true;
    driver.available.largest = 16000;
    assert(service.invite(2, 1, now) == R::Rejected);
    driver.available.largest = 60000;
    --driver.available.dmaBlock;
    assert(service.invite(2, 1, now) == R::Rejected);
    ++driver.available.dmaBlock;
    assert(service.invite(2, 1, now) == R::Accepted && service.cancel(1, now));
    assert(driver.trace.empty());
    auto play = [&](uint64_t id) {
        assert(service.invite(2, id, now) == R::Accepted);
        assert(service.invite(2, id, now) == R::Duplicate);
        assert(service.invite(2, id + 1, now) == R::Busy);
        assert(service.answer(id, now));
        return service.ack(id, now, 123, 96, 1, 1);
    };
    driver.partial = true;
    assert(!play(2) && driver.trace == "Cc");
    assert(service.takeHealthEvents() == 32 && !service.takeHealthEvents());
    driver.partial = false;
    driver.trace.clear();
    driver.failAfter = true;
    assert(!play(3) && driver.trace == "CEec" && state() == S::Stopped);
    driver.failAfter = false;
    driver.trace.clear();
    for (uint64_t id = 4; id < 104; ++id) {
        assert(play(id) && state() == S::Running && !service.bind(4));
        assert(service.stop(id, now) && state() == S::Stopped && driver.trace == "CEec");
        driver.trace.clear();
    }
#if FASTBEE_ENABLE_CAMERA_PERSON
    assert(service.arm(2, now) && driver.trace == "CD");
    assert(play(104) && service.stop(104, now));
    assert(service.detecting() && driver.trace == "CDEe");
    driver.failAfter = true;
    assert(!play(105) && service.detecting() && driver.trace == "CDEeEe");
    driver.failAfter = false;
#endif
    assert(play(106));
    uint8_t frame[3000] = {0,0,1,0x67,1,0,0,1,0x68,1,0,0,1,0x65,0x80};
    int sent = 0;
    auto clock = [&] { return now; };
    auto sink = [&](const uint8_t*, size_t) { ++sent; features.on = false; return true; };
    assert(service.send(1, 106, frame, sizeof(frame), 1, clock, sink) == PsRtp::Result::Interrupted);
    assert(sent == 0);
    assert(service.send(2, 106, frame, sizeof(frame), 1, clock, sink) == PsRtp::Result::Interrupted);
    assert(sent == 1);
    driver.releaseReady = false;
    service.tick(now);
    assert(state() == S::CleanupPending && !service.detecting());
    features.on = true;
    assert(service.invite(2, 107, now) == R::Rejected);
    driver.releaseReady = true;
    service.tick(now += 400);
    assert(state() == S::Stopped && !service.needsRestart());
    service.unbind(now);
    assert(!service.bind(2) && service.bind(4));
    assert(service.invite(2, 107, now) == R::Rejected);
    assert(service.invite(4, 107, now) == R::Accepted && service.answer(107, now));
    assert(service.ack(107, now, 123, 96, 1, 1));
    driver.releaseReady = false;
    service.disable(now);
    service.tick(now + 5000);
    assert(service.needsRestart() && state() == S::CleanupPending);
    assert(service.invite(4, 108, now + 5001) == R::Rejected);
}
