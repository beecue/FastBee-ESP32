// Exercise the actual trial channel, endpoint, session, mux and local preview.
// The peer, physical driver, clock and heap are deterministic host fixtures.
#include "core/CameraChannel.h"
#include "camera_fixture.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <string>

using namespace FastBee::Camera;
using std::string;
using Gb::Sip;

enum Consumer : unsigned { Local = 1, Person = 2, Video = 4, All = 7 };
constexpr unsigned C = unsigned(Stage::Capture), D = unsigned(Stage::Detection), E = unsigned(Stage::Encoder);

struct Sensor : CameraFixture::Driver {
    unsigned starts[3]{}, stops[3]{}, frames = 0, samples = 0;
    bool held[3]{}, blocked[3]{}, failStart[3]{}, failAfter[3]{};
    FrameResult result = FrameResult::Ready;

    bool admit(Stage stage, bool allocated) const { return !allocated || !failAfter[unsigned(stage)]; }
    bool start(Stage stage) {
        auto i = unsigned(stage);
        assert(!held[i] && (i == C || held[C]));
        ++starts[i];
        held[i] = true; // failure can leave a partial allocation
        return !failStart[i];
    }
    bool release(Stage stage) {
        auto i = unsigned(stage);
        assert(held[i]);
        if (blocked[i]) return false;
        ++stops[i];
        held[i] = false;
        return true;
    }
    FrameResult next(bool live, bool detecting, uint64_t pts, AccessUnit& unit) {
        assert(held[C] && (!live || held[E]) && (!detecting || held[D]));
        assert(live || detecting || localPreview().wanted());
        ++frames;
        if (result == FrameResult::DriverError) return result;
        if (detecting) ++samples;
        static uint8_t rgb[4 * LocalPreview::Bytes]{};
        rgb[0] = uint8_t(frames);
        rgb[1] = 0xa5;
        localPreview().offer(rgb, sizeof(rgb));
        if (live && result == FrameResult::Ready) return Driver::next(live, detecting, pts, unit);
        return result;
    }
};

static Sensor sensor;
static CameraFixture::Features features;
using Service = CameraService<Sensor, CameraFixture::Features>;
static Service& service = Service::instance(sensor, features);
static uint32_t nowMs() { return static_cast<uint32_t>(fakeMs); }

struct Network {
    ChannelNetwork value{1, "192.0.2.10", true};
    uint32_t revision = 1;
    unsigned personCalls = 0;
    bool loading = false, memory = true;
    ChannelNetwork snapshot() const { return value; }
    bool current(uint32_t rev) const { return rev == revision; }
    bool canRemove(const char*) const { return true; }
    bool admit(size_t, bool) const { return memory; }
    Resources resources() const { return sensor.resources(); }
    uint32_t clock() const { return nowMs(); }
    bool frameDue(uint64_t& pts) const { pts = fakeMs * 90; return true; }
    uint8_t person(uint64_t binding, ChannelStatus& out) {
        assert(binding == 42 && sensor.held[D] && service.detecting());
        ++personCalls;
        if (loading) out.reason = "CAMERA_PERSON_UNAVAILABLE";
        else out.count = 2;
        return loading ? 0 : 1;
    }
};

struct Socket {
    static inline string incoming, sent;
    static inline unsigned sockets = 0, packets = 0;
    static inline bool drop = false;
    bool opened = false, media = false;
    bool open(const char*, uint16_t port, const char*, uint16_t dest) {
        assert(!opened);
        media = port == 30004;
        assert(dest == (media ? 30002 : 5060));
        opened = true;
        ++sockets;
        return true;
    }
    void stop() {
        assert(opened && sockets);
        opened = false;
        --sockets;
    }
    bool write(const void* data, size_t bytes) {
        assert(opened && data && bytes);
        if (media) {
            if (drop) return false;
            assert(bytes > 12 && (static_cast<const uint8_t*>(data)[1] & 0x7f) == 98);
            ++packets;
        } else sent.assign(static_cast<const char*>(data), bytes);
        return true;
    }
    template<size_t N> Sip::Text read(char (&buffer)[N]) {
        assert(opened && !media && incoming.size() < N);
        const auto size = incoming.copy(buffer, N);
        incoming.clear();
        return {buffer, size};
    }
};

struct Crypto {
    bool random(unsigned char* bytes, size_t n) { std::memset(bytes, 42, n); return true; }
    bool hash(bool, Sip::Text, unsigned char (&out)[32]) { std::memset(out, 1, sizeof(out)); return true; }
};

