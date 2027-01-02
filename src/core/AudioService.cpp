#include "core/AudioService.h"

#if FASTBEE_ENABLE_AUDIO
#include "core/MemoryBudget.h"
#include "peripherals/AudioEs8311.h"
#include "AudioPhrases.h"
#include <Arduino.h>
#include <cstring>
#include <esp_heap_caps.h>
#if FASTBEE_ENABLE_VOICE_CHAT
#include "core/RuntimeFeatureManager.h"
#include "network/VoiceHttpsChannel.h"
#include "VoiceBindingStore.h"
#include <WiFi.h>
#include <ctime>
#include <cstdio>
#include <new>
#include "VoiceWakeProfile.h"
#include "VoiceLocalSpeech.h"
#include "core/SensorConfigEpoch.h"
#include "screen/ScreenInteraction.h"
#endif

namespace FastBee {
namespace {
constexpr uint32_t kMaxToneAgeMs = 250;
constexpr uint32_t kCleanupRetryMs = 1000;
constexpr uint32_t kPermitMs = 60000;
constexpr uint32_t kCaptureMs = 5000;
constexpr uint32_t kHoldMs = 1200;
constexpr uint32_t kWorkerStack = 5120;
constexpr uint32_t kMinFreeBytes = 48U * 1024U;
constexpr uint32_t kMinBlockBytes = 16U * 1024U;

// One envelope per utterance. Apply it to the final mono sample before
// duplicating it into the two slots, never to captured or uploaded PCM.
class SpeechVolume {
public:
    int16_t apply(int sample, int percent) {
        const int scaled = sample * percent / 100;
#if FASTBEE_JC_V3_APP
        // Low-level padding, as in wakePadding(), must not spend the rise
        // before the first audible sample. Preserve the padding and timing.
        if (!gain_ && sample > -32 && sample < 32) return static_cast<int16_t>(scaled);
        constexpr int riseSamples = 16000 / 50; // 20 ms at 16 kHz
        const int target = percent * riseSamples;
        // A volume increase during speech has the same bounded slope as
        // startup. Attenuation and mute take effect on the current block.
        if (gain_ < target) gain_ += percent;
        if (gain_ < target)
            return static_cast<int16_t>(scaled * gain_ / target);
        gain_ = target;
#endif
        return static_cast<int16_t>(scaled);
    }

private:
#if FASTBEE_JC_V3_APP
    int gain_ = 0; // Percent times riseSamples, bounded by 32,000.
#endif
};
}

AudioService& AudioService::instance() {
    static AudioService service;
    static const FeatureInstanceObserver observer{"audio", &AudioService::observe, &service};
    static const bool registered = FeatureInstanceRegistry::instance().registerObserver(&observer);
    (void)registered;
    return service;
}

FeatureInstanceSnapshot AudioService::observe(const void* self) {
    const auto& service = *static_cast<const AudioService*>(self);
    if (service.cleanup_.load()) return FeatureInstanceSnapshot::lifecycle(FeatureInstanceState::CleanupPending);
    if (service.running_.load()) return FeatureInstanceSnapshot::lifecycle(FeatureInstanceState::Running);
#if FASTBEE_ENABLE_VOICE_CHAT
    if (service.warming_.load()) return FeatureInstanceSnapshot::lifecycle(FeatureInstanceState::Running);
#endif
    // The on-demand service owns no worker between tones. Admission and the
    // last tone result are reported separately from the worker lifecycle.
    return FeatureInstanceSnapshot::lifecycle(FeatureInstanceState::Stopped);
}

#if FASTBEE_ENABLE_VOICE_CHAT
namespace {
#if FASTBEE_JC_V3_APP
// Fixed, content-free milestones. Use the board's existing HWCDC queue and
// skip a busy link. Never flush, retry or touch Serial under the audio lock.
template<size_t N>
void voiceStage(const char (&line)[N]) {
    if (Serial.availableForWrite() >= static_cast<int>(N - 1))
        Serial.write(reinterpret_cast<const uint8_t*>(line), N - 1);
}
#define JC_V3_VOICE_STAGE(name) voiceStage("JC_V3_VOICE stage=" #name "\r\n")
#else
#define JC_V3_VOICE_STAGE(name) ((void)0)
#endif

#include "AudioPhrase-awake.h"
// Skip only the low-level padding on the private prompt, preserving the
// voice, amplifier start-up and DMA drain. Recheck replacement clips at build time.
constexpr size_t kWakeSamples = sizeof(clip_awake) / sizeof(int16_t);
constexpr size_t wakePadding() {
    constexpr size_t padding = 400; // 25 ms at each end
    if (kWakeSamples <= padding * 2) return 0;
    for (size_t i = 0; i < padding; ++i) {
        const int a = clip_awake[i], b = clip_awake[kWakeSamples - i - 1];
        if (a <= -32 || a >= 32 || b <= -32 || b >= 32) return 0;
    }
    return padding;
}
constexpr AudioPhrase kWakeReply{"", clip_awake + wakePadding(), kWakeSamples - 2 * wakePadding()};
constexpr size_t kAnswerBytes = 4097; // Full transport text, outside the PCM span.
constexpr size_t kVoiceInputBytes = 160000;
constexpr size_t kVoicePcmBytes = 640000; // Shared transport buffer, up to 20 s of mono s16le playback.
constexpr uint32_t kQuestionWaitMs = 4000;
constexpr uint32_t kWakeEventMs = 1500;
// Keep the original admission budget, including headroom for the TCB and
// concurrent allocations. The stack itself stays in internal, byte-accessible RAM.
constexpr uint32_t kVoiceStackBudget = 16384;
constexpr uint32_t kVoiceStack = 12800;
constexpr uint32_t kWarmHoldMs = 15000;
constexpr uint32_t kWarmIntervalMs = 60000;
constexpr uint32_t kVoiceStartMs = 12500; // Open + begin, still requires continuous contact.
constexpr uint32_t kVoiceNoticeMs = 1500;
constexpr uint32_t kChoiceMs = 15000;
constexpr uint32_t kDraftMs = 300000;
constexpr uint32_t kVoiceCaps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;

void voiceCopy(char* out, size_t capacity, const char* text) {
    if (!out || !capacity) return;
    size_t n = strlen(text);
    const bool truncate = n >= capacity;
    const bool ellipsis = truncate && capacity >= sizeof("…");
    if (truncate) {
        n = capacity - (ellipsis ? sizeof("…") : 1);
        while (n && (text[n] & 0xc0) == 0x80) --n;
    }
    memcpy(out, text, n);
    if (ellipsis) memcpy(out + n, "…", sizeof("…"));
    else out[n] = 0;
}

bool voiceNetworkReady() {
    // On both the S3 and the P4 with hosted Wi-Fi, an AP alone is insufficient.
    return RuntimeFeatureManager::instance().networkReady() && WiFi.status() == WL_CONNECTED;
}

// FreeRTOS can place the stack in a separate block. Budget its bytes up
// front, then measure the actual contiguous reserve again from the worker
// before touching the codec or network. Never count PSRAM as internal RAM.
bool voiceResources(bool pcmAllocated = false, uint32_t pendingStack = kVoiceStackBudget) {
    static_assert(kVoiceStack <= kVoiceStackBudget && kVoiceStackBudget <= MemoryBudget::MQTTS_READY_LARGEST_BLOCK);
    return MemoryBudget::dram8Free() >= MemoryBudget::MQTTS_READY_DRAM_FREE + pendingStack &&
           MemoryBudget::dram8Largest() >= MemoryBudget::MQTTS_READY_LARGEST_BLOCK &&
           heap_caps_get_free_size(kVoiceCaps) >= (pcmAllocated ? 0U : kVoicePcmBytes + kAnswerBytes) +
                                                   kVoiceInputBytes + 128U * 1024U &&
           heap_caps_get_largest_free_block(kVoiceCaps) >= (pcmAllocated ? kVoiceInputBytes : kVoicePcmBytes + kAnswerBytes);
}
} // namespace

struct AudioService::VoiceTrial final : VoiceAuthority {
    using Phase = VoicePhase;
    Phase phase = Phase::Pair;
    char challenge[65]{};
    char* const answer;
    bool textOnly = false;
    std::atomic<bool> stopPlayback{false};
    Feedback feedback = Feedback::None;
    uint32_t feedbackAt = 0;
    VoiceLocalAction resultAction{};
    VoiceLocalAction action{};
    Screen::ScreenControlSession controls;
    char proposed[97]{};
    uint32_t controlEpoch = 0;
    uint32_t ticket = 0, offeredAt = 0;
    bool confirmed = false;
    bool approved = false;
    bool persistent = false;
    bool inputWindow = false;
    bool handsFree = false;
    std::atomic<uint32_t> pageLease{0};
    uint32_t physicalPress = 0;
    uint32_t admissionAt = 0;
    uint32_t dispatchMs = 0, renewMs = 0, beginMs = 0, codecMs = 0;
    uint32_t retryAt = 0;
    uint8_t* pcm;
    VoiceHttpsChannel channel;
    VoiceDeviceClient client;

