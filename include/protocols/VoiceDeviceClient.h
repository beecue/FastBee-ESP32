#pragma once
#ifndef UNIT_TEST
#include "core/FeatureFlags.h"
#endif
#if FASTBEE_ENABLE_VOICE_CHAT || defined(UNIT_TEST)

#include <atomic>
#include <cstddef>
#include <cstdint>
#include "core/VoiceLocalAction.h"

namespace FastBee {

// Installed by a trusted firmware build, never by a page, model, URL or rule.
#ifdef FASTBEE_VOICE_SERVER_HOST
inline constexpr char kVoiceHost[] = FASTBEE_VOICE_SERVER_HOST;
#else
inline constexpr char kVoiceHost[] = "";
#endif

// Device-only transport. The real implementation verifies the server with
// the firmware trust bundle. A default or incomplete adapter cannot pair.
// No general-purpose URL, headers, cookies or browser token enter this API.
struct VoiceChannel {
    virtual ~VoiceChannel() = default;
    virtual bool provisioned() const = 0;
    virtual bool pairingMaterial(uint8_t[32], uint8_t[6]) { return false; }
    virtual bool connect() = 0;
    virtual size_t write(const uint8_t* data, size_t length) = 0;
    virtual int read(uint8_t* data, size_t length) = 0; // zero: disconnected, negative: idle
    virtual void close() = 0;
    virtual bool sha256(const uint8_t* data, size_t length, uint8_t out[32]) = 0;
};

// Live gates must come from the trusted device owner. In particular there
// is no adapter from AudioService's local-only microphone permission.
struct VoiceAuthority {
    virtual ~VoiceAuthority() = default;
    virtual uint32_t nowMs() const = 0;
    virtual int64_t epochSeconds() const = 0;
    virtual bool deviceAuthorized() const = 0;
    virtual bool providerReady() const = 0;
    virtual bool uploadConfirmed(uint32_t pressId) const = 0;
    virtual bool microphoneApproved(uint32_t pressId) const = 0;
    virtual bool networkReady() const = 0;
};

// One network worker owns this object and a dedicated caller-supplied PSRAM
// span for its lifetime. The screen may read state() or call requestCancel().
// Reply pointers belong to the worker only and are valid until the next
// mutation. The audio owner must independently stop output on cancellation.
class VoiceDeviceClient {
public:
    enum class State : uint8_t { Closed, Opening, Starting, Recording, Uploading, Waiting, Reply, Ready, Failed };
    enum class Fault : uint8_t { None, Denied, InvalidInput, Timeout, Network, Protocol, Unauthorized,
                                 Busy, RepeatRequired, Quota, Provider, Cancelled, Clock,
                                 DailyLimit, ModelConfig, Recognition, Model, AccessRejected, QuotaDisabled };
    enum class RemoteStop : uint8_t { NotRequested, Confirmed, Unknown };
    struct Reply {
        const char* text;
        const uint8_t* pcm;
        size_t bytes;
        VoiceLocalAction action{};
        const char* speechReason = nullptr;
        uint32_t synthesisMs = 0;
    };
    VoiceDeviceClient(VoiceChannel& channel, VoiceAuthority& authority, uint8_t* pcm, size_t capacity);
    ~VoiceDeviceClient();
    VoiceDeviceClient(const VoiceDeviceClient&) = delete;
    VoiceDeviceClient& operator=(const VoiceDeviceClient&) = delete;

    // One explicit enterprise handoff. Only the public digest may cross
    // the browser boundary. open consumes the secret even on failure.
    bool createChallenge(char (&challenge)[65]);
    uint32_t challengeRemainingMs() const;
    // Only request a device credential after an explicit persistent handoff.
    // The caller owns and must wipe both issuance and renewal buffers.
    bool open(char (*issued)[65] = nullptr);
    bool renew(const char (&device)[65]);
    bool sessionReady() const;
    bool needsRenewal() const;

    // Only the audio owner grants a fresh turn (physical press or explicitly
    // enabled hands-free speech). No audio leaves before release.
    void setImmediate(bool enabled) { immediate_ = enabled; }
    bool begin(uint32_t pressId);
    bool append(uint32_t pressId, const uint8_t* pcm16le, size_t bytes);
    bool release(uint32_t pressId);
    Reply reply() const;
    void consumed();
    void poll();
    void requestCancel() { cancelled_.store(true); }
    bool end();
    State state() const { return state_.load(); }
    Fault fault() const { return fault_; }
    uint16_t responseStatus() const { return responseStatus_; }
    RemoteStop remoteStop() const { return remoteStop_; }
    bool uploadAttempted() const { return attempted_; }

private:
    enum class Op : uint8_t { Open, Begin, Chunk, Commit, Cancel, End };
    struct Header {
        uint32_t length = 0, text = 0, audio = 0, turn = 0;
        VoiceLocalAction action{};
        const char* speechReason = nullptr;
        uint32_t synthesisMs = 0;
        bool panelOffered = false; // Set by the outgoing commit only.
    };
    bool ready() const;
    bool live() const;
    bool abort(Fault fault);
    void clearClip();
    void clearChallenge();
    void forgetSession(bool closeTransport = true);
    bool startSession(const char* device, char* issued);
    bool exchange(Op op, uint32_t sequence = 0, const uint8_t* body = nullptr, size_t length = 0,
                  const char* device = nullptr, char* issued = nullptr);
    bool checkTime();
    struct Response;
    bool responseHeader(Response& input, Op operation, Header& header, char* issued);
    bool parseSession(Response& input, size_t length);
    bool parseReply(Response& input, const Header& header);

    VoiceChannel& channel_;
    VoiceAuthority& authority_;
    uint8_t* pcm_;
    size_t capacity_, bytes_ = 0;
    std::atomic<State> state_{State::Closed};
    std::atomic<bool> cancelled_{false};
    Fault fault_ = Fault::None;
    uint16_t responseStatus_ = 0;
    RemoteStop remoteStop_ = RemoteStop::NotRequested;
    bool attempted_ = false, stopping_ = false;
    bool immediate_ = false;
    bool boundSession_ = false;
    bool completedResponse_ = false;
    uint32_t lastResponseAt_ = 0;
    uint32_t press_ = 0, lastPress_ = 0, turn_ = 0;
    uint32_t sessionAt_ = 0, turnAt_ = 0, recordingAt_ = 0, requestAt_ = 0, timeout_ = 0;
    uint32_t maxInput_ = 0, maxOutput_ = 0, maxChunk_ = 0;
    int64_t expires_ = 0;
    uint32_t challengeAt_ = 0, requestNumber_ = 0;
    bool challengePending_ = false;
    uint8_t nonce_[32]{};
    char token_[65]{};
    char session_[37]{};
    char text_[4097]{};
    VoiceLocalAction action_{};
    const char* speechReason_ = nullptr;
    uint32_t synthesisMs_ = 0;
};

} // namespace FastBee
#endif