static string reply(string status, string extra) {
    Sip req;
    assert(req.parse(Socket::sent) && req.method == "REGISTER");
    return "SIP/2.0 " + status + "\r\nVia: " + string(req.via) + "\r\nFrom: " +
        string(req.from) + "\r\nTo: " + string(req.to) + ";tag=peer\r\nCall-ID: " +
        string(req.call) + "\r\nCSeq: " + std::to_string(req.sequence) + " REGISTER\r\n" +
        extra + "Content-Length: 0\r\n\r\n";
}

static string request(string method, string call, string tag = "") {
    const string uri = "sip:01234567890123456789@192.0.2.10";
    const string body = method != "INVITE" ? "" :
        "v=0\r\no=server 0 0 IN IP4 192.0.2.1\r\ns=Play\r\nc=IN IP4 192.0.2.5\r\nt=0 0\r\n"
        "m=video 30002 RTP/AVP 98\r\na=recvonly\r\na=rtpmap:98 PS/90000\r\ny=0123456789\r\n";
    return method + " " + uri + " SIP/2.0\r\nVia: SIP/2.0/UDP 192.0.2.1;branch=z9hG4bK" + call +
        "\r\nFrom: <sip:12345678901234567890@192.0.2.1>;tag=peer\r\nTo: <" + uri + ">" +
        (tag.empty() ? "" : ";tag=" + tag) + "\r\nCall-ID: " + call + "\r\nCSeq: " +
        (method == "BYE" ? "6 " : "5 ") + method + "\r\n" + (body.empty() ? "" :
        "Subject: 01234567890123456789:0,12345678901234567890:0\r\nContent-Type: application/sdp\r\n")
        + "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
}

struct Rig {
    Network net;
    Crypto crypto;
    ChannelSettings settings;
    CameraChannel<Service, Network, Crypto, Socket> channel{service, net, crypto, settings};
    unsigned serial = 0;
    string call, tag;
    Rig() {
        settings.revision = net.revision;
        auto& cfg = settings.config;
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
        cfg.rtpPort = 30004;
        settings.password[0] = char(33 + settings.revision);
    }
    void change(bool video, bool person) {
        auto& cfg = settings.config;
        service.tick(nowMs());
        channel.reconfigure(nowMs(), video != cfg.video, person != cfg.person);
        cfg.video = video;
        cfg.person = person;
        settings.revision = ++net.revision;
        assert(!settings.modeError(true));
        assert(bool(settings.modeError(false)) == (video && person));
    }
    ChannelStatus poll(string message = "", uint32_t wait = 100) {
        fakeMs += wait;
        Socket::sent.clear();
        Socket::incoming = message;
        service.tick(nowMs());
        const auto before = sensor.frames;
        auto out = channel.poll("front", 42, nowMs());
        assert(sensor.frames - before <= 1 && !service.needsRestart());
        return out;
    }
    void login() {
        assert(!poll().registered && Socket::sent.find("REGISTER ") == 0);
        poll(reply("401 Unauthorized",
            "WWW-Authenticate: Digest realm=\"1234567890\",nonce=\"n\",algorithm=SHA-256,qop=auth\r\n"));
        assert(Socket::sent.find("Authorization: Digest ") != string::npos);
        assert(poll(reply("200 OK", "Expires: 3600\r\n")).registered && Socket::sockets == 1);
    }
    void invite() {
        call = "trio" + std::to_string(++serial);
        unsigned before = Socket::packets;
        assert(!poll(request("INVITE", call)).streaming && Socket::sent.find("SIP/2.0 100 ") == 0);
        assert(!poll("", 179).streaming && Socket::sent.empty());
        assert(!poll("", 1).streaming);
        Sip response;
        assert(response.parse(Socket::sent) && response.status == 200);
        tag = string(response.toTag);
        assert(!sensor.held[E] && Socket::packets == before);
    }
    uint64_t play() {
        invite();
        const auto status = poll(request("ACK", call, tag));
        assert(status.streaming && status.firstFrameSent && status.session && Socket::sockets == 2);
        return status.session;
    }
    ChannelStatus check(unsigned mask) {
        if (mask & Local) localPreview().request();
        auto frames = sensor.frames, packets = Socket::packets, calls = net.personCalls;
        const auto status = poll("", 600);
        assert(status.detecting == bool(mask & Person) && status.streaming == bool(mask & Video));
        assert(status.firstFrameSent == status.streaming && sensor.held[C] == bool(mask));
        assert(sensor.frames == frames + bool(mask) && net.personCalls == calls + bool(mask & Person));
        assert((Socket::packets > packets) == bool(mask & Video));
        assert(localPreview().wanted() == bool(mask & Local));
        if (mask & Local) {
            auto image = localPreview().request();
            assert(image && image.get()[0] == uint8_t(sensor.frames) && image.get()[1] == 0xa5);
        }
        return status;
    }
    void finish() {
        localPreview().clear();
        change(false, false);
        assert(!check(0).active && !Socket::sockets && !imageCount);
        for (unsigned i = 0; i < 3; ++i) assert(!sensor.held[i] && sensor.starts[i] == sensor.stops[i]);
    }
};

