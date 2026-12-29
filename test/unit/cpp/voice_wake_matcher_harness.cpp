// Synthetic spectral sequences exercise the local matcher, not human accuracy.
#include "src/core/VoiceWakeMatcher.h"
#include <cassert>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <type_traits>

using Matcher = FastBee::VoiceWakeMatcher;
using Sample = Matcher::Sample;
static_assert(sizeof(Matcher) <= 8192, "Wake matcher PSRAM budget");
static_assert(sizeof(Sample) <= 400 && std::is_trivially_copyable<Sample>::value, "NVS format");

namespace {
constexpr double tau = 6.283185307179586;
constexpr int word[] = {0, 1, 2};
constexpr int reverse[] = {2, 1, 0};
constexpr int other[] = {3, 4, 5};
constexpr int longer[] = {0, 1, 2, 3, 4, 5};
constexpr int frequencies[][3] = {
    {400, 800, 1200}, {1800, 2500, 3100}, {700, 3500, 4700},
    {3800, 5100, 5700}, {300, 600, 900}, {1300, 1900, 2400}
};

int silence(Matcher& m, int count) {
    const int16_t quiet[160]{};
    int hits = 0;
    for (int n = 0; n < count; ++n) hits += m.push(quiet);
    return hits;
}

template <size_t N>
void utterance(Matcher& m, const int (&order)[N], int blocks, int volume, int pause = 0) {
    int16_t pcm[160];
    for (size_t syllable = 0; syllable < N; ++syllable) {
        if (syllable) assert(silence(m, pause) == 0);
        const int* f = frequencies[order[syllable]];
        for (int n = 0; n < blocks; ++n) {
            const double envelope = 0.65 + 0.35 * std::sin(tau * n / blocks);
            for (int i = 0; i < 160; ++i) {
                const double t = tau * i / 16000;
                pcm[i] = static_cast<int16_t>(envelope * volume *
                    (std::sin(t * f[0]) + 0.8 * std::sin(t * f[1]) + 0.6 * std::sin(t * f[2])));
            }
            assert(!m.push(pcm));
        }
    }
}

// A listener can restart in an already noisy room after every reply.
// The previous gate joined that noise, the word and the trailing silence
// into one overlong sample. Exercise the exact 10 ms streaming interface.
template <size_t N>
bool noisyWord(const Sample& reference, const int (&order)[N], bool broadband,
               int amplitude, int lead, int blocks, bool click = false) {
    Matcher m;
    uint32_t state = 147;
    bool matched = false;
    int16_t pcm[160];
    auto frame = [&](int syllable, int n) {
        for (int i = 0; i < 160; ++i) {
            state = state * 1664525U + 1013904223U;
            const double t = tau * i / 16000;
            double v = amplitude * (broadband ? (int(state >> 20) - 2048) / 2048.0 : std::sin(200 * t));
            if (syllable >= 0) {
                const auto* f = frequencies[syllable];
                v += 3800 * (0.65 + 0.35 * std::sin(tau * n / blocks)) *
                     (std::sin(t * f[0]) + 0.8 * std::sin(t * f[1]) + 0.6 * std::sin(t * f[2]));
            }
            pcm[i] = static_cast<int16_t>(v);
        }
        const bool end = m.push(pcm);
        if ((end || m.earlyCandidate()) && Matcher::similar(reference, m.sample(), !end))
            matched = true;
    };
    assert(silence(m, 70) == 0);
    for (int i = 0; i < lead; ++i) frame(-1, 0);
    assert(!matched);
    if (click) {
        frame(4, 0);
        for (int i = 0; i < 12; ++i) frame(-1, 0);
    }
    for (int index : order)
        for (int n = 0; n < blocks; ++n) frame(index, n);
    for (int i = 0; i < 40; ++i) frame(-1, 0);
    return matched;
}

void backgroundTests(const Sample& ref) {
    for (int mode = 0; mode < 2; ++mode) {
        for (int lead = 28; lead <= 148; lead += 60) {
            assert(noisyWord(ref, word, mode, 220, lead, 22));
            assert(noisyWord(ref, word, mode, 220, lead, 37));
            assert(!noisyWord(ref, reverse, mode, 220, lead, 30));
            assert(!noisyWord(ref, other, mode, 220, lead, 30));
            assert(!noisyWord(ref, longer, mode, 220, lead, 30));
        }
    }
    // A tap before a near miss must not shift alignment enough to hide
    // the changed syllable, or prevent a genuine word from matching.
    constexpr int first[] = {3, 1, 2}, middle[] = {0, 4, 2}, last[] = {0, 1, 5};
    for (int blocks = 22; blocks <= 37; ++blocks) {
        assert(noisyWord(ref, word, false, 0, 28, blocks, true));
        assert(!noisyWord(ref, first, false, 0, 28, blocks, true));
        assert(!noisyWord(ref, middle, false, 0, 28, blocks, true));
        assert(!noisyWord(ref, last, false, 0, 28, blocks, true));
    }
    // The follow-up detector must see a quiet boundary even with a fan.
    Matcher m;
    int8_t features[12]{};
    int16_t pcm[160];
    bool loud = false;
    for (int n = 0; n < 72; ++n) {
        for (int i = 0; i < 160; ++i)
            pcm[i] = static_cast<int16_t>(240 * std::sin(tau * i / 80));
        const bool speech = m.speechFrame(pcm, features, loud);
        if (n >= 15) assert(!speech && !loud);
    }
    // Once speech starts a sustained vowel or flat tail is not a new
    // calibration interval. Do not create an artificial end of question.
    for (int n = 0; n < 40; ++n) {
        for (int i = 0; i < 160; ++i) {
            const double t = tau * i / 16000;
            pcm[i] = static_cast<int16_t>(n < 8 ? 3000 * (std::sin(800*t) + std::sin(1800*t))
                                               : 950 * std::sin(200*t));
        }
        m.speechFrame(pcm, features, loud);
        assert(loud);
    }
}

void rejectContinuousSuffix(const Sample& reference) {
    Matcher m;
    Sample templates[3] = {reference, {}, {}};
    utterance(m, word, 29, 4000);
    assert(silence(m, 25) == 1);
    templates[1] = m.sample();
    utterance(m, word, 31, 6000);
    assert(silence(m, 25) == 1);
    templates[2] = m.sample();
    assert(Matcher::matchesWake(templates, reference, true));

    int16_t voiced[160], fan[160];
    for (int i = 0; i < 160; ++i) {
        const double t = tau * i / 16000;
        voiced[i] = static_cast<int16_t>(300 * (std::sin(800*t) + std::sin(1800*t)));
        fan[i] = static_cast<int16_t>(240 * std::sin(200*t));
    }
    // The 2.5 s cap is crossed during sustained structured sound. Neither
    // a louder suffix nor a 240 ms pause constitutes a new isolated word.
    for (int gap : {0, 24}) {
        for (int i = 0; i < 320; ++i) assert(!m.push(voiced));
        assert(silence(m, gap) == 0);
        utterance(m, word, 30, 5000);
        assert(silence(m, 10) == 0 && !m.earlyCandidate());
        assert(silence(m, 15) == 0);
        utterance(m, word, 30, 5000);
        assert(silence(m, 25) == 1 && Matcher::matchesWake(templates, m.sample(), false));
    }
    // Do not leave the listener stuck if an actual background fan starts
    // during the rejected phrase and continues across the next boundary.
    for (int i = 0; i < 320; ++i) assert(!m.push(voiced));
    for (int i = 0; i < 70; ++i) assert(!m.push(fan));
    utterance(m, word, 30, 5000);
    int hits = 0;
    for (int i = 0; i < 40; ++i) hits += m.push(fan);
    assert(hits == 1 && Matcher::matchesWake(templates, m.sample(), false));
}

void rejectNonWords() {
    Matcher m;
    assert(!m.push(nullptr));
    assert(silence(m, 400) == 0 && !Matcher::valid(m.sample()));
    int16_t pcm[160]{};
    for (int n = 0; n < 100; ++n) {
        for (auto& v : pcm) v = n % 2 ? 32767 : -32768;
        assert(!m.push(pcm)); // DC jumps alone cannot wake
    }
    assert(silence(m, 40) == 0);
    for (int n = 0; n < 120; ++n) {
        for (int i = 0; i < 160; ++i)
            pcm[i] = static_cast<int16_t>(18000 * std::sin(tau * 1000 * i / 16000));
        assert(!m.push(pcm));
    }
    assert(silence(m, 40) == 0);
    uint32_t state = 123;
    for (int n = 0; n < 120; ++n) {
        for (auto& v : pcm) {
            state = state * 1664525U + 1013904223U;
            v = static_cast<int16_t>((state >> 20) - 2048);
        }
        assert(!m.push(pcm));
    }
    assert(silence(m, 40) == 0);
    utterance(m, word, 6, 8000);
    assert(silence(m, 40) == 0); // transient
    utterance(m, longer, 43, 1800);
    assert(silence(m, 40) == 0); // oversize: never accept a clipped prefix
    utterance(m, word, 24, 5000);
    assert(silence(m, 40) == 1); // recovery on the next complete utterance
}
} // namespace

