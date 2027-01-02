#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace FastBee {
namespace RtuSlave {

// The wire view contains a single coherent observation. No callbacks for writes.
enum class Quality : uint16_t { Unknown, Good, Stale, Offline, Fault };
struct Sample {
    Quality quality = Quality::Unknown;
    uint32_t ageMs = UINT32_MAX;
    float value = 0;
};

inline bool validSource(const char* text, size_t size) {
    if (!text || !size || size > 80 || std::strlen(text) != size) return false;
    for (size_t i = 0; i < size; ++i) {
        const char c = text[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' || c == ':')) return false;
    }
    return true;
}

inline uint16_t crc16(const uint8_t* data, size_t length) {
    uint16_t crc = 0xffff;
    for (size_t i = 0; i < length; ++i) {
        crc ^= data[i];
        for (uint8_t bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1) ? 0xa001 : 0);
    }
    return crc;
}

// Never act on a prefix. Frames are delimited only after observing an empty
// receive queue for a full silent interval. On overflow drop until silence.
struct Receiver {
    uint8_t bytes[256] = {};
    size_t length = 0;
    uint32_t lastByteUs = 0;
    bool invalid = false;

    void reset() { length = 0; invalid = false; lastByteUs = 0; }
    void push(uint8_t byte, uint32_t nowUs) {
        lastByteUs = nowUs;
        if (length < sizeof(bytes) && !invalid) bytes[length++] = byte;
        else invalid = true;
    }
    bool complete(uint32_t nowUs, uint32_t baud) const {
        if (!baud || (!length && !invalid)) return false;
        const uint32_t gap = baud > 19200 ? 1750 : (35000000UL + baud - 1) / baud;
        return uint32_t(nowUs - lastByteUs) >= gap;
    }
};

struct Reply {
    uint8_t bytes[15] = {};
    size_t length = 0;
    void finish(size_t body) {
        const uint16_t crc = crc16(bytes, body);
        bytes[body] = static_cast<uint8_t>(crc);
        bytes[body + 1] = static_cast<uint8_t>(crc >> 8);
        length = body + 2;
    }
    void exception(uint8_t code) {
        bytes[1] |= 0x80;
        bytes[2] = code;
        finish(3);
    }
};

// A partial FIFO submission still needs its already-submitted bytes drained.
// An uncertain outcome must never re-submit the same response.
template<class Submit, class Drain>
inline bool transmitOnce(const Reply& reply, Submit submit, Drain drain) {
    if (!reply.length || reply.length > sizeof(reply.bytes)) return false;
    const int written = submit(reply.bytes, reply.length);
    return written > 0 && drain() && written == static_cast<int>(reply.length);
}

enum class Result : uint8_t { Silent, Malformed, ReplyReady };
template <typename Read>
Result respond(const uint8_t* frame, size_t length, uint8_t station, Read read, Reply& out) {
    out.length = 0;
    if (!frame || length < 4 || length > 256 || crc16(frame, length) != 0)
        return Result::Malformed;
    if (!station || station > 247 || frame[0] != station || frame[1] >= 0x80)
        return Result::Silent;
    out.bytes[0] = station;
    const uint8_t fn = out.bytes[1] = frame[1];
    // Never invoke the source reader for writes, unknown functions or bad ranges.
    if (fn < 1 || fn > 4) {
        out.exception(1);
        return Result::ReplyReady;
    }
    if (length != 8) {
        out.exception(3);
        return Result::ReplyReady;
    }
    const bool bits = fn <= 2;
    const uint16_t address = uint16_t(frame[2] << 8) | frame[3];
    const uint16_t count = uint16_t(frame[4] << 8) | frame[5];
    const uint32_t end = uint32_t(address) + count;
    if (!count || count > (bits ? 2000 : 125)) out.exception(3);
    else if (end > (bits ? 4u : 5u)) out.exception(2);
    else {
        Sample sample = read();
        if (sample.quality == Quality::Good &&
            (!std::isfinite(sample.value) || sample.ageMs == UINT32_MAX))
            sample.quality = Quality::Fault;
        if (bits) {
            const uint8_t flags = (sample.quality == Quality::Good ? 1 : 0) |
                                  (sample.quality == Quality::Stale ? 2 : 0) |
                                  (sample.quality == Quality::Offline ? 4 : 0) |
                                  (sample.quality == Quality::Fault ? 8 : 0);
            out.bytes[2] = 1;
            out.bytes[3] = (flags >> address) & ((1u << count) - 1u);
            out.finish(4);
        } else if (end > 3 && sample.quality != Quality::Good) {
            out.exception(4);
        } else {
            static_assert(sizeof(float) == sizeof(uint32_t), "32-bit sample required");
            uint32_t value;
            std::memcpy(&value, &sample.value, sizeof(value));
            const uint16_t registers[] = {
                uint16_t(sample.quality), uint16_t(sample.ageMs >> 16), uint16_t(sample.ageMs),
                uint16_t(value >> 16), uint16_t(value)
            };
            out.bytes[2] = uint8_t(count * 2);
            for (size_t i = 0; i < count; ++i) {
                out.bytes[3 + 2 * i] = uint8_t(registers[address + i] >> 8);
                out.bytes[4 + 2 * i] = uint8_t(registers[address + i]);
            }
            out.finish(3 + 2 * count);
        }
    }
    return Result::ReplyReady;
}

} // namespace RtuSlave
} // namespace FastBee
