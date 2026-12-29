#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace FastBee::SdMedia {

enum class Kind : uint8_t { Background, Music };
struct Source {
    Kind kind;
    uint64_t generation = 0;
    // A mount change or a mutation of this file invalidates the handle.
    // Native 32-bit atomics let the I2S worker check before every frame.
    uint32_t revision = 0;
    uint32_t bytes = 0;
    int64_t modified = 0;
};
constexpr size_t MaxChunk = 4096;
constexpr uint32_t MaxPixels = 800U * 480U;
constexpr uint32_t MaxPcm = 32000U * 300U;
constexpr uint32_t HeaderBytes = 12;
inline uint16_t le16(const uint8_t* p) { return uint16_t(p[0]) | (uint16_t(p[1]) << 8); }
inline uint32_t le32(const uint8_t* p) { return le16(p) | (uint32_t(le16(p + 2)) << 16); }

// FBG1, little-endian dimensions, FNV-1a of the RGB565LE payload.
inline bool image(const uint8_t* h, uint32_t bytes, uint16_t width, uint16_t height) {
    const uint32_t pixels = uint32_t(width) * height;
    return pixels && pixels <= MaxPixels && bytes == HeaderBytes + 2 * pixels &&
           !memcmp(h, "FBG1", 4) && le16(h + 4) == width && le16(h + 6) == height;
}
constexpr uint32_t InitialHash = 2166136261u;
inline uint32_t updateHash(uint32_t hash, const uint8_t* data, size_t size) {
    while (size--) hash = (hash ^ *data++) * 16777619u;
    return hash;
}

struct Pcm { uint32_t offset = 0, size = 0; };

// A single mono PCM16 stream. Bound the RIFF walk and reject malformed
// extents, duplicate fmt/data chunks and unsupported stream encodings.
template<class Read>
bool wav(const uint8_t* hdr, uint32_t bytes, Read read, Pcm& pcm) {
    if (bytes < 46 || bytes > MaxPcm + MaxChunk || memcmp(hdr, "RIFF", 4) ||
        le32(hdr + 4) != bytes - 8 || memcmp(hdr + 8, "WAVE", 4)) return false;
    bool format = false;
    uint32_t pos = 12;
    for (unsigned i = 0; i < 16 && pos <= bytes - 8 && pos <= MaxChunk - 8; ++i) {
        uint8_t b[16];
        if (!read(pos, b, 8)) return false;
        const uint32_t size = le32(b + 4);
        pos += 8;
        if (size > bytes - pos) return false;
        if (!memcmp(b, "fmt ", 4)) {
            if (format || size != 16 || !read(pos, b, 16) || le16(b) != 1 || le16(b + 2) != 1 ||
                le32(b + 4) != 16000 || le32(b + 8) != 32000 || le16(b + 12) != 2 ||
                le16(b + 14) != 16) return false;
            format = true;
        } else if (!memcmp(b, "data", 4)) {
            if (!format || !size || size % 2 || size > MaxPcm || size != bytes - pos) return false;
            pcm = {pos, size};
            return true;
        } else if (memcmp(b, "LIST", 4) && memcmp(b, "JUNK", 4)) return false;
        pos += size + (size & 1);
    }
    return false;
}

// Read in 40 ms chunks, emit 5 ms stereo I2S frames. No output is retried.
template<class Read, class Write, class Enabled>
bool play(Pcm pcm, Read read, Write write, Enabled enabled) {
    if (!pcm.size || pcm.size > MaxPcm || pcm.size % 2 ||
        pcm.offset < 44 || pcm.offset > MaxChunk) return false;
    uint8_t block[1280];
    int16_t frames[160];
    while (pcm.size) {
        const size_t n = pcm.size < sizeof(block) ? pcm.size : sizeof(block);
        if (!enabled() || !read(pcm.offset, block, n)) return false;
        for (size_t at = 0; at < n; at += 160) {
            if (!enabled()) return false;
            for (size_t i = 0; i < 80; ++i) {
                const size_t pos = at + 2 * i;
                const int16_t value = pos < n ? int16_t(le16(block + pos)) : 0;
                // Fixed, conservative digital attenuation for an external DAC.
                frames[2*i] = frames[2*i+1] = value / 8;
            }
            if (!write(frames, sizeof(frames))) return false;
        }
        pcm.offset += n;
        pcm.size -= n;
    }
    // Give DMA the last samples before disabling the three-descriptor channel.
    memset(frames, 0, sizeof(frames));
    for (int i = 0; i < 4; ++i)
        if (!enabled() || !write(frames, sizeof(frames))) return false;
    return true;
}

} // namespace FastBee::SdMedia
