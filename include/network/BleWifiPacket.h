#pragma once
#include <stddef.h>
#include <string.h>

namespace FastBee {
// BLE accepts one flat object. Validate framing before ArduinoJson consumes it:
// no ignored suffixes, duplicate names, embedded NULs, ownership or product fields.
class BleWifiPacket {
public:
    static bool valid(const char* data, size_t length) {
        if (!data || !length || length > 512) return false;
        BleWifiPacket p{data, data + length};
        if (!p.take('{')) return false;
        unsigned seen = 0;
        for (;;) {
            const unsigned key = p.key();
            if (!key || (seen & key) || !p.take(':') || !p.value()) return false;
            seen |= key;
            if (!p.take(',')) break;
        }
        if (!(seen & 1) || !p.take('}')) return false;
        p.space();
        return p.it == p.end;
    }
private:
    BleWifiPacket(const char* first, const char* last) : it(first), end(last) {}
    const char *it, *end;
    void space() {
        while (it != end && (*it == ' ' || *it == '\t' || *it == '\r' || *it == '\n')) ++it;
    }
    bool take(char c) {
        space();
        if (it == end || *it != c) return false;
        ++it;
        return true;
    }
    unsigned key() {
        space();
        if (end - it >= 6 && !memcmp(it, "\"ssid\"", 6)) { it += 6; return 1; }
        if (end - it >= 10 && !memcmp(it, "\"password\"", 10)) { it += 10; return 2; }
        return 0;
    }
    bool hexUnit(unsigned& unit) {
        if (end - it < 4) return false;
        unit = 0;
        for (int i = 0; i < 4; ++i) {
            const char h = *it++;
            unit <<= 4;
            if (h >= '0' && h <= '9') unit += h - '0';
            else if (h >= 'A' && h <= 'F') unit += h - 'A' + 10;
            else if (h >= 'a' && h <= 'f') unit += h - 'a' + 10;
            else return false;
        }
        return true;
    }
    bool value() {
        if (!take('"')) return false;
        while (it < end) {
            const auto c = static_cast<unsigned char>(*it++);
            if (c == '"') return true;
            if (c < 32 || c == 127) return false;
            if (c >= 0x80) {
                // Reject stray continuation bytes, overlong forms, surrogates
                // and values outside the Unicode range before JSON decoding.
                if (c < 0xc2 || c > 0xf4) return false;
                const int count = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
                if (end - it < count) return false;
                const auto next = static_cast<unsigned char>(*it);
                if ((c == 0xe0 && next < 0xa0) || (c == 0xed && next >= 0xa0) ||
                    (c == 0xf0 && next < 0x90) || (c == 0xf4 && next >= 0x90)) return false;
                for (int i = 0; i < count; ++i)
                    if ((static_cast<unsigned char>(*it++) & 0xc0) != 0x80) return false;
                continue;
            }
            if (c != '\\') continue;
            if (it == end) return false;
            const char escaped = *it++;
            if (escaped == '\\' || escaped == '"' || escaped == '/') continue;
            unsigned unit;
            if (escaped != 'u' || !hexUnit(unit) || unit < 32 || unit == 127) return false;
            // A supplementary character may be sent as UTF-8 or two adjacent
            // JSON escapes. Never let a lone surrogate reach the decoder.
            if (unit >= 0xd800 && unit <= 0xdfff) {
                if (unit >= 0xdc00 || end - it < 6 || it[0] != '\\' || it[1] != 'u')
                    return false;
                it += 2;
                if (!hexUnit(unit) || unit < 0xdc00 || unit > 0xdfff) return false;
            }
        }
        return false;
    }
};
} // namespace FastBee
