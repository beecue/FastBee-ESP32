#ifndef FASTBEE_JC_V3_GB
#define FASTBEE_JC_V3_GB 1
#endif
#include "camera/gb/Udp.h"
#include "camera/gb/Endpoint.h"
#include "camera_fixture.h"
#include <cassert>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

using namespace FastBee::Camera;
using namespace FastBee::Camera::Gb;
using std::string;

using CameraFixture::Features;

struct Driver : CameraFixture::Driver {
    FrameResult next(bool live, bool, uint64_t, AccessUnit& unit) {
        static const uint8_t frame[3000] = {0,0,1,0x67,1,0,0,1,0x68,1,0,0,1,0x65,0x80};
        assert(live);
        unit = {frame, sizeof(frame)};
        return FrameResult::Ready;
    }
};

static const PlayProfile profile{"01234567890123456789", "12345678901234567890",
                                 "192.0.2.10", "192.0.2.5", 5060, 30004, 30000, 30100, 42};

static string request(string method, string call, string tag = "", string seq = "5") {
    const string uri = "sip:" + string(profile.channel) + "@192.0.2.10";
    const string body = method != "INVITE" ? "" :
        "v=0\r\no=server 0 0 IN IP4 192.0.2.1\r\ns=Play\r\nc=IN IP4 192.0.2.5\r\nt=0 0\r\n"
        "m=video 30002 RTP/AVP 98\r\na=recvonly\r\na=rtpmap:98 PS/90000\r\ny=0123456789\r\n";
    return method + " " + uri + " SIP/2.0\r\nVia: SIP/2.0/UDP 192.0.2.1;branch=z9hG4bK" + call +
        "\r\nFrom: <sip:12345678901234567890@192.0.2.1>;tag=peer\r\nTo: <" + uri + ">" +
        (tag.empty() ? "" : ";tag=" + tag) + "\r\nCall-ID: " + call + "\r\nCSeq: " + seq + " " +
        method + "\r\n" + (body.empty() ? "" :
        "Subject: 01234567890123456789:0,12345678901234567890:0\r\nContent-Type: application/sdp\r\n")
        + "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
}

using Service = CameraService<Driver, Features>;
using Dialog = PlayDialog<Service>;
using State = Dialog::State;

static string fullDatagram(string packet) {
    const auto position = packet.find("Content-Length:");
    assert(position != string::npos);
    while (packet.size() < Sip::MaxBytes) {
        const auto left = Sip::MaxBytes - packet.size();
        // Keep each extension line below the parser limit, with enough
        // room for a final header even when close to a chunk boundary.
        const size_t n = left > 500 ? 480 : left;
        assert(n > 10);
        packet.insert(position, "X-Test: " + string(n - 10, 'x') + "\r\n");
    }
    assert(packet.size() == Sip::MaxBytes);
    return packet;
}

static void loopback(Dialog& dialog, uint16_t port, uint16_t peer) {
    Udp udp;
    assert(!udp.open("invalid", port, "127.0.0.1", peer));
    assert(udp.open("127.0.0.1", port, "127.0.0.1", peer));
    assert(!udp.open("127.0.0.1", port, "127.0.0.1", peer));
    char buf[Sip::MaxBytes + 1]{};
    buf[Sip::MaxBytes] = 'x';
    assert(udp.read(buf).empty());
    const auto invite = request("INVITE", "udp");
    assert(udp.write(invite.data(), invite.size()));
    auto send = [&](Sip::Text data) { return udp.write(data.data(), data.size()); };
    for (unsigned i = 0; i < 2000; ++i) {
        const auto data = udp.read(buf);
        if (data.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }
        assert(data == invite);
        // The peer sent a 4096-byte datagram before the valid INVITE.
        // No rejected bytes may survive beyond the new message.
        for (size_t j = data.size(); j < sizeof(buf); ++j) assert(!buf[j]);
        dialog.receive(profile, true, 1, data, 13, send);
        dialog.poll(profile, true, 2, send);
        break;
    }
    assert(dialog.state() == State::AwaitAck);
    dialog.stop(3);
    udp.stop();
    assert(!udp.write("a", 1));
    assert(udp.open("127.0.0.1", port, "127.0.0.1", peer));
}

static string replyTo(const string& wire, string status, string extra) {
    Sip req;
    assert(req.parse(wire));
    return "SIP/2.0 " + status + "\r\nVia: " + string(req.via) + "\r\nFrom: " +
        string(req.from) + "\r\nTo: " + string(req.to) + ";tag=peer\r\nCall-ID: " +
        string(req.call) + "\r\nCSeq: " + std::to_string(req.sequence) + " " +
        string(req.method) + "\r\n" + extra + "Content-Length: 0\r\n\r\n";
}

