// Datagram-only tests. No SIP service, network access, credentials or camera.
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#endif
#include "java_udp.h"

namespace Gb = FastBee::Camera::Gb;
using std::string;
using std::string_view;

namespace {
const string local = "192.0.2.7:5062", peer = "192.0.2.8:5060", domain = "9900000000";
const string server = "99000000002000000001", channel = "99000000001320000002", device = "99000000001320000001";
const string contact = "<sip:" + server + "@" + peer + ">";
const string from = "<sip:" + server + "@" + domain + ">;tag=play";
const string to = "<sip:" + channel + "@" + domain + ">";
const string request = "sip:" + channel + "@" + local;

string change(string data, string_view original, string_view replacement) {
    const auto pos = data.find(original);
    if (pos == string::npos) throw "fixture";
    return data.replace(pos, original.size(), replacement);
}
string frame(const string& head, const string& body = {}) {
    return head + "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
}
string offer(bool advanced = false) {
    const string body = "v=0\r\no=" + channel + " 0 0 IN IP4 192.0.2.9\r\ns=Play\r\n"
        "c=IN IP4 192.0.2.9\r\nt=0 0\r\nm=video 30000 RTP/AVP " +
        (advanced ? "96 126 125 99 34 98 97\r\na=recvonly\r\na=rtpmap:96 PS/90000\r\n"
                    "a=fmtp:126 profile-level-id=42e01e\r\na=rtpmap:126 H264/90000\r\n"
                    "a=rtpmap:125 H264S/90000\r\na=fmtp:125 profile-level-id=42e01e\r\n"
                    "a=rtpmap:99 MP4V-ES/90000\r\na=fmtp:99 profile-level-id=3\r\n"
                    "a=rtpmap:98 H264/90000\r\na=rtpmap:97 MPEG4/90000\r\n"
                  : "96 97 98\r\na=recvonly\r\na=rtpmap:96 PS/90000\r\n"
                    "a=rtpmap:97 MPEG4/90000\r\na=rtpmap:98 H264/90000\r\n") + "y=0000000001\r\n";
    return frame("INVITE " + request + " SIP/2.0\r\nVia: SIP/2.0/UDP " + local +
                 ";branch=z9hG4bK0123456789;rport\r\nFrom: " + from + "\r\nTo: " + to +
                 "\r\nCall-ID: play1\r\nCSeq: 12 INVITE\r\nContact: " + contact +
                 "\r\nSubject: " + channel + ":0000000001,192.0.2.8:0\r\nContent-Type: APPLICATION/SDP\r\n", body);
}
string query(const string& name) {
    return frame("MESSAGE sip:" + device + "@" + local + " SIP/2.0\r\nVia: SIP/2.0/UDP " + peer +
                 ";branch=Via" + name + "Branch\r\nFrom: " + contact + ";tag=From" + name +
                 "Tag\r\nTo: <sip:" + device + "@" + local + ">" + (name == "DeviceInfo" ? ";tag=ToDeviceInfoTag" : "") +
                 "\r\nCall-ID: " + name + "\r\nCSeq: 1 MESSAGE\r\nContent-Type: APPLICATION/MANSCDP+xml\r\n",
                 "<?xml version=\"1.0\" encoding=\"GB2312\"?>\r\n<Query><CmdType>" + name +
                 "</CmdType><SN>1234</SN><DeviceID>" + device + "</DeviceID></Query>\r\n");
}
} // namespace

#define CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "java_udp line %d\n", __LINE__); return 1; } } while (false)

