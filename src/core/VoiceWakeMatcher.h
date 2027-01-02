#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>

namespace FastBee {

// Speaker-dependent, isolated word matching. Amplitude only delimits the word.
// Keep this instance in PSRAM. All scratch space is fixed, with no FFT globals.
class VoiceWakeMatcher {
    static constexpr int kSteps = 32;
    static constexpr int kCoeffs = 12;
    static constexpr int kBands = 20;
    static constexpr int kMaxFrames = 250;
    static constexpr int kEndGap = 25;
    static constexpr int kMaxFloorLevel = 640;
    static constexpr float kPi = 3.14159265f;

public:
    struct Sample {
        uint8_t frames;
        uint8_t voiced;
        uint16_t check;
        int8_t features[kSteps][kCoeffs];
    };
    static_assert(sizeof(Sample) == 388, "Persistent wake template format changed");

    VoiceWakeMatcher() {
        for (int i = 0; i < 128; ++i) {
            cosine_[i] = cosf(kPi * i / 128);
            sine_[i] = sinf(kPi * i / 128);
        }
        for (int c = 0; c < kCoeffs; ++c)
            for (int b = 0; b < kBands; ++b)
                dct_[c][b] = 1.9f * cosf(kPi * (c + 1) * (b + 0.5f) / kBands);
    }

    // One 10 ms block at 16 kHz. A long or rejected utterance cannot trigger
    // on its suffix. Resume only after a complete silence boundary.
    bool push(const int16_t* mono160) {
        if (!mono160) return false;
        int sum = 0;
        for (int i = 0; i < 160; ++i) sum += mono160[i];
        const int mean = sum / 160;
        int level = 0;
        for (int i = 0; i < 160; ++i) {
            const int v = mono160[i] - mean;
            level += v < 0 ? -v : v;
        }
        level /= 160;
        const bool loud = level >= 48 && level > noise_ * (length_ ? 2 : 3);
        if (!loud) noise_ += (level - noise_) * 0.03125f;

        bool ready = false;
        if (!loud) {
            if (length_) ++gap_;
            // A 10–20 ms tap followed by 60 ms of silence cannot be the
            // beginning of a valid word. Including it distorts DTW timing.
            if (length_ && length_ <= 2 && gap_ == 6) {
                length_ = gap_ = voiced_ = structured_ = 0;
            } else if (gap_ == kEndGap) {
                ready = !overflow_ && finish();
                length_ = gap_ = voiced_ = structured_ = 0;
                overflow_ = false;
            }
        } else if (overflow_ || length_ + gap_ >= kMaxFrames) {
            // Tracking loud speech as noise would manufacture a silence
            // boundary and admit the suffix of an overlong utterance. A
            // newly started fan can still qualify via the normal floor
            // probe. Reuse the discarded sequence as scratch space.
            if (level > kMaxFloorLevel) {
                resetFloorProbe();
            } else {
                if (!overflow_ || gap_ || probeSpeech_ >= 2) resetFloorProbe();
                probeFloor(level, extract(mono160, mean, sequence_[0]));
            }
            overflow_ = true;
            gap_ = 0;
        } else {
            // Preserve intra-word pauses in time, without learning room noise.
            while (gap_ > 0) {
                std::memset(sequence_[length_++], 0, kCoeffs);
                --gap_;
            }
            const bool structured = extract(mono160, mean, sequence_[length_++]);
            if (structured) ++structured_;
            ++voiced_;
            // A fan already running when the listener starts can exceed the
            // initial gate indefinitely. Calibrate only on an uninterrupted
            // non-speech prefix, never on the middle or end of a word.
            if (length_ == 1) resetFloorProbe();
            if (length_ == voiced_ && probeFloor(level, structured))
                length_ = voiced_ = structured_ = 0;
        }
        std::memcpy(previous_, mono160 + 64, sizeof(previous_));
        return ready;
    }

    const Sample& sample() const { return result_; }

    // Listening may test an apparent word ending after 100 ms. Keep the
    // original sequence intact until the regular 250 ms boundary so a pause
    // inside a longer word never discards the prefix. Enrollment uses push().
    bool earlyCandidate() { return gap_ == 10 && !overflow_ && finish(); }

    // For the short question window only. The caller keeps a bounded prefix
    // and checks changes in the spectrum to reject flat or stationary sounds.
    bool speechFrame(const int16_t* mono160, int8_t (&features)[kCoeffs], bool& loud) {
        int sum = 0, level = 0;
        for (int i = 0; i < 160; ++i) sum += mono160[i];
        const int mean = sum / 160;
        for (int i = 0; i < 160; ++i) {
            const int v = mono160[i] - mean;
            level += v < 0 ? -v : v;
        }
        level /= 160;
        loud = level >= 64 && level > noise_ * 2.5f;
        if (!loud) noise_ += (level - noise_) * 0.0625f;
        const bool speech = loud && extract(mono160, mean, features);
        if (!loud && probeSpeech_ < 2) resetFloorProbe();
        if (loud && probeFloor(level, speech)) loud = false;
        std::memcpy(previous_, mono160 + 64, sizeof(previous_));
        return loud && speech;
    }