static void orders(Rig& r) {
    unsigned seen = 0, cycles = 0;
    std::array<unsigned, 3> start{Local, Person, Video};
    do {
        std::array<unsigned, 3> stop{Local, Person, Video};
        do {
            uint64_t session = 0;
            unsigned mask = 0;
            for (unsigned item : start) {
                mask |= item;
                if (item == Local) localPreview().request();
                else r.change(mask & Video, mask & Person);
                if (item == Video) {
                    r.login();
                    session = r.play();
                }
                const auto status = r.check(mask);
                assert(status.session == session && !status.reason);
                seen |= 1U << mask;
            }
            assert(sensor.starts[C] == ++cycles);
            for (unsigned item : stop) {
                mask &= ~item;
                if (item == Local) localPreview().clear();
                else r.change(mask & Video, mask & Person);
                const auto status = r.check(mask);
                assert(status.session == ((mask & Video) ? session : 0));
                assert(!status.reason && sensor.starts[C] == cycles);
            }
            r.finish();
        } while (std::next_permutation(stop.begin(), stop.end()));
    } while (std::next_permutation(start.begin(), start.end()));
    assert(cycles == 36 && seen == 0xfe);
}

static void release(Rig& r) {
    fakeMs = UINT32_MAX - 2000ULL;
    localPreview().request();
    r.change(true, true);
    r.login();
    auto id = r.play();
    r.check(All);
    sensor.blocked[D] = true;
    r.change(true, false);
    assert(service.retiringDetector() && !service.detecting());
    r.change(true, true);
    for (int i = 0; i < 12; ++i) {
        const auto s = r.check(Local | Video);
        assert(s.session == id && s.personReason && !s.videoReason);
        assert(sensor.starts[D] == 1 && !service.arm(42, nowMs()));
        assert(FastBee::FeatureInstanceRegistry::instance().observe("camera").state ==
               FastBee::FeatureInstanceState::CleanupPending);
    }
    sensor.blocked[D] = false;
    assert(r.check(All).session == id && sensor.starts[D] == 2);
    sensor.blocked[E] = true;
    r.change(false, true);
    assert(!service.owns(42, id) && service.retiringEncoder() && !Socket::sockets);
    for (int i = 0; i < 12; ++i) {
        const auto s = r.check(Local | Person);
        assert(!s.personReason && s.videoReason && sensor.starts[E] == 1);
        assert(service.invite(42, service.nextSessionId(), nowMs()) == Uplink::Result::Rejected);
    }
    sensor.blocked[E] = false;
    r.change(true, true);
    r.login();
    const auto next = r.play();
    assert(next > id && !service.stop(id, nowMs()));
    assert(r.check(All).session == next && sensor.starts[C] == 1);
}

static void preview(Rig& r) {
    r.change(true, true);
    r.login();
    const auto id = r.play();
    denyImage = true;
    localPreview().request();
    assert(r.poll("", 600).session == id && localPreview().limited() && !imageCount);
    assert(!localPreview().request());
    denyImage = false;
    assert(r.poll("", 1100).session == id && !localPreview().limited());
    auto slowReader = localPreview().request();
    assert(slowReader && imageCount == 1);
    const auto byte = slowReader.get()[0];
    const auto packets = Socket::packets, samples = sensor.samples;
    for (int i = 0; i < 6; ++i) {
        auto s = r.poll("", 600);
        assert(s.detecting && s.session == id && !localPreview().request());
        assert(imageCount == 1 && byte == slowReader.get()[0]);
    }
    assert(sensor.samples == samples + 6 && Socket::packets >= packets + 6);
    slowReader.reset();
    assert(r.check(All).session == id);
    for (int i = 0; i < 5; ++i) assert(r.poll("", 600).session == id);
    assert(!localPreview().wanted() && !imageCount);
    r.check(Person | Video);
}

