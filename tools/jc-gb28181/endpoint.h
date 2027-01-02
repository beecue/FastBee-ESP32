#pragma once

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#if defined(GB_ENDPOINT_BUILD)
#define GB_API __declspec(dllexport)
#else
#define GB_API __declspec(dllimport)
#endif
#else
#define GB_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

/*
 * One instance per loaded library. Use the default C calling convention
 * (ctypes.CDLL), on the creating thread, without concurrent or nested calls.
 * The caller authorizes the peer, interface and consent window BEFORE create.
 * On revocation, loss of the source grant, network change or error, stop
 * supplying frames and close the handle immediately. Never queue old frames.
 *
 * Input strings are NUL-terminated UTF-8. Addresses are numeric IPv4 unicast
 * accepted by the firmware profile (no loopback). IDs are 20 decimal digits.
 * Pin algorithm to "sha256", "md5" or "legacy". Only the explicit FastBee
 * Java UDP profile uses "java" (legacy MD5 plus its SIP message dialect).
 * All ports are in host order.
 * The inclusive media range constrains the remote SDP destination. Lease and
 * heartbeat are seconds. Password is 1..128 bytes, copied only until close.
 * Wipe the caller's password buffer after this function returns.
 *
 * Returns an opaque token or NULL. Success only means the UDP endpoint
 * started. A valid token must always be closed, even when polling returns 0.
 */
GB_API void* gb_create(const char* localIp, const char* sipIp, const char* mediaIp,
                       const char* server, const char* device, const char* channel,
                       const char* domain, const char* realm, const char* name, const char* algorithm,
                       uint32_t serverPort, uint32_t sipPort, uint32_t rtpPort,
                       uint32_t firstMediaPort, uint32_t lastMediaPort,
                       uint32_t lease, uint32_t heartbeat, const void* password, size_t passwordLength);

enum {
    GB_RUNNING = 1,
    GB_REGISTERED = 2,
    GB_CATALOG_SENT = 4,
    GB_STREAMING = 8
};

/* Call regularly, also when idle. One nonblocking SIP receive per poll.
 * Returns flags above, or 0 for an invalid handle/thread or stopped endpoint.
 * A sent catalog does not establish acceptance by the platform.
 * STREAMING means ACK and media socket ready, not that a frame was received. */
GB_API int gb_poll(void* handle);

/* After STREAMING, supply one fresh, authorized Annex B SPS/PPS + IDR access
 * unit (<=512 KiB) with strictly increasing 90 kHz PTS. Borrowed for this call.
 * Returns 1 for all packets accepted locally. 0 includes partial sends, invalid
 * frames, stale calls and inactive sessions. Never replay a failed frame. */
GB_API int gb_push(void* handle, const void* data, size_t size, uint64_t pts90k);

/* Stop media, attempt unregister, close sockets and wipe local credentials.
 * No wait for the registrar. Invalid tokens and wrong-thread calls are ignored. */
GB_API void gb_close(void* handle);

#ifdef __cplusplus
}
#endif
