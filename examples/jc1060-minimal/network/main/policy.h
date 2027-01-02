#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace Jc::Net {
constexpr uint32_t apIp = 0xc0a80401U;  // Host order throughout the policy.
constexpr uint32_t apMask = 0xffffff00U;
constexpr size_t maxBody = 2 + 31 + 63;
constexpr int64_t second = 1000000;
constexpr int64_t window = 600 * second;
constexpr unsigned maxRetries = 3;

inline void wipe(void* data, size_t size) {
    auto* p = static_cast<volatile uint8_t*>(data);
    while (size--) *p++ = 0;
}

inline bool versionAllowed(unsigned major, unsigned minor, unsigned patch) {
    // Candidates only. Require the correct chip in the transport and actual RPC replies too.
    return major == 2 && ((minor == 3 && patch == 2) || (minor == 12 && patch == 3));
}

inline bool printable(const uint8_t* s, size_t n, uint8_t upper) {
    for (size_t i = 0; i < n; ++i)
        if (s[i] < 32 || s[i] > upper || s[i] == 127) return false;
    return true;
}

inline bool apKey(const char* text, size_t len) {
    return len >= 16 && len <= 32 && printable(reinterpret_cast<const uint8_t*>(text), len, 126);
}

inline bool apPeer(uint32_t local, uint32_t peer) {
    return local == apIp && (peer & apMask) == (apIp & apMask) && (peer & 255) > 1 && (peer & 255) != 255;
}

struct Route {
    uint32_t ip = 0, mask = 0;
    bool valid() const {
        uint32_t host = ~mask;
        return ip != 0 && mask != 0 && host >= 3 && (host & (host + 1)) == 0 &&
               (ip & host) != 0 && (ip & host) != host &&
               ((ip ^ apIp) & mask & apMask) != 0;
    }
    bool broker(uint32_t addr) const {
        const bool lan = (addr >> 24) == 10 || (addr >> 20) == 0xac1 || (addr >> 16) == 0xc0a8;
        return valid() && lan && ((addr ^ ip) & mask) == 0 && addr != ip &&
               (addr & ~mask) != 0 && (addr & ~mask) != ~mask;
    }
};

enum class Action : uint8_t { None, Join, Leave, StartMqtt, StopMqtt, End };
struct Request {
    Action action = Action::None;
    uint8_t ssid[32]{};
    uint8_t password[64]{};
    uint32_t address = 0;
    void clear() { wipe(this, sizeof(*this)); }
};

// Single binary message. SSID must be NUL terminated for the Hosted strlen encoder.
inline bool decode(const uint8_t* b, size_t n, bool mqtt, Request& out) {
    out.clear();
    if (!n || n > maxBody) return false;
    if (b[0] == 'J' && n >= 11 && b[1] && b[1] <= 31 && n >= size_t(b[1]) + 10) {
        size_t sn = b[1], pn = n - sn - 2;
        if (pn > 63 || !printable(b + 2, sn, 255) || !printable(b + 2 + sn, pn, 126)) return false;
        std::memcpy(out.ssid, b + 2, sn);
        std::memcpy(out.password, b + 2 + sn, pn);
        out.action = Action::Join;
    } else if (n == 1 && b[0] == 'L') {
        out.action = Action::Leave;
    } else if (mqtt && n == 5 && b[0] == 'M') {
        for (unsigned i = 1; i < 5; ++i) out.address = (out.address << 8) | b[i];
        out.action = Action::StartMqtt;
    } else if (mqtt && n == 1 && b[0] == 'D') {
        out.action = Action::StopMqtt;
    } else if (n == 1 && b[0] == 'X') {
        out.action = Action::End;
    }
    return out.action != Action::None;
}

struct Retry {
    unsigned attempts = 0;
    int64_t due = 0;
    bool later(int64_t now) {
        if (attempts >= maxRetries) {
            due = 0;
            return false;
        }
        due = now + (2LL << attempts++) * second;
        return true;
    }
    bool take(int64_t now) {
        if (!due || now < due) return false;
        due = 0;
        return true;
    }
};

struct Probe {
    int subscribeId = -1;
    int publishId = -1;
    bool subscribed = false;
    bool ack = false;
    bool echoed = false;
    bool suback(int id, int grant) {
        subscribed = subscribeId > 0 && id == subscribeId && grant == 1;
        return subscribed;
    }
    void sent(int id) {
        publishId = id;
        ack = echoed = false;
    }
    void puback(int id) {
        if (subscribed && publishId > 0 && id == publishId) ack = true;
    }
    void receive(bool retained, int qos, int offset, int total, const char* actualTopic, int tn,
                 const char* data, int n, const char* topic, const char* expected) {
        if (!subscribed || publishId <= 0 || retained || qos != 1 || offset != 0 || total != n ||
            !actualTopic || !data || n <= 0 || tn <= 0 || size_t(tn) != std::strlen(topic) ||
            size_t(n) != std::strlen(expected)) return;
        if (!std::memcmp(actualTopic, topic, tn) && !std::memcmp(data, expected, n)) echoed = true;
    }
    bool success() const { return subscribed && ack && echoed; }
};
}  // namespace Jc::Net