static void registration() {
    static Registrar client({"01234567890123456788", profile.server, "1234567890", profile.localIp, 5060});
    assert(client.configure(3600, 60, 1234));
    string wire;
    auto send = [&](Sip::Text msg) { wire = string(msg); return true; };
    auto response = [&](string status, string extra) {
        return replyTo(wire, status, extra);
    };
    auto sign = [](Sip::Text, Sip::Text method, Sip::Text uri, Sip::Text device) -> Sip::Text {
        assert(method == "REGISTER" && uri == "sip:12345678901234567890@1234567890" &&
               device == "01234567890123456788");
        return "Digest fixture";
    };
    uint32_t now = UINT32_MAX - 250;
    client.poll(now, true, true, send);
    const string first = wire;
    wire.clear();
    client.poll(now += 500, true, true, send);
    assert(wire == first);
    const auto challenge = response("401 Unauthorized", "WWW-Authenticate: Digest fixture\r\n");
    client.receive(challenge, now, sign, send);
    assert(wire != first && wire.find("Authorization: Digest fixture") != string::npos);
    Sip local;
    assert(local.parse(wire));
    assert(!local.parse(string(wire).insert(wire.find("Via:"), "authorization: Digest duplicate\r\n")));
    const auto ok = response("200 OK", "Expires: 3600\r\n");
    client.receive(challenge, now, sign, send);
    client.receive(string(ok).insert(ok.find("z9hG4bK")+7, "other"), now, sign, send);
    assert(!client.registered(now));
    client.receive(ok, now, sign, send);
    assert(client.registered(now));
    const Messages::Channel channel{"01234567890123456788", profile.channel, "front", true};
    string query = request("MESSAGE", "catalog");
    for (auto pos = query.find(profile.channel); pos != string::npos; pos = query.find(profile.channel))
        query.replace(pos, 20, channel.device);
    const string body = "<Query><CmdType>Catalog</CmdType><SN>0042</SN>"
                        "<DeviceID>01234567890123456788</DeviceID></Query>";
    query.resize(query.find("Content-Length"));
    query += "Content-Type: Application/MANSCDP+xml\r\nContent-Length: " +
             std::to_string(body.size()) + "\r\n\r\n" + body;
    assert(!client.query(query, false, now, channel, send));
    std::vector<string> replies;
    auto collect = [&](Sip::Text packet) { replies.emplace_back(packet); return true; };
    assert(client.query(query, true, now, channel, collect));
    assert(client.query(query, true, now, channel, collect));
    assert(replies.size() == 3 && replies[0] == replies[2] &&
           replies[0].find("SIP/2.0 200") == 0 && replies[1].find("MESSAGE ") == 0 &&
           replies[1].find("<SN>0042</SN>") != string::npos &&
           replies[1].find("<DeviceID>01234567890123456789</DeviceID>") != string::npos);
    client.poll(now += 500, true, true, send);
    assert(wire == replies[1]);
    client.receive(response("200 OK", ""), now, sign, send);
    client.poll(now += 60000, true, true, send);
    assert(wire.find("MESSAGE ") == 0 && wire.find("<CmdType>Keepalive") != string::npos &&
           wire.find("Authorization:") == string::npos);
    client.receive(response("200 OK", ""), now, sign, send);
    client.poll(now += 2700000, true, true, send);
    assert(wire.find("REGISTER ") == 0);
    client.receive(response("401 Unauthorized", "WWW-Authenticate: Digest fixture\r\n"), now, sign, send);
    assert(wire.find("Authorization: Digest fixture") != string::npos);
    client.receive(ok, now, sign, send); // delayed 200 for the previous lease
    client.receive(response("200 OK", "Expires: 180\r\n"), now, sign, send);
    assert(client.registered(now + 179999) && !client.registered(now + 180000));
    client.poll(now, false, true, send);
    assert(wire.find("Expires: 0\r\n") != string::npos && !client.registered(now));
    client.poll(++now, true, true, send);
    client.receive(response("200 OK", "Expires: 3600\r\n"), now, sign, send);
    assert(!client.registered(now));
    client.poll(now += 1000, true, true, send);
    const auto retry = wire;
    client.receive(response("401 Unauthorized", "WWW-Authenticate: Digest fixture\r\n"), now,
                   [](auto...) { return "Digest invalid\r\nX-Test: invalid"; }, send);
    assert(wire == retry && !client.registered(now));
    std::cout << "registrar_bytes=" << sizeof(Registrar) << '\n';
}

struct ScriptSocket {
    static inline string incoming, sent, previous;
    static inline unsigned sockets = 0, packets = 0;
    bool opened = false, media = false;
    bool open(const char*, uint16_t port, const char*, uint16_t dest) {
        assert(!opened);
        media = port == profile.rtpPort;
        assert(dest == (media ? 30002 : 5060));
        opened = true;
        ++sockets;
        return true;
    }
    void stop() {
        assert(opened);
        opened = false;
        --sockets;
    }
    bool write(const void* data, size_t bytes) {
        assert(opened);
        if (media) ++packets;
        else {
            previous = sent;
            sent.assign(static_cast<const char*>(data), bytes);
        }
        return true;
    }
    template<size_t N> Sip::Text read(char (&buffer)[N]) {
        assert(opened && !media && incoming.size() < N);
        const auto size = incoming.copy(buffer, N);
        incoming.clear();
        return {buffer, size};
    }
};