    static bool valid(const Sample& s) {
        return s.frames >= kSteps && s.frames <= kMaxFrames && s.voiced >= 20 &&
               s.voiced <= s.frames && s.voiced * 2 >= s.frames && s.check == checksum(s);
    }

    static bool similar(const Sample& a, const Sample& b, bool early = false, bool strict = false) {
        if (!valid(a) || !valid(b) || 5 * a.frames > 9 * b.frames || 5 * b.frames > 9 * a.frames)
            return false;
        if (early && (4 * a.frames > 5 * b.frames || 4 * b.frames > 5 * a.frames ||
                      3 * a.voiced > 4 * b.voiced || 3 * b.voiced > 4 * a.voiced)) return false;
        // Partial cepstral mean subtraction reduces stationary microphone and
        // room bias. Retain some absolute spectrum for distinguishing vowels.
        int offsetA[kCoeffs]{}, offsetB[kCoeffs]{};
        for (int c = 0; c < kCoeffs; ++c) {
            for (int i = 0; i < kSteps; ++i) {
                offsetA[c] += a.features[i][c];
                offsetB[c] += b.features[i][c];
            }
            offsetA[c] /= 48;
            offsetB[c] /= 48;
        }
        // Symmetric band-limited DTW. Every path has total weight 2*kSteps.
        constexpr int inf = 10000000;
        int row[kSteps + 1];
        row[0] = 0;
        for (int j = 1; j <= kSteps; ++j) row[j] = inf;
        for (int i = 1; i <= kSteps; ++i) {
            int diagonal = row[0];
            row[0] = inf;
            for (int j = 1; j <= kSteps; ++j) {
                const int above = row[j];
                if (i - j > 5 || j - i > 5) {
                    row[j] = inf;
                } else {
                    int diff = 0, energy = 128;
                    for (int c = 0; c < kCoeffs; ++c) {
                        const int x = a.features[i - 1][c] - offsetA[c];
                        const int y = b.features[j - 1][c] - offsetB[c];
                        diff += (x - y) * (x - y);
                        energy += x * x + y * y;
                    }
                    const int cost = static_cast<int>(1000U * diff / energy);
                    const int warp = (above < row[j - 1] ? above : row[j - 1]) + cost + 35;
                    const int direct = diagonal + 2 * cost;
                    row[j] = direct < warp ? direct : warp;
                }
                diagonal = above;
            }
        }
        return row[kSteps] <= (early || strict ? 250 : 350) * 2 * kSteps;
    }

    // A brief pause may be inside a longer phrase. Require unanimous
    // evidence there. At the endpoint allow one outlier and variable
    // speaking rates, but keep the tighter spectral threshold.
    static bool matchesWake(const Sample (&templates)[3], const Sample& candidate, bool early) {
        int votes = 0;
        for (const auto& sample : templates) {
            const bool match = similar(sample, candidate, early, true);
            if (early && !match) return false;
            if (match && ++votes == (early ? 3 : 2)) return true;
        }
        return false;
    }

private:
    // 160 ms of stable, modest background energy, allowing one edge
    // transient. Two structured frames veto adaptation for this utterance.
    // This only raises the energy gate. DTW and voting are unchanged.
    void resetFloorProbe() {
        probeFrames_ = probeSpeech_ = floorMin_ = floorMax_ = 0;
    }
    bool probeFloor(int level, bool structured) {
        if (probeSpeech_ >= 2) return false;
        if (structured && ++probeSpeech_ >= 2) return false;
        if (level > kMaxFloorLevel) {
            probeFrames_ = 0;
            return false;
        }
        if (!probeFrames_ || level < floorMin_) floorMin_ = level;
        if (!probeFrames_ || level > floorMax_) floorMax_ = level;
        if (++probeFrames_ != 16) return false;
        probeFrames_ = 0;
        if (floorMax_ * 2 > floorMin_ * 3) return false;
        const float floor = (floorMin_ + floorMax_) * 0.5f;
        if (floor <= noise_) return false;
        noise_ = floor;
        return true;
    }

    static uint16_t checksum(const Sample& s) {
        // Format-specific corruption check; this is never an identity check.
        uint32_t hash = 0x574B0100U ^ (s.frames << 8) ^ s.voiced;
        for (const auto& frame : s.features)
            for (int8_t value : frame) hash = (hash ^ static_cast<uint8_t>(value)) * 16777619U;
        return static_cast<uint16_t>(hash ^ (hash >> 16));
    }

