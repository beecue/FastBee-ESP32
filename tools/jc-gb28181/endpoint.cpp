#define GB_ENDPOINT_BUILD
#include "endpoint.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <windows.h>
#include <bcrypt.h>
#else
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <thread>
#endif

#include <atomic>
#include <chrono>
#include <cstring>
#include <initializer_list>
#include <optional>
#include <string_view>
#include "camera/gb/Endpoint.h"
#include "java_udp.h"

namespace {
using FastBee::Camera::PsRtp;
using FastBee::Camera::Uplink;
namespace Gb = FastBee::Camera::Gb;
using Text = std::string_view;

uint32_t millis() {
    using namespace std::chrono;
    return static_cast<uint32_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

struct Crypto {
    bool random(unsigned char* out, size_t size) const {
#ifdef _WIN32
        return BCryptGenRandom(nullptr, out, static_cast<ULONG>(size), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
#else
        return RAND_bytes(out, static_cast<int>(size)) == 1;
#endif
    }

    bool entropy(uint32_t& value) const {
        return random(reinterpret_cast<unsigned char*>(&value), sizeof(value)) && value;
    }

    bool hash(bool sha, Text input, unsigned char* out) const {
#ifdef _WIN32
        BCRYPT_ALG_HANDLE provider = nullptr;
        BCRYPT_HASH_HANDLE handle = nullptr;
        const auto algorithm = sha ? BCRYPT_SHA256_ALGORITHM : BCRYPT_MD5_ALGORITHM;
        if (BCryptOpenAlgorithmProvider(&provider, algorithm, nullptr, 0) != 0) return false;
        auto* data = reinterpret_cast<PUCHAR>(const_cast<char*>(input.data()));
        const bool ok = BCryptCreateHash(provider, &handle, nullptr, 0, nullptr, 0, 0) == 0 &&
                        BCryptHashData(handle, data, static_cast<ULONG>(input.size()), 0) == 0 &&
                        BCryptFinishHash(handle, out, sha ? 32 : 16, 0) == 0;
        if (handle) BCryptDestroyHash(handle);
        BCryptCloseAlgorithmProvider(provider, 0);
        return ok;
#else
        unsigned int length = 0;
        return EVP_Digest(input.data(), input.size(), out, &length, sha ? EVP_sha256() : EVP_md5(),
                          nullptr) == 1 && length == (sha ? 32U : 16U);
#endif
    }
};

// The C caller owns the encoder. Unlike the board driver, this adapter has
// no queued capture or asynchronous release. The frame is borrowed only
// inside gb_push. SIP transitions and packetization stay in the firmware.
class Media {
    Uplink link_;
    PsRtp mux_;
    uint64_t session_ = 0;

    void released() {
        mux_.stop();
        mux_ = PsRtp{};
        link_.released(session_);
        session_ = 0;
    }

public:
    struct Frame { const uint8_t* data; size_t size; };
    struct Step { bool offeredToMux; PsRtp::Result media; };
    Frame frame{};
    uint64_t revision = 0;

    bool available(uint64_t rev) const { return rev && rev == revision; }
    bool owns(uint64_t rev, uint64_t id) const { return available(rev) && id && id == session_; }
    uint64_t nextSessionId() const { return link_.nextId(); }
    void tick(uint32_t now) {
        if (link_.tick(now) == Uplink::Phase::Draining) released();
    }
    Uplink::Result invite(uint64_t rev, uint64_t id, uint32_t now) {
        const auto result = link_.invite(id, now, available(rev));
        if (result == Uplink::Result::Accepted) session_ = id;
        return result;
    }
    bool answer(uint64_t id, uint32_t now) { return link_.answer(id, now); }
    bool ack(uint64_t id, uint32_t now, uint32_t ssrc, uint8_t payload,
             uint16_t sequence, uint32_t timestamp) {
        return link_.ack(id, now) && mux_.start(ssrc, payload, sequence, timestamp);
    }
    void cancel(uint64_t id, uint32_t now) {
        if (link_.cancel(id, now)) released();
    }
    void stop(uint64_t id, uint32_t now) {
        if (link_.stop(id, now)) released();
    }

    template<class Clock, class Sink>
    Step pump(uint64_t rev, uint64_t id, uint64_t pts, Clock clock, Sink&& sink) {
        if (!frame.data || !owns(rev, id) || !link_.canSend(id, clock()))
            return {false, PsRtp::Result::Interrupted};
        // No inter-frame references to a previous authorization window.
        // Require parameter sets and an IDR on every call, retaining PTS.
        mux_.dropped();
        return {true, mux_.send(frame.data, frame.size, pts, [&](const uint8_t* bytes, size_t n) {
            return link_.canSend(id, clock()) && sink(bytes, n);
        })};
    }
};

// Keep one connected UDP socket per transport. The optional Java wire codec
// is selected only for SIP. Neither RTP nor Edge packets pass through it.
class Socket {
    Gb::Udp udp_;
    JcGateway::JavaSip* java_ = nullptr;

public:
    bool open(const char* local, uint16_t port, const char* peer, uint16_t destination);
    void stop() { udp_.stop(); java_ = nullptr; }
    bool write(const void* data, size_t size) {
        if (!java_) return udp_.write(data, size);
        return java_->outgoing(Text(static_cast<const char*>(data), size), millis(), [this](Text packet) {
            return udp_.write(packet.data(), packet.size());
        });
    }
    template<size_t N>
    Text read(char (&bytes)[N]) {
        if (!java_) return udp_.read(bytes);
        std::string queued, packet;
        const auto now = millis();
        const Text raw = java_->nextDatagram(udp_.read(bytes), now, queued);
        if (raw.empty()) return {};
        if (!java_->incoming(raw, now, packet) || packet.empty() || packet.size() >= N) {
            std::memset(bytes, 0, N);
            return {};
        }
        std::memcpy(bytes, packet.data(), packet.size());
        return {bytes, packet.size()};
    }
};

using Endpoint = Gb::Endpoint<Media, Socket>;

template<size_t N>
bool copyField(char (&dest)[N], const char* src) {
    if (!src || !*src) return false;
    for (size_t i = 0; i < N; ++i) {
        dest[i] = src[i];
        if (!dest[i]) return true;
    }
    return false;
}

struct Gateway {
#ifdef _WIN32
    const DWORD owner = GetCurrentThreadId();
    bool sameThread() const { return owner == GetCurrentThreadId(); }
    bool winsock = false;
#else
    const std::thread::id owner = std::this_thread::get_id();
    bool sameThread() const { return owner == std::this_thread::get_id(); }
#endif
    // All views retained by Endpoint refer to this object's stable storage.
    char localIp[16]{}, sipIp[16]{}, mediaIp[16]{}, server[21]{}, device[21]{}, channel[21]{};
    char domain[64]{}, realm[65]{}, name[97]{}, algorithm[7]{};
    char password[128]{};
    size_t passwordLength = 0;
    Crypto crypto;
    Media media;
    std::optional<JcGateway::JavaSip> java;
    uint16_t javaSipPort = 0;
    std::optional<Endpoint> endpoint;

    ~Gateway() {
        endpoint.reset();
        volatile char* p = password;
        for (size_t i = 0; i < sizeof(password); ++i) p[i] = 0;
#ifdef _WIN32
        if (winsock) WSACleanup();
#endif
    }

    bool start(uintptr_t revision, uint16_t serverPort, uint16_t sipPort, uint16_t rtpPort,
               uint16_t first, uint16_t last, uint32_t lease, uint32_t heartbeat) {
        using Mode = Gb::Digest::Mode;
        Mode mode;
        if (Text(algorithm) == "sha256") mode = Mode::Sha256;
        else if (Text(algorithm) == "md5") mode = Mode::Md5Auth;
        else if (Text(algorithm) == "legacy") mode = Mode::LegacyMd5;
        else if (Text(algorithm) == "java" && Text(domain) == Text(realm) &&
                 Text(domain).size() == 10 && Text(domain).find_first_not_of("0123456789") == Text::npos) {
            mode = Mode::LegacyMd5;
            javaSipPort = sipPort;
            java.emplace(server, device, channel, domain, localIp, sipPort, sipIp, serverPort, mediaIp, first, last);
        }
        else return false;
        for (unsigned char c : Text(realm))
            if (c < 32 || c > 126 || c == '"' || c == '\\' || c == ':') return false;
        uint32_t seed;
        if (!crypto.entropy(seed)) return false;
#ifdef _WIN32
        WSADATA startup{};
        if (WSAStartup(MAKEWORD(2, 2), &startup) != 0) return false;
        winsock = true;
#endif
        media.revision = revision;
        Endpoint::Profile profile{
            {channel, server, localIp, mediaIp, sipPort, rtpPort, first, last, revision},
            device, domain, name, sipIp, serverPort, {realm, mode}};
        endpoint.emplace(media, profile);
        return endpoint->start(millis(), revision, lease, heartbeat, seed);
    }

    int poll() {
        uint32_t entropy;
        if (!crypto.entropy(entropy)) {
            endpoint->stop(millis(), true);
            return 0;
        }
        endpoint->poll(millis(), media.revision, true, Text(password, passwordLength), entropy, crypto);
        if (java) java->state(endpoint->registered(millis()));
        if (!endpoint->running()) return 0;
        if (!endpoint->registered(millis())) return GB_RUNNING;
        int flags = GB_RUNNING | GB_REGISTERED;
        if (endpoint->catalogSent()) flags |= GB_CATALOG_SENT;
        if (endpoint->streaming()) flags |= GB_STREAMING;
        return flags;
    }

    bool push(const void* data, size_t size, uint64_t pts) {
        if (!data || size < 5 || size > PsRtp::MaxAccessUnit ||
            !endpoint->registered(millis()) || !endpoint->streaming()) return false;
        media.frame = {static_cast<const uint8_t*>(data), size};
        const bool sent = endpoint->pump(media.revision, true, pts, millis);
        media.frame = {};
        return sent;
    }
};

// ctypes releases the GIL. Reject overlapping calls without ever dereferencing
// a foreign pointer. A closed token cannot alias a later instance.
std::atomic_flag busy = ATOMIC_FLAG_INIT;
struct Call {
    const bool entered = !busy.test_and_set();
    ~Call() { if (entered) busy.clear(); }
};
std::optional<Gateway> gateway;
bool Socket::open(const char* local, uint16_t port, const char* peer, uint16_t destination) {
    if (!udp_.open(local, port, peer, destination)) return false;
    if (gateway && gateway->java && port == gateway->javaSipPort) java_ = &*gateway->java;
    return true;
}
uintptr_t generation = UINT16_MAX; // Keep null and small sentinel values invalid.
bool valid(void* handle) {
    return gateway && handle && handle == reinterpret_cast<void*>(generation) && gateway->sameThread();
}
}  // namespace

extern "C" GB_API void* gb_create(const char* localIp, const char* sipIp, const char* mediaIp,
    const char* server, const char* device, const char* channel,
    const char* domain, const char* realm, const char* name, const char* algorithm,
    uint32_t serverPort, uint32_t sipPort, uint32_t rtpPort, uint32_t firstMediaPort, uint32_t lastMediaPort,
    uint32_t lease, uint32_t heartbeat, const void* password, size_t passwordLength) {
    Call call;
    if (!call.entered || gateway || generation == UINTPTR_MAX || !password || !passwordLength ||
        passwordLength > sizeof(Gateway::password)) return nullptr;
    for (auto port : {serverPort, sipPort, rtpPort, firstMediaPort, lastMediaPort})
        if (!port || port > UINT16_MAX) return nullptr;
    try {
        auto& g = gateway.emplace();
        if (copyField(g.localIp, localIp) && copyField(g.sipIp, sipIp) && copyField(g.mediaIp, mediaIp) &&
            copyField(g.server, server) && copyField(g.device, device) && copyField(g.channel, channel) &&
            copyField(g.domain, domain) && copyField(g.realm, realm) && copyField(g.name, name) &&
            copyField(g.algorithm, algorithm) &&
            g.start(generation + 1, static_cast<uint16_t>(serverPort), static_cast<uint16_t>(sipPort),
                    static_cast<uint16_t>(rtpPort), static_cast<uint16_t>(firstMediaPort),
                    static_cast<uint16_t>(lastMediaPort), lease, heartbeat)) {
            std::memcpy(g.password, password, passwordLength);
            g.passwordLength = passwordLength;
            return reinterpret_cast<void*>(++generation);
        }
    } catch (...) {
        // No exception, profile data or diagnostics cross the C boundary.
    }
    gateway.reset();
    return nullptr;
}

extern "C" GB_API int gb_poll(void* handle) {
    Call call;
    if (!call.entered || !valid(handle)) return 0;
    try {
        return gateway->poll();
    } catch (...) {
        gateway.reset();
        return 0;
    }
}

extern "C" GB_API int gb_push(void* handle, const void* data, size_t size, uint64_t pts90k) {
    Call call;
    if (!call.entered || !valid(handle)) return 0;
    try {
        return gateway->push(data, size, pts90k) ? 1 : 0;
    } catch (...) {
        gateway.reset();
        return 0;
    }
}

extern "C" GB_API void gb_close(void* handle) {
    Call call;
    if (!call.entered || !valid(handle)) return;
    try {
        gateway->endpoint->stop(millis(), true);
    } catch (...) {
        // Always continue local teardown even when unregister fails.
    }
    gateway.reset();
}