int main() {
    rejectNonWords();
    Matcher m;
    utterance(m, word, 30, 5000);
    assert(silence(m, 9) == 0 && !m.earlyCandidate());
    assert(silence(m, 1) == 0 && m.earlyCandidate());
    const Sample quick = m.sample();
    assert(silence(m, 14) == 0 && !m.earlyCandidate());
    assert(silence(m, 1) == 1);
    const Sample reference = m.sample();
    assert(!std::memcmp(&quick, &reference, sizeof(reference)));
    assert(Matcher::similar(reference, quick, true));
    assert(Matcher::valid(reference) && Matcher::similar(reference, reference));
    backgroundTests(reference);
    rejectContinuousSuffix(reference);

    unsigned char stored[sizeof(Sample)];
    std::memcpy(stored, &reference, sizeof(stored));
    Sample restored{};
    std::memcpy(&restored, stored, sizeof(restored));
    assert(Matcher::similar(reference, restored));
    restored.features[3][4] ^= 1;
    assert(!Matcher::valid(restored) && !Matcher::similar(reference, restored));
    restored = reference;
    restored.frames = 0;
    assert(!Matcher::valid(restored));
    assert(!Matcher::similar(reference, Sample{}));

    const Sample enrolled[3] = {reference, quick, reference};
    assert(Matcher::matchesWake(enrolled, reference, true));
    utterance(m, reverse, 30, 5000);
    assert(silence(m, 40) == 1);
    assert(!Matcher::matchesWake(enrolled, m.sample(), false));
    const Sample mixed[3] = {reference, quick, m.sample()};
    assert(!Matcher::matchesWake(mixed, reference, true));
    assert(Matcher::matchesWake(mixed, reference, false));

    // Different speed and gain, then brief gaps well inside one utterance.
    utterance(m, word, 21, 550);
    assert(silence(m, 10) == 0 && m.earlyCandidate());
    assert(!Matcher::similar(reference, m.sample(), true));
    assert(silence(m, 30) == 1);
    assert(Matcher::similar(reference, m.sample()) && Matcher::similar(m.sample(), reference));
    assert(Matcher::matchesWake(enrolled, m.sample(), false));
    // A pause delimited by the early check cannot split a longer word.
    constexpr int beginning[] = {0, 1}, ending[] = {2};
    utterance(m, beginning, 30, 5000);
    assert(silence(m, 10) == 0 && m.earlyCandidate());
    assert(!Matcher::similar(reference, m.sample(), true));
    assert(silence(m, 2) == 0);
    utterance(m, ending, 30, 5000);
    assert(silence(m, 25) == 1 && m.sample().frames == 102 && m.sample().voiced == 90);
    utterance(m, word, 37, 9500, 5);
    assert(silence(m, 40) == 1 && Matcher::similar(reference, m.sample()));
    utterance(m, reverse, 30, 5000);
    assert(silence(m, 10) == 0 && m.earlyCandidate() && !Matcher::similar(reference, m.sample(), true));
    assert(silence(m, 30) == 1 && !Matcher::similar(reference, m.sample()));
    utterance(m, other, 30, 5000);
    assert(silence(m, 40) == 1 && !Matcher::similar(reference, m.sample()));
    utterance(m, longer, 32, 5000);
    assert(silence(m, 40) == 1 && Matcher::valid(m.sample()) && !Matcher::similar(reference, m.sample()));
}