    bool finish() {
        if (length_ < kSteps || voiced_ < 20 || voiced_ * 2 < length_ || structured_ * 4 < voiced_)
            return false;
        // Reduce to 32 equal intervals. Require both a distinct spectral shape
        // and movement over time, so steady hum and flat noise do not enroll.
        int energy = 0, movement = 0;
        for (int c = 0; c < kCoeffs; ++c) {
            int sum = 0;
            for (int i = 0; i < kSteps; ++i) {
                const int begin = i * length_ / kSteps;
                const int end = (i + 1) * length_ / kSteps;
                int value = 0;
                for (int j = begin; j < end; ++j) value += sequence_[j][c];
                value /= end - begin;
                result_.features[i][c] = static_cast<int8_t>(value);
                sum += value;
                energy += value * value;
            }
            movement -= sum * sum / kSteps;
        }
        movement += energy;
        if (energy < kSteps * 220 || movement < kSteps * 80) return false;
        result_.frames = static_cast<uint8_t>(length_);
        result_.voiced = static_cast<uint8_t>(voiced_);
        result_.check = checksum(result_);
        return true;
    }

    // 16 ms Hann window, 10 ms hop. The 256-point radix-2 FFT is only run
    // above the noise gate. No audio is needed beyond the 96-sample overlap.
    bool extract(const int16_t* samples, int mean, int8_t* out) {
        for (int i = 0, reversed = 0; i < 256; ++i) {
            const float window = 0.5f - 0.5f * (i < 128 ? cosine_[i] : -cosine_[i - 128]);
            real_[reversed] = ((i < 96 ? previous_[i] : samples[i - 96]) - mean) * window;
            imag_[reversed] = 0;
            int bit = 128;
            while (reversed & bit) {
                reversed ^= bit;
                bit >>= 1;
            }
            reversed ^= bit;
        }
        for (int span = 1; span < 256; span *= 2) {
            for (int base = 0; base < 256; base += 2 * span) {
                for (int j = 0; j < span; ++j) {
                    const int a = base + j, b = a + span, w = j * (128 / span);
                    const float x = real_[b] * cosine_[w] + imag_[b] * sine_[w];
                    const float y = imag_[b] * cosine_[w] - real_[b] * sine_[w];
                    real_[b] = real_[a] - x;
                    imag_[b] = imag_[a] - y;
                    real_[a] += x;
                    imag_[a] += y;
                }
            }
        }
        float total = 0;
        int peak = 1;
        for (int i = 1; i < 128; ++i) {
            real_[i] = real_[i] * real_[i] + imag_[i] * imag_[i];
            total += real_[i];
            if (real_[i] > real_[peak]) peak = i;
        }
        const float narrow = real_[peak] + (peak > 1 ? real_[peak - 1] : 0) +
                             (peak < 127 ? real_[peak + 1] : 0);
        // Triangular mel filters at 62.5 Hz per bin. Normalize filter width,
        // floor at -30 dB and omit the DC cepstrum for level independence.
        static constexpr int edges[] = {
            1, 3, 5, 7, 9, 12, 15, 18, 21, 25, 29, 34, 39, 45, 52, 59, 67, 77, 87, 99, 113, 128
        };
        float bands[kBands];
        float maximum = 1;
        for (int b = 0; b < kBands; ++b) {
            const int lo = edges[b], mid = edges[b + 1], hi = edges[b + 2];
            float left = 0, right = 0;
            for (int k = lo + 1; k <= mid; ++k) left += (k - lo) * real_[k];
            for (int k = mid + 1; k < hi; ++k) right += (hi - k) * real_[k];
            bands[b] = (left / (mid - lo) + right / (hi - mid)) / (hi - lo);
            if (bands[b] > maximum) maximum = bands[b];
        }
        for (float& band : bands) band = logf(band / maximum + 0.001f);
        for (int c = 0; c < kCoeffs; ++c) {
            float value = 0;
            for (int b = 0; b < kBands; ++b) value += bands[b] * dct_[c][b];
            out[c] = static_cast<int8_t>(value > 127 ? 127 : value < -127 ? -127 : value);
        }
        return real_[peak] > total * 0.085f && narrow < total * 0.96f;
    }

    Sample result_{};
    int length_ = 0, gap_ = 0, voiced_ = 0, structured_ = 0;
    uint16_t floorMin_ = 0, floorMax_ = 0;
    uint8_t probeFrames_ = 0, probeSpeech_ = 0;
    bool overflow_ = false;
    float noise_ = 12;
    int16_t previous_[96]{};
    int8_t sequence_[kMaxFrames][kCoeffs];
    float real_[256], imag_[256], cosine_[128], sine_[128], dct_[kCoeffs][kBands];
};

} // namespace FastBee
