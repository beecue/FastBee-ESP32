// Linux-only JC7 integration fixture. Only the capture source, clock and network
// publication are synthetic. No camera, serial port or external network interface.
#include "camera/boards/JcGbMedia.h"
#include "camera/gb/Endpoint.h"
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <ifaddrs.h>
#include <iostream>
#include <net/if.h>
#include <optional>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <poll.h>
#include <string>
#include <vector>

using namespace FastBee::Camera;
using Text = std::string_view;

static void require(bool ok) {
    if (!ok) {
        std::cout << "failure\n" << std::flush;
        std::exit(1);
    }
}

static void loopbackOnly() {
    ifaddrs* addresses = nullptr;
    require(getifaddrs(&addresses) == 0);
    bool server = false, device = false;
    for (auto* entry = addresses; entry; entry = entry->ifa_next) {
        require(entry->ifa_flags & IFF_LOOPBACK);
        if (!entry->ifa_addr || entry->ifa_addr->sa_family != AF_INET) continue;
        const auto a = ntohl(reinterpret_cast<sockaddr_in*>(entry->ifa_addr)->sin_addr.s_addr);
        server |= a == 0x0ae71101;
        device |= a == 0x0ae71102;
    }
    freeifaddrs(addresses);
    require(server && device);
}

namespace FastBee::Camera::JcStill {
static bool live = false;
static size_t next = 0;
static std::vector<std::vector<uint8_t>> frames;
bool gbStart(uint32_t) {
    require(!live);
    next = 0;
    return live = true;
}
bool gbStop() {
    live = false;
    return true;
}
bool gbAllowed() { return live; }
bool gbFaulted() { return false; }
GbResult gbPoll(uint32_t, uint64_t, const uint8_t*& data, size_t& length) {
    require(live);
    const auto& frame = frames[next++ % frames.size()];
    data = frame.data();
    length = frame.size();
    return GbResult::Frame;
}
}  // namespace FastBee::Camera::JcStill

struct Crypto {
    bool random(unsigned char* dest, size_t n) const { return RAND_bytes(dest, n) == 1; }
    bool hash(bool sha, Text text, unsigned char (&dest)[32]) const {
        unsigned int n = 0;
        return EVP_Digest(text.data(), text.size(), dest, &n,
                          sha ? EVP_sha256() : EVP_md5(), nullptr) == 1 && n == (sha ? 32U : 16U);
    }
};

static uint32_t entropy() {
    uint32_t n = 0;
    require(RAND_bytes(reinterpret_cast<unsigned char*>(&n), sizeof(n)) == 1);
    return n ? n : 1;
}

// Observe only event types. Never print SIP data, headers, credentials or URLs.
struct Observer : Gb::Udp {
    static inline bool loss = false;
    static inline uint16_t server = 0;
    bool media = false;
    bool open(const char* local, uint16_t port, const char* remote, uint16_t dest) {
        require(Text(local) == "10.231.17.2" && Text(remote) == "10.231.17.1");
        media = dest != server;
        if (!Gb::Udp::open(local, port, remote, dest)) return false;
        if (media) std::cout << "port " << dest << '\n';
        return true;
    }
    template<size_t N>
    Text read(char (&buffer)[N]) {
        auto packet = Gb::Udp::read(buffer);
        if (packet.substr(0, 7) == "INVITE ") {
            Gb::Sip req;
            if (req.parse(packet))
                std::cout << "invite " << std::hash<Text>{}(req.call) << '\n';
            else std::cout << "bad_invite\n";
        } else if (packet.substr(0, 8) == "SIP/2.0 ") {
            Gb::Sip response;
            if (response.parse(packet)) {
                std::cout << "reply " << response.status << '\n';
                if (response.method == "REGISTER" && response.status == 200 &&
                    !response.expires.empty() && response.expires != "0")
                    std::cout << "lease_reply\n";
            } else std::cout << "bad_response\n";
        } else if (packet.substr(0, 8) == "MESSAGE ") std::cout << "query\n";
        return packet;
    }
    bool write(const void* data, size_t n) {
        if (media && loss) return true;  // Network drops RTP after local acceptance.
        if (!Gb::Udp::write(data, n)) {
            std::cout << (media ? "rtp_error " : "sip_error ") << errno << '\n';
            return false;
        }
        if (media) {
            if (n >= 12 && (static_cast<const uint8_t*>(data)[1] & 128)) std::cout << "frame\n";
            return true;
        }
        Text packet(static_cast<const char*>(data), n);
        if (packet.substr(0, 8) == "MESSAGE ") {
            for (const auto type : {"DeviceInfo", "Catalog", "Keepalive"}) {
                const auto tag = std::string("<CmdType>") + type + "</CmdType>";
                if (packet.find(tag) != Text::npos) std::cout << type << '\n';
            }
        } else if (packet.substr(0, 8) == "SIP/2.0 ") {
            Gb::Sip rep;
            if (rep.parse(packet)) {
                if (rep.method == "BYE" && rep.status == 200) std::cout << "bye\n";
                if (rep.method == "BYE" && rep.status == 481) std::cout << "prior\n";
                if (rep.status >= 400) std::cout << "rejected " << rep.status << '\n';
            }
        }
        return true;
    }
};