static void endpointChecks(Service& service, Driver& driver) {
    // Digest interoperability is tested separately on real UDP sockets.
    struct Crypto {
        bool random(unsigned char*, size_t) { return true; }
        bool hash(bool, Sip::Text, unsigned char (&)[32]) { return true; }
    } crypto;
    Endpoint<Service, ScriptSocket> endpoint(service, {profile, "01234567890123456788", "1234567890",
        "front", "192.0.2.1", 5060, {"1234567890"}});
    uint32_t now = UINT32_MAX - 10000;
    uint64_t network = 1;
    auto& wire = ScriptSocket::sent;
    auto poll = [&](const string& data = "") {
        ScriptSocket::incoming = data;
        wire.clear();
        endpoint.poll(now, network, true, "fixture", 71, crypto);
    };
    auto login = [&] {
        assert(endpoint.start(now, network, 120, 40, 100 + network));
        poll();
        poll(replyTo(wire, "401 Unauthorized",
            "WWW-Authenticate: Digest realm=\"1234567890\",nonce=\"n\",algorithm=SHA-256,qop=auth\r\n"));
        assert(wire.find("Authorization: Digest ") != string::npos);
        poll(replyTo(wire, "200 OK", "Expires: 120\r\n"));
        assert(endpoint.registered(now) && ScriptSocket::sockets == 1);
    };
    auto answer = [&](const string& call) {
        poll(request("INVITE", call));
        assert(wire.find("SIP/2.0 100 ") == 0);
        poll();
        Sip response;
        assert(response.parse(wire) && response.status == 200);
        return string(response.toTag);
    };
    login();
    // The final INVITE response can cross CANCEL. A new poll, not an
    // artificial sleep, separates Trying from AwaitAck on the endpoint.
    const auto crossed = answer("crossed");
    const auto finalReply = wire;
    const auto cancel = request("CANCEL", "crossed");
    poll(cancel);
    Sip late;
    assert(late.parse(wire) && late.status == 200 && late.method == "CANCEL" &&
           late.call == "crossed" && late.sequence == 5 && late.toTag == crossed);
    assert(!endpoint.streaming() && ScriptSocket::sockets == 1 && driver.trace.empty());
    poll(request("INVITE", "crossed"));
    assert(wire == finalReply);
    poll(request("ACK", "crossed", crossed));
    assert(endpoint.streaming() && ScriptSocket::sockets == 2 && driver.trace == "CE");
    poll(cancel);
    assert(late.parse(wire) && late.status == 200 && late.method == "CANCEL" &&
           endpoint.streaming() && ScriptSocket::packets == 0);
    poll(request("BYE", "crossed", crossed, "6"));
    assert(late.parse(wire) && late.status == 200 && late.method == "BYE" &&
           !endpoint.streaming() && ScriptSocket::sockets == 1 && driver.trace == "CEec");
    driver.trace.clear();
    const auto oldTag = answer("old");
    now += 32000;
    poll(request("INVITE", "cancel"));
    assert(wire.find("SIP/2.0 100 ") == 0);
    poll(request("CANCEL", "cancel"));
    assert(wire.find("SIP/2.0 487 ") == 0 && driver.trace.empty());
    Sip terminated;
    assert(terminated.parse(wire) && terminated.method == "INVITE" && terminated.call == "cancel");
    poll(request("ACK", "cancel", string(terminated.toTag)));
    assert(wire.empty() && !endpoint.streaming() && ScriptSocket::sockets == 1 && driver.trace.empty());
    answer("timeout");
    now += 32000;
    const auto next = service.nextSessionId();
    const auto tag = answer("new");
    poll(request("ACK", "old", oldTag));
    assert(!endpoint.streaming() && driver.trace.empty());
    poll(request("ACK", "new", tag));
    assert(endpoint.session() == next && endpoint.streaming() && ScriptSocket::sockets == 2);
    endpoint.watchPeer(nullptr, [](const void*) { return ScriptSocket::packets == 0; });
    assert(!endpoint.pump(network, true, 1, [&] { return now; }));
    assert(ScriptSocket::packets == 1 && !ScriptSocket::sockets && !endpoint.running());
    assert(!endpoint.session() && driver.trace == "CEec");

    ++network;
    endpoint.watchPeer(nullptr, nullptr);
    login();
    poll(request("ACK", "new", tag));
    assert(!endpoint.streaming());
    now += 119999;
    const auto fresh = answer("fresh");
    poll(request("ACK", "fresh", fresh));
    assert(endpoint.streaming() && endpoint.session() > next);
    ScriptSocket::packets = 0;
    auto clock = [&] { return now + ScriptSocket::packets; };
    assert(!endpoint.pump(network, true, 2, clock));
    assert(ScriptSocket::packets == 1 && ScriptSocket::sockets == 1);
    assert(!endpoint.streaming() && !endpoint.registered(clock()) && driver.trace == "CEecCEec");
    endpoint.poll(clock(), network, false, "fixture", 72, crypto);
    assert(!endpoint.running() && !ScriptSocket::sockets);
    driver.trace.clear();
}

