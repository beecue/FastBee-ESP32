#include "camera/gb/Udp.h"
#include "camera/gb/Endpoint.h"
#include "camera_fixture.h"
#ifdef ESP_PLATFORM
#include "camera/gb/EspDigestCrypto.h"
#elif defined(_WIN32)
#include <windows.h>
#include <bcrypt.h>
#else
#include <openssl/evp.h>
#include <openssl/rand.h>
#endif
#include <cassert>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>

using namespace FastBee::Camera::Gb;
using Text = Sip::Text;
using Mode = Digest::Mode;

#ifdef ESP_PLATFORM
using Crypto = EspDigestCrypto;
#else
struct Crypto {
    bool random(unsigned char* dest, size_t n) const {
#ifdef _WIN32
        return BCryptGenRandom(nullptr, dest, n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
#else
        return RAND_bytes(dest, n) == 1;
#endif
    }
    bool hash(bool sha, Text data, unsigned char (&dest)[32]) const {
#ifdef _WIN32
        BCRYPT_ALG_HANDLE provider = nullptr;
        if (BCryptOpenAlgorithmProvider(&provider, sha ? BCRYPT_SHA256_ALGORITHM : BCRYPT_MD5_ALGORITHM,
                                        nullptr, 0) != 0) return false;
        BCRYPT_HASH_HANDLE handle = nullptr;
        const bool ok = BCryptCreateHash(provider, &handle, nullptr, 0, nullptr, 0, 0) == 0 &&
            BCryptHashData(handle, reinterpret_cast<PUCHAR>(const_cast<char*>(data.data())), data.size(), 0) == 0 &&
            BCryptFinishHash(handle, dest, sha ? 32 : 16, 0) == 0;
        if (handle) BCryptDestroyHash(handle);
        BCryptCloseAlgorithmProvider(provider, 0);
        return ok;
#else
        unsigned int size = 0;
        return EVP_Digest(data.data(), data.size(), dest, &size, sha ? EVP_sha256() : EVP_md5(),
                          nullptr) == 1 && size == (sha ? 32U : 16U);
#endif
    }
};
#endif

static constexpr Text device = "01234567890123456788";
static constexpr Text realm = "1234567890";
static constexpr Text server = "12345678901234567890";

static void checks(Text secret) {
    Digest digest;
    Digest::Output out;
    Crypto crypto;
    const Text uri = "sip:12345678901234567890@1234567890";
    auto check = [&](Text challenge, Mode mode = Mode::Sha256) {
        const bool result = digest.authorize({realm, mode}, challenge, "REGISTER", uri,
                                             device, secret, crypto, out);
        assert(result == !out.view().empty());
        return result;
    };
    const std::string prefix = "Digest realm=\"1234567890\", nonce=\"n1\"";
    const std::string good = prefix + ", algorithm=SHA-256, qop=\"auth-int,auth\"";
    assert(check(good) && out.view().find("nc=00000001") != Text::npos);
    assert(check(good) && out.view().find("nc=00000002") != Text::npos);
    assert(!check(good + ", Nonce=\"another\""));
    assert(!check(good + ", Realm=\"1234567890\""));
    assert(!check(good + ", algorithm=MD5"));
    assert(!check(good + ", unknown=1"));
    assert(!check(good + ","));
    assert(!check(good + "\r\nX-Test: ignored"));
    assert(!check(good + ", opaque=\"" + std::string(129, 'x') + "\""));
    assert(!check(std::string(good).replace(good.find("123"), 3, "000")));
    assert(!check(prefix + ", algorithm=SHA-256, qop=\"auth-int\""));
    assert(!check(prefix + ", algorithm=MD5, qop=auth"));
    assert(!check(prefix, Mode::Md5Auth) && !check(prefix));
    assert(!check(prefix + ", qop=auth", Mode::LegacyMd5));
    assert(!check(good, Mode::Md5Auth));
    assert(!check(prefix + ", qop=\"auth\", algorithm=SHA-256, opaque=\"bad"));
    assert(!digest.authorize({realm}, good, "REGISTER", uri, device, {}, crypto, out));
    struct Broken : Crypto {
        bool random(unsigned char*, size_t) const { return false; }
    } broken;
    assert(!digest.authorize({realm}, good, "REGISTER", uri, device, secret, broken, out));
    struct Failed : Crypto {
        bool hash(bool, Text, unsigned char (&)[32]) const { return false; }
    } failed;
    assert(!digest.authorize({realm}, good, "REGISTER", uri, device, secret, failed, out));
    assert(out.view().empty());
    assert(check("Digest realm=\"1234567890\",nonce=\"n2\"", Mode::LegacyMd5));
    assert(!check("Digest realm=\"1234567890\",nonce=\"n2\"", Mode::LegacyMd5));
}

// Keep production address validation intact. Only the test socket maps
// documentation addresses to two separate, connected loopback sockets.
struct LocalSocket : Udp {
    static inline unsigned reads = 0;
    bool open(const char* local, uint16_t port, const char* peer, uint16_t destination) {
        assert(Text(local) == "192.0.2.10");
        assert(Text(peer) == "192.0.2.1" || Text(peer) == "192.0.2.5");
        return Udp::open("127.0.0.1", port, "127.0.0.1", destination);
    }
    template<size_t N>
    Text read(char (&buffer)[N]) {
        const auto packet = Udp::read(buffer);
        if (!packet.empty()) ++reads;
        return packet;
    }
};

struct EncodedDriver : CameraFixture::Driver {
    std::string frame;
    FastBee::Camera::FrameResult next(bool live, bool armed, uint64_t pts, FastBee::Camera::AccessUnit& unit) {
        if (frame.empty()) return Driver::next(live, armed, pts, unit);
        assert(live);
        unit = {reinterpret_cast<const uint8_t*>(frame.data()), frame.size()};
        return FastBee::Camera::FrameResult::Ready;
    }
};

using Service = FastBee::Camera::CameraService<EncodedDriver, CameraFixture::Features>;
using Client = Endpoint<Service, LocalSocket>;

static void exchange(uint16_t local, uint16_t peer, uint16_t mediaLocal, uint16_t mediaPeer,
                     Mode mode, Text secret, const char* sample) {
    static EncodedDriver driver;
    if (sample) {
        auto* file = std::fopen(sample, "rb");
        assert(file);
        driver.frame.resize(65536);
        const auto size = std::fread(driver.frame.data(), 1, driver.frame.size(), file);
        assert(size && size < driver.frame.size() && std::feof(file));
        assert(std::fclose(file) == 0);
        driver.frame.resize(size);
    }
    static CameraFixture::Features features;
    auto& service = Service::instance(driver, features);
    assert(service.observe() && service.bind(42));
    const PlayProfile play{"01234567890123456789", server, "192.0.2.10", "192.0.2.5",
                           local, mediaLocal, mediaPeer, mediaPeer, 42};
    static Client endpoint(service, {play, device, realm, "front", "192.0.2.1", peer, {realm, mode}});
    Crypto crypto;
    uint32_t now = 0;
    const uint64_t network = 17;
    auto poll = [&] { endpoint.poll(now, network, true, secret, 55, crypto); };
    auto receive = [&] {
        const auto before = LocalSocket::reads;
        for (int i = 0; i < 2500 && LocalSocket::reads == before; ++i) {
            poll();
            if (before == LocalSocket::reads) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(LocalSocket::reads == before + 1);
    };
    bool allowed = false;
    endpoint.watchPeer(&allowed, [](const void* context) { return *static_cast<const bool*>(context); });
    assert(!endpoint.start(now, network, 3600, 60, 98765) && !endpoint.running());
    allowed = true;
    assert(endpoint.start(now, network, 3600, 60, 98765));
    // poll() can consume a loopback reply in the same call that sends the
    // request. Snapshot the read count before the first poll at each tick.
    receive();  // send REGISTER and receive the challenge
    assert(!endpoint.registered(now));
    now += 500;
    receive();  // identical retransmission and confirmation
    assert(endpoint.registered(now));
    receive();  // Catalog
    assert(endpoint.catalogSent());
    receive();  // confirmation of outbound MESSAGE
    now += 60000;
    receive();  // send Keepalive and receive its confirmation
    receive();  // INVITE
    poll();
    assert(!endpoint.streaming() && driver.trace.empty());
    receive();  // ACK
    assert(endpoint.streaming() && driver.trace == "CE");
    auto clock = [&] { return now; };
    assert(endpoint.pump(network, true, 90000, clock));
    receive();  // BYE
    assert(!endpoint.streaming() && driver.trace == "CEec");
    assert(!endpoint.pump(network, true, 180000, clock));
    endpoint.stop(now, true);
    assert(!endpoint.running() && !endpoint.registered(now) && !endpoint.catalogSent());
    assert(endpoint.start(++now, network + 1, 3600, 60, 98766));
    endpoint.poll(now, network + 2, true, secret, 56, crypto);
    assert(!endpoint.running() && !endpoint.registered(now) && !endpoint.streaming());
    assert(endpoint.start(++now, network + 2, 3600, 60, 98767));
    allowed = false;
    endpoint.poll(now, network + 2, true, secret, 57, crypto);
    assert(!endpoint.running());
    allowed = true;
    assert(endpoint.start(++now, network + 3, 3600, 60, 98768));
    features.on = false;
    endpoint.poll(now, network + 3, true, secret, 58, crypto);
    assert(!endpoint.running() && !endpoint.registered(now));
    endpoint.watchPeer(nullptr, nullptr);
}

int main(int argc, char** argv) {
    std::string secret;
    assert(std::getline(std::cin, secret) && secret.size() == 48);
    checks(secret);
    if (argc == 1) return 0;
    assert(argc == 6 || argc == 7);
#ifdef _WIN32
    WSADATA data;
    assert(WSAStartup(MAKEWORD(2, 2), &data) == 0);
#endif
    const Mode mode = Text(argv[3]) == "sha" ? Mode::Sha256 :
                      Text(argv[3]) == "md5" ? Mode::Md5Auth : Mode::LegacyMd5;
    exchange(std::atoi(argv[1]), std::atoi(argv[2]), std::atoi(argv[4]), std::atoi(argv[5]),
             mode, secret, argc == 7 ? argv[6] : nullptr);
#ifdef _WIN32
    WSACleanup();
#endif
}