static void faults(Rig& r) {
    localPreview().request();
    sensor.failStart[C] = true;
    assert((r.poll().events & 0x20) && !sensor.held[C]);
    sensor.failStart[C] = false;
    r.check(Local);
    r.check(Local);
    assert(r.check(Local).events & 0x80);
    r.change(true, true);
    sensor.failStart[D] = true;
    r.login();
    const auto id = r.play();
    const auto noPerson = r.check(Local | Video);
    assert(noPerson.session == id && noPerson.personReason && !sensor.held[D]);
    sensor.failStart[D] = false;
    r.change(true, false);
    r.change(true, true);
    assert(r.check(All).session == id);
    sensor.failAfter[D] = true;
    assert(r.check(Local | Video).session == id && !sensor.held[D]);
    sensor.failAfter[D] = false;
    r.change(true, false);
    r.change(true, true);
    assert(r.check(All).session == id);
    sensor.failAfter[E] = true;
    assert(r.check(Local | Person).videoReason && !sensor.held[E]);
    sensor.failAfter[E] = false;
    sensor.failStart[E] = true;
    r.invite();
    assert(!r.poll(request("ACK", r.call, r.tag)).streaming && !sensor.held[E]);
    r.check(Local | Person);
    sensor.failStart[E] = false;
    r.play();
    sensor.result = FrameResult::EncoderError;
    assert(r.check(Local | Person).videoReason && !sensor.held[E]);
    sensor.result = FrameResult::Ready;
    r.play();
    r.net.loading = true;
    r.net.memory = false;
    const auto limited = r.check(Local | Person);
    assert(limited.videoReason && limited.personReason && !Socket::sockets);
    r.net.loading = false;
    // No new resource admission for longer than all five retry windows.
    // The same network lease can register again when headroom returns.
    for (unsigned n = 0; n < 40; ++n) {
        const auto s = r.check(Local | Person);
        assert(!Socket::sockets && s.videoReason);
        if (n) assert(!std::strcmp(s.videoReason, "CAMERA_MEMORY"));
    }
    r.net.memory = true;
    r.login();
    r.play();
    r.check(All);
    r.change(false, true);
    assert(!r.check(Local | Person).reason);
    sensor.result = FrameResult::DriverError;
    assert((r.poll().events & 0x40) && !sensor.held[C] && !sensor.held[D]);
    sensor.result = FrameResult::Ready;
    r.change(false, false);
    r.change(false, true);
    r.check(Local | Person);
}

static void dialog(Rig& r) {
    localPreview().request();
    r.change(true, true);
    r.login();
    assert(!r.poll(request("INVITE", "cancel")).streaming);
    assert(r.poll("", 60).detecting && Socket::sent.empty());
    assert(!r.poll(request("CANCEL", "cancel"), 105).streaming);
    assert(Socket::sent.find("SIP/2.0 487 ") == 0);
    r.invite();
    const auto stale = request("ACK", r.call, r.tag);
    for (int i = 0; i < 55; ++i) r.check(Local | Person);
    assert(!r.poll(stale).streaming && !Socket::packets && !sensor.starts[E]);
    const auto id = r.play();
    assert(r.poll(stale).session == id);
    const auto bye = request("BYE", r.call, r.tag);
    assert(!r.poll(bye).streaming);
    r.check(Local | Person);
    const auto next = r.play();
    assert(next > id && r.poll(bye).session == next);
    Socket::drop = true;
    for (int i = 0; i < 3; ++i) assert(r.poll().detecting);
    Socket::drop = false;
    r.check(Local | Person);
    r.play();
    r.net.value.authorized = false;
    assert(r.check(Local | Person).videoReason && !Socket::sockets);
    r.net.value.authorized = true;
    ++r.net.value.generation;
    r.login();
    r.play();
    const auto packets = Socket::packets;
    r.channel.reconfigure(nowMs(), true, false);
    ++r.net.revision;
    r.settings.revision = r.net.revision;
    std::strcpy(r.settings.config.sipIp, "192.0.2.2");
    assert(!Socket::sockets && r.check(Local | Person).detecting && Socket::packets == packets);
}

int main(int argc, char** argv) {
    assert(argc == 2 && service.observe() && !service.bind(41) && service.bind(42));
    Rig rig;
    const string scenario = argv[1];
    if (scenario == "orders") orders(rig);
    else if (scenario == "release") release(rig);
    else if (scenario == "preview") preview(rig);
    else if (scenario == "faults") faults(rig);
    else if (scenario == "dialog") dialog(rig);
    else return 2;
    rig.finish();
}
