#pragma once

#include <string>
#include <string_view>
#include <utility>
#ifdef _WIN32
#include <windows.h>
#else
#include <iconv.h>
#endif
#include "camera/gb/Endpoint.h"

namespace JcGateway {

// One configured FastBee Java SIP peer. Only the SIP socket uses this codec.
// Keep the shared Registrar, Digest, PlayDialog and connected RTP socket in
// charge of authentication, dialog state, destination checks and media.
class JavaSip {
    using Sip = FastBee::Camera::Gb::Sip;
    using Text = std::string_view;
    using String = std::string;
    const String server_, device_, channel_, domain_, sipIp_, mediaIp_, local_, peer_, contact_;
    const uint16_t first_, last_;

    // Keep only transaction identifiers. Never cache a signed REGISTER.
    struct Transaction {
        String call, branch, method, from, to;
        uint32_t sequence = 0, started = 0;
        bool matches(const Sip& msg) const {
            return msg.call == call && msg.sequence == sequence && msg.branch == branch &&
                   msg.method == method && msg.from == from &&
                   msg.to.substr(0, msg.to.find(';')) == to;
        }
    } pending_;
    // MessageInvokerImpl can send DeviceInfo, Catalog and an unrelated
    // subscription back-to-back. Registrar has one outstanding XML slot.
    String queued_;
    uint32_t queuedAt_ = 0;
    bool registered_ = false;
    String replyVia_, replyTo_, replyCall_;

    static bool digits(Text s, size_t length) {
        return s.size() == length && s.find_first_not_of("0123456789") == Text::npos;
    }
    static String address(const String& user, const String& host) {
        return "<sip:" + user + "@" + host + ">";
    }
    static bool replaceHeader(String& packet, Text key, const String& value) {
        size_t pos = packet.find("\r\n");
        while (pos != String::npos) {
            pos += 2;
            const auto end = packet.find("\r\n", pos);
            if (end == String::npos || pos == end) return false;
            Text line(packet.data() + pos, end - pos);
            if (Sip::same(Sip::take(line, ':'), key)) {
                packet.replace(pos, end - pos, String(key) + ": " + value);
                return true;
            }
            pos = end;
        }
        return false;
    }

    // NIST may omit a To-tag on a non-dialog transaction. This internal tag
    // is used only after matching an outstanding client transaction. No
    // request tag or INVITE response is synthesized here.
    bool response(String& packet, const Sip& msg) {
        if (!pending_.matches(msg)) return false;
        if (msg.status == 401 && msg.method == "REGISTER" &&
            Sip::same(msg.challenge.substr(0, 7), "Digest ")) {
            // DigestAuthUtil explicitly sets opaque="". Permit that single
            // empty optional field only. Shared Digest verifies all others.
            Text rest = msg.challenge.substr(7);
            String challenge;
            bool opaque = false, removed = false;
            while (!rest.empty()) {
                Text item = Sip::trim(Sip::take(rest, ','));
                Text value = item;
                const auto key = Sip::trim(Sip::take(value, '='));
                if (item.empty() || value.empty()) return false;
                if (Sip::same(key, "opaque")) {
                    if (opaque) return false;
                    opaque = true;
                    if (Sip::trim(value) == "\"\"") { removed = true; continue; }
                }
                challenge += challenge.empty() ? "Digest " : ", ";
                challenge += item;
            }
            if (removed && !replaceHeader(packet, "WWW-Authenticate", challenge)) return false;
        }
        if (msg.toTag.empty() && !replaceHeader(packet, "To", pending_.to + ";tag=fb-java-txn")) return false;
        if (msg.status >= 200) pending_ = {};
        return true;
    }

