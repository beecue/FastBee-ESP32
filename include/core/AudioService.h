#pragma once

#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_AUDIO
#include "core/FeatureInstanceRegistry.h"
#include <atomic>
#include <cstdint>
#include <mutex>
#if FASTBEE_ENABLE_VOICE_CHAT
#include "core/VoiceLocalAction.h"
#endif

namespace FastBee {

class AudioEs8311;

// Only the worker touches the codec. Admission and control take a short
// state lock; no lock is held during codec operations or task allocation.
class AudioService {
public:
    static AudioService& instance();
    void configure(bool enabled);
    void setSuspended(bool suspended);
    void poll();
    bool requestTone();
    bool requestAlert();
    bool requestPhrase(const char* key);
    void cancel();
    void stopAndRevoke();
    bool setVolume(uint8_t percent);
    uint8_t volume() const { return volume_.load(); }
    void setMuted(bool muted);
    bool muted() const { return muted_.load(); }

    // RAM-only local test. A capture id correlates hold/release with the
    // matching press; it is not an authorization token. No PCM export API.
    bool grantLocalMic();
    void revokeLocalMic();
    uint32_t micPermitRemainingMs() const;
    uint32_t beginLocalCapture();
    bool holdLocalCapture(uint32_t id);
    bool finishLocalCapture(uint32_t id);
    uint32_t captureRemainingMs() const;
    bool capturing() const { return captureRemainingMs() > 0; }
#if FASTBEE_JC_V3_APP
    // The screen owns this reservation until the camera has actually stopped.
    // Check and reserve under the same lock as manual and wake microphone jobs.
    bool reserveCamera();
    void releaseCamera();
    bool cameraReserved() const;
#endif
    bool enabled() const { return enabled_.load() && !suspended_.load(); }
    bool acceptsTones() const { return enabled() && !cleanup_.load() && !muted() && volume(); }
    const char* error() const { return error_.load(); }
    const char* toneState() const;
    uint32_t busyDrops() const { return busyDrops_.load(); }
#if FASTBEE_ENABLE_VOICE_CHAT
    enum class VoicePhase : uint8_t {
        Disabled, Unpaired, Pair, Opening, Ready, Starting, Recording, Sending, Speaking, Closing, Muted, Failed,
        Bound, Offline, Retry, Cancelled, TimedOut, Confirm, Listening, HandsFreeRecording,
#if FASTBEE_JC_V3_APP
        CameraBusy, Stopped,
#endif
    };
    // One consistent snapshot for the on-device card. Never returns PCM or credentials.
    // The countdown applies to the current recording or confirmation only.
    VoicePhase voicePresentation(char* answer, size_t capacity, uint32_t* recordingRemainingMs = nullptr,
                                 bool* textOnly = nullptr, uint32_t* choice = nullptr,
                                 size_t offset = 0, size_t* total = nullptr) const;
    uint32_t pendingVoiceChoice() const;
    bool peekVoiceChoice(uint32_t ticket, VoiceLocalAction& action) const;
    bool prepareVoiceControl(uint32_t ticket, const char* binding, uint32_t revision,
                             uint32_t epoch, uint32_t idleSeconds, const char* prompt);
    void resetVoiceControls();
    void finishVoiceChoice(uint32_t ticket, bool confirm);
    bool takeVoiceChoice(uint32_t ticket, VoiceLocalAction& action);
    bool takeImmediateVoiceChoice(uint32_t ticket, VoiceLocalAction& action);
    void reportVoiceChoice(uint32_t ticket, const char* text, bool accepted = false);
    bool voiceDraft(VoiceLocalAction& draft, uint32_t& id, uint32_t& remaining);
    void configureVoice(bool enabled);
    struct VoiceDiagnostics {
        uint32_t turns = 0, cloud = 0, local = 0, degraded = 0, synthesisMs = 0, playbackMs = 0;
        const char* reason = "NONE";
        const char* playback = "NONE";
        bool released = true;
    };
    VoiceDiagnostics voiceDiagnostics() const;
    void stopPlayback();
    struct VoiceBindingStatus { bool bound, pending, failed; };
    VoiceBindingStatus voiceBindingStatus();
    bool forgetVoiceBinding();
    bool prepareVoice(char challenge[65], bool persistent = false);
    bool openVoice(const char* challenge, bool persistent = false);
    bool cancelVoice(const char* challenge = nullptr);
    // Visible card only. No credential, HTTP request or codec during TLS setup.
    void setVoiceCardVisible(bool visible);
    struct WakeStatus {
        char word[19] = "小蜜蜂";
        const char* state = "off";
        uint32_t remainingMs = 0;
        uint8_t count = 0;
        bool enabled = false;
        bool handsFree = false;
    };
    WakeStatus wakeStatus(bool includeSaved = false) const;
    bool learnWakeWord(const char* word);
    // Enabling requires the continuous hold measured by the touch handler.
    // Status, Web and cancellation paths cannot supply consent.
    bool setWakeHandsFree(bool enabled, uint32_t heldMs = 0);
    bool clearWakeWord();
    // Renewed only by the screen task, including while this page sleeps.
    bool serviceWakePage(bool eligible);
    // Scheduling hint only. serviceWakePage still validates the page and consent.
    bool wakePending() const { return wakeEvent_.load(std::memory_order_relaxed); }
    // A consumed local wake event is required in addition to saved consent.
    bool beginHandsFreeCapture();
    void cancelHandsFree();
    uint32_t beginVoiceCapture();
    bool cancelVoiceCapture(uint32_t id);
    void voiceLabel(char* out, size_t capacity) const;
#endif

private:
    enum class Job : uint8_t { None, Tone, Alert, Phrase, Local, Cleanup, VoiceOpen, VoiceTurn, VoiceClose, Feedback, Wake, VoiceWait };
    AudioService() = default;
    static FeatureInstanceSnapshot observe(const void* self);
    static void worker(void* self);
    const char* playTone(AudioEs8311& codec, bool& sent);
    const char* playPhrase(AudioEs8311& codec, bool& sent);
    const char* runRecording(AudioEs8311& codec, bool& sent);
#if FASTBEE_ENABLE_VOICE_CHAT
    struct VoiceTrial;
    struct WakeProfile;
    WakeProfile* wake_ = nullptr;
    uint32_t wakePageAt_ = 0, wakeStart_ = 0, wakeAt_ = 0, wakeRetryAt_ = 0;
    std::atomic<bool> wakeEvent_{false};
    bool wakePage_ = false, wakeFailed_ = false, wakeRecent_ = false, wakePaused_ = false;
    bool handsFreeArmed_ = false, wakeReplying_ = false;
    uint32_t beginVoiceLocked(bool handsFree);
    void queueVoiceTurnLocked(bool handsFree);
    bool handsFreeAllowedLocked(uint32_t now) const;
    void cancelHandsFreeLocked();
    const char* recordQuestion(AudioEs8311& codec, int16_t* samples, size_t& count);
    bool wakeAllowedLocked(uint32_t now) const;
    void releaseWakeLocked();
    void loadWakeLocked();
    void learnLocalClip(const int16_t* mono, size_t count);
    const char* listenWake(AudioEs8311& codec, bool& sent);
    VoiceTrial* voice_ = nullptr;
    static void warmTransport(void* self);
    bool voiceCardVisible_ = false;
    std::atomic<bool> warming_{false};
    bool warmedOnce_ = false;
    uint32_t warmAt_ = 0;
    VoiceLocalAction draft_{};
    uint32_t draftId_ = 0, draftAt_ = 0;
    bool voiceEnabled_ = false;
    bool voiceFailed_ = false;
    bool voiceMemoryRetry_ = false;
    char voiceHint_[80]{};
    void voiceFailureLocked(const char* error);
    bool bound_ = false;
    bool bindingKnown_ = false;
    VoicePhase voiceNotice_ = VoicePhase::Disabled;
    uint32_t voiceNoticeAt_ = 0;
    bool cancelVoiceCaptureLocked(uint32_t id, uint32_t now);
    uint32_t choiceRemainingLocked(uint32_t now) const;
    void dismissChoiceLocked(const char* message);
    VoiceTrial* allocateVoiceLocked();
    void stopVoiceLocked();
    void scheduleVoiceLocked(uint32_t now);
    void releaseVoice();
    VoiceDiagnostics diagnostics_;
    enum class Feedback : uint8_t { None, Result, Confirm, Cancelled, Expired, Fallback, Unavailable };
    void feedbackLocked(Feedback kind);
    const char* playFeedback(AudioEs8311& codec, bool& sent);
    static bool voiceJob(Job job) {
        return job == Job::VoiceOpen || job == Job::VoiceTurn || job == Job::Feedback || job == Job::VoiceClose;
    }
#endif
    bool current() const;
    void cancelLocked();
    void enqueueLocked(Job job);
    uint32_t permitLocked(uint32_t now) const;
    uint32_t remainingLocked(uint32_t now) const;
    void failStart(const char* error);
    mutable std::mutex state_;
    Job queued_ = Job::None;
    Job active_ = Job::None;
    uint8_t phraseIndex_ = 0;
    uint32_t queuedAt_ = 0;
    uint32_t nextCapture_ = 0;
    uint32_t captureId_ = 0;
    uint32_t pressedAt_ = 0;
    uint32_t heldAt_ = 0;
    uint32_t permitAt_ = 0;
#if FASTBEE_JC_V3_APP
    bool cameraReserved_ = false;
#endif
    bool permitted_ = false;
    bool released_ = false;
    std::atomic<uint8_t> volume_{50};
    std::atomic<bool> muted_{false};
    std::atomic<bool> enabled_{false};
    std::atomic<bool> suspended_{false};
    std::atomic<bool> running_{false};
    std::atomic<bool> cleanup_{false};
    std::atomic<uint32_t> lastCleanupAttemptMs_{0};
    std::atomic<uint32_t> generation_{0};
    std::atomic<const char*> error_{nullptr};
    std::atomic<const char*> result_{"idle"};
    std::atomic<uint32_t> busyDrops_{0};
    uint32_t workerGeneration_ = 0;
    uint32_t requestedAt_ = 0;
};

} // namespace FastBee
#elif FASTBEE_ENABLE_SD_AUDIO
#include <atomic>
#include <cstdint>

namespace FastBee {
// Mutually exclusive playback-only backend. No microphone, voice transport,
// extra codec control, amplifier GPIO or automatic replay.
class AudioService {
public:
    static AudioService& instance();
    bool requestSdPlayback();
    void stopSdPlayback();
    // Final shutdown only. Returns true once the worker has released the DAC.
    bool shutdownSdPlayback();
    bool sdPlaybackActive() const;
    const char* sdPlaybackState() const;
private:
    enum class Phase : uint8_t { Idle, Starting, Playing, Stopping, Cleaning, Pending };
    AudioService() = default;
    static void worker(void* context);
    bool launch(bool cleanup);
    const char* play();
    std::atomic<Phase> phase_{Phase::Idle};
    std::atomic<const char*> result_{"idle"};
    std::atomic<bool> shutdown_{false};
    uint64_t generation_ = 0;
    uint32_t revision_ = 0;
    uint32_t requestedAt_ = 0;
};
} // namespace FastBee
#endif
