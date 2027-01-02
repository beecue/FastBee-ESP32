#pragma once
#include <cstddef>
#include <cstdint>
#if FASTBEE_ENABLE_LORA_UART
#include "core/LoraTemperatureProbe.h"
#endif

namespace FastBee { namespace UartFrames {
constexpr uint8_t Binary = 1, LoRa = 2, MaxPayload = 96;
constexpr size_t MaxWire = MaxPayload + 4;
constexpr uint32_t IdleMs = 500;

// POD in PeripheralConfig's params union. Zero denotes the existing text UART.
struct Settings {
    uint8_t mode, head, fixedLength, offset, littleEndian;
    uint16_t periodSec, node, batch;
    bool newBatch; // Never serialized or restored from a file.
};

#if FASTBEE_ENABLE_LORA_UART
// The single receiver has one monotonic batch space, even across node changes.
// Editing an unrelated field may retain an unused confirmation for the exact pair.
inline bool confirmBatch(const Settings& old, Settings& next, bool supplied) {
    next.newBatch = false;
    if (!next.node || !next.batch || next.mode != LoRa) return false;
    if (old.mode == LoRa && old.node == next.node && old.batch == next.batch) {
        next.newBatch = old.newBatch;
        return true;
    }
    if (!supplied || next.batch <= old.batch) return false;
    next.newBatch = true;
    return true;
}

struct BatchFence {
    uint16_t highest = 0;
    void remember(uint16_t batch) { if (batch > highest) highest = batch; }
    bool allows(const Settings& s) const {
        return s.mode == LoRa && s.newBatch && s.node && s.batch > highest;
    }
    void consume(Settings& s) {
        remember(s.batch);
        s.newBatch = false;
    }
};
#endif

inline bool valid(const Settings& s) {
    if (s.mode == 0) return true;
    if (!s.periodSec) return false;
    if (s.mode == Binary)
        return s.fixedLength <= MaxPayload && s.littleEndian <= 1 && !s.node && !s.batch &&
               s.offset + 2 <= (s.fixedLength ? s.fixedLength : MaxPayload);
#if FASTBEE_ENABLE_LORA_UART
    if (s.mode == LoRa)
        return s.node && s.batch && !s.head && !s.fixedLength && !s.offset && !s.littleEndian;
#endif
    return false;
}

inline uint16_t crc(const uint8_t* p, size_t len) {
    uint16_t v = 0xffff;
    while (len--) {
        v ^= static_cast<uint16_t>(*p++) << 8;
        for (unsigned i = 0; i < 8; ++i)
            v = static_cast<uint16_t>((v << 1) ^ ((v & 0x8000) ? 0x1021 : 0));
    }
    return v;
}

// Deliberate static UART_SEND literals only. Never interpret received data
// or a previously configured ordinary UART action as a framed command.
inline size_t encode(const Settings& s, const char* text, size_t len, uint8_t (&out)[MaxWire]) {
    if (!valid(s) || s.mode != Binary || !text || len < 8 || len > 6 + 2 * MaxPayload || len % 2) return 0;
    for (size_t i = 0; i < 6; ++i) if (text[i] != "frame:"[i]) return 0;
    const size_t count = (len - 6) / 2;
    if (s.fixedLength && s.fixedLength != count) return 0;
    size_t used = 0;
    out[used++] = s.head;
    if (!s.fixedLength) out[used++] = static_cast<uint8_t>(count);
    for (size_t i = 6; i < len; i += 2) {
        uint8_t byte = 0;
        for (size_t j = i; j < i + 2; ++j) {
            const char c = text[j];
            const int digit = c >= '0' && c <= '9' ? c - '0' :
                              c >= 'a' && c <= 'f' ? c - 'a' + 10 :
                              c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (digit < 0) return 0;
            byte = static_cast<uint8_t>((byte << 4) | digit);
        }
        out[used++] = byte;
    }
    const uint16_t check = crc(out, used);
    out[used++] = static_cast<uint8_t>(check >> 8);
    out[used++] = static_cast<uint8_t>(check);
    return used;
}

struct Sample {
    uint64_t receivedMs = 0;
    uint32_t ttlMs = 0, accepted = 0, rejected = 0, timeouts = 0;
    uint32_t badCrc = 0, wrongSource = 0, duplicate = 0, outOfOrder = 0, lost = 0;
    uint16_t sequence = 0;
    int16_t value = 0;
    bool known = false;
    bool fresh(uint64_t now) const {
        return known && now >= receivedMs && now - receivedMs <= ttlMs;
    }
};

// The owning PeripheralManager serializes every call with its existing mutex.
class Receiver {
    static void inc(uint32_t& n) { if (n != UINT32_MAX) ++n; }
    Settings settings_{};
    uint32_t generation_ = 0, lastByte_ = 0;
    uint8_t bytes_[MaxWire] = {};
    size_t size_ = 0;
    bool discard_ = false, draining_ = false;
    Sample sample_;
#if FASTBEE_ENABLE_LORA_UART
    TemperatureProbe probe_;
#endif
    void accept(int16_t value, uint64_t now, uint16_t seq = 0) {
        sample_.value = value;
        sample_.receivedMs = now;
        sample_.sequence = seq;
        sample_.known = true;
        inc(sample_.accepted);
    }
public:
    uint32_t generation() const { return generation_; }
    const Sample& sample() const { return sample_; }
    void stop() { *this = Receiver{}; }
    bool begin(const Settings& s, uint32_t generation) {
        stop();
        if (!valid(s) || !s.mode || !generation) return false;
#if FASTBEE_ENABLE_LORA_UART
        if (s.mode == LoRa && (!s.newBatch || !probe_.bind(s.node, s.batch))) return false;
#endif
        generation_ = generation;
        settings_ = s;
        sample_.ttlMs = static_cast<uint32_t>(s.periodSec) * 3000u;
        return true;
    }
    void loss(uint32_t now) {
        sample_.known = false;
        inc(sample_.lost);
        size_ = 0;
        lastByte_ = now;
        discard_ = true;
#if FASTBEE_ENABLE_LORA_UART
        if (settings_.mode == LoRa) probe_.lostBytes(now);
#endif
    }
    enum class Poll { Ready, Discarded, Failed };