    bool invite(String& packet, const Sip& msg) const {
        if (msg.uri != "sip:" + channel_ + "@" + local_ ||
            msg.from != address(server_, domain_) + ";tag=play" ||
            msg.to != address(channel_, domain_) || msg.contact != contact_ ||
            !Sip::same(msg.type, "application/sdp")) return false;
        // Accept only the two UDP Play offers built by SipCmdImpl. Do not
        // strip arbitrary SDP attributes, extra media sections or destinations.
        Text body = msg.body;
        const String prefix = "v=0\r\no=" + channel_ + " 0 0 IN IP4 " + mediaIp_ +
            "\r\ns=Play\r\nc=IN IP4 " + mediaIp_ + "\r\nt=0 0\r\nm=video ";
        if (body.substr(0, prefix.size()) != prefix) return false;
        body.remove_prefix(prefix.size());
        const auto portText = Sip::take(body, ' ');
        uint32_t port;
        if (!Sip::number(portText, port) || port < first_ || port > last_) return false;
        constexpr Text standard =
            "RTP/AVP 96 97 98\r\na=recvonly\r\na=rtpmap:96 PS/90000\r\n"
            "a=rtpmap:97 MPEG4/90000\r\na=rtpmap:98 H264/90000\r\ny=";
        constexpr Text advanced =
            "RTP/AVP 96 126 125 99 34 98 97\r\na=recvonly\r\na=rtpmap:96 PS/90000\r\n"
            "a=fmtp:126 profile-level-id=42e01e\r\na=rtpmap:126 H264/90000\r\n"
            "a=rtpmap:125 H264S/90000\r\na=fmtp:125 profile-level-id=42e01e\r\n"
            "a=rtpmap:99 MP4V-ES/90000\r\na=fmtp:99 profile-level-id=3\r\n"
            "a=rtpmap:98 H264/90000\r\na=rtpmap:97 MPEG4/90000\r\ny=";
        if (body.substr(0, standard.size()) == standard) body.remove_prefix(standard.size());
        else if (body.substr(0, advanced.size()) == advanced) body.remove_prefix(advanced.size());
        else return false;
        const auto ssrc = body.substr(0, 10);
        uint32_t number;
        if (!digits(ssrc, 10) || ssrc.front() != '0' || body.substr(10) != "\r\n" ||
            !Sip::number(ssrc, number) || !number ||
            msg.subject != channel_ + ":" + String(ssrc) + "," + sipIp_ + ":0") return false;
        const String canonical = prefix + String(portText) +
            " RTP/AVP 96\r\na=recvonly\r\na=rtpmap:96 PS/90000\r\ny=" + String(ssrc) + "\r\n";
        packet.resize(packet.size() - msg.body.size());
        if (!replaceHeader(packet, "Subject", channel_ + ":" + String(ssrc) + "," + server_ + ":0") ||
            !replaceHeader(packet, "Content-Length", std::to_string(canonical.size()))) return false;
        packet += canonical;
        return true;
    }

    bool dialogRequest(const Sip& msg) const {
        if (msg.uri != "sip:" + channel_ + "@" + local_ || !msg.body.empty() ||
            msg.from != address(server_, domain_) + ";tag=play") return false;
        if (msg.method == "CANCEL") return msg.to == address(channel_, domain_);
        // Pass the original tag to PlayDialog for exact dialog and duplicate
        // matching. Never infer it from a timestamp, Call-ID or source IP.
        if (msg.toTag.substr(0, 2) != "fb") return false;
        const String tag = ";tag=" + String(msg.toTag);
        if (msg.method == "ACK") return msg.to == address(channel_, domain_) + tag;
        return msg.method == "BYE" && (msg.contact.empty() || msg.contact == contact_) &&
               (msg.to == address(channel_, domain_) + tag || msg.to == address(channel_, local_) + tag);
    }

    static bool encodeXml(Text utf8, String& result) {
        if (utf8.empty() || utf8.size() > 2048) return false;
        char bytes[2048];
#ifdef _WIN32
        // Python additionally verifies that the name is representable in
        // GB2312. Reject best-fit substitutions rather than changing names.
        wchar_t wide[2048];
        const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                                          static_cast<int>(utf8.size()), wide, 2048);
        BOOL replaced = FALSE;
        const int used = n > 0 ? WideCharToMultiByte(936, WC_NO_BEST_FIT_CHARS, wide, n, bytes,
                                                     sizeof(bytes), nullptr, &replaced) : 0;
        if (!used || replaced) return false;
#else
        iconv_t converter = iconv_open("GB2312", "UTF-8");
        if (converter == (iconv_t)-1) return false;
        String input(utf8);
        char *src = input.data(), *dest = bytes;
        size_t remaining = input.size(), room = sizeof(bytes);
        const auto converted = iconv(converter, &src, &remaining, &dest, &room);
        iconv_close(converter);
        if (converted != 0 || remaining) return false;
        const auto used = sizeof(bytes) - room;
#endif
        result.assign(bytes, used);
        return true;
    }

    static bool xmlMessage(Text packet, const Sip& msg, String& wire) {
        String xml(msg.body), encoded;
        const auto encoding = xml.find("encoding=\"UTF-8\"");
        if (encoding == String::npos) return false;
        xml.replace(encoding, sizeof("encoding=\"UTF-8\"") - 1, "encoding=\"GB2312\"");
        if (xml.find("<CmdType>DeviceInfo</CmdType>") != String::npos) {
            const auto end = xml.find("</Result>");
            if (end == String::npos) return false;
            xml.insert(end + 9, "<DeviceName>JC7</DeviceName><Manufacturer>FastBee</Manufacturer>"
                                "<Model>JC1060P470C</Model>");
        }
        if (!encodeXml(xml, encoded)) return false;
        wire.assign(packet.substr(0, packet.size() - msg.body.size()));
        if (!replaceHeader(wire, "Content-Length", std::to_string(encoded.size()))) return false;
        wire += encoded;
        return wire.size() <= Sip::MaxBytes;
    }

public:
    JavaSip(const char* server, const char* device, const char* channel, const char* domain,
            const char* local, uint16_t sipPort, const char* sipIp, uint16_t serverPort,
            const char* mediaIp, uint16_t first, uint16_t last)
        : server_(server), device_(device), channel_(channel), domain_(domain), sipIp_(sipIp), mediaIp_(mediaIp),
          local_(String(local) + ":" + std::to_string(sipPort)),
          peer_(sipIp_ + ":" + std::to_string(serverPort)), contact_(address(server_, peer_)),
          first_(first), last_(last) {}

