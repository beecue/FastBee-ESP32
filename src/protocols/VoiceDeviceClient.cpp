#include "protocols/VoiceDeviceClient.h"
#if FASTBEE_ENABLE_VOICE_CHAT || defined(UNIT_TEST)

#include <ArduinoJson.h>
#include <cstdio>
#include <cstring>
#include <strings.h>

namespace FastBee {
namespace {
constexpr size_t kInputBytes = 160000; // five seconds, mono s16le
constexpr size_t kOutputBytes = 640000;
constexpr uint32_t kTurnMs = 60000;
constexpr uint32_t kPlaybackMs = kOutputBytes / 32 + 500;
constexpr uint32_t kSessionMs = 120000;
constexpr uint32_t kPressMs = 5000;
// Keep the fast path for consecutive exchanges, but retire an idle socket
// well before the gateway's 65 s keep-alive limit. TLS can mask a peer FIN.
constexpr uint32_t kTransportIdleMs = 30000;

void eraseBytes(void* p, size_t length) {
    volatile uint8_t* bytes = static_cast<volatile uint8_t*>(p);
    while (length--) *bytes++ = 0;
}

struct EraseOnExit {
    void* p;
    size_t length;
    ~EraseOnExit() { eraseBytes(p, length); }
};

void hexEncode(const uint8_t* src, size_t length, char* dst, const char* alphabet = "0123456789abcdef") {
    for (size_t i = 0; i < length; ++i) {
        dst[2*i] = alphabet[src[i] >> 4];
        dst[2*i+1] = alphabet[src[i] & 15];
    }
    dst[2*length] = 0;
}

bool trustedHost(const char* host, size_t len) {
    if (len < 4 || len > 127) return false;
    bool dot = false;
    size_t label = 0;
    for (size_t i = 0; i < len; ++i) {
        const char c = host[i];
        if (c == '.') {
            if (!label || host[i-1] == '-') return false;
            label = 0;
            dot = true;
        } else {
            if (!(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') && !(c == '-' && label)) return false;
            if (++label > 63) return false;
        }
    }
    return dot && label >= 2 && host[len-1] >= 'a' && host[len-1] <= 'z';
}

bool uuid(const char* value) {
    if (!value || strlen(value) != 36) return false;
    for (unsigned i = 0; i < 36; ++i) {
        const char c = value[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (c != '-') return false;
        } else if (!(c >= '0' && c <= '9') && !(c >= 'a' && c <= 'f')) return false;
    }
    return true;
}

bool decimal(const char* value, uint32_t& out) {
    if (!*value || (*value == '0' && value[1])) return false;
    out = 0;
    for (; *value; ++value) {
        if (*value < '0' || *value > '9' || out >= 100000000) return false;
        out = out * 10 + static_cast<unsigned>(*value - '0');
    }
    return true;
}

bool utf8Text(const char* bytes, size_t size) {
    bool visible = false;
    for (size_t i = 0; i < size;) {
        uint32_t cp = static_cast<uint8_t>(bytes[i++]);
        if (cp < 128) {
            if ((cp < 32 && cp != 9 && cp != 10 && cp != 13) || cp == 127) return false;
            if (cp > 32) visible = true;
            continue;
        }
        if (cp < 0xc2 || cp > 0xf4) return false;
        const unsigned more = cp < 0xe0 ? 1 : cp < 0xf0 ? 2 : 3;
        cp &= 0x7fU >> (more + 1);
        for (unsigned j = 0; j < more; ++j) {
            if (i >= size || (bytes[i] & 0xc0) != 0x80) return false;
            cp = (cp << 6) | (bytes[i++] & 0x3f);
        }
        if ((more == 2 && cp < 0x800) || (more == 3 && cp < 0x10000) ||
            (cp >= 0xd800 && cp <= 0xdfff) || cp > 0x10ffff) return false;
        visible = true;
    }
    return visible;
}
} // namespace

VoiceDeviceClient::VoiceDeviceClient(VoiceChannel& channel, VoiceAuthority& authority,
                                     uint8_t* pcm, size_t capacity)
    : channel_(channel), authority_(authority), pcm_(pcm),
      capacity_(pcm && capacity <= kOutputBytes && !(capacity % 2) ? capacity : 0) {}

VoiceDeviceClient::~VoiceDeviceClient() {
    clearClip();
    forgetSession();
}

void VoiceDeviceClient::clearClip() {
    if (pcm_) eraseBytes(pcm_, bytes_);
    eraseBytes(text_, sizeof(text_));
    action_ = {};
    bytes_ = 0;
}

void VoiceDeviceClient::forgetSession(bool closeTransport) {
    if (closeTransport) channel_.close();
    clearChallenge();
    boundSession_ = false;
    immediate_ = false;
    eraseBytes(token_, sizeof(token_));
    requestNumber_ = 0;
    eraseBytes(session_, sizeof(session_));
    expires_ = 0;
    turn_ = 0;
    press_ = 0;
}

void VoiceDeviceClient::clearChallenge() {
    eraseBytes(nonce_, sizeof(nonce_));
    challengePending_ = false;
    challengeAt_ = 0;
}

bool VoiceDeviceClient::createChallenge(char (&challenge)[65]) {
    eraseBytes(challenge, sizeof(challenge));
    if (state() != State::Closed && state() != State::Failed) return false;
    clearChallenge();
    cancelled_.store(false);
    fault_ = Fault::Denied;
    if (capacity_ < 2 || !trustedHost(kVoiceHost, sizeof(kVoiceHost) - 1) ||
        !channel_.provisioned() || !authority_.networkReady()) return false;
    uint8_t input[45]{}, mac[6]{}, digest[32]{};
    EraseOnExit wipeInput{input, sizeof(input)}, wipeHash{digest, sizeof(digest)};
    if (!channel_.pairingMaterial(input, mac) || (mac[0] & 1U)) return false;
    uint8_t hasMac = 0, hasRandom = 0;
    for (uint8_t byte : mac) hasMac |= byte;
    for (size_t i = 0; i < sizeof(nonce_); ++i) hasRandom |= input[i];
    if (!hasMac || !hasRandom) return false;
    hexEncode(mac, sizeof(mac), reinterpret_cast<char*>(input + sizeof(nonce_)), "0123456789ABCDEF");
    if (!channel_.sha256(input, sizeof(input) - 1, digest) || cancelled_.load()) return false;
    memcpy(nonce_, input, sizeof(nonce_));
    hexEncode(digest, sizeof(digest), challenge);
    challengeAt_ = authority_.nowMs();
    challengePending_ = true;
    fault_ = Fault::None;
    state_.store(State::Closed);
    return true;
}

uint32_t VoiceDeviceClient::challengeRemainingMs() const {
    const uint32_t elapsed = authority_.nowMs() - challengeAt_;
    return challengePending_ && !cancelled_.load() && elapsed < kSessionMs ? kSessionMs - elapsed : 0;
}

bool VoiceDeviceClient::open(char (*issued)[65]) {
    if (issued) eraseBytes(*issued, sizeof(*issued));
    if (state() != State::Closed) return false;
    if (!challengeRemainingMs() || !ready()) return abort(Fault::Denied);
    challengePending_ = false;
    if (startSession(nullptr, issued ? *issued : nullptr)) return true;
    if (issued) eraseBytes(*issued, sizeof(*issued));
    return false;
}

bool VoiceDeviceClient::renew(const char (&device)[65]) {
    if (challengePending_ || cancelled_.load() || !ready() || device[64] ||
        strspn(device, "0123456789abcdef") != 64) return false;
    if (state() == State::Ready) {
        if (!needsRenewal()) return true;
        // The server replaces the previous short session on successful renewal.
        // exchange() may reuse a recent TLS connection. The new session
        // never inherits the old credentials or request counter.
        forgetSession(false);
    } else if (state() != State::Closed) return false;
    return startSession(device, nullptr);
}

bool VoiceDeviceClient::startSession(const char* device, char* issued) {
    state_.store(State::Opening);
    sessionAt_ = authority_.nowMs();
    if (!exchange(Op::Open, 0, nullptr, 0, device, issued) || !live())
        return abort(fault_ == Fault::None ? Fault::Denied : fault_);
    // A successful trial proof alone must never confer device capabilities.
    boundSession_ = device || issued;
    state_.store(State::Ready);
    return true;
}

bool VoiceDeviceClient::needsRenewal() const {
    // A slow turn may still have a full reply to play. Renew before capture,
    // never extend the server deadline or retry a submitted question.
    if (!sessionReady()) return true;
    const uint32_t playback = (maxOutput_ + 31U) / 32U + 500U;
    const uint32_t reserve = kTurnMs + playback;
    return expires_ - authority_.epochSeconds() <= (reserve + 999U) / 1000U ||
           authority_.nowMs() - sessionAt_ >= kSessionMs - reserve;
}

bool VoiceDeviceClient::sessionReady() const {
    return state() == State::Ready && session_[0] && token_[0] && live();
}

bool VoiceDeviceClient::ready() const {
    return capacity_ >= 2 && trustedHost(kVoiceHost, sizeof(kVoiceHost) - 1) && channel_.provisioned() &&
           authority_.deviceAuthorized() && authority_.networkReady() && authority_.providerReady() &&
           authority_.epochSeconds() > 1577836800;
}

bool VoiceDeviceClient::live() const {
    const uint32_t now = authority_.nowMs();
    return ready() && !cancelled_.load() && (!session_[0] ||
        (authority_.epochSeconds() < expires_ && now - sessionAt_ < kSessionMs)) &&
        (!press_ || (authority_.uploadConfirmed(press_) && authority_.microphoneApproved(press_) &&
         now - turnAt_ < kTurnMs + (state() == State::Reply ? kPlaybackMs : 0U) &&
         (state() != State::Recording || now - recordingAt_ < kPressMs)));
}

bool VoiceDeviceClient::abort(Fault fault) {
    const auto previous = state();
    state_.store(State::Failed);
    clearClip();
    channel_.close(); // A partial HTTP response cannot be reused.
    const bool active = previous == State::Starting || previous == State::Recording ||
                        previous == State::Uploading || previous == State::Waiting;
    if (active) remoteStop_ = RemoteStop::Unknown;
    if (session_[0] && token_[0] && ready() && authority_.epochSeconds() < expires_) {
        stopping_ = true;
        if (active) {
            if (exchange(Op::Cancel)) remoteStop_ = RemoteStop::Confirmed;
            else channel_.close();
        }
        exchange(Op::End);
        stopping_ = false;
    }
    forgetSession();
    fault_ = fault;
    return false;
}

bool VoiceDeviceClient::begin(uint32_t pressId) {
    if (state() != State::Ready || !session_[0] || !token_[0]) return false;
    if (pressId == 0 || pressId <= lastPress_) return false;
    remoteStop_ = RemoteStop::NotRequested;
    fault_ = Fault::None;
    attempted_ = false;
    press_ = lastPress_ = pressId; // Failed presses cannot be resubmitted either.
    turnAt_ = authority_.nowMs();
    if (!live()) return abort(Fault::Denied);
    if (++turn_ > 999999999) return abort(Fault::Protocol);
    state_.store(State::Starting);
    if (!exchange(Op::Begin) || !live()) return abort(fault_ == Fault::None ? Fault::Denied : fault_);
    recordingAt_ = authority_.nowMs();
    state_.store(State::Recording);
    return true;
}

bool VoiceDeviceClient::append(uint32_t pressId, const uint8_t* pcm, size_t count) {
    if (state() != State::Recording || pressId != press_) return false;
    if (!live()) return abort(cancelled_.load() ? Fault::Cancelled : Fault::Denied);
    if (!pcm || !count || (count & 1) || count > maxInput_ - bytes_) return abort(Fault::InvalidInput);
    memcpy(pcm_ + bytes_, pcm, count);
    bytes_ += count;
    return true;
}

bool VoiceDeviceClient::release(uint32_t pressId) {
    if (state() != State::Recording || pressId != press_) return false;
    if (!live()) return abort(cancelled_.load() ? Fault::Cancelled : Fault::Denied);
    if (!bytes_) return abort(Fault::InvalidInput);
    state_.store(State::Uploading);
    uint32_t sequence = 0;
    for (size_t offset = 0; offset < bytes_;) {
        const size_t left = bytes_ - offset;
        const size_t n = left < maxChunk_ ? left : maxChunk_;
        if (!exchange(Op::Chunk, sequence++, pcm_ + offset, n)) return abort(fault_);
        offset += n;
    }
    state_.store(State::Waiting);
    if (!exchange(Op::Commit) || !live()) return abort(fault_ == Fault::None ? Fault::Denied : fault_);
    state_.store(State::Reply);
    return true;
}

VoiceDeviceClient::Reply VoiceDeviceClient::reply() const {
    if (state() != State::Reply || !live()) return {nullptr, nullptr, 0};
    return {text_, bytes_ ? pcm_ : nullptr, bytes_, action_, speechReason_, synthesisMs_};
}

void VoiceDeviceClient::consumed() {
    if (state() != State::Reply) return;
    if (!live()) { abort(cancelled_.load() ? Fault::Cancelled : Fault::Denied); return; }
    clearClip();
    press_ = 0;
    state_.store(State::Ready);
}

void VoiceDeviceClient::poll() {
    if (challengePending_ && (!challengeRemainingMs() || !authority_.networkReady())) clearChallenge();
    if (state() != State::Failed && state() != State::Closed && !live())
        abort(cancelled_.load() ? Fault::Cancelled : Fault::Denied);
}

bool VoiceDeviceClient::end() {
    if (press_) return abort(Fault::Cancelled);
    stopping_ = true;
    const bool ok = !session_[0] || (ready() && exchange(Op::End));
    stopping_ = false;
    clearClip();
    forgetSession();
    state_.store(State::Closed);
    return ok;
}

bool VoiceDeviceClient::checkTime() {
    if (authority_.nowMs() - requestAt_ >= timeout_) {
        fault_ = Fault::Timeout;
        return false;
    }
    if (stopping_ ? !ready() : !live()) {
        fault_ = !authority_.networkReady() ? Fault::Network :
            cancelled_.load() ? Fault::Cancelled : Fault::Denied;
        return false;
    }
    return true;
}

// Reuse the outgoing header's wiped-on-exit storage for this response only.
// Checking Wi-Fi, the clock and TLS once per byte delayed microphone admission.
struct VoiceDeviceClient::Response {
    VoiceDeviceClient& client;
    uint8_t* buffer;
    size_t capacity;
    size_t pos = 0, end = 0;

    bool read(uint8_t* dest, size_t count) {
        while (count) {
            if (pos == end) {
                if (!client.checkTime()) return false;
                const int got = client.channel_.read(buffer, capacity);
                if (got < 0) continue;
                if (!got || static_cast<size_t>(got) > capacity) {
                    client.fault_ = Fault::Network;
                    return false;
                }
                pos = 0;
                end = static_cast<size_t>(got);
                if (!client.checkTime()) return false;
            }
            const size_t n = count < end - pos ? count : end - pos;
            memcpy(dest, buffer + pos, n);
            pos += n;
            dest += n;
            count -= n;
        }
        return true;
    }
};

bool VoiceDeviceClient::responseHeader(Response& input, Op operation, Header& header, char* issued) {
    // Only the fixed-length Admin contract is supported. No redirects,
    // response decompression, chunked encoding or automatic reconnect/retry.
    char line[257];
    EraseOnExit wipeLine{line, sizeof(line)};
    bool first = true, hasLength = false, hasType = false;
    bool serviceError = false;
    bool hasText = false, hasAudio = false, hasTurn = false;
    size_t used = 0;
    for (unsigned total = 0; total < 2048; ++total) {
        uint8_t ch;
        if (!input.read(&ch, 1)) return false;
        if (ch != '\n') {
            if (used == sizeof(line) - 1 || !ch || (used && line[used-1] == '\r')) return false;
            line[used++] = static_cast<char>(ch);
            continue;
        }
        if (!used || line[used-1] != '\r') return false;
        line[--used] = 0;
        if (first) {
            first = false;
            if (used < 12 || strncmp(line, "HTTP/1.1 ", 9) || (used > 12 && line[12] != ' ')) return false;
            line[12] = 0;
            uint32_t status;
            if (!decimal(line + 9, status)) return false;
            if (!stopping_) responseStatus_ = static_cast<uint16_t>(status);
            const unsigned expected = operation == Op::Open || operation == Op::Commit ? 200 : 204;
            if (status != expected) {
                // A proxy or the transport check may also return 401/403.
                // Never erase a device binding based on an HTTP status alone.
                fault_ = status == 401 || status == 403 ? Fault::AccessRejected :
                    status == 409 ? Fault::Busy : status == 422 ? Fault::RepeatRequired :
                    status == 429 ? Fault::Quota : status >= 500 ? Fault::Provider : Fault::Protocol;
                // Recognize only bounded, fixed-length errors from the voice
                // endpoint. Never pass arbitrary peer text to the UI or logs.
                if (stopping_ || (status != 403 && status != 429 && status != 502 && status != 503)) return false;
                serviceError = true;
            }
        } else if (!used) {
            if (serviceError) {
                if (!hasType || !hasLength || !header.length || header.length > 80) return false;
                const Fault original = fault_;
                if (!input.read(reinterpret_cast<uint8_t*>(line), header.length) || input.pos != input.end) {
                    fault_ = original;
                    return false;
                }
                const auto matches = [&](const char* json) {
                    return header.length == strlen(json) && !memcmp(line, json, header.length);
                };
                if (responseStatus_ == 403 && matches(R"({"code":"VOICE_NOT_AUTHORIZED"})"))
                    fault_ = Fault::Unauthorized;
                else if (responseStatus_ == 429 && matches(R"({"code":"VOICE_QUOTA_EXCEEDED"})"))
                    fault_ = Fault::DailyLimit;
                else if (responseStatus_ == 429 && matches(R"({"code":"VOICE_QUOTA_DISABLED"})"))
                    fault_ = Fault::QuotaDisabled;
                else if (responseStatus_ == 503 && matches(R"({"code":"VOICE_MODEL_NOT_CONFIGURED"})"))
                    fault_ = Fault::ModelConfig;
                else if (responseStatus_ == 502 && matches(R"({"code":"VOICE_ASR_FAILED"})"))
                    fault_ = Fault::Recognition;
                else if (responseStatus_ == 502 && (matches(R"({"code":"VOICE_MODEL_FAILED"})") ||
                         matches(R"({"code":"VOICE_INVALID_ANSWER"})")))
                    fault_ = Fault::Model;
                return false;
            }
            if (operation == Op::Open) return token_[0] && (!issued || (issued[0] && strcmp(token_, issued))) &&
                                              hasLength && hasType && header.length && header.length <= 256;
            if (operation == Op::Commit) return hasLength && hasType && hasText && hasAudio && hasTurn;
            return !header.length;
        } else {
            char* value = strchr(line, ':');
            if (!value || value == line) return false;
            // Reject folded lines and whitespace before the colon. Otherwise
            // an invalid duplicate X-Voice-Local could be silently ignored.
            for (const char* c = line; c < value; ++c)
                if (*c <= ' ' || static_cast<unsigned char>(*c) >= 127) return false;
            *value++ = 0;
            while (*value == ' ' || *value == '\t') ++value;
            if (!strcasecmp(line, "Transfer-Encoding") || !strcasecmp(line, "Content-Encoding")) return false;
            if (serviceError && !strncasecmp(line, "X-Voice-", 8)) return false;
            if (!strcasecmp(line, "X-Voice-Token")) {
                if (operation != Op::Open || token_[0] || strlen(value) != 64 ||
                    strspn(value, "0123456789abcdef") != 64) return false;
                memcpy(token_, value, sizeof(token_));
            } else if (!strcasecmp(line, "X-Voice-Device")) {
                if (operation != Op::Open || !issued || issued[0] || strlen(value) != 64 ||
                    strspn(value, "0123456789abcdef") != 64) return false;
                memcpy(issued, value, 65);
            } else if (!strcasecmp(line, "Content-Type")) {
                const char* expected = serviceError || operation == Op::Open ? "application/json" : "application/octet-stream";
                if (hasType || strcasecmp(value, expected)) return false;
                hasType = true;
            } else if (!strcasecmp(line, "Content-Length")) {
                if (hasLength || !decimal(value, header.length)) return false;
                hasLength = true;
            } else if (!strcasecmp(line, "X-Voice-Text-Length")) {
                if (hasText || !decimal(value, header.text)) return false;
                hasText = true;
            } else if (!strcasecmp(line, "X-Voice-Audio-Length")) {
                if (hasAudio || !decimal(value, header.audio)) return false;
                hasAudio = true;
            } else if (!strcasecmp(line, "X-Voice-Speech")) {
                // Store firmware literals only. Unknown diagnostics cannot alter a turn.
                static constexpr const char* reasons[] = {"OK", "LOCAL", "TEXT", "BUDGET", "TIMEOUT", "RATE",
                    "HTTP", "TRANSPORT", "EMPTY", "LIMIT", "AUDIO", "OTHER"};
                for (auto reason : reasons) if (!strcmp(value, reason)) header.speechReason = reason;
            } else if (!strcasecmp(line, "X-Voice-Synthesis-Ms")) {
                uint32_t ms;
                if (decimal(value, ms) && ms <= 60000) header.synthesisMs = ms;
            } else if (!strcasecmp(line, "X-Voice-Local")) {
                if (operation != Op::Commit || header.action.kind != VoiceLocalAction::None) return false;
                header.action = VoiceLocalAction::parse(value);
                if (header.action.kind == VoiceLocalAction::None) return false;
                if ((header.action.motor() || header.action.kind == VoiceLocalAction::Weather ||
                     header.action.kind == VoiceLocalAction::Temperature || header.action.kind == VoiceLocalAction::Brightness ||
                     header.action.kind == VoiceLocalAction::MotorStatus) &&
                    !header.panelOffered) return false;
            } else if (!strcasecmp(line, "X-Voice-Turn")) {
                if (hasTurn || !decimal(value, header.turn)) return false;
                hasTurn = true;
            }
        }
        used = 0;
    }
    return false;
}

bool VoiceDeviceClient::parseSession(Response& input, size_t length) {
    char data[257]{};
    if (!input.read(reinterpret_cast<uint8_t*>(data), length)) return false;
    JsonDocument doc;
    const auto problem = deserializeJson(doc, static_cast<const char*>(data), length, DeserializationOption::NestingLimit(1));
    eraseBytes(data, sizeof(data));
    if (problem || doc.overflowed() || doc.size() != 5 || !doc["expiresAt"].is<int64_t>() ||
        !doc["maxInput"].is<uint32_t>() || !doc["maxOutput"].is<uint32_t>() ||
        !doc["maxChunk"].is<uint32_t>()) return false;
    const char* id = doc["id"].as<const char*>();
    if (!uuid(id)) return false;
    const int64_t now = authority_.epochSeconds();
    const auto expires = doc["expiresAt"].as<int64_t>();
    const auto in = doc["maxInput"].as<uint32_t>();
    const auto out = doc["maxOutput"].as<uint32_t>();
    const auto chunk = doc["maxChunk"].as<uint32_t>();
    // The server reports whole epoch seconds. Allow a small clock offset,
    // but never extend the server deadline or our monotonic session budget.
    constexpr int64_t lifetime = kSessionMs / 1000;
    if (expires <= now || expires - now > lifetime + 3) {
        fault_ = Fault::Clock;
        return false;
    }
    if (in < 2 || in > kInputBytes || in > capacity_ ||
        out < 2 || out > capacity_ || chunk != 8192 || ((in | out) & 1U)) return false;
    memcpy(session_, id, sizeof(session_));
    expires_ = expires - now > lifetime ? now + lifetime : expires;
    maxInput_ = in;
    maxOutput_ = out;
    maxChunk_ = chunk;
    return true;
}

bool VoiceDeviceClient::parseReply(Response& input, const Header& h) {
    if (h.turn != turn_ || !h.text || h.text >= sizeof(text_) || h.audio > maxOutput_ ||
        (h.audio & 1U) || h.length != h.text + h.audio) return false;
    clearClip();
    bytes_ = h.audio; // Wipe partial replies on every failure.
    if (!input.read(reinterpret_cast<uint8_t*>(text_), h.text) || !utf8Text(text_, h.text)) return false;
    if (!input.read(pcm_, bytes_)) return false;
    action_ = h.action;
    speechReason_ = h.speechReason;
    synthesisMs_ = h.synthesisMs;
    return true;
}

bool VoiceDeviceClient::exchange(Op op, uint32_t sequence, const uint8_t* body, size_t length,
                                 const char* device, char* issued) {
    requestAt_ = authority_.nowMs();
    // Cancel/end during abort must not mask the failed operation.
    if (!stopping_) responseStatus_ = 0;
    timeout_ = stopping_ ? 2500 : op == Op::Commit ? 45000 : op == Op::Chunk ? 4000 : 6000;
    const char* names[] = {"open", "begin", "chunk", "commit", "cancel", "end"};
    char header[768];
    EraseOnExit wipeHeader{header, sizeof(header)};
    int used = snprintf(header, sizeof(header),
        "POST /device-ai/v1/voice/%s HTTP/1.1\r\nHost: %s\r\nContent-Type: application/octet-stream\r\n"
        "Content-Length: %u\r\nConnection: keep-alive\r\n",
        names[static_cast<unsigned>(op)], kVoiceHost, static_cast<unsigned>(length));
    auto field = [&](const char* key, const char* value) {
        if (used < 0 || static_cast<size_t>(used) >= sizeof(header)) return false;
        const int added = snprintf(header + used, sizeof(header) - used, "X-Voice-%s: %s\r\n", key, value);
        if (added < 0) return false;
        used += added;
        return static_cast<size_t>(used) < sizeof(header);
    };
    auto number = [&](const char* key, uint32_t value) {
        char decimalValue[11];
        snprintf(decimalValue, sizeof(decimalValue), "%lu", static_cast<unsigned long>(value));
        return field(key, decimalValue);
    };
    fault_ = Fault::Protocol;
    Header response;
    if (op == Op::Open) {
        char proof[65];
        EraseOnExit wipeProof{proof, sizeof(proof)};
        if (!device) hexEncode(nonce_, sizeof(nonce_), proof);
        clearChallenge();
        if (!(device ? field("Device", device) : field("Proof", proof)) ||
            !field("Format", "pcm-s16le-16000-mono") ||
            !number("Max-Input", capacity_ < kInputBytes ? capacity_ : kInputBytes) ||
            !number("Max-Output", capacity_)) return false;
    } else {
        if (!token_[0] || requestNumber_ >= 999999999 ||
            !field("Token", token_) || !number("Request", ++requestNumber_) ||
            !field("Session", session_) || (op != Op::End && !number("Turn", turn_))) return false;
        if (op == Op::Chunk && !number("Seq", sequence)) return false;
        if (op == Op::Commit) {
            uint8_t digest[32];
            char hex[65]{};
            EraseOnExit wipeDigest{digest, sizeof(digest)}, wipeHex{hex, sizeof(hex)};
            if (!channel_.sha256(pcm_, bytes_, digest)) return false;
            hexEncode(digest, sizeof(digest), hex);
            if (!number("Length", bytes_) || !field("SHA256", hex) || !field("Local", "1") ||
                !field("Overview", "1") || (immediate_ && !field("Immediate", "1"))) return false;
#if (FASTBEE_BOARD_OSPTEK_4PRO || FASTBEE_JC_V3_APP) && FASTBEE_ENABLE_SCREEN_UI && FASTBEE_ENABLE_MODBUS
            if (boundSession_ && immediate_) {
                if (!field("Panel", "1") || !field("Feedback", "1")) return false;
                response.panelOffered = true;
            }
#endif
        }
    }
    if (used < 0 || static_cast<size_t>(used) + 2 > sizeof(header)) return false;
    header[used++] = '\r';
    header[used++] = '\n';
    if (!checkTime()) return false;
    if (completedResponse_ && requestAt_ - lastResponseAt_ >= kTransportIdleMs) channel_.close();
    completedResponse_ = false;
    if (!channel_.connect()) {
        // Only re-establish transport before *any* HTTP bytes are written.
        // Never repeat a proof, begin, upload, commit or ambiguous response.
        fault_ = Fault::Network;
        channel_.close();
        if (op != Op::Open || !device || !checkTime() ||
            authority_.nowMs() - requestAt_ >= 2500 || !channel_.connect()) return false;
    }
    const auto send = [&](const uint8_t* source, size_t count) {
        while (count) {
            if (!checkTime()) return false;
            const size_t n = count < 1024 ? count : 1024;
            if (source == body) attempted_ = true;
            if (channel_.write(source, n) != n) { fault_ = Fault::Network; return false; }
            source += n;
            count -= n;
        }
        return true;
    };
    if (!send(reinterpret_cast<const uint8_t*>(header), used) || !send(body, length)) return false;
    Response input{*this, reinterpret_cast<uint8_t*>(header), sizeof(header)};
    if (!responseHeader(input, op, response, issued)) {
        channel_.close();
        return false;
    }
    if (op == Op::Open && !parseSession(input, response.length)) return false;
    if (op == Op::Commit && !parseReply(input, response)) return false;
    if (input.pos != input.end || !checkTime()) return false;
    lastResponseAt_ = authority_.nowMs();
    completedResponse_ = true;
    fault_ = Fault::None;
    return true;
}
} // namespace FastBee
#endif
