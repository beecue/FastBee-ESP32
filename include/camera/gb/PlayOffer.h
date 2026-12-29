#pragma once

#include <cstdint>
#include <string_view>

namespace FastBee::Camera::Gb {

// A strict first profile: SIP source already authenticated by the transport,
// one IPv4 destination pinned by configuration, UDP, video PS at 90 kHz.
// Never return an address from untrusted SDP to the socket layer.
struct PlayOffer {
    uint32_t ssrc = 0;
    uint16_t port = 0;
    uint8_t payload = 0;

    static bool channelId(std::string_view id) {
        return id.size() == 20 && id.find_first_not_of("0123456789") == id.npos;
    }

    static bool parse(std::string_view subject, std::string_view channel,
                      std::string_view body, std::string_view allowedHost,
                      uint16_t lowPort, uint16_t highPort, PlayOffer& out) {
        if (!channelId(channel) || subject.size() > 128 || subject.size() < 22 ||
            subject.substr(0, 20) != channel || subject[20] != ':' ||
            subject.find_first_not_of("0123456789:,") != subject.npos ||
            body.size() > 2048 || body.substr(0, 5) != "v=0\r\n" ||
            !ipv4(allowedHost) || !lowPort || highPort < lowPort) return false;
        subject.remove_prefix(21);
        auto source = take(subject, ',');
        if (!digits(source) || source.size() > 10 || !channelId(take(subject, ':')) ||
            !digits(subject) || subject.size() > 10) return false;
        body.remove_prefix(5);
        PlayOffer candidate;
        bool play = false, address = false, recv = false, timing = false, origin = false;
        uint32_t formats = 0, mapped = 0;
        while (!body.empty()) {
            const auto end = body.find("\r\n");
            if (end == body.npos || end > 256 || end < 3 || body[1] != '=') return false;
            auto line = body.substr(0, end);
            body.remove_prefix(end + 2);
            for (unsigned char c : line) if (c < 32 || c > 126) return false;
            auto value = line.substr(2);
            switch (line[0]) {
                case 'o':
                    if (origin || play) return false;
                    origin = true;
                    break;
                case 's':
                    if (!origin || play || value != "Play") return false;
                    play = true;
                    break;
                case 't':
                    if (!play || timing || value != "0 0") return false;
                    timing = true;
                    break;
                case 'c':
                    if (!play || address || value.substr(0, 7) != "IN IP4 " ||
                        value.substr(7) != allowedHost) return false;
                    address = true;
                    break;
                case 'm': {
                    if (!timing || candidate.port || take(value, ' ') != "video") return false;
                    uint32_t port;
                    if (!number(take(value, ' '), port) || port < lowPort || port > highPort ||
                        take(value, ' ') != "RTP/AVP") return false;
                    candidate.port = static_cast<uint16_t>(port);
                    while (!value.empty()) {
                        uint32_t pt;
                        if (!number(take(value, ' '), pt) || pt < 96 || pt > 127) return false;
                        const uint32_t bit = 1U << (pt - 96);
                        if (formats & bit) return false;
                        formats |= bit;
                    }
                    break;
                }
                case 'a':
                    if (!candidate.port) return false;
                    if (value == "recvonly" && !recv) {
                        recv = true;
                    } else if (value.substr(0, 7) == "rtpmap:") {
                        value.remove_prefix(7);
                        uint32_t pt;
                        if (!number(take(value, ' '), pt) || pt < 96 || pt > 127 || value.empty())
                            return false;
                        const uint32_t bit = 1U << (pt - 96);
                        if (!(bit & formats) || (mapped & bit)) return false;
                        mapped |= bit;
                        if (value == "PS/90000") {
                            if (candidate.payload) return false;
                            candidate.payload = static_cast<uint8_t>(pt);
                        }
                    } else return false;
                    break;
                case 'y':
                    if (!candidate.port || candidate.ssrc || value.size() != 10 ||
                        value.front() != '0' || !number(value, candidate.ssrc) || !candidate.ssrc)
                        return false;
                    break;
                case 'f': break; // Optional format description; never used to select a codec.
                default: return false;
            }
        }
        if (!address || !recv || !candidate.ssrc || !candidate.payload) return false;
        out = candidate;
        return true;
    }

private:
    static std::string_view take(std::string_view& text, char separator) {
        const auto pos = text.find(separator);
        auto token = text.substr(0, pos);
        text.remove_prefix(pos == text.npos ? text.size() : pos + 1);
        return token;
    }
    static bool digits(std::string_view s) {
        return !s.empty() && s.find_first_not_of("0123456789") == s.npos;
    }
    static bool number(std::string_view text, uint32_t& n) {
        if (text.size() > 10 || !digits(text)) return false;
        n = 0;
        for (char c : text) {
            const unsigned d = c - '0';
            if (n > (UINT32_MAX - d) / 10) return false;
            n = n * 10 + d;
        }
        return true;
    }
public:
    static bool ipv4(std::string_view host) {
        if (host.empty() || host.size() > 15 || host.back() == '.') return false;
        for (int i = 0; i < 4; ++i) {
            const auto octet = take(host, '.');
            uint32_t n;
            if ((octet.size() > 1 && octet.front() == '0') || !number(octet, n) || n > 255 ||
                (!i && (!n || n == 127 || n >= 224))) return false;
        }
        return host.empty();
    }
};

}  // namespace FastBee::Camera::Gb
