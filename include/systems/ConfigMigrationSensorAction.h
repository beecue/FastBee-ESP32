#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace FastBee { namespace ConfigMigration {

constexpr size_t MigrationSensorActionMaxBytes = 1024;

struct MigrationSensorActionFields {
    char channelField[65] = {};
    char unit[33] = {};
    char dataField[65] = {};
    char sensorCategory[33] = {};
};

class MigrationSensorActionParser {
    struct SelectedField {
        char* data = nullptr;
        size_t capacity = 0;
    };

    const unsigned char* next_;
    const unsigned char* end_;
    MigrationSensorActionFields& fields_;
    bool overflow_ = false;

    void whitespace() {
        while (next_ != end_ && (*next_ == ' ' || *next_ == '\t' || *next_ == '\r' || *next_ == '\n')) ++next_;
    }

    bool consume(unsigned char expected) {
        whitespace();
        if (next_ == end_ || *next_ != expected) return false;
        ++next_;
        return true;
    }

    static void append(unsigned char value, char* output, size_t capacity, size_t& length, bool& overflow) {
        if (output) {
            if (length + 1 < capacity) {
                output[length] = static_cast<char>(value);
                output[length + 1] = '\0';
            } else {
                overflow = true;
            }
        }
        ++length;
    }

    static void appendCodepoint(uint32_t codepoint, char* output, size_t capacity,
                                size_t& length, bool& overflow) {
        if (!codepoint && output) {
            overflow = true;
            ++length;
            return;
        }
        if (codepoint <= 0x7F) {
            append(static_cast<unsigned char>(codepoint), output, capacity, length, overflow);
        } else if (codepoint <= 0x7FF) {
            append(static_cast<unsigned char>(0xC0 | (codepoint >> 6)), output, capacity, length, overflow);
            append(static_cast<unsigned char>(0x80 | (codepoint & 0x3F)), output, capacity, length, overflow);
        } else if (codepoint <= 0xFFFF) {
            append(static_cast<unsigned char>(0xE0 | (codepoint >> 12)), output, capacity, length, overflow);
            append(static_cast<unsigned char>(0x80 | ((codepoint >> 6) & 0x3F)), output, capacity, length, overflow);
            append(static_cast<unsigned char>(0x80 | (codepoint & 0x3F)), output, capacity, length, overflow);
        } else {
            append(static_cast<unsigned char>(0xF0 | (codepoint >> 18)), output, capacity, length, overflow);
            append(static_cast<unsigned char>(0x80 | ((codepoint >> 12) & 0x3F)), output, capacity, length, overflow);
            append(static_cast<unsigned char>(0x80 | ((codepoint >> 6) & 0x3F)), output, capacity, length, overflow);
            append(static_cast<unsigned char>(0x80 | (codepoint & 0x3F)), output, capacity, length, overflow);
        }
    }

    bool hex4(uint32_t& value) {
        if (static_cast<size_t>(end_ - next_) < 4) return false;
        value = 0;
        for (uint8_t i = 0; i < 4; ++i) {
            const unsigned char c = *next_++;
            value <<= 4;
            if (c >= '0' && c <= '9') value |= c - '0';
            else if (c >= 'a' && c <= 'f') value |= c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') value |= c - 'A' + 10;
            else return false;
        }
        return true;
    }

    bool string(char* output, size_t capacity, size_t& length, bool& overflow) {
        if (next_ == end_ || *next_ != '"') return false;
        ++next_;
        length = 0;
        if (output && capacity) output[0] = '\0';
        while (next_ != end_) {
            const unsigned char c = *next_;
            if (c == '"') {
                ++next_;
                return true;
            }
            if (c < 0x20) return false;
            if (c == '\\') {
                ++next_;
                if (next_ == end_) return false;
                const unsigned char escaped = *next_++;
                unsigned char simple = 0;
                switch (escaped) {
                    case '"': simple = '"'; break;
                    case '\\': simple = '\\'; break;
                    case '/': simple = '/'; break;
                    case 'b': simple = '\b'; break;
                    case 'f': simple = '\f'; break;
                    case 'n': simple = '\n'; break;
                    case 'r': simple = '\r'; break;
                    case 't': simple = '\t'; break;
                    case 'u': {
                        uint32_t codepoint = 0;
                        if (!hex4(codepoint)) return false;
                        if (codepoint >= 0xD800 && codepoint <= 0xDBFF) {
                            if (static_cast<size_t>(end_ - next_) < 6 || next_[0] != '\\' || next_[1] != 'u') return false;
                            next_ += 2;
                            uint32_t low = 0;
                            if (!hex4(low) || low < 0xDC00 || low > 0xDFFF) return false;
                            codepoint = 0x10000 + ((codepoint - 0xD800) << 10) + (low - 0xDC00);
                        } else if (codepoint >= 0xDC00 && codepoint <= 0xDFFF) {
                            return false;
                        }
                        appendCodepoint(codepoint, output, capacity, length, overflow);
                        continue;
                    }
                    default: return false;
                }
                append(simple, output, capacity, length, overflow);
                continue;
            }
            if (c < 0x80) {
                append(c, output, capacity, length, overflow);
                ++next_;
                continue;
            }
            uint8_t bytes = 0;
            uint32_t codepoint = 0;
            uint32_t minimum = 0;
            if (c >= 0xC2 && c <= 0xDF) {
                bytes = 2; codepoint = c & 0x1F; minimum = 0x80;
            } else if (c >= 0xE0 && c <= 0xEF) {
                bytes = 3; codepoint = c & 0x0F; minimum = 0x800;
            } else if (c >= 0xF0 && c <= 0xF4) {
                bytes = 4; codepoint = c & 0x07; minimum = 0x10000;
            } else {
                return false;
            }
            if (static_cast<size_t>(end_ - next_) < bytes) return false;
            for (uint8_t i = 1; i < bytes; ++i) {
                if ((next_[i] & 0xC0) != 0x80) return false;
                codepoint = (codepoint << 6) | (next_[i] & 0x3F);
            }
            if (codepoint < minimum || codepoint > 0x10FFFF ||
                (codepoint >= 0xD800 && codepoint <= 0xDFFF)) return false;
            for (uint8_t i = 0; i < bytes; ++i) append(next_[i], output, capacity, length, overflow);
            next_ += bytes;
        }
        return false;
    }