int main() {
    JcGateway::JavaSip java(server.c_str(), device.c_str(), channel.c_str(), domain.c_str(),
                             "192.0.2.7", 5062, "192.0.2.8", 5060, "192.0.2.9", 30000, 30010);
    string wire, out;
    auto send = [&](string_view raw) { wire.assign(raw); return true; };
    const auto client = [&](const string& method, const string& target) {
        return "Via: SIP/2.0/UDP " + local + ";branch=z9hG4bK21\r\nFrom: <sip:" + device + "@" + domain +
               ">;tag=fb1\r\nTo: <sip:" + target + "@" + domain + ">\r\nCall-ID: fb1\r\nCSeq: 1 " + method + "\r\n";
    };
    const auto reg = client("REGISTER", device);
    const auto challenge = frame("SIP/2.0 401 Unauthorized\r\n" + reg +
        "WWW-Authenticate: Digest realm=\"9900000000\",nonce=\"synthetic\",opaque=\"\",stale=FALSE,algorithm=MD5\r\n");
    Gb::Sip sip;
    CHECK(!java.incoming(challenge, 0, out));
    CHECK(java.outgoing(frame("REGISTER sip:" + server + "@" + domain + " SIP/2.0\r\n" + reg), 1, send));
    CHECK(!java.incoming(change(challenge, "z9hG4bK21", "z9hG4bK22"), 2, out));
    CHECK(!java.incoming(change(challenge, "opaque=\"\"", "opaque=\"\",opaque=\"\""), 2, out));
    CHECK(java.incoming(challenge, 2, out) && sip.parse(out) && !sip.toTag.empty());
    CHECK(sip.challenge == "Digest realm=\"9900000000\", nonce=\"synthetic\", stale=FALSE, algorithm=MD5");
    CHECK(!java.incoming(challenge, 3, out));
    CHECK(!java.incoming(offer(), 3, out) && !java.incoming(query("DeviceInfo"), 3, out));

    java.state(true);
    CHECK(java.incoming(query("DeviceInfo"), 4, out) && sip.parse(out) && sip.toTag.empty());
    CHECK(java.outgoing(frame("SIP/2.0 200 OK\r\nVia: " + string(sip.via) + "\r\nFrom: " + string(sip.from) +
                              "\r\nTo: " + string(sip.to) + ";tag=fb-1\r\nCall-ID: DeviceInfo\r\nCSeq: 1 MESSAGE\r\n"), 5, send));
    CHECK(wire.find(";branch=ViaDeviceInfoBranch") != string::npos && wire.find(";tag=ToDeviceInfoTag") != string::npos);
    const string msg = client("MESSAGE", server);
    Gb::Messages xml;
    auto sendResponse = [&]() {
        const auto body = xml.respond(sip.body, {device, channel, u8"\u4e2d\u6587", true});
        return !body.empty() && java.outgoing(frame("MESSAGE sip:" + server + "@" + domain + " SIP/2.0\r\n" + msg +
            "Content-Type: Application/MANSCDP+xml\r\n", string(body)), 6, send);
    };
    CHECK(sendResponse() && sip.parse(wire) && sip.body.find("<DeviceName>JC7</DeviceName>") != string::npos);
    CHECK(!java.incoming(query("Catalog"), 7, out));
    string next;
    CHECK(java.nextDatagram({}, 8, next).empty());
    CHECK(java.incoming(frame("SIP/2.0 200 OK\r\n" + msg), 9, out));
    const string common = "Via: SIP/2.0/UDP " + local + ";branch=z9hG4bK0123456789;rport\r\nFrom: " + from + "\r\nTo: ";
    const string localTo = "<sip:" + channel + "@" + local + ">";
    const string bye = frame("BYE " + request + " SIP/2.0\r\n" + common + localTo +
                            ";tag=fb12-1\r\nCall-ID: play1\r\nCSeq: 13 BYE\r\nContact: " + contact + "\r\n");
    CHECK(java.nextDatagram(bye, 10, next) == bye && next.empty());
    CHECK(java.nextDatagram({}, 10, next) == query("Catalog") && java.incoming(next, 10, out) && sip.parse(out));
    CHECK(sendResponse() && sip.parse(wire) && sip.body.find("GB2312") != string::npos);
    CHECK(sip.body.find("<Name>\xd6\xd0\xce\xc4</Name>") != string::npos);
    CHECK(!java.incoming(query("DeviceInfo"), 11, out) && java.nextDatagram({}, 5011, next).empty());

    for (const bool advanced : {false, true}) {
        const auto req = offer(advanced);
        CHECK(java.incoming(req, 12, out) && sip.parse(out));
        Gb::PlayOffer parsed;
        CHECK(Gb::PlayOffer::parse(sip.subject, channel, sip.body, "192.0.2.9", 30000, 30010, parsed));
        CHECK(parsed.port == 30000 && parsed.payload == 96 && parsed.ssrc == 1);
        CHECK(!java.incoming(change(req, "192.0.2.8:0", "192.0.2.7:0"), 13, out));
        CHECK(!java.incoming(change(req, "c=IN IP4 192.0.2.9", "c=IN IP4 192.0.2.8"), 13, out));
        CHECK(!java.incoming(change(req, channel, device), 13, out));
        CHECK(!java.incoming(change(req, server, device), 13, out));
        CHECK(!java.incoming(change(req, "y=0000000001", "y=0000000002"), 13, out));
        CHECK(!java.incoming(change(req, "30000", "30011"), 13, out));
        CHECK(!java.incoming(change(req, " RTP/AVP", " TCP/AVP"), 13, out));
        CHECK(!java.incoming(change(req, "PS/90000", "PC/90000"), 13, out));
    }
    CHECK(!java.incoming(change(offer(true), "42e01e", "42e01f"), 14, out));
    const string ack = frame("ACK " + request + " SIP/2.0\r\n" + common + to +
                             ";tag=fb12-1\r\nCall-ID: play1\r\nCSeq: 12 ACK\r\n");
    for (const auto& req : {ack, bye}) {
        CHECK(java.incoming(req, 17, out) && out == req);
        CHECK(!java.incoming(change(req, request, "sip:" + channel + "@192.0.2.1:5062"), 17, out));
        CHECK(!java.incoming(change(req, "tag=play", "tag=stop"), 17, out));
        CHECK(!java.incoming(change(req, "tag=fb12-1", "tag=1800000000000"), 17, out));
    }
    CHECK(!java.incoming(change(bye, localTo, "<sip:" + channel + "@192.0.2.1:5062>"), 17, out));
    java.state(false);
    CHECK(!java.incoming(bye, 19, out));
    std::puts("java_udp OK");
}
