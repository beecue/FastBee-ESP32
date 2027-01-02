#pragma once

#include <cstdint>
#include <cstdio>
#include <string_view>

namespace FastBee::Camera::Gb {

// Restricted single-hop UDP profile. All views borrow exactly one datagram.
struct Sip {
    using Text = std::string_view;
    static constexpr size_t MaxBytes = 3072;
    Text method, uri, via, from, to, call, subject, type, body, branch, fromTag, toTag;
    Text challenge, expires, contact;
    uint32_t sequence = 0, status = 0;

    static bool same(Text a, Text b) {
        if (a.size() != b.size()) return false;
        auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? c + 32 : int(c); };
        for (size_t i = 0; i < a.size(); ++i) if (lower(a[i]) != lower(b[i])) return false;
        return true;
    }

    static bool number(Text s, uint32_t& value) {
        if (s.empty() || s.size() > 10) return false;
        value = 0;
        for (char c : s) {
            if (c < '0' || c > '9' || value > (UINT32_MAX - unsigned(c - '0')) / 10) return false;
            value = 10 * value + (c - '0');
        }
        return true;
    }

    static bool token(Text s, size_t max) {
        return !s.empty() && s.size() <= max &&
               s.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz-.!%*_+~'") == s.npos;
    }

    static bool target(Text uri, Text id) {
        return id.size() == 20 && uri.size() > 25 && uri.substr(0, 4) == "sip:" &&
               uri.substr(4, 20) == id && uri[24] == '@' &&
               uri.substr(25).find_first_not_of(
                   "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.:-") == Text::npos;
    }

    static bool identity(Text header, Text id) {
        if (header.empty() || header.front() != '<') return false;
        header.remove_prefix(1);
        const auto end = header.find('>');
        return end != header.npos && target(header.substr(0, end), id) &&
               (end + 1 == header.size() || header.substr(end + 1, 5) == ";tag=");
    }

    static Text take(Text& s, char delimiter) {
        const auto n = s.find(delimiter);
        const auto part = s.substr(0, n);
        s.remove_prefix(n == s.npos ? s.size() : n + 1);
        return part;
    }

    static Text trim(Text s) {
        while (!s.empty() && s.front() == ' ') s.remove_prefix(1);
        while (!s.empty() && s.back() == ' ') s.remove_suffix(1);
        return s;
    }

    // Fail on duplicate parameters, including mixed-case aliases.
    static bool parameter(Text header, Text key, Text& result) {
        take(header, ';');
        while (!header.empty()) {
            auto param = trim(take(header, ';'));
            if (!same(trim(take(param, '=')), key)) continue;
            if (!result.empty() || !token(param, 80)) return false;
            result = param;
        }
        return true;
    }