    // Driver backlog and decoder synchronization are separate. Once a read
    // is uncertain, even a valid LF-delimited tail is old until an empty
    // snapshot is observed. Discard at most 255 bytes per scheduler turn.
    template<class Stream, class Current>
    Poll poll(Stream& stream, uint64_t now, bool suspend, size_t& received, Current current) {
        received = 0;
        const auto owner = generation_;
        const auto tick = static_cast<uint32_t>(now);
        const auto live = [&] { return owner && generation_ == owner && current(); };
        const auto failed = [&] {
            if (owner && generation_ == owner) {
                if (!draining_) loss(tick);
                draining_ = true;
                lastByte_ = tick;
            }
            return Poll::Failed;
        };
        if (!live()) return failed();
        const int available = stream.available();
        if (available < 0 || !live()) return failed();
        uint8_t staged[128];
        const bool drop = suspend || available > static_cast<int>(sizeof(staged)) ||
                          (draining_ && available != 0);
        if (drop) {
            if (!draining_) loss(tick);
            draining_ = true;
            lastByte_ = tick;
        }
        const int count = available > 255 ? 255 : available;
        for (int i = 0; i < count; ++i) {
            const int byte = stream.read();
            if (byte < 0 || byte > 255 || !live()) return failed();
            if (!drop) staged[i] = static_cast<uint8_t>(byte);
        }
        if (drop) {
            // An empty queue immediately after draining is already a boundary.
            // Waiting for the next scheduler turn can starve periodic senders.
            // Keep the decoder's independent LF or idle resynchronization.
            if (count && count == available) {
                const int pending = stream.available();
                if (pending < 0 || !live()) return failed();
                draining_ = pending != 0;
            }
            return Poll::Discarded;
        }
        draining_ = false;
        if (!count) idle(tick);
        for (int i = 0; i < count; ++i) push(staged[i], now);
        if (!live()) return failed();
        received = static_cast<size_t>(count);
        return Poll::Ready;
    }
    // Empty driver read only. Lora always waits for LF, even after an idle.
    void idle(uint32_t now) {
#if FASTBEE_ENABLE_LORA_UART
        if (settings_.mode == LoRa) {
            if (probe_.idle(now) == TemperatureProbe::Result::Timeout) inc(sample_.timeouts);
            return;
        }
#endif
        if (uint32_t(now - lastByte_) < IdleMs) return;
        if (size_) inc(sample_.timeouts);
        size_ = 0;
        discard_ = false;
    }
    void push(uint8_t byte, uint64_t now) {
        if (!generation_) return;
        lastByte_ = static_cast<uint32_t>(now);
#if FASTBEE_ENABLE_LORA_UART
        if (settings_.mode == LoRa) {
            using R = TemperatureProbe::Result;
            uint16_t seq = 0;
            int16_t value = 0;
            const auto result = probe_.push(byte, lastByte_, [&](uint16_t n, int16_t v) {
                seq = n; value = v; return R::None;
            });
            // The callback precedes sequence validation, so publish only on Valid.
            if (result == R::Valid) accept(value, now, seq);
            else if (result != R::None) {
                inc(sample_.rejected);
                if (result == R::Duplicate) inc(sample_.duplicate);
                if (result == R::OutOfOrder) inc(sample_.outOfOrder);
                if (result == R::Checksum) inc(sample_.badCrc);
                if (result == R::WrongBatch || result == R::UnknownNode) inc(sample_.wrongSource);
            }
            return;
        }
#endif
        if (discard_) return;
        if (!size_ && byte != settings_.head) { inc(sample_.rejected); return; }
        bytes_[size_++] = byte;
        if (size_ < 2) return;
        const size_t prefix = settings_.fixedLength ? 1 : 2;
        const size_t len = settings_.fixedLength ? settings_.fixedLength : bytes_[1];
        if (len > MaxPayload || len < static_cast<size_t>(settings_.offset) + 2) {
            discard_ = true; size_ = 0; inc(sample_.rejected); return;
        }
        if (size_ < prefix + len + 2) return;
        size_ = 0;
        const uint8_t* trailer = bytes_ + prefix + len;
        if (crc(bytes_, prefix + len) != ((trailer[0] << 8) | trailer[1])) {
            inc(sample_.badCrc); inc(sample_.rejected); return;
        }
        const uint8_t* word = bytes_ + prefix + settings_.offset;
        const int raw = settings_.littleEndian ? (word[1] << 8) | word[0] : (word[0] << 8) | word[1];
        accept(static_cast<int16_t>(raw >= 32768 ? raw - 65536 : raw), now);
    }
};
static_assert(sizeof(Receiver) <= 512, "Only one bounded UART receiver is admitted");
} }
