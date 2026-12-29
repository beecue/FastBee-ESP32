#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace FastBee::Camera {

// Single-owner, synchronous packetizer. Input is one complete Annex B access
// unit, no B frames. The sink must consume or reject each datagram immediately.
class PsRtp {
public:
    static constexpr size_t MaxAccessUnit = 512 * 1024;
    static constexpr size_t PacketBytes = 1212;
    enum class Result { Sent, Invalid, NeedKeyframe, Interrupted };

    bool start(uint32_t ssrc, uint8_t payload, uint16_t sequence, uint32_t origin) {
        if (ssrc_ || !ssrc || payload < 96 || payload > 127) return false;
        ssrc_ = ssrc;
        payload_ = payload;
        sequence_ = sequence;
        origin_ = origin;
        haveTime_ = false;
        needKey_ = true;
        return true;
    }

    void stop() {
        ssrc_ = 0;
        used_ = 12;
        needKey_ = true;
    }

    void dropped() { needKey_ = true; }

    template<class Sink>
    Result send(const uint8_t* frame, size_t size, uint64_t pts90k, Sink&& sink) {
        if (!ssrc_ || !frame || size < 5 || size > MaxAccessUnit ||
            (haveTime_ && pts90k <= last_)) return reject();

        bool sps = false, pps = false, key = false, slice = false;
        size_t zeros = 0;
        bool nal = false, payload = false;
        for (size_t i = 0; i < size; ++i) {
            if (!frame[i]) { ++zeros; continue; }
            if (zeros >= 2 && frame[i] == 1) {
                // A header followed only by padding or another start code
                // cannot establish a valid reference chain.
                if (nal && !payload) return reject();
                if (++i >= size || (frame[i] & 0x80)) return reject();
                nal = true;
                payload = false;
                // Single-layer AVC Annex B only. Reject unsupported NALs
                // before emitting any part of the access unit.
                const bool reference = (frame[i] & 0x60) != 0;
                switch (frame[i] & 31) {
                    case 7:
                        if (!reference) return reject();
                        sps = true;
                        break;
                    case 8:
                        if (!reference) return reject();
                        pps = sps;
                        break;
                    case 5:
                        if (!reference || !pps || (slice && !key)) return reject();
                        key = slice = true;
                        break;
                    case 1:
                        if (key) return reject();
                        slice = true;
                        break;
                    case 6:  // SEI
                    case 9:  // Access unit delimiter
                    case 10: // End of sequence
                    case 11: // End of stream
                    case 12: // Filler
                        if (reference) return reject();
                        break;
                    default: return reject();
                }
            } else if (!nal) return reject();
            else payload = true;
            zeros = 0;
        }
        if (!slice || !payload) return reject();
        if (needKey_ && !key) return Result::NeedKeyframe;
        needKey_ = true;  // Any failed write invalidates the reference chain.
        if (!haveTime_) first_ = pts90k;
        haveTime_ = true;
        last_ = pts90k;
        timestamp_ = origin_ + static_cast<uint32_t>(pts90k - first_);
        used_ = 12;
        const uint64_t scr = pts90k & 0x1ffffffffULL;
        uint8_t pack[] = {0,0,1,0xba, 0x44,0,4,0,4,1, 0,0x4e,0x23,0xf8};
        pack[4] |= ((scr >> 27) & 0x38) | ((scr >> 28) & 3);
        pack[5] = scr >> 20;
        pack[6] |= ((scr >> 12) & 0xf8) | ((scr >> 13) & 3);
        pack[7] = scr >> 5;
        pack[8] |= (scr & 31) << 3;
        if (!append(pack, sizeof(pack), sink)) return Result::Interrupted;
        if (key) {
            // 2 Mbit/s mux rate, one video stream, no audio. PSM stream type 0x1b = AVC.
            static constexpr uint8_t system[] = {
                0,0,1,0xbb,0,9, 0x80,0x27,0x11,0,0x21,0x7f,0xe0,0xe2,0
            };
            uint8_t map[] = {0,0,1,0xbc,0,14,0xe0,0xff,0,0,0,4,0x1b,0xe0,0,0,0,0,0,0};
            uint32_t crc = 0xffffffffU;
            for (size_t i = 0; i < sizeof(map) - 4; ++i) {
                crc ^= uint32_t(map[i]) << 24;
                for (int bit = 0; bit < 8; ++bit)
                    crc = (crc << 1) ^ ((crc >> 31) ? 0x04c11db7U : 0U);
            }
            put32(map + 16, crc);
            if (!append(system, sizeof(system), sink) || !append(map, sizeof(map), sink))
                return Result::Interrupted;
        }

        bool first = true;
        while (size) {
            const size_t n = size > 65527 ? 65527 : size;
            uint8_t pes[] = {0,0,1,0xe0,0,0,0x80,0,0,0,0,0,0,0};
            put16(pes + 4, n + (first ? 8 : 3));
            if (first) {
                pes[7] = 0x80;
                pes[8] = 5;
                pes[9] = 0x21 | ((scr >> 29) & 14);
                put16(pes + 10, ((scr >> 14) & 0xfffe) | 1);
                put16(pes + 12, ((scr << 1) & 0xfffe) | 1);
            }
            if (!append(pes, first ? 14 : 9, sink) || !append(frame, n, sink))
                return Result::Interrupted;
            first = false;
            size -= n;
            frame += n;
        }
        if (!flush(true, sink)) return Result::Interrupted;
        needKey_ = false;
        return Result::Sent;
    }

private:
    Result reject() { needKey_ = true; return Result::Invalid; }

    static void put16(uint8_t* dest, uint16_t val) {
        dest[0] = val >> 8;
        dest[1] = val;
    }
    static void put32(uint8_t* dest, uint32_t val) {
        put16(dest, val >> 16);
        put16(dest + 2, val);
    }

    template<class Sink>
    bool flush(bool last, Sink& sink) {
        if (!ssrc_) return false;
        packet_[0] = 0x80;
        packet_[1] = payload_ | (last ? 0x80 : 0);
        put16(packet_ + 2, sequence_++);
        put32(packet_ + 4, timestamp_);
        put32(packet_ + 8, ssrc_);
        const bool ok = sink(packet_, used_);
        used_ = 12;
        return ok && ssrc_;
    }

    template<class Sink>
    bool append(const uint8_t* data, size_t n, Sink& sink) {
        while (n) {
            if (used_ == PacketBytes && !flush(false, sink)) return false;
            const size_t room = PacketBytes - used_;
            const size_t take = n < room ? n : room;
            std::memcpy(packet_ + used_, data, take);
            used_ += take;
            data += take;
            n -= take;
        }
        return true;
    }

    uint8_t packet_[PacketBytes]{};
    size_t used_ = 12;
    uint64_t first_ = 0, last_ = 0;
    uint32_t ssrc_ = 0, origin_ = 0, timestamp_ = 0;
    uint16_t sequence_ = 0;
    uint8_t payload_ = 0;
    bool haveTime_ = false, needKey_ = true;
};

}  // namespace FastBee::Camera