    bool literal(const char* text, size_t length) {
        if (static_cast<size_t>(end_ - next_) < length || std::memcmp(next_, text, length) != 0) return false;
        next_ += length;
        return true;
    }

    bool number() {
        if (next_ != end_ && *next_ == '-') ++next_;
        if (next_ == end_) return false;
        if (*next_ == '0') {
            ++next_;
            if (next_ != end_ && *next_ >= '0' && *next_ <= '9') return false;
        } else {
            if (*next_ < '1' || *next_ > '9') return false;
            do { ++next_; } while (next_ != end_ && *next_ >= '0' && *next_ <= '9');
        }
        if (next_ != end_ && *next_ == '.') {
            ++next_;
            if (next_ == end_ || *next_ < '0' || *next_ > '9') return false;
            do { ++next_; } while (next_ != end_ && *next_ >= '0' && *next_ <= '9');
        }
        if (next_ != end_ && (*next_ == 'e' || *next_ == 'E')) {
            ++next_;
            if (next_ != end_ && (*next_ == '+' || *next_ == '-')) ++next_;
            if (next_ == end_ || *next_ < '0' || *next_ > '9') return false;
            do { ++next_; } while (next_ != end_ && *next_ >= '0' && *next_ <= '9');
        }
        return true;
    }

    SelectedField selectedField(const char* key, size_t length) {
        if (length == 12 && std::memcmp(key, "channelField", 12) == 0)
            return {fields_.channelField, sizeof(fields_.channelField)};
        if (length == 4 && std::memcmp(key, "unit", 4) == 0)
            return {fields_.unit, sizeof(fields_.unit)};
        if (length == 9 && std::memcmp(key, "dataField", 9) == 0)
            return {fields_.dataField, sizeof(fields_.dataField)};
        if (length == 14 && std::memcmp(key, "sensorCategory", 14) == 0)
            return {fields_.sensorCategory, sizeof(fields_.sensorCategory)};
        return {};
    }

    bool value(uint8_t depth, char* output = nullptr, size_t capacity = 0) {
        if (depth > 10) return false;
        whitespace();
        if (next_ == end_) return false;
        if (*next_ == '"') {
            size_t length = 0;
            bool discardedOverflow = false;
            return string(output, capacity, length, output ? overflow_ : discardedOverflow);
        }
        if (*next_ == '{') return object(depth, false);
        if (*next_ == '[') return array(depth);
        if (*next_ == 't') return literal("true", 4);
        if (*next_ == 'f') return literal("false", 5);
        if (*next_ == 'n') return literal("null", 4);
        return number();
    }

    bool object(uint8_t depth, bool root) {
        if (!consume('{')) return false;
        whitespace();
        if (next_ != end_ && *next_ == '}') {
            ++next_;
            return true;
        }
        while (true) {
            whitespace();
            char key[16];
            size_t keyLength = 0;
            bool keyOverflow = false;
            if (!string(key, sizeof(key), keyLength, keyOverflow) || !consume(':')) return false;
            const SelectedField selected = root ? selectedField(key, keyLength) : SelectedField{};
            if (selected.data) selected.data[0] = '\0';
            if (!value(depth + 1, selected.data, selected.capacity)) return false;
            whitespace();
            if (next_ != end_ && *next_ == '}') {
                ++next_;
                return true;
            }
            if (!consume(',')) return false;
        }
    }

    bool array(uint8_t depth) {
        if (!consume('[')) return false;
        whitespace();
        if (next_ != end_ && *next_ == ']') {
            ++next_;
            return true;
        }
        while (true) {
            if (!value(depth + 1)) return false;
            whitespace();
            if (next_ != end_ && *next_ == ']') {
                ++next_;
                return true;
            }
            if (!consume(',')) return false;
        }
    }

public:
    MigrationSensorActionParser(const char* json, size_t length, MigrationSensorActionFields& fields)
        : next_(reinterpret_cast<const unsigned char*>(json)), end_(next_ + length), fields_(fields) {}

    bool parse() {
        fields_ = MigrationSensorActionFields{};
        whitespace();
        if (next_ != end_ && *next_ == '{') {
            if (!object(0, true)) return false;
        } else if (!value(0)) {
            return false;
        }
        whitespace();
        return next_ == end_ && !overflow_;
    }
};

inline bool parseMigrationSensorAction(const char* json, size_t length, MigrationSensorActionFields& fields) {
    if (!json || !length || length > MigrationSensorActionMaxBytes) return false;
    return MigrationSensorActionParser(json, length, fields).parse();
}

}} // namespace FastBee::ConfigMigration