    void state(bool registered) {
        registered_ = registered;
        if (!registered) queued_.clear();
    }

    // Input views always refer to the unmodified packet. Only the resulting
    // copy is passed to Endpoint, where the whole packet is parsed again.
    bool incoming(Text raw, uint32_t now, String& packet) {
        replyCall_.clear();
        replyVia_.clear();
        replyTo_.clear();
        const Text original = raw;
        packet.assign(raw);
        String parsed;
        if (raw.substr(0, 8) == "MESSAGE ") {
            // The two historical JAIN MESSAGE branches may lack the magic
            // cookie. Keep the real Via for the transaction's wire response.
            const auto at = raw.find(";branch=Via");
            if (at != Text::npos && at < raw.find("\r\n\r\n")) {
                const auto end = raw.find_first_of(";\r", at + 8);
                const auto branch = raw.substr(at + 8, end - at - 8);
                if (branch != "ViaDeviceInfoBranch" && branch != "ViaCatalogBranch") return false;
                packet.insert(at + 8, "z9hG4bK");
                parsed = packet;
                raw = parsed;
            }
        }
        Sip msg;
        if (!msg.parse(raw)) return false;
        if (msg.status) return response(packet, msg);
        if (!registered_) return false;
        if (msg.method == "INVITE") return invite(packet, msg);
        if (msg.method == "BYE" || msg.method == "ACK" || msg.method == "CANCEL")
            return dialogRequest(msg);
        if (msg.method != "MESSAGE" || !Sip::same(msg.type, "application/manscdp+xml") ||
            msg.uri != "sip:" + device_ + "@" + local_ ||
            msg.from.substr(0, msg.from.find(';')) != contact_ ||
            msg.to.substr(0, msg.to.find(';')) != address(device_, local_)) return false;
        const bool info = msg.fromTag == "FromDeviceInfoTag";
        if ((info && (msg.toTag != "ToDeviceInfoTag" ||
                      msg.body.find("<CmdType>DeviceInfo</CmdType>") == Text::npos)) ||
            (!info && (msg.fromTag != "FromCatalogTag" || !msg.toTag.empty() ||
                       msg.body.find("<CmdType>Catalog</CmdType>") == Text::npos))) return false;
        if (!parsed.empty()) {
            if (msg.branch != (info ? "z9hG4bKViaDeviceInfoBranch" : "z9hG4bKViaCatalogBranch")) return false;
            replyVia_ = msg.via;
            const auto branchAt = replyVia_.find(";branch=z9hG4bKVia");
            if (branchAt == String::npos) return false;
            replyVia_.erase(branchAt + 8, 7);
        }
        replyCall_ = msg.call;
        if (info) {
            replyTo_ = msg.to;
            if (!replaceHeader(packet, "To", address(device_, local_))) return false;
        }
        if (!pending_.call.empty() && now - pending_.started < 5000) {
            FastBee::Camera::Gb::Messages validator;
            if (queued_.empty() && !validator.respond(msg.body, {device_, channel_, "JC7", true}).empty()) {
                queued_.assign(original);
                queuedAt_ = now;
            }
            return false;
        }
        return true;
    }

    // Give live control datagrams (especially BYE) priority over any held
    // read-only XML request. A queued request never supplants a socket read.
    Text nextDatagram(Text live, uint32_t now, String& out) {
        if (!live.empty() || queued_.empty()) return live;
        if (now - queuedAt_ >= 5000) { queued_.clear(); return {}; }
        if (!pending_.call.empty() && now - pending_.started < 5000) return {};
        out = std::move(queued_);
        queued_.clear();
        return out;
    }

    template<class Send>
    bool outgoing(Text packet, uint32_t now, Send&& send) {
        Sip msg;
        if (!msg.parse(packet)) return false;
        String wire;
        if (!msg.status) {
            if (msg.method == "MESSAGE" && !xmlMessage(packet, msg, wire)) return false;
            if (!pending_.matches(msg))
                pending_ = {String(msg.call), String(msg.branch), String(msg.method), String(msg.from),
                            String(msg.to), msg.sequence, now};
        } else if (msg.call == replyCall_ && msg.method == "MESSAGE") {
            wire.assign(packet);
            if (!replyVia_.empty() && !replaceHeader(wire, "Via", replyVia_)) return false;
            if (!replyTo_.empty() && !replaceHeader(wire, "To", replyTo_)) return false;
        }
        return send(wire.empty() ? packet : Text(wire));
    }
};

} // namespace JcGateway
