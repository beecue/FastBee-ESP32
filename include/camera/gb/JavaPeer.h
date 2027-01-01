#pragma once

#if FASTBEE_JC_V3_GB
#include "PlayOffer.h"
#include "Sip.h"
#include <initializer_list>

namespace FastBee::Camera::Gb {

// The FastBee Java SIP server builds different MESSAGE and dialog addresses.
// Match its exact subscriber and UDP profile without changing a dialog tag,
// advertised media destination, Call-ID or CSeq. Views belong to Endpoint.
struct JavaPeer {
    using Text = Sip::Text;
    Text domain, sipIp;
    uint16_t serverPort;

    static bool parts(Text data, std::initializer_list<Text> expected) {
        for (const Text part : expected) {
            if (data.substr(0, part.size()) != part) return false;
            data.remove_prefix(part.size());
        }
        return data.empty();
    }

    bool address(Text header, Text server, Text suffix = {}) const {
        SipBuffer<5> port;
        port.add(serverPort);
        return parts(header, {"<sip:", server, "@", sipIp, ":", port.view(), ">", suffix});
    }

    template<class Profile>
    bool query(const Sip& msg, const Profile& p) const {
        const bool info = msg.fromTag == "FromDeviceInfoTag";
        SipBuffer<5> port;
        port.add(p.port);
        if (!parts(msg.uri, {"sip:", p.device, "@", p.localIp, ":", port.view()}) ||
            !address(msg.from, p.server, info ? ";tag=FromDeviceInfoTag" : ";tag=FromCatalogTag") ||
            !parts(msg.to, {"<", msg.uri, ">", info ? ";tag=ToDeviceInfoTag" : ""})) return false;
        const auto branch = info ? "ViaDeviceInfoBranch" : "ViaCatalogBranch";
        return (msg.branch == branch || msg.branch.substr(0, 7) == "z9hG4bK") &&
               msg.body.find(info ? "<CmdType>DeviceInfo</CmdType>" : "<CmdType>Catalog</CmdType>") != Text::npos;
    }

    template<class Profile>
    bool dialog(const Sip& msg, const Profile& p) const {
        SipBuffer<5> port;
        port.add(p.sipPort);
        if (!parts(msg.uri, {"sip:", p.channel, "@", p.localIp, ":", port.view()}) ||
            !parts(msg.from, {"<sip:", p.server, "@", domain, ">;tag=play"})) return false;
        if (msg.method == "INVITE" || msg.method == "CANCEL") {
            return parts(msg.to, {"<sip:", p.channel, "@", domain, ">"}) &&
                   (msg.method == "CANCEL" || address(msg.contact, p.server));
        }
        if (msg.toTag.substr(0, 2) != "fb") return false;
        const bool tagged = parts(msg.to, {"<sip:", p.channel, "@", domain, ">;tag=", msg.toTag});
        if (msg.method == "ACK") return tagged;
        return msg.method == "BYE" && (msg.contact.empty() || address(msg.contact, p.server)) &&
               (tagged || parts(msg.to, {"<", msg.uri, ">;tag=", msg.toTag}));
    }

    // Only SipCmdImpl's two complete UDP Play variants. In particular the
    // extra fmtp lines do not grant a second codec, port or media section.
    template<class Profile>
    bool offer(const Sip& msg, const Profile& p, PlayOffer& out) const {
        Text body = msg.body;
        auto prefix = [&](Text part) {
            if (body.substr(0, part.size()) != part) return false;
            body.remove_prefix(part.size());
            return true;
        };
        if (!prefix("v=0\r\no=") || !prefix(p.channel) || !prefix(" 0 0 IN IP4 ") ||
            !prefix(p.mediaIp) || !prefix("\r\ns=Play\r\nc=IN IP4 ") || !prefix(p.mediaIp) ||
            !prefix("\r\nt=0 0\r\nm=video ")) return false;
        uint32_t port;
        if (!Sip::number(Sip::take(body, ' '), port) || port < p.firstMediaPort || port > p.lastMediaPort)
            return false;
        constexpr Text standard =
            "RTP/AVP 96 97 98\r\na=recvonly\r\na=rtpmap:96 PS/90000\r\n"
            "a=rtpmap:97 MPEG4/90000\r\na=rtpmap:98 H264/90000\r\ny=";
        constexpr Text advanced =
            "RTP/AVP 96 126 125 99 34 98 97\r\na=recvonly\r\na=rtpmap:96 PS/90000\r\n"
            "a=fmtp:126 profile-level-id=42e01e\r\na=rtpmap:126 H264/90000\r\n"
            "a=rtpmap:125 H264S/90000\r\na=fmtp:125 profile-level-id=42e01e\r\n"
            "a=rtpmap:99 MP4V-ES/90000\r\na=fmtp:99 profile-level-id=3\r\n"
            "a=rtpmap:98 H264/90000\r\na=rtpmap:97 MPEG4/90000\r\ny=";
        if (!prefix(standard) && !prefix(advanced)) return false;
        uint32_t ssrc;
        const auto digits = body.substr(0, 10);
        if (body.size() != 12 || body.substr(10) != "\r\n" || digits.front() != '0' ||
            !Sip::number(digits, ssrc) || !ssrc ||
            !parts(msg.subject, {p.channel, ":", digits, ",", sipIp, ":0"})) return false;
        out = {ssrc, static_cast<uint16_t>(port), 96};
        return true;
    }
};

}  // namespace FastBee::Camera::Gb
#endif