#if FASTBEE_JC_V3_GB
static string javaQuery(const string& name) {
    const string local = "sip:01234567890123456788@192.0.2.10:5060";
    const string body = "<?xml version=\"1.0\" encoding=\"GB2312\"?>\r\n<Query><CmdType>" + name +
        "</CmdType><SN>1234</SN><DeviceID>01234567890123456788</DeviceID></Query>\r\n";
    return "MESSAGE " + local + " SIP/2.0\r\nVia: SIP/2.0/UDP 192.0.2.1:5060;branch=Via" + name +
        "Branch\r\nFrom: <sip:12345678901234567890@192.0.2.1:5060>;tag=From" + name + "Tag\r\nTo: <" +
        local + ">" + (name == "DeviceInfo" ? ";tag=ToDeviceInfoTag" : "") + "\r\nCall-ID: " + name +
        "\r\nCSeq: 1 MESSAGE\r\nContent-Type: APPLICATION/MANSCDP+xml\r\nContent-Length: " +
        std::to_string(body.size()) + "\r\n\r\n" + body;
}

static string javaPlay(const string& method, const string& call, const string& tag, bool advanced) {
    const string uri = "sip:01234567890123456789@192.0.2.10:5060";
    string packet = method + " " + uri + " SIP/2.0\r\nVia: SIP/2.0/UDP 192.0.2.10:5060;"
        "branch=z9hG4bK0123456789;rport\r\nFrom: <sip:12345678901234567890@1234567890>;tag=play\r\nTo: <" +
        (method == "BYE" ? uri : "sip:01234567890123456789@1234567890") + ">" +
        (tag.empty() ? "" : ";tag=" + tag) + "\r\nCall-ID: " + call + "\r\nCSeq: " +
        (method == "BYE" ? "6 " : "5 ") + method + "\r\n";
    if (method != "INVITE") return packet + "Content-Length: 0\r\n\r\n";
    packet += "Contact: <sip:12345678901234567890@192.0.2.1:5060>\r\n"
              "Subject: 01234567890123456789:0123456789,192.0.2.1:0\r\nContent-Type: APPLICATION/SDP\r\n";
    const string body = string("v=0\r\no=01234567890123456789 0 0 IN IP4 192.0.2.5\r\ns=Play\r\n"
        "c=IN IP4 192.0.2.5\r\nt=0 0\r\nm=video 30002 RTP/AVP ") +
        (advanced ? "96 126 125 99 34 98 97\r\na=recvonly\r\na=rtpmap:96 PS/90000\r\n"
                    "a=fmtp:126 profile-level-id=42e01e\r\na=rtpmap:126 H264/90000\r\n"
                    "a=rtpmap:125 H264S/90000\r\na=fmtp:125 profile-level-id=42e01e\r\n"
                    "a=rtpmap:99 MP4V-ES/90000\r\na=fmtp:99 profile-level-id=3\r\n"
                    "a=rtpmap:98 H264/90000\r\na=rtpmap:97 MPEG4/90000\r\n"
                  : "96 97 98\r\na=recvonly\r\na=rtpmap:96 PS/90000\r\n"
                    "a=rtpmap:97 MPEG4/90000\r\na=rtpmap:98 H264/90000\r\n") + "y=0123456789\r\n";
    return packet + "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
}

