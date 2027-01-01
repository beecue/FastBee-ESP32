#pragma once

#include "Sip.h"
#include "PlayOffer.h"
#include <initializer_list>

namespace FastBee::Camera::Gb {

// One instance per account and registrar generation. The caller pins both
// realm and algorithm. A challenge cannot select a weaker profile.
class Digest {
public:
    using Text = Sip::Text;
    enum class Mode { Sha256, Md5Auth, LegacyMd5 };
    struct Policy {
        Text realm;
        Mode mode = Mode::Sha256;
#if FASTBEE_JC_V3_GB
        bool javaUdp = false;
#endif
    };
    using Output = SipBuffer<480>;

    // Only used synchronously. No ownership of passwords, HA1 or headers.
    template<class Crypto>
    bool authorize(Policy policy, Text challenge, Text method, Text uri, Text device,
                   Text password, Crypto& crypto, Output& out) {
        out.erase();
        Fields f;
        if (method != "REGISTER" || !PlayOffer::channelId(device) ||
            uri.size() <= 25 || uri.size() > 128 || !Sip::target(uri, uri.substr(4, 20)) ||
            !PlayOffer::channelId(uri.substr(4, 20)) || password.empty() || password.size() > 128 ||
            !parse(challenge, f, policy) || f.realm != policy.realm) return false;

        const bool sha = policy.mode == Mode::Sha256;
        const bool legacy = policy.mode == Mode::LegacyMd5;
        if (!sha && !legacy && policy.mode != Mode::Md5Auth) return false;
        const Text algorithm = sha ? "SHA-256" : "MD5";
        if (f.algorithm.empty() ? sha : !Sip::same(f.algorithm, algorithm)) return false;
        if (legacy ? !f.qop.empty() : !hasAuth(f.qop)) return false;

        const bool repeated = nonce_.view() == f.nonce;
        if (repeated && (legacy || count_ == UINT32_MAX)) return false;
        const uint32_t count = repeated ? count_ + 1 : 1;
        char nc[9];
        std::snprintf(nc, sizeof(nc), "%08lx", static_cast<unsigned long>(count));
        Temporary<32> cnonce;
        if (!legacy) {
            unsigned char random[16]{};
            if (!crypto.random(random, sizeof(random))) return false;
            hex(random, sizeof(random), cnonce.b);
        }

        Temporary<64> ha1, ha2, response;
        auto hash = [&](std::initializer_list<Text> pieces, Temporary<64>& dest) {
            Temporary<400> input;
            bool first = true;
            for (auto s : pieces) {
                if (!first) input.b.add(":");
                input.b.add(s);
                first = false;
            }
            unsigned char bytes[32]{};
            const bool ok = !input.b.view().empty() && crypto.hash(sha, input.b.view(), bytes);
            if (ok) hex(bytes, sha ? 32 : 16, dest.b);
            volatile unsigned char* ptr = bytes;
            for (size_t i = 0; i < sizeof(bytes); ++i) ptr[i] = 0;
            return ok;
        };
        if (!hash({device, f.realm, password}, ha1) || !hash({method, uri}, ha2)) return false;
        if (legacy) {
            if (!hash({ha1.b.view(), f.nonce, ha2.b.view()}, response)) return false;
        } else if (!hash({ha1.b.view(), f.nonce, nc, cnonce.b.view(), "auth", ha2.b.view()}, response)) {
            return false;
        }

        out.add("Digest username=\""); out.add(device);
        out.add("\", realm=\""); out.add(f.realm);
        out.add("\", nonce=\""); out.add(f.nonce);
        out.add("\", uri=\""); out.add(uri);
        out.add("\", response=\""); out.add(response.b.view());
        out.add("\", algorithm="); out.add(algorithm);
        if (!legacy) {
            out.add(", qop=auth, nc="); out.add(nc);
            out.add(", cnonce=\""); out.add(cnonce.b.view()); out.add("\"");
        }
        if (!f.opaque.empty()) {
            out.add(", opaque=\""); out.add(f.opaque); out.add("\"");
        }
        if (out.view().empty()) { out.erase(); return false; }
        nonce_.reset();
        nonce_.add(f.nonce);
        count_ = count;
        return true;
    }

private:
    template<size_t N>
    struct Temporary {
        SipBuffer<N> b;
        ~Temporary() { b.erase(); }
    };
    template<size_t N>
    static void hex(const unsigned char* data, size_t size, SipBuffer<N>& dst) {
        constexpr char digits[] = "0123456789abcdef";
        for (size_t i = 0; i < size; ++i) {
            const char pair[] = {digits[data[i] >> 4], digits[data[i] & 15]};
            dst.add(Text(pair, 2));
        }
    }
    struct Fields { Text realm, nonce, algorithm, qop, opaque, stale, charset; };
    static bool hasAuth(Text list) {
        bool found = false;
        if (list.empty() || list.back() == ',') return false;
        while (!list.empty()) {
            const auto token = Sip::trim(Sip::take(list, ','));
            if (Sip::same(token, "auth") && !found) found = true;
            else if (!Sip::same(token, "auth-int")) return false;
        }
        return found;
    }