    explicit VoiceTrial(uint8_t* buffer)
        : answer(reinterpret_cast<char*>(buffer + kVoicePcmBytes)), pcm(buffer),
          client(channel, *this, pcm, kVoicePcmBytes) { memset(answer, 0, kAnswerBytes); }
    uint32_t nowMs() const override { return millis(); }
    int64_t epochSeconds() const override { return static_cast<int64_t>(time(nullptr)); }
    // The matched enterprise handoff permits only a redemption attempt.
    // The server still checks device ownership, grant, service and quota.
    bool deviceAuthorized() const override { return approved; }
    bool providerReady() const override { return approved && channel.provisioned(); }
    bool networkReady() const override { return voiceNetworkReady(); }
    bool uploadConfirmed(uint32_t id) const override {
        return id && id == physicalPress && (!handsFree || millis() - pageLease.load() < WakeProfile::PageLeaseMs);
    }
    bool microphoneApproved(uint32_t id) const override { return id && id == physicalPress; }
};

namespace {
struct WakeWorkspace {
    VoiceWakeMatcher matcher;
    VoiceWakeMatcher::Sample learned{};
    int16_t stereo[160]{}, mono[160]{};
    template<class Active> bool readMono(AudioEs8311& codec, Active active) {
        for (unsigned block = 0; block < 2; ++block) {
            if (!active() || !codec.readFrames(stereo, sizeof(stereo))) return false;
            int left = 0, right = 0;
            for (int i = 0; i < 160; i += 2) {
                left += abs(int(stereo[i]));
                right += abs(int(stereo[i + 1]));
            }
            for (int i = 0; i < 80; ++i)
                mono[block * 80 + i] = stereo[2 * i + (right > left)];
        }
        return true;
    }
    static WakeWorkspace* create() {
        if (heap_caps_get_free_size(kVoiceCaps) < sizeof(WakeWorkspace) + 65536 ||
            heap_caps_get_largest_free_block(kVoiceCaps) < sizeof(WakeWorkspace)) return nullptr;
        void* storage = heap_caps_malloc(sizeof(WakeWorkspace), kVoiceCaps);
        return storage ? new (storage) WakeWorkspace{} : nullptr;
    }
    void destroy() {
        auto* p = reinterpret_cast<volatile uint8_t*>(this);
        for (size_t i = 0; i < sizeof(*this); ++i) p[i] = 0;
        heap_caps_free(this);
    }
};
}

void AudioService::releaseWakeLocked() {
    cancelHandsFreeLocked();
    if (active_ == Job::Wake) ++generation_;
    if (wake_) wake_->destroy();
    wake_ = nullptr;
    wakeRecent_ = wakeEvent_ = wakeFailed_ = false;
}

void AudioService::loadWakeLocked() {
    releaseWakeLocked();
    wakePaused_ = false;
    if (bound_) wake_ = WakeProfile::load(wakeFailed_);
}

AudioService::WakeStatus AudioService::wakeStatus(bool includeSaved) const {
    std::lock_guard<std::mutex> lock(state_);
    WakeStatus result;
    const auto now = millis();
    bool failed = wakeFailed_;
    auto* profile = wake_;
    // A paused feature holds no template in the runtime. Report the saved
    // preference without turning the microphone on.
    if (includeSaved && !profile && (wakePaused_ || !voiceEnabled_ || !enabled()) && !failed)
        profile = WakeProfile::load(failed);
    if (!profile) {
        if (failed) result.state = "failed";
        return result;
    }
    memcpy(result.word, profile->word, sizeof(result.word));
    result.count = profile->count;
    result.enabled = profile->count == 3;
    result.handsFree = profile->handsFree();
    if (!result.enabled) {
        result.state = failed ? "retry" : "learning";
        const auto elapsed = now - wakeStart_;
        if (elapsed < WakeProfile::LearnMs) result.remainingMs = WakeProfile::LearnMs - elapsed;
    } else result.state = failed ? "failed" : wakeRecent_ ? "awake" :
                          active_ == Job::Wake && current() ? "listening" : "ready";
    if (profile != wake_) profile->destroy();
    return result;
}

bool AudioService::learnWakeWord(const char* word) {
    if (!WakeProfile::validLabel(word)) return false;
    std::lock_guard<std::mutex> lock(state_);
    if (!bound_ || !voiceEnabled_ || !acceptsTones() || captureId_ || queued_ != Job::None ||
        (active_ != Job::None && active_ != Job::Wake)) return false;
    auto* profile = WakeProfile::allocate();
    if (!profile) return false;
    releaseWakeLocked();
    permitted_ = false; // Require a new physical grant after the learning request.
    wake_ = profile;
    wakePaused_ = false;
    memcpy(wake_->word, word, strlen(word) + 1);
    wakeStart_ = millis();
    return true;
}

bool AudioService::setWakeHandsFree(bool enabled, uint32_t heldMs) {
    std::lock_guard<std::mutex> lock(state_);
    if (enabled && (heldMs < 2000U || heldMs > 5000U || !voiceEnabled_ || !bound_ ||
                    !acceptsTones() || captureId_ || wakeReplying_ || wakeRecent_ ||
                    !wake_ || wake_->count != 3 || wakeFailed_)) return false;
    if (!enabled) cancelHandsFreeLocked();
    if (!wake_ || wake_->handsFree() == enabled) return true;
    // A partial match or a pending acknowledgement belongs to the old mode.
    if (active_ == Job::Wake) ++generation_;
    wakeEvent_ = wakeRecent_ = handsFreeArmed_ = false;
    wake_->setHandsFree(enabled);
    return true;
}

bool AudioService::clearWakeWord() {
    std::lock_guard<std::mutex> lock(state_);
    releaseWakeLocked();
    wakeFailed_ = !WakeProfile::erase();
    return !wakeFailed_;
}

bool AudioService::serviceWakePage(bool eligible) {
    std::lock_guard<std::mutex> lock(state_);
#if FASTBEE_JC_V3_APP
    eligible = eligible && !cameraReserved_;
#endif
    wakePage_ = eligible;
    wakePageAt_ = millis();
    if (eligible && voice_ && voice_->handsFree) voice_->pageLease.store(wakePageAt_);
    if (!eligible) {
        cancelHandsFreeLocked();
        if (active_ == Job::Wake && current()) ++generation_;
        wakeEvent_ = wakeRecent_ = false;
    }
    // One physical match authorizes at most one question.
    if (!wakeEvent_) return false;
    wakeEvent_ = false;
    const bool fresh = wakeRecent_ && wakePageAt_ - wakeAt_ < kWakeEventMs &&
                       acceptsTones() && bound_ && voiceEnabled_;
    handsFreeArmed_ = fresh && wake_ && wake_->handsFree();
    return fresh;
}

bool AudioService::handsFreeAllowedLocked(uint32_t now) const {
    return wake_ && wake_->count == 3 && wake_->handsFree() && wakePage_ &&
           now - wakePageAt_ < WakeProfile::PageLeaseMs && !permitted_ && bound_ && voiceEnabled_ &&
           acceptsTones() && voiceNetworkReady() && time(nullptr) > 1577836800;
}

void AudioService::cancelHandsFreeLocked() {
    if (wake_ && wake_->handsFree()) wakeRecent_ = false;
    handsFreeArmed_ = wakeEvent_ = false;
    if (wakeReplying_ && current()) ++generation_;
    if (voice_ && voice_->handsFree) stopVoiceLocked();
}

void AudioService::cancelHandsFree() {
    std::lock_guard<std::mutex> lock(state_);
    cancelHandsFreeLocked();
}

bool AudioService::wakeAllowedLocked(uint32_t now) const {
    return wake_ && wake_->count == 3 && wakePage_ && now - wakePageAt_ < WakeProfile::PageLeaseMs &&
           voiceEnabled_ && bound_ && acceptsTones() && !permitted_ && !captureId_ && !warming_ &&
           voiceNotice_ != VoicePhase::Retry &&
           !wakeRecent_ && (!wakeFailed_ || now - wakeRetryAt_ >= 30000) &&
           (wakeReplying_ || !voice_ || voice_->phase == VoicePhase::Bound || voice_->phase == VoicePhase::Ready);
}

void AudioService::learnLocalClip(const int16_t* mono, size_t count) {
    {
        std::lock_guard<std::mutex> lock(state_);
        if (!wake_ || wake_->count >= 3 || !current() || !permitLocked(millis())) return;
    }
    // Use the existing physical local recording only. No web-supplied audio
    // and no transcript, model response or cloud turn can train a word.
    auto* work = WakeWorkspace::create();
    bool found = false;
    if (work) {
        for (size_t n = 0; n < count + 6400 && current(); n += 160) {
            if (!work->matcher.push(n + 160 <= count ? mono + n : work->mono)) continue;
            if (found) { found = false; break; }
            work->learned = work->matcher.sample();
            found = VoiceWakeMatcher::valid(work->learned);
        }
    }
    {
        std::lock_guard<std::mutex> lock(state_);
        if (wake_ && wake_->count < 3 && current() && permitLocked(millis()) &&
            millis() - wakeStart_ < WakeProfile::LearnMs) {
            for (unsigned i = 0; found && i < wake_->count; ++i)
                found = VoiceWakeMatcher::similar(work->learned, wake_->samples[i], false, true);
            wakeFailed_ = !found;
            if (found) {
                wake_->samples[wake_->count++] = work->learned;
                if (wake_->count == 3 && !wake_->save()) {
                    wake_->samples[--wake_->count] = {};
                    wakeFailed_ = true;
                }
            }
        }
    }
    if (work) work->destroy();
}

const char* AudioService::listenWake(AudioEs8311& codec, bool& sent) {
    const auto allowed = [](const void* context) {
        auto& service = *static_cast<const AudioService*>(context);
        std::lock_guard<std::mutex> lock(service.state_);
        return service.current() && service.wakeAllowedLocked(millis());
    };
    if (!allowed(this)) return nullptr;
    auto* work = WakeWorkspace::create();
    if (!work) return "WAKE_MEMORY";
    const char* error = codec.start(allowed, this);
    if (!error) result_.store("listening");
    while (!error && allowed(this)) {
        if (!work->readMono(codec, [this] { return current(); })) { error = "WAKE_RX"; break; }
        if (!current()) break;
        const bool early = !work->matcher.push(work->mono);
        if (early && !work->matcher.earlyCandidate()) continue;
        std::lock_guard<std::mutex> lock(state_);
        if (!current() || !wakeAllowedLocked(millis())) break;
        if (VoiceWakeMatcher::matchesWake(wake_->samples, work->matcher.sample(), early)) {
            wakeReplying_ = true;
            // The listener may have run for hours. Age the prompt from the
            // actual match, independently of the next question's deadline.
            requestedAt_ = millis();
            break;
        }
    }
    work->destroy();
    if (!error && wakeReplying_ && allowed(this)) {
        if (!codec.stop()) return "AUDIO_RX_STOP";
        if (allowed(this)) error = playPhrase(codec, sent);
    }
    return current() ? error : nullptr;
}

const char* AudioService::recordQuestion(AudioEs8311& codec, int16_t* samples, size_t& count) {
    // A wake event only opens a local question window. Never send the wake
    // phrase itself, or start a billable turn before a complete utterance.
    const auto allowed = [](const void* context) {
        auto& service = *static_cast<const AudioService*>(context);
        std::lock_guard<std::mutex> lock(service.state_);
        return service.current() && service.handsFreeAllowedLocked(millis());
    };
    if (!allowed(this)) return nullptr;
    auto* work = WakeWorkspace::create();
    if (!work) return "WAKE_MEMORY";
    const char* error = codec.start(allowed, this);
    uint32_t start = 0;
    if (!error) {
        JC_V3_VOICE_STAGE(rx);
        std::lock_guard<std::mutex> lock(state_);
        start = millis();
        if (current() && handsFreeAllowedLocked(start)) {
            // The entire question window belongs to the enabled RX channel.
            pressedAt_ = start;
            result_.store("waiting_question");
        }
    }
    constexpr size_t block = 160, prefix = 16 * block, limit = kVoiceInputBytes / 2;
    static_assert(prefix * 2 <= limit, "Insufficient PCM space for prefix rotation");
    size_t used = 0, next = 0;
    unsigned voiced = 0, quiet = 0, onset = 0;
    bool recording = false, changed = false;
    int8_t first[12]{}, features[12]{};
    // Bound by both the sample count and the clock, even with a faulty codec.
    for (unsigned n = 0; !error && n < (kQuestionWaitMs + kCaptureMs) / 10 && allowed(this); ++n) {
        if (!recording && millis() - start >= kQuestionWaitMs) break;
        if (recording && (used + block > limit || millis() - pressedAt_ >= kCaptureMs)) break;
        if (!work->readMono(codec, [this] { return current(); })) { error = "WAKE_RX"; break; }
        if (!current()) break;
        bool loud;
        const bool speech = work->matcher.speechFrame(work->mono, features, loud);
        if (!recording) {
            // Keep 160 ms before onset without shifting 4800 bytes of PSRAM
            // every 10 ms. Linearize the ring only when speech is confirmed.
            memcpy(samples + next, work->mono, sizeof(work->mono));
            next = (next + block) % prefix;
            if (used < prefix) used += block;
            onset = speech ? onset + 1 : 0;
            if (onset < 4) continue;
            if (used == prefix && next) {
                memcpy(samples + prefix, samples, next * sizeof(*samples));
                memmove(samples, samples + next, prefix * sizeof(*samples));
            }
            std::lock_guard<std::mutex> lock(state_);
            if (!current() || !handsFreeAllowedLocked(millis())) break;
            recording = true;
            pressedAt_ = millis() - static_cast<uint32_t>(used / 16);
            voice_->phase = VoicePhase::HandsFreeRecording;
            result_.store("recording");
            memcpy(first, features, sizeof(first));
        } else {
            memcpy(samples + used, work->mono, sizeof(work->mono));
            used += block;
        }
        if (speech) {
            ++voiced;
            int difference = 0;
            for (unsigned i = 0; i < sizeof(first); ++i) {
                const int delta = features[i] - first[i];
                difference += delta * delta;
            }
            changed |= difference > 150;
        }
        quiet = loud ? 0 : quiet + 1;
        if (quiet >= 55) {
            // Keep 100 ms of trailing silence. Reject clicks, steady tones
            // and any overlong input whose ending could change the intent.
            if (voiced >= 15 && changed) count = used - (quiet - 10) * block;
            break;
        }
    }
    if (!codec.stop()) error = "AUDIO_RX_STOP";
    work->destroy();
    if (!error && count) {
        std::lock_guard<std::mutex> lock(state_);
        if (current() && handsFreeAllowedLocked(millis())) {
            released_ = true;
            voice_->phase = VoicePhase::Sending;
        } else count = 0;
    }
    return current() ? error : nullptr;
}

void AudioService::configureVoice(bool enabled) {
    std::lock_guard<std::mutex> lock(state_);
    if (enabled && !voiceEnabled_) {
        bound_ = VoiceBindingStore{}.load();
        bindingKnown_ = true;
        loadWakeLocked();
    }
    voiceEnabled_ = enabled;
    if (!enabled) {
        releaseWakeLocked();
        draft_ = {};
        voiceFailed_ = false;
        voiceNotice_ = VoicePhase::Disabled;
        stopVoiceLocked();
    }
}

AudioService::VoiceBindingStatus AudioService::voiceBindingStatus() {
    std::lock_guard<std::mutex> lock(state_);
    if (!bindingKnown_) {
        bound_ = VoiceBindingStore{}.load();
        bindingKnown_ = true;
    }
    const bool pending = voice_ && voice_->persistent &&
        (voice_->phase == VoicePhase::Pair || voice_->phase == VoicePhase::Opening);
    return {bound_, pending, voiceFailed_};
}

bool AudioService::forgetVoiceBinding() {
    std::lock_guard<std::mutex> lock(state_);
    releaseWakeLocked();
    const bool cleared = WakeProfile::erase();
    draft_ = {};
    voiceNotice_ = VoicePhase::Disabled;
    stopVoiceLocked();
    bound_ = false;
    bindingKnown_ = VoiceBindingStore::forget();
    voiceFailed_ = !bindingKnown_;
    return bindingKnown_ && cleared;
}

AudioService::VoiceTrial* AudioService::allocateVoiceLocked() {
    auto* pcm = static_cast<uint8_t*>(heap_caps_malloc(kVoicePcmBytes + kAnswerBytes, kVoiceCaps));
    if (!pcm) return nullptr;
    auto* trial = new (std::nothrow) VoiceTrial(pcm);
    if (!trial) heap_caps_free(pcm);
    return trial;
}

bool AudioService::prepareVoice(char challenge[65], bool persistent) {
    if (!challenge) return false;
    challenge[0] = 0;
    std::lock_guard<std::mutex> lock(state_);
    if (!voiceEnabled_ || !enabled() || cleanup_.load() || bound_ || voice_ || active_ != Job::None ||
        queued_ != Job::None || !voiceNetworkReady() || !voiceResources() || time(nullptr) < 1577836800)
        return false;
    auto* trial = allocateVoiceLocked();
    if (!trial) return false;
    if (!trial->client.createChallenge(trial->challenge)) {
        auto* pcm = trial->pcm;
        delete trial; // No socket was opened.
        heap_caps_free(pcm);
        return false;
    }
    trial->persistent = persistent;
    voice_ = trial;
    voiceNotice_ = VoicePhase::Disabled;
    voiceFailed_ = false;
    memcpy(challenge, trial->challenge, sizeof(trial->challenge));
    return true;
}

bool AudioService::openVoice(const char* challenge, bool persistent) {
    std::lock_guard<std::mutex> lock(state_);
    if (!voiceEnabled_ || !enabled() || !voice_ || !challenge || cleanup_.load() ||
        active_ != Job::None || queued_ != Job::None || voice_->phase != VoiceTrial::Phase::Pair ||
        persistent != voice_->persistent || strcmp(challenge, voice_->challenge) ||
        !voice_->client.challengeRemainingMs() ||
        !voiceNetworkReady()) return false;
    voice_->approved = true;
    voice_->phase = VoiceTrial::Phase::Opening;
    enqueueLocked(Job::VoiceOpen);
    return true;
}

void AudioService::stopVoiceLocked() {
    if (queued_ == Job::VoiceWait) {
        queued_ = Job::None;
        captureId_ = 0;
    }
    if (!voice_ || voice_->phase == VoiceTrial::Phase::Closing) return;
    voice_->feedback = Feedback::None;
    if (voice_->phase == VoicePhase::Speaking) diagnostics_.playback = "CANCELLED";
    voice_->phase = VoiceTrial::Phase::Closing;
    voice_->action = {};
    voice_->ticket = 0;
    voice_->confirmed = false;
    memset(voice_->answer, 0, kAnswerBytes);
    voice_->client.requestCancel(); // Atomic. All network cleanup belongs to the worker.
    if (active_ == Job::VoiceTurn || queued_ == Job::VoiceTurn) {
        captureId_ = 0;
        released_ = false;
    }
    if (voiceJob(queued_)) queued_ = Job::None;
    if (voiceJob(active_)) ++generation_;
    voice_->retryAt = millis() - kCleanupRetryMs;
}

bool AudioService::cancelVoice(const char* challenge) {
    std::lock_guard<std::mutex> lock(state_);
    if (!voice_ || (challenge && strcmp(challenge, voice_->challenge))) return false;
    draft_ = {};
    stopVoiceLocked();
    return true;
}

bool AudioService::cancelVoiceCaptureLocked(uint32_t id, uint32_t now) {
    if (id && queued_ == Job::VoiceWait && id == captureId_) {
        stopVoiceLocked();
        return true;
    }
    // A stray touch, cancelled contact, or old screen must never interrupt a
    // pending binding, a different press, or a turn whose release was accepted.
    if (!id || !voice_ || id != captureId_ || id != voice_->physicalPress || released_ ||
        (active_ != Job::VoiceTurn && queued_ != Job::VoiceTurn) ||
        (voice_->phase != VoicePhase::Starting && voice_->phase != VoicePhase::Recording)) return false;
    voiceNoticeAt_ = now;
    voiceNotice_ = voice_->inputWindow && now - pressedAt_ >= kCaptureMs
        ? VoicePhase::TimedOut : VoicePhase::Cancelled;
    stopVoiceLocked();
    return true;
}

bool AudioService::cancelVoiceCapture(uint32_t id) {
    std::lock_guard<std::mutex> lock(state_);
    return cancelVoiceCaptureLocked(id, millis());
}

void AudioService::voiceFailureLocked(const char* error) {
    voiceFailed_ = true;
    diagnostics_.reason = voice_ && voice_->client.fault() == VoiceDeviceClient::Fault::Network
        ? "NETWORK" : error;
    diagnostics_.playback = "NONE";
    diagnostics_.synthesisMs = diagnostics_.playbackMs = 0;
    voiceMemoryRetry_ = !strcmp(error, "AUDIO_NO_MEMORY") || !strcmp(error, "AUDIO_PSRAM") ||
                        !strcmp(error, "AUDIO_TASK_ALLOC");
    if (voiceMemoryRetry_) {
        // Keep the listener from immediately reclaiming the released stack
        // during the retry notice. Only another press can authorize a turn.
        if (active_ == Job::Wake) ++generation_;
        voiceNotice_ = VoicePhase::Retry;
        voiceNoticeAt_ = millis();
#if defined(ARDUINO_ARCH_ESP32) && !defined(UNIT_TEST)
        Serial.printf("[VOICE] stage=admission reason=%s active=%u free=%u largest=%u psram=%u block=%u\n",
                      error, unsigned(active_), unsigned(MemoryBudget::dram8Free()),
                      unsigned(MemoryBudget::dram8Largest()), unsigned(heap_caps_get_free_size(kVoiceCaps)),
                      unsigned(heap_caps_get_largest_free_block(kVoiceCaps)));
#endif
    }
    // Only firmware-owned error names and numeric HTTP status are displayed.
    // No reply body, speech, host or authorization data survives teardown.
    const bool renew = !strcmp(error, "VOICE_RENEW");
    const bool begin = !strcmp(error, "VOICE_BEGIN");
    const bool submit = !strcmp(error, "VOICE_SUBMIT");
    if (!voice_ || !(renew || begin || submit || !strcmp(error, "VOICE_INPUT"))) {
        const char* hint = "语音未完成";
        if (!strcmp(error, "VOICE_BINDING_READ")) hint = "无法读取绑定";
        else if (strstr(error, "MEMORY") || strstr(error, "PSRAM") || strstr(error, "TASK_ALLOC"))
            hint = "可用内存不足";
        else if (!strncmp(error, "AUDIO_", 6)) hint = "音频异常";
        snprintf(voiceHint_, sizeof(voiceHint_), "%s %s", hint, error);
        return;
    }
    using Fault = VoiceDeviceClient::Fault;
    const auto& client = voice_->client;
    const char* stage = renew ? "续期" : begin ? "启动" : submit ? "提交" : "录音";
    const char* reason = "失败";
    switch (client.fault()) {
    case Fault::DailyLimit: voiceCopy(voiceHint_, sizeof(voiceHint_), "今日语音对话次数已用完"); return;
    case Fault::QuotaDisabled: voiceCopy(voiceHint_, sizeof(voiceHint_), "本部门已停用语音对话"); return;
    case Fault::ModelConfig: voiceCopy(voiceHint_, sizeof(voiceHint_), "请检查后台模型设置"); return;
    case Fault::Recognition: voiceCopy(voiceHint_, sizeof(voiceHint_), "语音识别服务异常"); return;
    case Fault::Model: voiceCopy(voiceHint_, sizeof(voiceHint_), "模型回答失败"); return;
    case Fault::RepeatRequired: voiceCopy(voiceHint_, sizeof(voiceHint_), "没听清，请再说一次"); return;
    case Fault::Clock: voiceCopy(voiceHint_, sizeof(voiceHint_), "请检查设备校时"); return;
    case Fault::Timeout: reason = "超时"; break;
    case Fault::Network:
        if (renew) {
            voiceCopy(voiceHint_, sizeof(voiceHint_), "续期连接中断，未发送语音");
            return;
        }
        reason = "连接中断";
        break;
    case Fault::Busy: reason = "服务忙"; break;
    case Fault::Quota: reason = "请求受限"; break;
    case Fault::Provider: reason = "服务不可用"; break;
    case Fault::Protocol: reason = "响应异常"; break;
    case Fault::Unauthorized: reason = "授权失效"; break;
    case Fault::AccessRejected: reason = "访问受限"; break;
    case Fault::Denied: reason = "已过期"; break;
    default: break;
    }
    const unsigned status = client.responseStatus();
    if (status) snprintf(voiceHint_, sizeof(voiceHint_), "%s%s %u", stage, reason, status);
    else snprintf(voiceHint_, sizeof(voiceHint_), "%s%s", stage, reason);
}

void AudioService::setVoiceCardVisible(bool visible) {
    {
        std::lock_guard<std::mutex> lock(state_);
        if (!visible) {
            if (voice_) voice_->controls.reset();
            voiceCardVisible_ = false;
#if FASTBEE_JC_V3_APP
            // A released request may already have reached the server. Closing
            // locally discards late speech and control proposals without replay.
            if (voice_ && ((voice_->phase == VoicePhase::Recording && released_) ||
                           voice_->phase == VoicePhase::Sending || voice_->phase == VoicePhase::Speaking))
                stopVoiceLocked();
#endif
            if (queued_ == Job::VoiceWait) stopVoiceLocked();
            if (voice_) feedbackLocked(Feedback::None);
            if (voice_ && voice_->handsFree) cancelHandsFreeLocked();
            if (voice_ && voice_->phase == VoicePhase::Bound) stopVoiceLocked();
            else if (voice_) cancelVoiceCaptureLocked(voice_->physicalPress, millis());
            return;
        }
#if FASTBEE_JC_V3_APP
        // A navigation repaint can precede the old camera's final teardown.
        // Leave visibility unlatched so the next pass can still warm the link.
        if (cameraReserved_) return;
#endif
        // A trained microphone takes priority over speculative TLS. The
        // actual question will still connect after the local utterance ends.
        if ((wake_ && wake_->count == 3) ||
            voiceCardVisible_ || !bound_ || !voiceEnabled_ || !acceptsTones() ||
            !voiceNetworkReady() || time(nullptr) < 1577836800) return;
        if (active_ != Job::None || queued_ != Job::None) return;
        voiceCardVisible_ = true;
        const uint32_t now = millis();
        if (voice_ || voiceFailed_ || (warmedOnce_ && now - warmAt_ < kWarmIntervalMs) ||
            !voiceResources()) return;
        voice_ = allocateVoiceLocked();
        if (!voice_) return;
        voice_->phase = VoicePhase::Bound;
        voice_->persistent = true;
        warming_ = true;
        warmedOnce_ = true;
        warmAt_ = now;
    }
    // TLS may block on DNS. Do not occupy the screen or the audio worker:
    // an offline alarm must still be able to preempt a pending press.
    if (xTaskCreate(warmTransport, "voice-tls", kVoiceStack, this, 1, nullptr) != pdPASS) {
        std::lock_guard<std::mutex> lock(state_);
        warming_ = false;
        // Leave the unopened channel available for a normal on-demand press.
    }
}

void AudioService::warmTransport(void* self) {
    auto& service = *static_cast<AudioService*>(self);
    VoiceTrial* trial = nullptr;
    {
        std::lock_guard<std::mutex> lock(service.state_);
        if (service.voice_->phase != VoicePhase::Closing && service.acceptsTones() &&
#if FASTBEE_JC_V3_APP
            !service.cameraReserved_ &&
#endif
            voiceNetworkReady()) trial = service.voice_;
    }
    if (trial && voiceResources(true, 0)) {
        JC_V3_VOICE_STAGE(warm);
        trial->channel.connect();
    }
#if defined(ARDUINO_ARCH_ESP32) && !defined(UNIT_TEST)
    Serial.printf("[VOICE] warm_stack_free_min=%u\n", unsigned(uxTaskGetStackHighWaterMark(nullptr)));
#endif
    {
        std::lock_guard<std::mutex> lock(service.state_);
        // Only poll() may now give the channel to a turn or to cleanup.
        service.warming_ = false;
        if (service.queued_ == Job::VoiceTurn) service.voice_->admissionAt = service.queuedAt_ = millis();
    }
    vTaskDelete(nullptr);
}

uint32_t AudioService::beginVoiceCapture() {
    std::lock_guard<std::mutex> lock(state_);
    return beginVoiceLocked(false);
}

bool AudioService::beginHandsFreeCapture() {
    std::lock_guard<std::mutex> lock(state_);
    const auto now = millis();
    if (!handsFreeArmed_) return false;
    handsFreeArmed_ = false;
    if (!wakeRecent_ || now - wakeAt_ >= kWakeEventMs || !handsFreeAllowedLocked(now) ||
        (voice_ && !voice_->persistent)) return false;
    // The previous worker's stack or expired session can still be retiring.
    // Retry admission on the next eligible screen refresh only, within the
    // original 1.5 s event. Never retry after starting RX or a network turn.
    if (warming_ || active_ == Job::VoiceClose || (voice_ && voice_->phase == VoicePhase::Closing) ||
        !voiceResources(voice_ != nullptr)) {
        wakeEvent_ = true;
        return false;
    }
    return beginVoiceLocked(true) != 0;
}

uint32_t AudioService::beginVoiceLocked(bool handsFree) {
#if FASTBEE_JC_V3_APP
    if (cameraReserved_) return 0;
#endif
    if (!voiceEnabled_ || !acceptsTones() || (active_ != Job::None && active_ != Job::Wake) || queued_ != Job::None ||
        !voiceNetworkReady() || time(nullptr) < 1577836800) return 0;
    // Ready and prewarmed sessions already own their PCM buffer. Let the
    // press stop the wake listener before poll() checks the full worker
    // budget. Checking while its stack and DMA are live can reject every
    // press without ever giving the listener a chance to retire.
    const bool waitForWake = !voice_ && !handsFree && active_ == Job::Wake && !voiceResources();
    if (!voice_) {
        if (!bound_) return 0;
        if (!waitForWake) {
            if (!voiceResources()) { voiceFailureLocked("AUDIO_NO_MEMORY"); return 0; }
            voice_ = allocateVoiceLocked();
            if (!voice_) { voiceFailureLocked("AUDIO_PSRAM"); return 0; }
            voice_->persistent = true;
        }
    } else if (voice_->phase == VoicePhase::Bound) {
        if (!bound_) return 0;
    } else if (voice_->phase != VoiceTrial::Phase::Ready ||
               (!voice_->persistent && !voice_->client.sessionReady())) return 0;
    permitted_ = false;
    wakeRecent_ = wakeEvent_ = handsFreeArmed_ = false;
    voiceNotice_ = VoicePhase::Disabled;
    voiceFailed_ = false;
    if (!++nextCapture_) ++nextCapture_;
    captureId_ = nextCapture_;
    pressedAt_ = heldAt_ = millis();
    released_ = false;
    // A manual press can arrive while the listener still owns DMA and its
    // task stack. Hold only the contact ID until it has stopped. No PCM,
    // worker, microphone or transport is acquired by this pending state.
    if (waitForWake) enqueueLocked(Job::VoiceWait);
    else queueVoiceTurnLocked(handsFree);
    return captureId_;
}

void AudioService::queueVoiceTurnLocked(bool handsFree) {
    voice_->feedback = Feedback::None;
    voice_->stopPlayback.store(false);
    voice_->resultAction = {};
    voice_->physicalPress = captureId_;
    voice_->admissionAt = pressedAt_;
    voice_->dispatchMs = voice_->renewMs = voice_->beginMs = voice_->codecMs = 0;
    voice_->approved = true;
    voice_->inputWindow = false;
    voice_->handsFree = handsFree;
    voice_->pageLease.store(wakePageAt_);
    voice_->action = {};
    voice_->ticket = 0;
    voice_->confirmed = false;
    voice_->phase = handsFree ? VoicePhase::Listening : VoicePhase::Starting;
    if (!handsFree) memset(voice_->answer, 0, kAnswerBytes);
    enqueueLocked(Job::VoiceTurn);
    queuedAt_ = pressedAt_;
}

uint32_t AudioService::choiceRemainingLocked(uint32_t now) const {
    if (!voice_ || voice_->phase != VoicePhase::Confirm || !voice_->ticket ||
        !acceptsTones() || !voiceEnabled_ || !voice_->client.sessionReady()) return 0;
    const uint32_t age = now - voice_->offeredAt;
    return age < kChoiceMs ? kChoiceMs - age : 0;
}

void AudioService::dismissChoiceLocked(const char* message) {
    if (!voice_ || voice_->phase != VoicePhase::Confirm) return;
    voice_->controls.reset();
    voice_->proposed[0] = 0;
    voice_->ticket = 0;
    voice_->action = {};
    voice_->confirmed = false;
    voice_->phase = VoicePhase::Ready;
    voiceCopy(voice_->answer, kAnswerBytes, message);
    feedbackLocked(!strcmp(message, "已取消") ? Feedback::Cancelled :
                   !strcmp(message, "确认已过期") ? Feedback::Expired : Feedback::Unavailable);
}

uint32_t AudioService::pendingVoiceChoice() const {
    std::lock_guard<std::mutex> lock(state_);
    return choiceRemainingLocked(millis()) && !voice_->confirmed ? voice_->ticket : 0;
}

void AudioService::resetVoiceControls() {
    std::lock_guard<std::mutex> lock(state_);
    if (voice_) voice_->controls.reset();
}

bool AudioService::peekVoiceChoice(uint32_t ticket, VoiceLocalAction& action) const {
    std::lock_guard<std::mutex> lock(state_);
    if (!ticket || !choiceRemainingLocked(millis()) || voice_->confirmed || voice_->ticket != ticket) return false;
    action = voice_->action;
    return true;
}

// A grant belongs to this live binding only. Preparing the prompt does not
// grant anything. Only an accepted command can open or refresh the window.
bool AudioService::prepareVoiceControl(uint32_t ticket, const char* binding, uint32_t revision,
                                       uint32_t epoch, uint32_t idleSeconds, const char* prompt) {
    std::lock_guard<std::mutex> lock(state_);
    const uint32_t now = millis();
    if (!ticket || !choiceRemainingLocked(now) || voice_->confirmed || voice_->ticket != ticket ||
        !voice_->action.control()) return false;
    auto& v = *voice_;
    if (!binding || !binding[0] || strlen(binding) >= sizeof(v.proposed) ||
        !revision || !SensorConfigEpoch::matches(epoch) || idleSeconds < 15 || idleSeconds > 600 ||
        (v.proposed[0] && (strcmp(binding, v.proposed) || v.controlEpoch != epoch))) {
        dismissChoiceLocked(!binding && prompt ? prompt : "设备配置已变化，请重新操作");
        return false;
    }
    if (!bound_ || !v.persistent) {
        if (v.action.motor()) dismissChoiceLocked("请先绑定独立语音");
        return false;
    }
    v.controls.observe(revision, now, idleSeconds);
    if (v.controlEpoch != epoch || !v.controls.allows(binding)) v.controls.reset();
    v.controlEpoch = epoch;
    strcpy(v.proposed, binding);
    if (!v.controls.allows(binding)) {
        voiceCopy(v.answer, kAnswerBytes, prompt);
        feedbackLocked(Feedback::Confirm);
        return false;
    }
    v.confirmed = true;
    return true;
}

void AudioService::finishVoiceChoice(uint32_t ticket, bool confirm) {
    std::lock_guard<std::mutex> lock(state_);
    if (!ticket || !voice_ || voice_->phase != VoicePhase::Confirm || voice_->ticket != ticket) return;
    if (confirm && choiceRemainingLocked(millis())) voice_->confirmed = true;
    else dismissChoiceLocked(confirm ? "确认已过期" : "已取消");
}

// The screen task consumes a confirmed selection on the same release event.
// There is no deferred command queue and no replay after a page change.
bool AudioService::takeVoiceChoice(uint32_t ticket, VoiceLocalAction& action) {
    std::lock_guard<std::mutex> lock(state_);
    if (!ticket || !voice_ || voice_->phase != VoicePhase::Confirm || ticket != voice_->ticket ||
        !voice_->confirmed) return false;
    if (!choiceRemainingLocked(millis())) {
        dismissChoiceLocked("确认已过期");
        return false;
    }
    if ((voice_->action.kind == VoiceLocalAction::Draft || voice_->action.motor()) && (!bound_ || !voice_->persistent)) {
        dismissChoiceLocked("请先绑定独立语音");
        return false;
    }
    if ((voice_->action.motor() && !voice_->proposed[0]) ||
        (voice_->proposed[0] && !SensorConfigEpoch::matches(voice_->controlEpoch))) {
        dismissChoiceLocked("设备配置已变化，请重新操作");
        return false;
    }
    feedbackLocked(Feedback::None);
    action = voice_->resultAction = voice_->action;
    if (action.kind == VoiceLocalAction::Draft) {
        draft_ = action;
        draftId_ = ticket;
        draftAt_ = millis();
    }
    voice_->action = {};
    voice_->confirmed = false;
    voice_->phase = VoicePhase::Ready;
    voiceCopy(voice_->answer, kAnswerBytes, "正在处理");
    return true;
}

bool AudioService::takeImmediateVoiceChoice(uint32_t ticket, VoiceLocalAction& action) {
    std::lock_guard<std::mutex> lock(state_);
    if (!ticket || !bound_ || !voice_ || !voice_->persistent || voice_->ticket != ticket ||
        voice_->confirmed || voice_->action.control() || !voice_->action.immediate() || !choiceRemainingLocked(millis())) return false;
    action = voice_->resultAction = voice_->action;
    voice_->action = {};
    voice_->phase = VoicePhase::Ready;
    voiceCopy(voice_->answer, kAnswerBytes, "正在处理");
    return true;
}

bool AudioService::voiceDraft(VoiceLocalAction& draft, uint32_t& id, uint32_t& remaining) {
    std::lock_guard<std::mutex> lock(state_);
    const uint32_t age = millis() - draftAt_;
    if (draft_.kind != VoiceLocalAction::Draft || !bound_ || !voiceEnabled_ || !enabled() || age >= kDraftMs)
        return false;
    draft = draft_;
    id = draftId_;
    remaining = kDraftMs - age;
    return true;
}

AudioService::VoiceDiagnostics AudioService::voiceDiagnostics() const {
    std::lock_guard<std::mutex> lock(state_);
    return diagnostics_;
}

void AudioService::stopPlayback() {
    std::lock_guard<std::mutex> lock(state_);
#if FASTBEE_JC_V3_APP
    if (voice_ && voice_->phase == VoicePhase::Sending) {
        voiceNotice_ = VoicePhase::Stopped;
        voiceNoticeAt_ = millis();
        stopVoiceLocked();
        return;
    }
#endif
    if (voice_ && voice_->phase == VoicePhase::Speaking) {
        if (active_ == Job::Feedback) ++generation_;
        else if (active_ == Job::VoiceTurn) voice_->stopPlayback.store(true);
    }
}

void AudioService::feedbackLocked(Feedback kind) {
    // One replaceable slot per session. A fast confirmation supersedes
    // its prompt, never the other way around. No command is queued here.
    if (active_ == Job::Feedback) ++generation_;
    voice_->feedback = kind;
    voice_->feedbackAt = millis();
}

const char* AudioService::playFeedback(AudioEs8311& codec, bool& sent) {
    VoiceLocalSpeech speech;
    using Prompt = VoiceLocalSpeech::Prompt;
    {
        std::lock_guard<std::mutex> lock(state_);
        if (!current() || !voice_ || !voice_->client.sessionReady()) return nullptr;
        auto& v = *voice_;
        const auto kind = v.feedback;
        v.feedback = Feedback::None;
        if (kind == Feedback::None || millis() - v.feedbackAt > 1500) return nullptr;
        if (kind == Feedback::Confirm) {
            if (!choiceRemainingLocked(millis()) || v.confirmed) return nullptr;
            speech.prepare(Prompt::Confirm);
        } else {
            if (v.phase != VoicePhase::Ready) return nullptr;
            if (kind == Feedback::Result) speech.prepare(v.resultAction, v.answer);
            else speech.prepare(kind == Feedback::Expired ? Prompt::Expired :
                                kind == Feedback::Cancelled ? Prompt::Cancelled :
                                kind == Feedback::Unavailable ? Prompt::Unavailable :
                                !strcmp(diagnostics_.reason, "TRANSPORT") ? Prompt::Network : Prompt::Fallback);
            v.phase = VoicePhase::Speaking;
            if (kind == Feedback::Result && speech.fallback()) {
                ++diagnostics_.degraded;
                v.textOnly = true;
            }
        }
        diagnostics_.playback = kind == Feedback::Confirm ? "CONFIRM" :
            kind == Feedback::Fallback || speech.fallback() ? "FALLBACK" : "LOCAL";
    }
    const auto start = millis();
    const auto valid = [&] { return current() && millis() - start < 20500 && voice_->client.sessionReady(); };
    if (!valid()) return nullptr;
    if (auto failure = codec.start()) return failure;
    int16_t mono[80]{}, frames[160]{};
    if (!codec.writeFrames(frames, sizeof(frames))) return "AUDIO_TX";
    if (!valid()) return nullptr;
    if (!codec.setAmplifier(true)) return "AUDIO_PA_ENABLE";
    result_.store("playing");
    bool played = false;
    SpeechVolume speechVolume;
    for (int drain = 0; drain < 4;) {
        if (!valid()) return nullptr;
        const auto n = speech.read(mono, 80);
        if (!n) ++drain;
        else played = true;
        const int level = volume();
        for (size_t i = 0; i < 80; ++i)
            frames[i * 2] = frames[i * 2 + 1] = i < n ? speechVolume.apply(mono[i], level) : 0;
        if (!codec.writeFrames(frames, sizeof(frames))) return "AUDIO_TX";
    }
    sent = played;
    return nullptr;
}

void AudioService::reportVoiceChoice(uint32_t ticket, const char* text, bool accepted) {
    std::lock_guard<std::mutex> lock(state_);
    if (!ticket || !voice_ || ticket != voice_->ticket || voice_->phase != VoicePhase::Ready) return;
    if (voice_->proposed[0]) {
        if (accepted && bound_ && voice_->persistent && SensorConfigEpoch::matches(voice_->controlEpoch))
            voice_->controls.approve(voice_->proposed, millis());
        else voice_->controls.reset();
        voice_->proposed[0] = 0;
    }
    voice_->ticket = 0;
    voiceCopy(voice_->answer, kAnswerBytes, text);
    feedbackLocked(voice_->resultAction.control() && !accepted ? Feedback::Unavailable : Feedback::Result);
}

AudioService::VoicePhase AudioService::voicePresentation(char* answer, size_t capacity,
                                                         uint32_t* recordingRemainingMs, bool* textOnly,
                                                         uint32_t* choice, size_t offset, size_t* total) const {
    if (total) *total = 0;
    std::lock_guard<std::mutex> lock(state_);
    if (choice) *choice = 0;
    if (textOnly) *textOnly = false;
    if (answer && capacity) answer[0] = 0;
    if (recordingRemainingMs) *recordingRemainingMs = 0;
    if (!voiceEnabled_ || !enabled()) return VoicePhase::Disabled;
#if FASTBEE_JC_V3_APP
    if (cameraReserved_) return VoicePhase::CameraBusy;
#endif
    const auto now = millis();
    if (voiceNotice_ != VoicePhase::Disabled && now - voiceNoticeAt_ < kVoiceNoticeMs &&
        !voiceFailed_ && voiceNetworkReady() && !muted() && volume()) return voiceNotice_;
    if (queued_ == Job::VoiceWait) return VoicePhase::Starting;
    if (!voice_) {
        if (!bound_) return voiceFailed_ ? VoicePhase::Failed : VoicePhase::Unpaired;
        if (muted() || !volume()) return VoicePhase::Muted;
        if (!voiceNetworkReady() || time(nullptr) < 1577836800) return VoicePhase::Offline;
        if (voiceFailed_ && answer && capacity) voiceCopy(answer, capacity, voiceHint_);
        return voiceFailed_ ? VoicePhase::Retry : VoicePhase::Bound;
    }
    const auto phase = voice_->phase;
    if (phase == VoicePhase::Listening || phase == VoicePhase::HandsFreeRecording) {
        const uint32_t limit = phase == VoicePhase::Listening ? kQuestionWaitMs : kCaptureMs;
        const uint32_t age = now - pressedAt_;
        if (recordingRemainingMs) *recordingRemainingMs = age < limit ? limit - age : 0;
        if (textOnly) *textOnly = voice_->textOnly && voice_->answer[0];
        voiceCopy(answer, capacity, voice_->answer);
    }
    if (phase == VoicePhase::Recording && recordingRemainingMs)
        *recordingRemainingMs = remainingLocked(now);
    if ((phase == VoicePhase::Ready || phase == VoicePhase::Bound) && (muted() || !volume()))
        return VoicePhase::Muted;
    if (textOnly && phase == VoicePhase::Ready) *textOnly = voice_->textOnly && voice_->answer[0];
    if (phase == VoicePhase::Confirm) {
        const uint32_t left = choiceRemainingLocked(now);
        if (recordingRemainingMs) *recordingRemainingMs = left;
        if (choice && left && !voice_->confirmed) *choice = voice_->ticket;
    }
    if (phase == VoicePhase::Ready || phase == VoicePhase::Speaking || phase == VoicePhase::Confirm) {
        const size_t length = strlen(voice_->answer);
        if (phase != VoicePhase::Ready || offset >= length || (voice_->answer[offset] & 0xc0) == 0x80)
            offset = 0;
        if (total) *total = length;
        voiceCopy(answer, capacity, voice_->answer + offset);
    }
    return phase;
}

void AudioService::voiceLabel(char* out, size_t capacity) const {
    if (!out || !capacity) return;
    const char* label = "";
    switch (voicePresentation(out, capacity)) {
    case VoicePhase::Disabled: label = "语音助手未启用"; break;
#if FASTBEE_JC_V3_APP
    case VoicePhase::CameraBusy: label = "请先停止相机"; break;
    case VoicePhase::Stopped: label = "已停止等待，录音可能已上传"; break;
#endif
    case VoicePhase::Unpaired: label = "请先配对授权"; break;
    case VoicePhase::Pair: label = "等待配对确认"; break;
    case VoicePhase::Opening: label = "正在验证授权"; break;
    case VoicePhase::Confirm: label = "请在屏幕确认"; break;
    case VoicePhase::Ready:
        if (out[0]) return;
        label = "按住说话，松开上传";
        break;
    case VoicePhase::Starting: label = "请保持按住，准备中"; break;
    case VoicePhase::Listening: label = "请说话，点击取消"; break;
    case VoicePhase::HandsFreeRecording: label = "正在收音，停顿后发送"; break;
    case VoicePhase::Recording: label = "录音中，松开上传"; break;
    case VoicePhase::Sending: label = "正在请求回答"; break;
    case VoicePhase::Speaking:
        if (out[0]) return;
        label = "正在播放回答";
        break;
    case VoicePhase::Closing: label = "正在结束会话"; break;
    case VoicePhase::Muted: label = "当前静音"; break;
    case VoicePhase::Failed: label = "连接失败，请重新授权"; break;
    case VoicePhase::Bound: label = "已绑定，按住说话"; break;
    case VoicePhase::Offline: label = "等待联网和校时"; break;
    case VoicePhase::Retry:
        if (out[0]) return;
        label = "未完成，按住重试"; break;
    case VoicePhase::Cancelled: label = "已取消，未发送"; break;
    case VoicePhase::TimedOut: label = "录音超时，未发送"; break;
    }
    voiceCopy(out, capacity, label);
}

void AudioService::scheduleVoiceLocked(uint32_t now) {
    if (queued_ == Job::VoiceWait) {
        if (!bound_ || !voiceEnabled_ || !acceptsTones() || !voiceNetworkReady() ||
            time(nullptr) < 1577836800 || !captureId_ || released_ || now - heldAt_ >= kHoldMs) {
            stopVoiceLocked();
        } else if (now - pressedAt_ > kMaxToneAgeMs) {
            stopVoiceLocked();
            if (active_ == Job::None && !voiceResources()) voiceFailureLocked("AUDIO_NO_MEMORY");
            // Failure timestamps may be newer than this poll's 'now'.
            // Do not expire a fresh notice via unsigned subtraction.
            return;
        } else if (active_ == Job::None && voiceResources()) {
            voice_ = allocateVoiceLocked();
            if (voice_) {
                voice_->persistent = true;
                queueVoiceTurnLocked(false);
            } else {
                stopVoiceLocked();
                voiceFailureLocked("AUDIO_PSRAM");
                return;
            }
        }
    }
    if (draft_.kind != VoiceLocalAction::None &&
        (!bound_ || !voiceEnabled_ || !enabled() || now - draftAt_ >= kDraftMs)) draft_ = {};
    if (voiceNotice_ != VoicePhase::Disabled && now - voiceNoticeAt_ >= kVoiceNoticeMs)
        voiceNotice_ = VoicePhase::Disabled;
    // A failed allocation can leave the same preflight numbers after the
    // stack is released. For passive recovery, require room for both in
    // one block. A new explicit turn can still use two separate blocks.
    if (voiceFailed_ && voiceMemoryRetry_ && bound_ && !voice_ && !cleanup_.load() &&
        now - voiceNoticeAt_ >= kVoiceNoticeMs) {
        voiceNoticeAt_ = now;
        if (voiceResources() && MemoryBudget::dram8Largest() >=
                MemoryBudget::MQTTS_READY_LARGEST_BLOCK + kVoiceStack + 1024U) {
            voiceFailed_ = voiceMemoryRetry_ = false;
            voiceHint_[0] = 0;
            // Keep the last failure in diagnostics. No capture or replay.
        }
    }
    // An opted-in question cannot start after the routing deadline. Do not
    // hold the listener off for the longer manual "awake" display period.
    if (wakeRecent_ && wake_ && wake_->handsFree() && now - wakeAt_ >= kWakeEventMs) {
        wakeRecent_ = wakeEvent_ = handsFreeArmed_ = false;
        if (handsFreeAllowedLocked(now) && !voiceResources(voice_ != nullptr)) {
            voiceFailureLocked("AUDIO_NO_MEMORY");
            stopVoiceLocked();
        }
    }
    if (!voice_) return;
    if (!voiceNetworkReady() || !voiceEnabled_ || !enabled() || cleanup_.load()) stopVoiceLocked();
    if (voice_->phase == VoicePhase::Bound && (!acceptsTones() || now - warmAt_ >= kWarmHoldMs))
        stopVoiceLocked();
    if (voice_->handsFree && !handsFreeAllowedLocked(now)) stopVoiceLocked();
    if (!voice_->handsFree && queued_ == Job::VoiceTurn && !remainingLocked(now))
        cancelVoiceCaptureLocked(captureId_, now);
    if (warming_) return;
    if (voiceJob(active_)) {
        if (!voice_->handsFree && active_ == Job::VoiceTurn && !released_ && !remainingLocked(now))
            cancelVoiceCaptureLocked(captureId_, now);
        return;
    }
    if (voice_->phase == VoiceTrial::Phase::Pair && !voice_->client.challengeRemainingMs()) stopVoiceLocked();
    if (voice_->phase == VoicePhase::Confirm && (now - voice_->offeredAt >= kChoiceMs || !acceptsTones()))
        dismissChoiceLocked("确认已过期");
    if ((voice_->phase == VoicePhase::Ready || voice_->phase == VoicePhase::Confirm) &&
        !voice_->client.sessionReady()) stopVoiceLocked();
    if (voice_->feedback != Feedback::None && active_ == Job::None && queued_ == Job::None) {
        if (!acceptsTones() || now - voice_->feedbackAt > 1500) {
            voice_->feedback = Feedback::None;
            voice_->textOnly = true;
            diagnostics_.playback = "BUSY";
            ++diagnostics_.degraded;
        } else enqueueLocked(Job::Feedback);
    }
    if (voice_->phase == VoiceTrial::Phase::Closing && active_ == Job::None &&
        queued_ == Job::None && !cleanup_.load() && now - voice_->retryAt >= kCleanupRetryMs) {
        voice_->retryAt = now;
        enqueueLocked(Job::VoiceClose);
    }
}

void AudioService::releaseVoice() {
    VoiceTrial* trial;
    {
        std::lock_guard<std::mutex> lock(state_);
        trial = voice_;
        voice_ = nullptr;
    }
    trial->client.end();
    auto* pcm = trial->pcm;
    delete trial;
    heap_caps_free(pcm);
}
#endif

void AudioService::configure(bool enabled) {
    std::lock_guard<std::mutex> lock(state_);
#if FASTBEE_BOARD_JC1060P470C && defined(ESP_PLATFORM) && !FASTBEE_JC_V3_APP
    // A linked probe cannot certify the amplifier polarity or microphone wiring.
    enabled = false;
#endif
    const bool prior = enabled_.exchange(enabled);
#if FASTBEE_ENABLE_VOICE_CHAT
    if (enabled && !prior && voiceEnabled_) loadWakeLocked();
#endif
    if (prior && !enabled) {
#if FASTBEE_ENABLE_VOICE_CHAT
        releaseWakeLocked();
        draft_ = {};
        stopVoiceLocked();
#endif
        permitted_ = false;
        cancelLocked();
    }
}

void AudioService::setSuspended(bool suspended) {
    std::lock_guard<std::mutex> lock(state_);
    if (suspended_.exchange(suspended) != suspended && suspended) {
#if FASTBEE_ENABLE_VOICE_CHAT
        draft_ = {};
        stopVoiceLocked();
#endif
        permitted_ = false;
        cancelLocked();
    }
}

void AudioService::cancelLocked() {
#if FASTBEE_ENABLE_VOICE_CHAT
    if (voice_) voice_->controls.reset();
    cancelHandsFreeLocked();
    dismissChoiceLocked("已取消");
    if (voice_) voice_->feedback = Feedback::None;
    if (voiceJob(active_) || voiceJob(queued_)) stopVoiceLocked();
#endif
    if (queued_ != Job::None) {
        queued_ = Job::None;
        if (!cleanup_.load()) {
            error_.store(nullptr);
            result_.store("cancelled");
        }
    }
    captureId_ = 0;
    released_ = false;
    ++generation_;
}

void AudioService::cancel() {
    std::lock_guard<std::mutex> lock(state_);
    cancelLocked();
}

void AudioService::stopAndRevoke() {
    std::lock_guard<std::mutex> lock(state_);
    permitted_ = false;
#if FASTBEE_ENABLE_VOICE_CHAT
    // An idle challenge or an open trial can still authorize the next press.
    releaseWakeLocked();
    wakePaused_ = true;
    draft_ = {};
    stopVoiceLocked();
#endif
    cancelLocked();
}

bool AudioService::setVolume(uint8_t percent) {
    if (percent > 100) return false;
    std::lock_guard<std::mutex> lock(state_);
    volume_.store(percent);
    if (!percent) cancelLocked();
    return true;
}

void AudioService::setMuted(bool muted) {
    std::lock_guard<std::mutex> lock(state_);
    muted_.store(muted);
    if (muted) cancelLocked();
}

const char* AudioService::toneState() const {
    if (cleanup_.load()) return "cleanup_pending";
    std::lock_guard<std::mutex> lock(state_);
    return queued_ != Job::None ? "queued" : result_.load();
}

void AudioService::enqueueLocked(Job job) {
    if (active_ == Job::Wake) ++generation_;
    queuedAt_ = millis();
    queued_ = job;
}

bool AudioService::requestTone() {
    std::lock_guard<std::mutex> lock(state_);
    if (!acceptsTones()) return false;
    if ((active_ != Job::None && active_ != Job::Wake) || queued_ != Job::None) {
        ++busyDrops_;
        return false;
    }
    enqueueLocked(Job::Tone);
    return true;
}

bool AudioService::requestPhrase(const char* key) {
    if (!key) return false;
    std::lock_guard<std::mutex> lock(state_);
    if (!acceptsTones()) return false;
    if ((active_ != Job::None && active_ != Job::Wake) || queued_ != Job::None) {
        ++busyDrops_;
        return false;
    }
    for (size_t i = 0; i < sizeof(kAudioPhrases) / sizeof(kAudioPhrases[0]); ++i) {
        if (std::strcmp(kAudioPhrases[i].key, key)) continue;
        // Another phrase cannot replace this index until the worker releases the codec.
        phraseIndex_ = static_cast<uint8_t>(i);
        enqueueLocked(Job::Phrase);
        return true;
    }
    return false;
}

bool AudioService::requestAlert() {
    std::lock_guard<std::mutex> lock(state_);
    if (!acceptsTones()) return false;
    if (active_ == Job::Alert || queued_ == Job::Alert) {
        ++busyDrops_;
        return false;
    }
    cancelLocked();
    enqueueLocked(Job::Alert);
    return true;
}

#if FASTBEE_JC_V3_APP
bool AudioService::reserveCamera() {
    std::lock_guard<std::mutex> lock(state_);
    const auto usesMic = [](Job job) {
        return job == Job::Local || job == Job::Wake || job == Job::VoiceWait || job == Job::VoiceTurn;
    };
    if (cameraReserved_ || cleanup_.load() || usesMic(active_) || usesMic(queued_)) return false;
#if FASTBEE_ENABLE_VOICE_CHAT
    if (voice_ && voice_->phase == VoicePhase::Confirm) return false;
    wakePage_ = false;
    cancelHandsFreeLocked();
    wakeRecent_ = false;
#endif
    permitted_ = false;
    cameraReserved_ = true;
    return true;
}

void AudioService::releaseCamera() {
    std::lock_guard<std::mutex> lock(state_);
    cameraReserved_ = false;
}

bool AudioService::cameraReserved() const {
    std::lock_guard<std::mutex> lock(state_);
    return cameraReserved_;
}
#endif

bool AudioService::grantLocalMic() {
    std::lock_guard<std::mutex> lock(state_);
#if FASTBEE_JC_V3_APP
    if (cameraReserved_) return false;
#endif
    if (!enabled() || cleanup_.load() || captureId_ || active_ == Job::Local) return false;
    permitAt_ = millis();
    if (active_ == Job::Wake) ++generation_;
    permitted_ = true;
    return true;
}

void AudioService::revokeLocalMic() {
    std::lock_guard<std::mutex> lock(state_);
    permitted_ = false;
    if (active_ == Job::Local || queued_ == Job::Local) cancelLocked();
}

uint32_t AudioService::permitLocked(uint32_t now) const {
    const uint32_t age = now - permitAt_;
    return permitted_ && age < kPermitMs ? kPermitMs - age : 0;
}

uint32_t AudioService::micPermitRemainingMs() const {
    std::lock_guard<std::mutex> lock(state_);
    return permitLocked(millis());
}

uint32_t AudioService::remainingLocked(uint32_t now) const {
    const uint32_t age = now - pressedAt_;
    if (!captureId_ || released_ || now - heldAt_ >= kHoldMs) return 0;
#if FASTBEE_ENABLE_VOICE_CHAT
    if (queued_ == Job::VoiceWait) return age <= kMaxToneAgeMs ? kMaxToneAgeMs + 1 - age : 0;
    if (active_ == Job::VoiceTurn || queued_ == Job::VoiceTurn) {
        if (!voice_ || voice_->handsFree || voice_->physicalPress != captureId_) return 0;
        const uint32_t limit = voice_->inputWindow ? kCaptureMs : kVoiceStartMs;
        return age < limit ? limit - age : 0;
    }
#endif
    if (age >= kCaptureMs) return 0;
    const uint32_t permit = permitLocked(now);
    return permit < kCaptureMs - age ? permit : kCaptureMs - age;
}

uint32_t AudioService::captureRemainingMs() const {
    std::lock_guard<std::mutex> lock(state_);
    return remainingLocked(millis());
}

uint32_t AudioService::beginLocalCapture() {
    std::lock_guard<std::mutex> lock(state_);
    const uint32_t now = millis();
    if (!acceptsTones() || !permitLocked(now) || queued_ != Job::None || active_ != Job::None) return 0;
    if (!++nextCapture_) ++nextCapture_;
    captureId_ = nextCapture_;
    pressedAt_ = heldAt_ = now;
    released_ = false;
    enqueueLocked(Job::Local);
    return captureId_;
}

bool AudioService::holdLocalCapture(uint32_t id) {
    std::lock_guard<std::mutex> lock(state_);
    const uint32_t now = millis();
    if (!id || id != captureId_ || !remainingLocked(now)) return false;
    heldAt_ = now;
    return true;
}

bool AudioService::finishLocalCapture(uint32_t id) {
    std::lock_guard<std::mutex> lock(state_);
    if (!id || id != captureId_ || !remainingLocked(millis())) return false;
#if FASTBEE_ENABLE_VOICE_CHAT
    if ((queued_ == Job::VoiceWait || (voice_ && voice_->phase == VoicePhase::Starting)) &&
        cancelVoiceCaptureLocked(id, millis()))
        return false;
#endif
    if (queued_ == Job::Local || queued_ == Job::VoiceTurn) {
        cancelLocked(); // Quick tap before the worker began. Never sample later.
        return false;
    }
    released_ = true;
    return true;
}

void AudioService::failStart(const char* error) {
    std::lock_guard<std::mutex> lock(state_);
#if FASTBEE_ENABLE_VOICE_CHAT
    if (active_ == Job::Wake) { wakeFailed_ = true; wakeRetryAt_ = millis(); }
    if ((active_ == Job::VoiceTurn || active_ == Job::VoiceOpen) &&
        voice_ && voice_->phase != VoicePhase::Closing) voiceFailureLocked(error);
    if (active_ == Job::Feedback && voice_) {
        voice_->feedback = Feedback::None;
        voice_->textOnly = true;
        diagnostics_.playback = error;
        ++diagnostics_.degraded;
    } else if (voiceJob(active_)) stopVoiceLocked();
#endif
    if (active_ == Job::Local) captureId_ = 0;
    if (active_ != Job::Cleanup) {
        error_.store(error);
        result_.store("failed");
    }
    active_ = Job::None;
    running_.store(false);
}

void AudioService::poll() {
    uint32_t stack = kWorkerStack;
    {
        std::lock_guard<std::mutex> lock(state_);
        const uint32_t now = millis();
        if (permitted_ && !permitLocked(now)) {
            permitted_ = false;
            if (active_ == Job::Local || queued_ == Job::Local) cancelLocked();
        }
#if FASTBEE_ENABLE_VOICE_CHAT
        scheduleVoiceLocked(now);
        if (queued_ == Job::VoiceWait) return;
        if (wake_ && wake_->count < 3 && now - wakeStart_ >= WakeProfile::LearnMs) loadWakeLocked();
        if (wakeRecent_ && now - wakeAt_ >= 8000) wakeRecent_ = wakeEvent_ = false;
        if (active_ == Job::None && queued_ == Job::None && wakeAllowedLocked(now))
            enqueueLocked(Job::Wake);
        // Let the idle task reclaim a just-finished handshake or wake stack before
        // reporting low memory. Never relax the actual admission thresholds.
        if (queued_ == Job::VoiceTurn && (warming_ ||
            (now - queuedAt_ <= kMaxToneAgeMs && now - voice_->admissionAt < 50 && !voiceResources(true)))) return;
#endif
        if (active_ != Job::None) return;
        if (cleanup_.load()) {
            // A failed release must recover even after disable or suspension.
            if (now - lastCleanupAttemptMs_ < kCleanupRetryMs) return;
            lastCleanupAttemptMs_ = now;
            active_ = Job::Cleanup;
        } else {
            if (queued_ == Job::None) return;
            requestedAt_ = queuedAt_;
            const Job job = queued_;
            if (job != Job::VoiceClose) error_.store(nullptr);
            const bool control = job == Job::VoiceClose || job == Job::VoiceOpen;
            if (!control && (!acceptsTones() || now - requestedAt_ > kMaxToneAgeMs)) {
#if FASTBEE_ENABLE_VOICE_CHAT
                if (job == Job::VoiceTurn) stopVoiceLocked();
#endif
                queued_ = Job::None;
                if (job == Job::Local) captureId_ = 0;
                result_.store("expired");
                return;
            }
            queued_ = Job::None;
            active_ = job;
#if FASTBEE_ENABLE_VOICE_CHAT
            if (job == Job::VoiceTurn || job == Job::VoiceOpen) stack = kVoiceStack;
            if (job == Job::VoiceClose) stack = kVoiceStackBudget;
            if (job == Job::Feedback) stack = 8192;
            if (job == Job::Wake || (job == Job::Local && wake_ && wake_->count < 3)) stack = 8192;
#endif
            workerGeneration_ = generation_.load();
            result_.store("starting");
        }
        running_.store(true);
    }
    if (
#if FASTBEE_ENABLE_VOICE_CHAT
        ((active_ == Job::VoiceTurn || active_ == Job::VoiceOpen) && !voiceResources(true)) ||
#endif
        MemoryBudget::dram8Free() < kMinFreeBytes + stack - kWorkerStack ||
        MemoryBudget::dram8Largest() < kMinBlockBytes + stack - kWorkerStack) {
        failStart("AUDIO_NO_MEMORY");
        return;
    }
    if (xTaskCreate(worker, "audio", stack, this, 1, nullptr) != pdPASS)
        failStart("AUDIO_TASK_ALLOC");
}

bool AudioService::current() const {
    return acceptsTones() && generation_.load() == workerGeneration_;
}

const char* AudioService::playTone(AudioEs8311& codec, bool& sent) {
    const bool alert = active_ == Job::Alert;
    const auto valid = [&] {
        return current() && millis() - requestedAt_ <= kMaxToneAgeMs;
    };
    if (!valid()) return nullptr;
    if (const char* error = codec.start()) return error;
    if (!valid()) return nullptr;
    constexpr int16_t wave[] = {0, 3135, 5792, 7568, 8192, 7568, 5792, 3135,
                                0, -3135, -5792, -7568, -8192, -7568, -5792, -3135};
    int16_t frames[160]{};
    if (!codec.writeFrames(frames, sizeof(frames))) return "AUDIO_TX";
    if (!valid()) return nullptr;
    if (!codec.setAmplifier(true)) return "AUDIO_PA_ENABLE";
    result_.store("playing");
    // One 40 ms chime, or two higher alert chimes. Each has a short
    // envelope and four silent blocks to drain the three DMA descriptors.
    for (int block = 0; block < (alert ? 24 : 12); ++block) {
        if (!valid()) return nullptr;
        const int phase = block % 12;
        const int level = volume();
        for (int i = 0; i < 80; ++i) {
            const int gain = phase == 0 ? i : phase < 7 ? 80 : phase == 7 ? 79 - i : 0;
            const auto sample = wave[(alert ? 2 * i : i) % 16] * gain * level / 8000;
            frames[i * 2] = frames[i * 2 + 1] = static_cast<int16_t>(sample);
        }
        if (!codec.writeFrames(frames, sizeof(frames))) return "AUDIO_TX";
    }
    sent = true;
    return nullptr;
}

const char* AudioService::playPhrase(AudioEs8311& codec, bool& sent) {
#if FASTBEE_ENABLE_VOICE_CHAT
    const auto& clip = active_ == Job::Wake ? kWakeReply : kAudioPhrases[phraseIndex_];
    const auto allowed = [&]() {
        if (active_ != Job::Wake) return current();
        std::lock_guard<std::mutex> lock(state_);
        return current() && wakeReplying_ && wakeAllowedLocked(millis());
    };
#else
    const auto& clip = kAudioPhrases[phraseIndex_];
    const auto allowed = [&] { return current(); };
#endif
    const auto fresh = [&] { return allowed() && millis() - requestedAt_ <= kMaxToneAgeMs; };
    if (!fresh()) return nullptr;
    if (const char* error = codec.start()) return error;
    if (!fresh()) return nullptr;
    int16_t frames[160]{};
    if (!codec.writeFrames(frames, sizeof(frames))) return "AUDIO_TX";
    if (!fresh()) return nullptr;
    if (!codec.setAmplifier(true)) return "AUDIO_PA_ENABLE";
    result_.store("playing");
    // Expire stale starts, not full sentences. Stream 5 ms at a time from
    // read-only flash, then drain the three DMA descriptors with four silent blocks.
    const uint32_t started = millis();
    const uint32_t limit = clip.samples / 16U + 500U;
    const size_t blocks = (clip.samples + 79U) / 80U;
    SpeechVolume speechVolume;
    for (size_t block = 0; block < blocks + 4; ++block) {
        if (!allowed()) return nullptr;
        if (millis() - started > limit) return "AUDIO_TX";
        const int level = volume();
        for (size_t i = 0; i < 80; ++i) {
            const size_t pos = block * 80 + i;
            const int16_t sample = pos < clip.samples ? speechVolume.apply(clip.pcm[pos], level) : 0;
            frames[i * 2] = frames[i * 2 + 1] = sample;
        }
        if (!codec.writeFrames(frames, sizeof(frames))) return "AUDIO_TX";
    }
    sent = true;
    return nullptr;
}

const char* AudioService::runRecording(AudioEs8311& codec, bool& sent) {
#if FASTBEE_ENABLE_VOICE_CHAT
    VoiceTrial* trial = active_ == Job::VoiceTurn ? voice_ : nullptr;
    const bool automatic = trial && trial->handsFree;
#else
    constexpr bool automatic = false;
#endif
    if (!current() || (!automatic && !capturing()) || millis() - requestedAt_ > kMaxToneAgeMs) return nullptr;
    // 5 s of 16 kHz mono PCM16. No fallback to internal RAM. A local
    // recording never obtains a voice transport, even with a live grant.
    constexpr size_t kSamples = 16000 * kCaptureMs / 1000;
    constexpr size_t kBytes = kSamples * sizeof(int16_t);
    constexpr uint32_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    if (heap_caps_get_free_size(caps) < kBytes + 65536 || heap_caps_get_largest_free_block(caps) < kBytes)
        return "AUDIO_PSRAM";
    struct Clip {
        int16_t* samples;
        int16_t frames[160]{};
        ~Clip() {
            for (volatile int16_t& sample : frames) sample = 0;
            if (samples) {
                volatile int16_t* data = samples;
                for (size_t i = 0; i < kSamples; ++i) data[i] = 0;
                heap_caps_free(samples);
            }
        }
    } clip{static_cast<int16_t*>(heap_caps_malloc(kBytes, caps))};
    if (!clip.samples) return "AUDIO_PSRAM";
    if (!current() || (!automatic && !capturing())) return nullptr;
    size_t count = 0;
    const uint8_t* playback = reinterpret_cast<const uint8_t*>(clip.samples);
    uint32_t playbackLimit = kCaptureMs + 500;
#if FASTBEE_ENABLE_VOICE_CHAT
    static_assert(kBytes == kVoiceInputBytes, "Unexpected voice recording capacity");
    if (trial) {
        const uint32_t dispatched = millis();
        trial->dispatchMs = dispatched - pressedAt_;
        if (automatic) {
            if (const auto* error = recordQuestion(codec, clip.samples, count)) return error;
            if (!count || !current()) return nullptr;
        }
        const auto allowedLocked = [&]() {
            return current() && (automatic ? released_ && handsFreeAllowedLocked(millis()) :
                                 remainingLocked(millis()) != 0);
        };
        if (trial->persistent && trial->client.needsRenewal()) {
            VoiceBindingStore binding;
            {
                std::lock_guard<std::mutex> lock(state_);
                if (!bound_ || !allowedLocked()) return nullptr;
                if (!binding.load()) return "VOICE_BINDING_READ";
            }
            JC_V3_VOICE_STAGE(renew);
            if (!trial->client.renew(binding.credential())) {
                if (trial->client.fault() == VoiceDeviceClient::Fault::Unauthorized) {
                    std::lock_guard<std::mutex> lock(state_);
                    draft_ = {};
                    releaseWakeLocked();
                    wakeFailed_ = !WakeProfile::erase();
                    bound_ = false;
                    bindingKnown_ = VoiceBindingStore::forget();
                }
                return "VOICE_RENEW";
            }
            std::lock_guard<std::mutex> lock(state_);
            if (!allowedLocked()) return nullptr;
        }
        const uint32_t starting = millis();
        trial->renewMs = starting - dispatched;
        JC_V3_VOICE_STAGE(begin);
        if (!trial->client.begin(trial->physicalPress)) return "VOICE_BEGIN";
        const uint32_t accepted = millis();
        trial->beginMs = accepted - starting;
        std::lock_guard<std::mutex> lock(state_);
        if (!allowedLocked()) return nullptr;
        // The transport's five-second limit already runs during codec setup.
        // Do not display "recording" until RX has actually started.
        if (!automatic) {
            pressedAt_ = accepted;
            trial->inputWindow = true;
        }
    }
#endif
    const auto permitted = [&]() {
#if FASTBEE_ENABLE_VOICE_CHAT
        if (trial) return current() && trial->networkReady();
#endif
        return current() && micPermitRemainingMs();
    };
    if (!automatic) {
        const char* error = codec.start([](const void* self) {
            const auto& service = *static_cast<const AudioService*>(self);
            return service.current() && service.capturing();
        }, this);
        if (error && (!current() || !capturing())) {
            codec.stop();
            return nullptr;
        }
#if FASTBEE_ENABLE_VOICE_CHAT
        if (trial && !error) {
            JC_V3_VOICE_STAGE(rx);
            std::lock_guard<std::mutex> lock(state_);
            if (!current() || !remainingLocked(millis())) return nullptr;
            trial->codecMs = millis() - pressedAt_;
            trial->phase = VoiceTrial::Phase::Recording;
        }
#endif
        if (!error) result_.store("recording");
        bool finished = false;
        int leftPeak = 0, rightPeak = 0;
        while (!error && permitted() && count < kSamples) {
            {
                std::lock_guard<std::mutex> lock(state_);
                if (!captureId_) break;
                if (released_) {
                    finished = true;
                    break;
                }
                if (!remainingLocked(millis())) break;
            }
            if (!codec.readFrames(clip.frames, sizeof(clip.frames))) {
                error = "AUDIO_RX";
                break;
            }
            // The board self-test compares both slots. Track the stronger
            // channel while folding each 5 ms stereo block into mono.
            for (int i = 0; i < 160; i += 2) {
                const int l = clip.frames[i], r = clip.frames[i + 1];
                if (l > leftPeak || -l > leftPeak) leftPeak = l < 0 ? -l : l;
                if (r > rightPeak || -r > rightPeak) rightPeak = r < 0 ? -r : r;
            }
            for (int i = rightPeak > leftPeak ? 1 : 0; i < 160; i += 2)
                clip.samples[count++] = clip.frames[i];
        }
        // The RX channel must be gone before a TX channel can be allocated.
        if (!codec.stop()) return "AUDIO_RX_STOP";
#if FASTBEE_ENABLE_VOICE_CHAT
        if (trial && !error && !finished && permitted()) {
            std::lock_guard<std::mutex> lock(state_);
            cancelVoiceCaptureLocked(trial->physicalPress, millis());
        }
#endif
        if (error || !finished || !count || !permitted()) return error;
    }
#if FASTBEE_ENABLE_VOICE_CHAT
    if (trial) {
        {
            std::lock_guard<std::mutex> lock(state_);
            if (!current() || !released_ || captureId_ != trial->physicalPress) return nullptr;
            trial->phase = VoiceTrial::Phase::Sending;
        }
        // RX is off. Only a matching release or an opted-in, complete
        // question on the same visible page can reach the transport.
        const auto* data = reinterpret_cast<const uint8_t*>(clip.samples);
        if (!trial->client.append(trial->physicalPress, data, count * sizeof(int16_t))) return "VOICE_INPUT";
        for (volatile int16_t& sample : clip.frames) sample = 0;
        volatile int16_t* raw = clip.samples;
        for (size_t i = 0; i < count; ++i) raw[i] = 0;
        trial->client.setImmediate(trial->persistent);
#if FASTBEE_JC_V3_APP
        if (!current()) return nullptr;
        JC_V3_VOICE_STAGE(send);
#endif
        if (!current() || !trial->client.release(trial->physicalPress))
            return current() ? "VOICE_SUBMIT" : nullptr;
        const auto answer = trial->client.reply();
        if (!answer.text || answer.bytes > kVoicePcmBytes || (answer.bytes & 1) ||
            (answer.bytes && !answer.pcm)) return "VOICE_REPLY";
        JC_V3_VOICE_STAGE(reply);
        {
            std::lock_guard<std::mutex> lock(state_);
            if (!current()) return nullptr;
            voiceCopy(trial->answer, kAnswerBytes, answer.text);
            trial->action = answer.action;
            // Resolve the ticket before choosing speech. Even a legacy server
            // cannot predict local grants, fresh readings or execution results.
            const bool local = trial->persistent && bound_ && answer.action.kind != VoiceLocalAction::None;
            count = local ? 0 : answer.bytes / sizeof(int16_t);
            diagnostics_.reason = local ? "LOCAL" : answer.speechReason ? answer.speechReason : count ? "OK" : "EMPTY";
            diagnostics_.synthesisMs = answer.synthesisMs;
            diagnostics_.playbackMs = 0;
            diagnostics_.playback = "NONE";
            if (!local && !count && answer.action.kind == VoiceLocalAction::None) ++diagnostics_.degraded;
            trial->textOnly = !count;
            if (count) {
                trial->feedbackAt = millis();
                trial->phase = VoiceTrial::Phase::Speaking;
            }
        }
        if (!count) {
            trial->client.consumed();
            if (!trial->client.sessionReady()) return "VOICE_EXPIRED";
#if defined(ARDUINO_ARCH_ESP32) && !defined(UNIT_TEST)
            Serial.println("[AUDIO] reply=text");
#endif
            sent = true; // Text-only. Never replay the captured input.
            return nullptr;
        }
        // The transport owns this span until consumed(). Do not copy a 20 s
        // reply into the strictly smaller 5 s microphone buffer.
        playback = answer.pcm;
        playbackLimit = kVoicePcmBytes / 32U + 500U;
    }
#endif
#if FASTBEE_ENABLE_VOICE_CHAT
    if (!trial) learnLocalClip(clip.samples, count);
#endif
    // Boost quiet clips before user attenuation. Bound the gain and leave
    // loud clips untouched. No change to recorded or uploaded samples.
    const auto sampleAt = [playback](size_t index) {
        int16_t sample;
        memcpy(&sample, playback + index * sizeof(sample), sizeof(sample));
        return static_cast<int>(sample);
    };
    int peak = 0;
    for (size_t i = 0; i < count; ++i) {
        const int v = sampleAt(i);
        if (v > peak || -v > peak) peak = v < 0 ? -v : v;
    }
    const int gain = peak < 1000 ? 12 : peak < 12000 ? 12000 / peak : 1;
    const uint32_t started = millis();
    const auto valid = [&] {
#if FASTBEE_ENABLE_VOICE_CHAT
        if (trial && (trial->stopPlayback.load() || !trial->client.reply().pcm)) return false;
#endif
        return permitted() && millis() - started < playbackLimit;
    };
    if (const char* failure = codec.start()) return failure;
    if (!valid()) return nullptr;
    for (auto& sample : clip.frames) sample = 0;
    if (!codec.writeFrames(clip.frames, sizeof(clip.frames))) return "AUDIO_TX";
    if (!valid()) return nullptr;
#if FASTBEE_ENABLE_VOICE_CHAT && FASTBEE_JC_V3_APP
    if (trial) JC_V3_VOICE_STAGE(pa);
#endif
    if (!codec.setAmplifier(true)) return "AUDIO_PA_ENABLE";
    result_.store("replaying");
    SpeechVolume speechVolume;
    for (size_t pos = 0; pos < count + 320; pos += 80) {
        if (!valid()) return nullptr;
        const int level = volume();
        for (size_t i = 0; i < 80; ++i) {
            const int16_t sample = pos + i < count ? speechVolume.apply(sampleAt(pos + i) * gain, level) : 0;
            clip.frames[i * 2] = clip.frames[i * 2 + 1] = sample;
        }
        if (!codec.writeFrames(clip.frames, sizeof(clip.frames))) return "AUDIO_TX";
    }
#if FASTBEE_ENABLE_VOICE_CHAT
    if (trial) {
        JC_V3_VOICE_STAGE(done);
        trial->client.consumed();
        if (!trial->client.sessionReady()) return "VOICE_EXPIRED";
    }
#endif
    sent = true;
    return nullptr;
}

#undef JC_V3_VOICE_STAGE

void AudioService::worker(void* self) {
    auto& service = *static_cast<AudioService*>(self);
    static AudioEs8311 codec;
    const Job job = service.active_;
#if FASTBEE_ENABLE_VOICE_CHAT
    if ((job == Job::VoiceTurn || job == Job::VoiceOpen) && !voiceResources(true, 0)) {
        service.failStart("AUDIO_NO_MEMORY");
        vTaskDelete(nullptr);
        return;
    }
#endif
    const bool cleanupOnly = job == Job::Cleanup;
#if FASTBEE_ENABLE_VOICE_CHAT
    const uint32_t jobStart = millis();
#endif
    bool sent = false;
    const char* error = nullptr;
    if (!cleanupOnly) {
#if FASTBEE_ENABLE_VOICE_CHAT
        if (job == Job::Wake) {
            error = service.listenWake(codec, sent);
        } else if (job == Job::Feedback) {
            error = service.playFeedback(codec, sent);
        } else if (job == Job::VoiceClose) {
            service.releaseVoice();
            sent = true;
        } else if (job == Job::VoiceOpen) {
            auto* trial = service.voice_;
            VoiceBindingStore binding;
            sent = trial->client.open(trial->persistent ? &binding.credential() : nullptr);
            if (sent && trial->persistent) {
                std::lock_guard<std::mutex> lock(service.state_);
                sent = service.current() && trial->phase == VoicePhase::Opening && trial->client.sessionReady() &&
                       WakeProfile::erase() && binding.save();
                if (sent) service.bound_ = true;
            }
            if (!sent) error = "VOICE_OPEN";
        } else
#endif
        if (job == Job::Local || job == Job::VoiceTurn) error = service.runRecording(codec, sent);
        else if (job == Job::Phrase) error = service.playPhrase(codec, sent);
        else error = service.playTone(codec, sent);
        service.result_.store("stopping");
    }
    bool released = codec.stop();
    for (unsigned attempt = 0; !cleanupOnly && !released && attempt < 2; ++attempt) {
        delay(20);
        released = codec.stop();
    }
#if defined(ARDUINO_ARCH_ESP32) && !defined(UNIT_TEST)
    if (job == Job::VoiceTurn || job == Job::Local || job == Job::Tone) {
        Serial.printf("[AUDIO] job=%s result=%s released=%u\n",
                      job == Job::VoiceTurn ? "voice" : job == Job::Local ? "local" : "tone",
                      error ? "failed" : sent ? "complete" : "cancelled", static_cast<unsigned>(released));
    }
#endif
#if FASTBEE_ENABLE_VOICE_CHAT && defined(ARDUINO_ARCH_ESP32) && !defined(UNIT_TEST)
    if (job == Job::VoiceTurn || job == Job::VoiceOpen) {
        Serial.printf("[VOICE] stack_free_min=%u\n", unsigned(uxTaskGetStackHighWaterMark(nullptr)));
    }
    // A local acknowledgement and the next question are separate events.
    // Never print the template, candidate features, or ambient audio levels.
    if (job == Job::Wake && (sent || error) && service.current()) {
        Serial.printf("[VOICE] wake_ack=%u released=%u\n",
                      unsigned(sent && !error), unsigned(released));
    }
    if (job == Job::VoiceTurn && sent) {
        const auto& t = *service.voice_;
        Serial.printf("[VOICE] dispatch_ms=%u renew_ms=%u begin_ms=%u codec_ms=%u\n",
                      unsigned(t.dispatchMs), unsigned(t.renewMs), unsigned(t.beginMs), unsigned(t.codecMs));
    }
    // One fixed-format diagnostic per failed turn, before session cleanup.
    // The stage is a firmware literal. Never log the request or response.
    if (job == Job::VoiceTurn && error && service.current()) {
        const auto& client = service.voice_->client;
        Serial.printf("[VOICE] stage=%s fault=%u http=%u free=%u largest=%u\n", error,
                      static_cast<unsigned>(client.fault()), static_cast<unsigned>(client.responseStatus()),
                      static_cast<unsigned>(MemoryBudget::dram8Free()),
                      static_cast<unsigned>(MemoryBudget::dram8Largest()));
    }
#endif
    {
        std::lock_guard<std::mutex> lock(service.state_);
        const bool cancelled = !service.current();
        if (!released) {
            error = "AUDIO_CLEANUP_PENDING";
            service.lastCleanupAttemptMs_ = millis();
#if FASTBEE_ENABLE_VOICE_CHAT
            if (service.queued_ == Job::VoiceTurn || service.queued_ == Job::VoiceWait)
                service.stopVoiceLocked();
#endif
            if (service.queued_ == Job::Local) service.captureId_ = 0;
            service.queued_ = Job::None;
        }
#if FASTBEE_ENABLE_VOICE_CHAT
        if (job == Job::Feedback && service.voice_) {
            auto& diag = service.diagnostics_;
            diag.released = released;
            diag.playbackMs = millis() - jobStart;
            if (cancelled || error || !sent) diag.playback = cancelled ? "CANCELLED" : error ? error : "INTERRUPTED";
            auto& v = *service.voice_;
            if (v.phase == VoicePhase::Speaking) {
                v.phase = VoicePhase::Ready;
                if (sent && !error && !cancelled) {
                    if (!strcmp(diag.playback, "LOCAL")) ++diag.local;
                } else if (!v.textOnly) {
                    v.textOnly = true;
                    ++diag.degraded;
                }
            }
        }
        if (job == Job::Local && service.wake_ && service.wake_->count == 3)
            service.permitted_ = false;
        if (job == Job::Wake && !cancelled) {
            service.wakeFailed_ = error != nullptr;
            if (service.wakeFailed_) service.wakeRetryAt_ = millis();
            if (sent && !cancelled && released && service.wakeAllowedLocked(millis())) {
                // Only a newly matched wake word can start another question.
                if (service.voice_) {
                    memset(service.voice_->answer, 0, kAnswerBytes);
                    service.voice_->textOnly = false;
                }
                service.voiceFailed_ = false;
                service.wakeAt_ = millis();
                service.wakeRecent_ = service.wakeEvent_ = true;
            }
        }
        if (job == Job::Wake) {
            service.wakeReplying_ = false;
            // Start the bounded resource grace period after the codec stops.
            // Do not extend the queue age, physical hold or recording deadlines.
            if (service.queued_ == Job::VoiceTurn) service.voice_->admissionAt = millis();
        }
        if (job == Job::VoiceTurn || job == Job::VoiceOpen) {
            auto* trial = service.voice_;
            const bool automatic = trial->handsFree;
            const bool idle = automatic && !cancelled && !sent && !error && released &&
                              (trial->phase == VoicePhase::Listening ||
                               trial->phase == VoicePhase::HandsFreeRecording);
            if (job == Job::VoiceTurn && !idle) {
                auto& diag = service.diagnostics_;
                ++diag.turns;
                diag.released = released;
                if (trial->phase == VoicePhase::Speaking && !cancelled) {
                    diag.playbackMs = millis() - trial->feedbackAt;
                    if (trial->stopPlayback.load() && !sent && released && !error) error = "CANCELLED";
                    diag.playback = error ? error : sent ? "CLOUD" : "INTERRUPTED";
                    if (sent && released) ++diag.cloud;
                    // A valid answer survives codec failure. Never replay a
                    // partial stream, or act on a failed confirmation.
                    if (error && released && trial->action.kind == VoiceLocalAction::None) {
                        trial->client.consumed();
                        if (trial->client.sessionReady()) {
                            trial->textOnly = true;
                            ++diag.degraded;
                            sent = true;
                            error = nullptr;
                        }
                    }
                } else if (cancelled || error) {
                    diag.reason = cancelled ? "CANCELLED" :
                        trial->client.fault() == VoiceDeviceClient::Fault::Network ? "NETWORK" : error;
                    diag.playback = "NONE";
                    diag.playbackMs = diag.synthesisMs = 0;
                }
            }
            if (!cancelled && error) service.voiceFailureLocked(error);
            if (job == Job::VoiceTurn) {
                service.captureId_ = 0;
                service.released_ = false;
                trial->physicalPress = 0;
                trial->handsFree = false;
            }
            if (!released || error || (!sent && !idle) || trial->phase == VoiceTrial::Phase::Closing ||
                !trial->client.sessionReady()) service.stopVoiceLocked();
            else if (job == Job::VoiceTurn && trial->action.kind != VoiceLocalAction::None) {
                trial->textOnly = false;
                trial->phase = VoicePhase::Confirm;
                if (trial->action.kind == VoiceLocalAction::Draft && (!service.bound_ || !trial->persistent)) {
                    service.dismissChoiceLocked("请先绑定独立语音");
                } else {
                    trial->ticket = service.nextCapture_;
                    trial->proposed[0] = 0;
                    trial->offeredAt = millis();
                    trial->action.describe(trial->answer, kAnswerBytes);
                    if (trial->persistent && trial->action.kind == VoiceLocalAction::Draft)
                        service.feedbackLocked(Feedback::Confirm);
                }
            } else {
                trial->phase = VoiceTrial::Phase::Ready;
                if (sent && trial->textOnly && !strcmp(service.diagnostics_.playback, "NONE") &&
                    strcmp(service.diagnostics_.reason, "TEXT")) service.feedbackLocked(Feedback::Fallback);
            }
        }
#endif
        if (job != Job::VoiceClose || error) service.error_.store(error);
        // Transmitted PCM does not establish physical playback.
        service.result_.store(error ? "failed" : cleanupOnly || job == Job::Wake || job == Job::VoiceClose ||
                              job == Job::VoiceOpen || job == Job::VoiceTurn ? "idle" : sent ?
                              "transmitted" : cancelled ? "cancelled" : "expired");
        service.cleanup_.store(!released);
        if (job == Job::Local) service.captureId_ = 0;
        service.active_ = Job::None;
        service.running_.store(false);
    }
    vTaskDelete(nullptr);
}

} // namespace FastBee
#elif FASTBEE_ENABLE_SD_AUDIO
#include "SdPlayback.inc"
#endif
