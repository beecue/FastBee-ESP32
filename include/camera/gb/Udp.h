#pragma once

#include <cstdint>
#include <string_view>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <fcntl.h>
#include <unistd.h>
#ifdef ESP_PLATFORM
#include <lwip/sockets.h>
#else
#include <arpa/inet.h>
#include <sys/socket.h>
#endif
#endif

namespace FastBee::Camera::Gb {

// The network owner supplies numeric addresses from the validated profile.
// Separate connected sockets for SIP and RTP. No DNS or blocking retry loop.
class Udp {
#ifdef _WIN32
    using Handle = SOCKET;
    static constexpr Handle Invalid = INVALID_SOCKET;
#else
    using Handle = int;
    static constexpr Handle Invalid = -1;
#endif
    Handle socket_ = Invalid;
public:
    Udp() = default;
    Udp(const Udp&) = delete;
    Udp& operator=(const Udp&) = delete;
    ~Udp() { stop(); }

    void stop() {
        if (socket_ == Invalid) return;
#ifdef _WIN32
        closesocket(socket_);
#else
        ::close(socket_);
#endif
        socket_ = Invalid;
    }

#if FASTBEE_HIWONDER_CAMERA_TRIAL && defined(ESP_PLATFORM)
    void markVideo() {
        if (socket_ == Invalid) return;
        const int tos = 136;  // AF41, best effort when the interface ignores DSCP.
        (void)setsockopt(socket_, IPPROTO_IP, IP_TOS, reinterpret_cast<const char*>(&tos), sizeof(tos));
    }
#endif

    bool open(const char* local, uint16_t port, const char* peer, uint16_t destination) {
        if (socket_ != Invalid || !local || !peer || !port || !destination) return false;
        sockaddr_in src{}, dst{};
        src.sin_family = dst.sin_family = AF_INET;
        src.sin_port = htons(port);
        dst.sin_port = htons(destination);
        if (inet_pton(AF_INET, local, &src.sin_addr) != 1 ||
            inet_pton(AF_INET, peer, &dst.sin_addr) != 1 ||
            !src.sin_addr.s_addr || !dst.sin_addr.s_addr) return false;
        socket_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (socket_ == Invalid) return false;
#ifdef _WIN32
        u_long enabled = 1;
        const bool nonblocking = ioctlsocket(socket_, FIONBIO, &enabled) == 0;
#else
        const bool nonblocking = fcntl(socket_, F_SETFL, O_NONBLOCK) == 0;
#endif
        if (!nonblocking || ::bind(socket_, reinterpret_cast<sockaddr*>(&src), sizeof(src)) ||
            ::connect(socket_, reinterpret_cast<sockaddr*>(&dst), sizeof(dst))) {
            stop();
            return false;
        }
        return true;
    }

    bool write(const void* data, size_t bytes) {
        if (!data || !bytes || bytes > 3072 || socket_ == Invalid) return false;
        return ::send(socket_, static_cast<const char*>(data), static_cast<int>(bytes), 0)
               == static_cast<int>(bytes);
    }

    // Reserve a sentinel byte to detect truncation on stacks without MSG_TRUNC.
    template<size_t N>
    std::string_view read(char (&bytes)[N]) {
        static_assert(N > 1 && N <= 3073);
        if (socket_ == Invalid) return {};
        const int n = ::recv(socket_, bytes, static_cast<int>(N), 0);
        bool truncated = n >= static_cast<int>(N);
#ifdef _WIN32
        // Winsock may fill the buffer and report SOCKET_ERROR instead of N.
        truncated = truncated || (n == SOCKET_ERROR && WSAGetLastError() == WSAEMSGSIZE);
#endif
        if (truncated) {
            volatile char* ptr = bytes;
            for (size_t i = 0; i < N; ++i) ptr[i] = 0;
            return {};
        }
        if (n <= 0) return {};
        return {bytes, static_cast<size_t>(n)};
    }
};

}  // namespace FastBee::Camera::Gb