static uint32_t clockMs() {
    using namespace std::chrono;
    return static_cast<uint32_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

int main(int argc, char** argv) {
    loopbackOnly();
    require(argc == 8);
    std::cout << std::unitbuf;
    std::ifstream input("input", std::ios::binary);
    uint32_t length;
    while (input.read(reinterpret_cast<char*>(&length), 4)) {
        require(length && length <= PsRtp::MaxAccessUnit && JcStill::frames.size() < 110);
        auto& frame = JcStill::frames.emplace_back(length);
        require(bool(input.read(reinterpret_cast<char*>(frame.data()), length)));
    }
    require(input.eof() && JcStill::frames.size() == 110);
    ChannelConfig cfg;
    cfg.video = true;
    cfg.heartbeat = 5;
    cfg.serverPort = Observer::server = std::stoi(argv[1]);
    cfg.sipPort = std::stoi(argv[2]);
    cfg.rtpPort = std::stoi(argv[3]);
    const bool java = cfg.serverPort == 15060;
    require(java || cfg.serverPort == 15061);
    cfg.firstMediaPort = 30000;
    cfg.lastMediaPort = java ? 30500 : 30100;
    auto field = [](auto& dest, const char* value) {
        require(std::strlen(value) < sizeof(dest));
        std::strcpy(dest, value);
    };
    field(cfg.peripheralId, "jc-camera");
    field(cfg.name, "JC7");
    field(cfg.algorithm, java ? "java" : "md5");
    field(cfg.device, argv[4]);
    field(cfg.channel, argv[5]);
    field(cfg.server, argv[6]);
    field(cfg.domain, argv[7]);
    field(cfg.realm, argv[7]);
    field(cfg.sipIp, "10.231.17.1");
    field(cfg.mediaIp, cfg.sipIp);
    char password[129]{};
    require(bool(std::cin.getline(password, sizeof(password))) && *password);
    using Endpoint = Gb::Endpoint<JcGbMedia, Observer>;
    JcGbMedia media(42);
    NetworkLease lease;
    // A long run must cover renewal of the unchanged one-hour SIP lease.
    // Keep the short fixture bounded unless the caller opts in explicitly.
    const char* hour = std::getenv("JC7_HOUR");
    const uint32_t limitMs = hour && Text(hour) == "1" ? 3900000U : 120000U;
    const auto start = clockMs();
    auto update = [&](uint32_t elapsed) {
        require(lease.publish(lease.ticket(), 0x0ae71102, 0xffffff00, elapsed));
    };
    update(0);
    auto peer = lease.read(cfg.sipIp, cfg.mediaIp, 0);
    Endpoint::Profile profile{};
    require(media.profile(cfg, peer, profile));
    std::optional<Endpoint> active;
    active.emplace(media, profile);
    Crypto crypto;
    require(active->start(start, peer.generation, cfg.lease, cfg.heartbeat, entropy()));
    bool registered = false;
    uint32_t lastFrame = start - 200;
    uint64_t session = 0;
    bool leaving = false;
    while (true) {
        pollfd pipe{STDIN_FILENO, POLLIN, 0};
        require(::poll(&pipe, 1, 4) >= 0);
        const auto now = clockMs();
        const uint32_t age = now - start;
        require(age < limitMs);
        media.tick(now);
        if (!active) {
            // Keep media, identity and both local ports. Only a fresh network
            // publication may start a new endpoint after a simulated outage.
            require(!JcStill::live && !lease.read(cfg.sipIp, cfg.mediaIp, age).authorized);
            if (!pipe.revents) continue;
            const auto command = std::cin.get();
            if (command == EOF || command == 'd') {
                std::cout << "dropped\n";
                break;
            }
            require(command == 'c' && !media.releasing());
            update(age);
            const auto oldGeneration = peer.generation;
            peer = lease.read(cfg.sipIp, cfg.mediaIp, age);
            require(peer.generation > oldGeneration && media.profile(cfg, peer, profile));
            active.emplace(media, profile);
            require(active->start(now, peer.generation, cfg.lease, cfg.heartbeat, entropy()));
            std::cout << "rebound\n";
            continue;
        }
        auto& endpoint = *active;
        update(age);
        if (pipe.revents) {
            const auto command = std::cin.get();
            if (command == EOF || command == 'd' || command == 'b') {
                lease.revoke();
                endpoint.poll(now, 0, false, password, entropy(), crypto);
                require(!endpoint.running() && !JcStill::live);
                if (command == 'b') {
                    require(session && registered && !leaving);
                    active.reset();
                    session = 0;
                    registered = false;
                    std::cout << "disconnected\n";
                    continue;
                }
                std::cout << "dropped\n";
                break;
            }
            if (command == 'p') Observer::loss = true;
            if (command == 'r') Observer::loss = false;
            if (command == 'u') {
                require(!leaving && endpoint.beginUnregister(now, true));
                require(!JcStill::live && !endpoint.running());
                leaving = true;
            }
        }
        const auto ticket = lease.read(cfg.sipIp, cfg.mediaIp, age);
        require(ticket.authorized && ticket.generation == peer.generation);
        if (leaving) {
            auto state = endpoint.pollUnregister(now, ticket.authorized, password, crypto);
            if (state == Endpoint::Logout::Pending) continue;
            std::cout << (state == Endpoint::Logout::Confirmed ? "logout\n" : "unconfirmed\n");
            break;
        }
        endpoint.poll(now, ticket.generation, ticket.authorized, password, entropy(), crypto);
        if (registered != endpoint.registered(now)) {
            registered = !registered;
            std::cout << (registered ? "registered\n" : "offline\n");
        }
        require(!media.failed() && !endpoint.authenticationFailed() && !endpoint.exhausted());
        if (session != endpoint.session()) {
            if (session) std::cout << "media_end " << age << '\n';
            session = endpoint.session();
            if (session) {
                std::cout << "ack\n";
                lastFrame = now - 200;
            }
        }
        if (session && now - lastFrame >= 200) {
            lastFrame = now;
            endpoint.pump(ticket.generation, ticket.authorized, uint64_t(age) * 90, clockMs);
            if (media.dropped()) std::cout << "lost " << media.dropped() << '\n';
        }
    }
    OPENSSL_cleanse(password, sizeof(password));
}
