#pragma once

#include "core/UartTextFramer.h"

namespace FastBee {

// T1 wire decoder shared by the L1 replay and the optional read-only UART adapter.
class TemperatureProbe {
public:
    enum class Result {
        None, Valid, Timeout, LostBytes, Oversize, InvalidByte, Truncated, Format,
        Checksum, UnknownNode, WrongBatch, Duplicate, OutOfOrder, Unexpected, Mismatch, Count
    };

    // Only an operator may confirm a sender boot ID, never the received bytes.
    bool bind(uint16_t node, uint16_t batch) {
        if (!node || !batch) return false;
        if (frame_.size()) frame_.discard(0);
        if (node != node_ || batch != batch_) {
            node_ = node;
            batch_ = batch;
            seen_ = false;
        }
        return true;
    }

    Result push(uint8_t byte, uint32_t now) {
        return push(byte, now, [](uint16_t, int16_t) { return Result::None; });
    }

    // Test a checked record against an optional host reference before advancing
    // the sequence window. Invalid sources and corrupt frames never get here.
    template <typename Compare>
    Result push(uint8_t byte, uint32_t now, Compare&& compare) {
        if (byte != '\n' && (byte < 0x20 || byte > 0x7e)) {
            if (frame_.discarding()) return Result::None;
            frame_.discard(now);
            return Result::InvalidByte;
        }
        const auto event = frame_.push(byte, now);
        if (event == Frame::Result::TooLong) return Result::Oversize;
        if (event != Frame::Result::Ready) return Result::None;
        const auto result = check(frame_.data(), frame_.size(), compare);
        frame_.clear();
        return result;
    }

    // Only call for an observed empty read. Even another idle interval must
    // not release a damaged tail before a real LF has been drained.
    Result idle(uint32_t now) {
        if (frame_.discarding() || frame_.idle(now) != Frame::Result::Ready) return Result::None;
        frame_.discard(now);
        return Result::Timeout;
    }

    Result lostBytes(uint32_t now) {
        frame_.discard(now);
        return Result::LostBytes;
    }

    Result finish() const { return frame_.size() ? Result::Truncated : Result::None; }

private:
    using Frame = UartTextFramer<96>;
    Frame frame_;
    uint16_t node_ = 0, batch_ = 0, last_ = 0;
    bool seen_ = false;

    static bool field(const char*& p, char separator, uint16_t& out) {
        if (*p < '0' || *p > '9' || (*p == '0' && p[1] != separator)) return false;
        uint32_t value = 0;
        do {
            value = value * 10 + (*p++ - '0');
            if (value > UINT16_MAX) return false;
        } while (*p >= '0' && *p <= '9');
        if (*p != separator) return false;
        ++p;
        out = static_cast<uint16_t>(value);
        return true;
    }

    template <typename Compare>
    Result check(const char* p, size_t size, Compare& compare) {
        if (size < 15 || p[size - 5] != '*') return Result::Format;
        // CRC-16/CCITT-FALSE covers the original payload before '*'.
        uint16_t crc = 0xffff;
        for (size_t i = 0; i < size - 5; ++i) {
            crc ^= static_cast<uint16_t>(p[i]) << 8;
            for (int bit = 0; bit < 8; ++bit)
                crc = static_cast<uint16_t>((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
        }
        for (int i = 0; i < 4; ++i) {
            const auto nibble = (crc >> (12 - 4 * i)) & 15;
            if (p[size - 4 + i] != "0123456789ABCDEF"[nibble]) return Result::Checksum;
        }
        if (p[0] != 'T' || p[1] != '1' || p[2] != ',') return Result::Format;
        const char* const checksum = p + size - 4;
        p += 3;
        uint16_t node, batch, seq, value;
        if (!field(p, ',', node) || !field(p, ',', batch) || !field(p, ',', seq) || !node || !batch)
            return Result::Format;
        const bool negative = *p == '-';
        if (negative) ++p;
        if (!field(p, '*', value) || p != checksum ||
            (negative ? (value == 0 || value > 4500) : value > 12500)) return Result::Format;
        if (node != node_) return Result::UnknownNode;
        if (batch != batch_) return Result::WrongBatch;
        const auto rejection = compare(seq, static_cast<int16_t>(negative ? -value : value));
        if (rejection != Result::None) return rejection;
        if (seen_) {
            const uint16_t delta = static_cast<uint16_t>(seq - last_);
            if (!delta) return Result::Duplicate;
            if (delta >= 0x8000) return Result::OutOfOrder;
        }
        last_ = seq;
        seen_ = true;
        return Result::Valid;
    }
};

} // namespace FastBee