static void nativeChecks(Service& service, Driver& driver, bool java) {
    struct Crypto {
        bool random(unsigned char*, size_t) { return true; }
        bool hash(bool, Sip::Text, unsigned char (&)[32]) { return true; }
    } crypto;
    using Terminal = Endpoint<Service, ScriptSocket>;
    Terminal::Profile config{profile, "01234567890123456788", "1234567890", u8"\u4e2d\u6587&",
        "192.0.2.1", 5060, {"1234567890", java ? Digest::Mode::LegacyMd5 : Digest::Mode::Md5Auth}, java};
    Digest digest;
    Digest::Output auth;
    auto sign = [&](const string& extra) {
        return digest.authorize({config.domain, Digest::Mode::LegacyMd5, java},
            "Digest realm=\"1234567890\",nonce=\"fresh\",algorithm=MD5" + extra,
            "REGISTER", "sip:12345678901234567890@1234567890", config.device, "fixture", crypto, auth);
    };
    assert(!sign(",opaque=\"\",opaque=\"\""));
    assert(sign(",opaque=\"\"") == java);
    assert(!sign(",opaque=\"\""));
    uint32_t now = UINT32_MAX - 2345;
    if (java) {
        auto bad = config;
        bad.auth.mode = Digest::Mode::Sha256;
        assert(!Terminal(service, bad).start(now, 1, 60, 5, 1));
        bad = config;
        bad.name = u8"\U0001f642";
        assert(!Terminal(service, bad).start(now, 1, 60, 5, 1));
        bad = config;
        bad.auth.realm = "0000000000";
        assert(!Terminal(service, bad).start(now, 1, 60, 5, 1));
    }
    Terminal ep(service, config);
    auto& wire = ScriptSocket::sent;
    auto poll = [&](const string& packet = "") {
        ScriptSocket::incoming = packet;
        wire.clear();
        ep.poll(now, 1, true, "fixture", 77, crypto);
    };
    auto reply = [&](string status, string extra = "") {
        string packet = replyTo(wire, status, extra);
        if (java) packet.erase(packet.find(";tag=peer"), 9);
        return packet;
    };
    unsigned renewals = 0, beats = 0;
    auto challenge = [&](const string& nonce) {
        return reply("401 Unauthorized", "WWW-Authenticate: Digest realm=\"1234567890\",nonce=\"" +
            nonce + "\",algorithm=MD5" + (java ? ",opaque=\"\",stale=FALSE\r\n" : ",qop=\"auth\"\r\n"));
    };
    auto login = [&] {
        assert(wire.find("REGISTER ") == 0);
        poll(challenge("n" + std::to_string(++renewals)));
        assert(wire.find("Authorization: Digest ") != string::npos);
        poll(reply("200 OK", "Expires: 60\r\n"));
        assert(ep.registered(now) && !ep.authenticationFailed());
    };
    assert(ep.start(now, 1, 60, 5, 11));
    poll();
    login();
    poll(javaQuery("DeviceInfo"));
    if (java) {
        assert(ScriptSocket::previous.find("SIP/2.0 200 OK") == 0 &&
               ScriptSocket::previous.find(";tag=ToDeviceInfoTag\r\n") != string::npos);
        assert(wire.find("<DeviceName>JC7</DeviceName>") != string::npos);
        const auto ok = reply("200 OK");
        poll(javaQuery("Catalog"));
        assert(wire.empty() && !ep.catalogSent());
        poll(ok);
        poll();
        assert(ep.catalogSent() && wire.find("encoding=\"GB2312\"") != string::npos &&
               wire.find("<Name>\xd6\xd0\xce\xc4&amp;</Name>") != string::npos);
        poll(reply("200 OK"));
    } else assert(wire.empty() && !ep.catalogSent());

    auto play = [&](string method, string call, string tag = "") {
        return java ? javaPlay(method, call, tag, call == "second") :
                      request(method, call, tag, method == "BYE" ? "6" : "5");
    };
    auto invalid = play("INVITE", "foreign");
    invalid.replace(invalid.rfind("192.0.2.5"), 9, "192.0.2.8");
    poll(invalid);
    assert(wire.find("SIP/2.0 488 ") == 0 && driver.trace.empty());
    auto begin = [&](string call) {
        const auto packets = ScriptSocket::packets;
        poll(play("INVITE", call));
        assert(wire.find("SIP/2.0 100 ") == 0);
        poll();
        Sip answer;
        assert(answer.parse(wire) && answer.status == 200);
        const string tag(answer.toTag);
        poll(play("ACK", call, "fb-other"));
        assert(!ep.streaming() && !ep.pump(1, true, 0, [&] { return now; }) &&
               ScriptSocket::packets == packets && ScriptSocket::sockets == 1);
        poll(play("ACK", call, tag));
        assert(ep.streaming() && ScriptSocket::sockets == 2);
        return tag;
    };
    const auto first = begin("first");
    const auto session = ep.session();
    // Accelerated clock crosses both uint32_t wrap and the old 30 min cutoff.
    for (unsigned n = 1; n <= 1805; ++n) {
        now += 1000;
        poll();
        if (wire.find("REGISTER ") == 0) login();
        else if (!wire.empty()) {
            assert(wire.find("<CmdType>Keepalive") != string::npos);
            ++beats;
            poll(reply("200 OK"));
        }
        assert(ep.session() == session && ep.pump(1, true, n * 90000ULL, [&] { return now; }));
    }
    assert(renewals == 41 && beats == 321);
    poll(play("BYE", "first", "fb-other"));
    assert(ep.session() == session);
    const auto bye = play("BYE", "first", first);
    poll(bye);
    assert(wire.find("SIP/2.0 200 ") == 0 && !ep.streaming() && ScriptSocket::sockets == 1);
    const auto second = begin("second");
    poll(bye);
    assert(ep.session() > session && wire.find("SIP/2.0 200 ") == 0);
    // A peer can deliver BYE for an older, uncached dialog after the new
    // stream has already sent data. Reject it without touching this session.
    const auto live = ep.session();
    assert(ep.pump(1, true, 1806 * 90000ULL, [&] { return now; }));
    const auto beforeLate = ScriptSocket::packets;
    poll(play("BYE", "obsolete", first));
    assert(wire.find("SIP/2.0 481 ") == 0 && ep.streaming() && ep.session() == live);
    assert(ep.pump(1, true, 1807 * 90000ULL, [&] { return now; }));
    assert(ScriptSocket::packets > beforeLate && ScriptSocket::sockets == 2);
    now += 5000;
    poll();
    assert(wire.find("<CmdType>Keepalive") != string::npos);
    poll(reply("403 Forbidden"));
    assert(!ep.registered(now) && !ep.streaming() && !ep.authenticationFailed() && ScriptSocket::sockets == 1);
    now += 999;
    poll();
    assert(wire.empty());
    ++now;
    poll();
    login();
    poll(play("ACK", "second", second));
    assert(!ep.streaming() && driver.trace == "CEecCEec");
    ep.stop(now, true);
    assert(!ScriptSocket::sockets && wire.find("Expires: 0\r\n") != string::npos);
    driver.trace.clear();

    // Explicit authentication refusal latches until the owner stops the channel.
    assert(ep.start(now, 1, 60, 5, 12));
    poll();
    poll(reply("403 Forbidden"));
    assert(ep.authenticationFailed() && !ep.registered(now));
    now += 60000;
    poll();
    assert(wire.empty());
    ep.stop(now, false);
    assert(ep.start(now, 1, 60, 5, 13));
    poll();
    for (unsigned n = 0; n < 7; ++n) {
        now += 5000;
        poll();
        if (n == 6) break;
        now += 1000U << n;
        poll();
        assert(wire.find("REGISTER ") == 0);
    }
    assert(ep.exhausted() && !ep.authenticationFailed());
    ep.stop(now, false);
    assert(!ScriptSocket::sockets);
    ScriptSocket::packets = 0;

    // Graceful shutdown must release the camera immediately. Only the SIP
    // socket survives, for a bounded, authenticated Expires: 0 exchange.
    using Logout = Terminal::Logout;
    auto leave = [&](bool streaming = false) {
        assert(ep.start(now, 1, 60, 5, 100 + renewals));
        poll();
        login();
        if (streaming) begin("logout");
        wire.clear();
        assert(ep.beginUnregister(now, true));
        assert(!ep.running() && !ep.registered(now) && !ep.streaming() && !ep.session());
        assert(ScriptSocket::sockets == 1 && wire.find("REGISTER ") == 0);
        assert(wire.find("Expires: 0\r\n") != string::npos && wire.find("Authorization:") == string::npos);
    };
    auto logoutPoll = [&](const string& packet = "", bool allowed = true, Sip::Text password = "fixture") {
        ScriptSocket::incoming = packet;
        wire.clear();
        const auto result = ep.pollUnregister(now, allowed, password, crypto);
        assert(!ep.running() && !ep.streaming() && !ScriptSocket::packets);
        assert(ScriptSocket::sockets == (result == Logout::Pending ? 1U : 0U));
        return result;
    };
    auto authorizeLogout = [&] {
        const string plain = wire;
        assert(logoutPoll(challenge("end" + std::to_string(renewals))) == Logout::Pending);
        Sip firstRequest, signedRequest;
        assert(firstRequest.parse(plain) && signedRequest.parse(wire));
        assert(signedRequest.method == "REGISTER" && signedRequest.expires == "0" &&
               signedRequest.call == firstRequest.call && signedRequest.sequence > firstRequest.sequence &&
               signedRequest.branch != firstRequest.branch && wire.find("Authorization: Digest ") != string::npos);
    };
    now = UINT32_MAX - 255;
    leave(true);
    assert(driver.trace == "CEec" && !ep.pump(1, true, 0, [&] { return now; }));
    driver.trace.clear();
    const string initial = wire;
    now += 499;
    assert(logoutPoll() == Logout::Pending && wire.empty());
    ++now;
    assert(logoutPoll() == Logout::Pending && wire == initial);
    const string stale = reply("200 OK", "Expires: 0\r\n");
    authorizeLogout();
    const string confirmed = reply("200 OK", "Expires: 0\r\n");
    assert(logoutPoll(stale) == Logout::Pending && wire.empty());
    assert(logoutPoll(confirmed) == Logout::Confirmed && wire.empty());

    leave();
    assert(logoutPoll(reply("200 OK", "Expires: 0\r\n")) == Logout::Failed);
    leave();
    authorizeLogout();
    assert(logoutPoll(reply("200 OK", "Expires: 60\r\n")) == Logout::Failed);
    leave();
    authorizeLogout();
    assert(logoutPoll(reply("403 Forbidden")) == Logout::Failed);
    leave();
    assert(logoutPoll(challenge("no-password"), true, {}) == Logout::Failed && wire.empty());
    leave();
    assert(logoutPoll(challenge("revoked"), false) == Logout::Failed && wire.empty());
    leave();
    assert(!ep.start(now, 2, 60, 5, 777));
    ep.stop(now, false);
    assert(!ScriptSocket::sockets && logoutPoll() == Logout::Failed);
    now = UINT32_MAX - 1000;
    leave();
    now += 1499;
    assert(logoutPoll() == Logout::Pending);
    ++now;
    assert(logoutPoll() == Logout::Failed && wire.empty());

    JcRtpPacing pacing;
    now = UINT32_MAX - 2;
    auto clock = [&] { return now; };
    auto pause = [&] { now += 80; };
    for (int i = 0; i < 12; ++i) assert(pacing.allow(clock, pause));
    assert(!pacing.allow(clock, pause));
    Uplink link;
    assert(link.invite(1, now, true) == Uplink::Result::Accepted && link.answer(1, now) && link.ack(1, now));
    assert(!link.canSend(2, now + 1799999) && link.tick(now + 1800000) == Uplink::Phase::Draining);
}
#endif