    bool parse(Text data, bool javaQuery = false) {
        *this = {};
        if (data.size() > MaxBytes || data.find('\0') != data.npos) return false;
        auto line = [&](Text& text) {
            const auto end = data.find("\r\n");
            if (end == data.npos || end > 512) return false;
            text = data.substr(0, end);
            for (unsigned char c : text) if (c < 32 || c >= 127) return false;
            data.remove_prefix(end + 2);
            return true;
        };
        Text first;
        if (!line(first)) return false;
        const auto verb = take(first, ' ');
        if (verb == "SIP/2.0") {
            const auto code = take(first, ' ');
            if (code.size() != 3 || !number(code, status) || status < 100 || status > 699) return false;
        } else {
            uri = take(first, ' ');
            if (first != "SIP/2.0" || uri.substr(0, 4) != "sip:" || uri.size() > 128) return false;
        }
        Text cseq, size;
        bool authorization = false;
        for (unsigned i = 0; ; ++i) {
            Text field;
            if (i > 32 || !line(field)) return false;
            if (field.empty()) break;
            const auto name = take(field, ':');
            field = trim(field);
            if (!token(name, 48) || name.size() == 1 || field.empty()) return false;
            Text* dest = nullptr;
            if (same(name, "Via")) dest = &via;
            else if (same(name, "From")) dest = &from;
            else if (same(name, "To")) dest = &to;
            else if (same(name, "Call-ID")) dest = &call;
            else if (same(name, "CSeq")) dest = &cseq;
            else if (same(name, "Subject")) dest = &subject;
            else if (same(name, "Content-Type")) dest = &type;
            else if (same(name, "Content-Length")) dest = &size;
            else if (same(name, "WWW-Authenticate")) {
                if (!status) return false;
                dest = &challenge;
            } else if (same(name, "Authorization")) {
                // Registrar also parses its own signed REGISTER for response
                // correlation. Never retain credentials on play transactions.
                if (status || verb != "REGISTER" || authorization) return false;
                authorization = true;
            } else if (same(name, "Proxy-Authorization") || same(name, "Proxy-Authenticate") ||
                       (!status && same(name, "Authentication-Info"))) return false;
            else if (same(name, "Expires")) dest = &expires;
            else if (same(name, "Contact")) dest = &contact;
            else if (same(name, "Content-Encoding") || same(name, "Require") ||
                     same(name, "Record-Route") || same(name, "Route")) return false;
            if (dest) {
                if (!dest->empty()) return false;
                *dest = field;
            }
        }
        uint32_t bytes;
        if (!number(size, bytes) || bytes != data.size() || bytes > 2048 ||
            !number(take(cseq, ' '), sequence) || sequence > 0x7fffffff ||
            !token(cseq, 16) || (!status && cseq != verb)) return false;
        method = cseq;
        body = data;
        if (call.empty() || call.size() > 96 || call.find_first_of(" ,;") != call.npos ||
            via.size() > 192 || via.substr(0, 12) != "SIP/2.0/UDP " || via.find(',') != via.npos ||
            from.empty() || to.empty() || from.size() > 160 || to.size() > 160 ||
            !parameter(via, "branch", branch) ||
            !parameter(from, "tag", fromTag) || fromTag.empty() ||
            !parameter(to, "tag", toTag)) return false;
        if (branch.substr(0, 7) != "z9hG4bK") {
#if FASTBEE_JC_V3_GB
            if (!javaQuery || status || method != "MESSAGE" ||
                (branch != "ViaDeviceInfoBranch" && branch != "ViaCatalogBranch")) return false;
#else
            (void)javaQuery;
            return false;
#endif
        }
        return !bytes || !type.empty();
    }
};

// A failed construction never exposes a truncated request or response.
template<size_t N>
class SipBuffer {
public:
    using Text = Sip::Text;
    void reset() { length_ = 0; }
    void erase() {
        volatile char* dst = bytes_;
        const size_t n = length_ > N ? N : length_;
        for (size_t i = 0; i < n; ++i) dst[i] = 0;
        reset();
    }
    void add(Text part) {
        if (length_ > N || part.size() > N - length_) { length_ = N + 1; return; }
        if (!part.empty()) part.copy(bytes_ + length_, part.size());
        length_ += part.size();
    }
    void add(uint32_t n) {
        char decimal[11];
        const int len = std::snprintf(decimal, sizeof(decimal), "%lu", static_cast<unsigned long>(n));
        if (len > 0) add(Text(decimal, len));
    }
    void header(Text key, Text value) {
        add(key); add(": "); add(value); add("\r\n");
    }
    void finish(Text type = {}, Text body = {}) {
        if (!body.empty()) header("Content-Type", type);
        add("Content-Length: "); add(static_cast<uint32_t>(body.size())); add("\r\n\r\n"); add(body);
    }
    Text view() const { return length_ <= N ? Text(bytes_, length_) : Text{}; }

private:
    char bytes_[N]{};
    size_t length_ = 0;
};

}  // namespace FastBee::Camera::Gb