    static bool parse(Text data, Fields& f, Policy policy) {
#if FASTBEE_JC_V3_GB
        bool opaqueSeen = false;
#else
        (void)policy;
#endif
        if (data.size() > 480 || !Sip::same(data.substr(0, 7), "Digest ")) return false;
        data.remove_prefix(7);
        for (unsigned char c : data) if (c < 32 || c >= 127 || c == '\\') return false;
        while (!data.empty()) {
            const auto name = Sip::trim(Sip::take(data, '='));
            data = Sip::trim(data);
            if (data.empty()) return false;
            const bool quoted = data.front() == '"';
            Text value;
            if (quoted) {
                data.remove_prefix(1);
                const auto end = data.find('"');
                if (end == Text::npos) return false;
                value = data.substr(0, end);
                data = Sip::trim(data.substr(end + 1));
            } else {
                const auto end = data.find(',');
                value = Sip::trim(data.substr(0, end));
                if (!Sip::token(value, 32)) return false;
                data.remove_prefix(end == Text::npos ? data.size() : end);
            }
            if (value.size() > 128) return false;
#if FASTBEE_JC_V3_GB
            // FastBee Java's DigestAuthUtil explicitly sets opaque="".
            // Do not permit empty fields on any other peer or algorithm.
            const bool opaque = Sip::same(name, "opaque") && quoted;
            if (opaque && opaqueSeen) return false;
            if (opaque) opaqueSeen = true;
            if (value.empty() && !(opaque && policy.javaUdp && policy.mode == Mode::LegacyMd5))
                return false;
#else
            if (value.empty()) return false;
#endif
            Text* field = nullptr;
            if (Sip::same(name, "realm") && quoted && value.size() <= 64 &&
                value.find(':') == Text::npos) field = &f.realm;
            else if (Sip::same(name, "nonce") && quoted) field = &f.nonce;
            else if (Sip::same(name, "algorithm")) field = &f.algorithm;
            else if (Sip::same(name, "qop")) field = &f.qop;
            else if (Sip::same(name, "opaque") && quoted) field = &f.opaque;
            else if (Sip::same(name, "charset") && Sip::same(value, "UTF-8")) field = &f.charset;
            else if (Sip::same(name, "stale") &&
                     (Sip::same(value, "true") || Sip::same(value, "false"))) field = &f.stale;
            if (!field || !field->empty()) return false;
            *field = value;
            if (!data.empty()) {
                if (data.front() != ',') return false;
                data = Sip::trim(data.substr(1));
                if (data.empty()) return false;
            }
        }
        return !f.realm.empty() && !f.nonce.empty();
    }

    SipBuffer<128> nonce_;
    uint32_t count_ = 0;
};

}  // namespace FastBee::Camera::Gb