int main(int argc, char** argv) {
    static Driver driver;
    static Features features;
    auto& service = Service::instance(driver, features);
    assert(service.observe() && service.bind(42));
    static Dialog dialog(service);
    if (argc == 3) {
#ifdef _WIN32
        WSADATA wsa;
        assert(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
#endif
        loopback(dialog, std::atoi(argv[1]), std::atoi(argv[2]));
#ifdef _WIN32
        WSACleanup();
#endif
        return 0;
    }
    registration();
    endpointChecks(service, driver);
#if FASTBEE_JC_V3_GB
    nativeChecks(service, driver, false);
    nativeChecks(service, driver, true);
#endif
    const auto invite = request("INVITE", "a");
    Sip parsed;
    assert(parsed.parse(invite));
    for (size_t n = 0; n < invite.size(); ++n)
        assert(!parsed.parse(Sip::Text(invite).substr(0, n)));
    assert(!parsed.parse(invite + "x"));
    assert(!parsed.parse(string(invite).insert(invite.find("Via:"), "content-length: 0\r\n")));
    assert(!parsed.parse(string(invite).insert(invite.find("peer"), "extra;TAG=")));
    assert(!parsed.parse(request("BYE", "a", "tag", "4294967296")));
    for (const auto* header : {"Authorization", "aUtHoRiZaTiOn", "Proxy-Authorization",
                               "WWW-Authenticate", "Proxy-Authenticate", "Authentication-Info"}) {
        for (const auto* method : {"INVITE", "ACK", "CANCEL", "BYE", "MESSAGE"}) {
            auto packet = request(method, "a");
            packet.insert(packet.find("Via:"), string(header) + ": Digest fixture\r\n");
            assert(!parsed.parse(packet));
        }
    }
    SipBuffer<4> small;
    small.add("abcd"); small.add("e");
    assert(small.view().empty());

    uint32_t now = UINT32_MAX - 250;
    std::vector<string> sent;
    auto send = [&](Sip::Text data) {
        assert(parsed.parse(data));
        sent.emplace_back(data);
        return true;
    };
    auto receive = [&](const string& packet) {
        dialog.receive(profile, true, now, packet, 77, send);
    };
    auto status = [&] { assert(parsed.parse(sent.back())); return parsed.status; };
    dialog.receive(profile, false, now, invite, 77, send);
    receive(string(invite).insert(invite.find("Via:"), "Proxy-Authorization: Digest fixture\r\n"));
    assert(sent.empty());
    for (const auto* port : {"00000", "29999", "30101", "65536"}) {
        receive(string(invite).replace(invite.find("30002"), 5, port));
        assert(status() == 488 && dialog.state() == State::Idle);
    }
    receive(string(invite).replace(invite.find("192.0.2.5"), 9, "192.0.2.6"));
    assert(status() == 488 && dialog.state() == State::Idle);
    for (auto invalid : {"127.0.0.1", "224.0.0.1", "255.255.255.255", "192.0.2.05", "0.0.0.0"}) {
        auto bad = profile;
        bad.mediaIp = invalid;
        assert(!bad.valid());
    }
    receive(invite);
    assert(status() == 100);
    receive(invite);
    assert(status() == 100 && driver.trace.empty());
    dialog.poll(profile, true, now, send);
    const auto answer = sent.back();
    assert(status() == 200 && parsed.body.find("a=sendonly") != string::npos &&
           parsed.body.find("y=0123456789") != string::npos);
    const string tag(parsed.toTag);
    receive(request("INVITE", "b"));
    assert(status() == 486);
    const auto busy = sent.back();
    dialog.poll(profile, true, now += 499, send);
    assert(status() == 486);
    dialog.poll(profile, true, ++now, send);
    assert(sent.back() == answer);
    receive(request("ACK", "a", "wrong"));
    receive(request("ACK", "a", tag, "6"));
    assert(driver.trace.empty() && !dialog.mediaPort());
    receive(request("ACK", "a", tag));
    receive(request("ACK", "a", tag));
    receive(invite);
    assert(sent.back() == answer && driver.trace == "CE" && dialog.mediaPort() == 30002);
    auto clock = [&] { return now; };
    auto sink = [](const uint8_t* data, size_t n) {
        return n > 12 && (data[1] & 127) == 98 && data[8] == 7 && data[11] == 21;
    };
    assert(dialog.pump(profile, true, 90000, clock, sink));
    receive(request("BYE", "a", tag));
    assert(status() == 481 && dialog.state() == State::Streaming);
    const auto bye = fullDatagram(request("BYE", "a", tag, "6"));
    receive(bye);
    const auto byeOk = sent.back();
    const auto afterBye = sent.size();
    receive(bye);
    assert(sent.size() == afterBye + 1 && sent.back() == byeOk);
    assert(status() == 200 && driver.trace == "CEec" && !dialog.mediaPort());
    for (const auto* part : {"branch=z9hG4bKa", "tag=peer", "192.0.2.10", "Call-ID: a"}) {
        auto changed = bye;
        const auto pos = changed.find(part);
        assert(pos != string::npos);
        changed[pos + string(part).size() - 1] = '1';
        const auto before = sent.size();
        receive(changed);
        assert(sent.size() == before + 1 && status() == 481);
    }
    receive(request("BYE", "a", tag, "7"));
    assert(status() == 481);
    receive(request("BYE", "a", "wrong", "6"));
    assert(status() == 481);
    receive(request("BYE", "a", tag, "6"));
    assert(sent.back() == byeOk);
    assert(!dialog.pump(profile, true, 180000, clock, sink));
    receive(invite);
    assert(status() == 481);
    receive(request("INVITE", "b"));
    assert(sent.back() == busy && !dialog.session());
    receive(request("INVITE", "cancelled"));
    const auto cancel = fullDatagram(request("CANCEL", "cancelled"));
    receive(cancel);
    assert(status() == 487 && sent[sent.size()-2].find("200 OK") != string::npos);
    const auto cancelOk = sent[sent.size()-2];
    const auto afterCancel = sent.size();
    receive(cancel);
    assert(sent.size() == afterCancel + 1 && sent.back() == cancelOk);
    receive(request("CANCEL", "cancelled", "", "6"));
    assert(status() == 481);
    receive(request("CANCEL", "cancelled"));
    assert(sent.back() == cancelOk);
    assert(dialog.state() == State::Idle);
    receive(request("INVITE", "c"));
    dialog.poll(profile, true, now, send);
    dialog.poll(profile, true, now += 32000, send);
    assert(dialog.state() == State::Idle && driver.trace == "CEec");
    receive(cancel);
    assert(status() == 481);
    for (int mode = 0; mode < 3; ++mode) {
        const auto call = std::to_string(mode);
        receive(request("INVITE", call));
        dialog.poll(profile, true, now, send);
        assert(status() == 200);
        receive(request("ACK", call, string(parsed.toTag)));
        assert(dialog.state() == State::Streaming);
        auto changed = profile;
        if (mode == 1) ++changed.revision;
        features.on = mode != 2;
        assert(!dialog.pump(changed, mode != 0, 90000, clock, sink));
        assert(dialog.state() == State::Idle);
    }
    features.on = true;
    receive(request("INVITE", "fault"));
    dialog.poll(profile, true, now, send);
    assert(status() == 200);
    receive(request("ACK", "fault", string(parsed.toTag)));
    auto blocked = [](const uint8_t*, size_t) { return false; };
    for (int i = 1; i <= 3; ++i) {
        assert(dialog.state() == State::Streaming);
        assert(!dialog.pump(profile, true, i * 90000, clock, blocked));
    }
    assert(dialog.state() == State::Idle && driver.trace.substr(driver.trace.size()-2) == "ec");
    now += 32001;
    for (int n = 0; n < 8; ++n) {
        receive(request("INVITE", std::to_string(n)));
        assert(status() == 100);
        dialog.stop(now);
    }
    receive(invite);
    assert(status() == 503);
    now += 32000;
    receive(invite);
    assert(status() == 100);
    dialog.poll(profile, true, now, [](Sip::Text) { return false; });
    assert(dialog.state() == State::Idle);
    now += 32000;
    receive(request("INVITE", "leader"));
    for (int i = 0; i < 7; ++i) {
        receive(request("INVITE", "busy" + std::to_string(i)));
        assert(status() == 486);
    }
    now += 1000;
    receive(request("INVITE", "overflow"));
    assert(status() == 486);
    dialog.stop(now);
    receive(request("INVITE", "leader"));
    assert(status() == 481);
    now += 31000; // The older seven entries expired, the uncached reject did not.
    receive(request("INVITE", "overflow"));
    assert(status() == 503 && !dialog.session());
    now += 1000;
    receive(request("INVITE", "overflow"));
    assert(status() == 100);
    dialog.stop(now);
    Dialog reconnected(service);
    reconnected.receive(profile, true, now, request("INVITE", "reconnected"), 81, send);
    assert(status() == 100 && reconnected.state() == State::Trying);
    reconnected.stop(now);
    std::cout << "dialog_bytes=" << sizeof(Dialog) << " service_bytes=" << sizeof(Service) << '\n';
}
