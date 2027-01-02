#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_AI || FASTBEE_ENABLE_MCP_CONFIG || defined(UNIT_TEST)
#include "core/AiPairingCode.h"

#ifdef UNIT_TEST
void esp_fill_random(void* buf, size_t len);
#else
#include <esp_random.h>
#endif

namespace {
constexpr char kPairingCodeAlphabet[] = "ABCDEFGHJKMNPQRSTUVWXYZ23456789";
constexpr size_t kPairingCodeLength = 10;
constexpr uint32_t kPairingCodeTtlMs = 5 * 60 * 1000;
}

AiPairingCodeSnapshot generateAiPairingCode(uint32_t now) {
    AiPairingCodeSnapshot snapshot;
    snapshot.code.reserve(kPairingCodeLength);
    uint8_t bytes[kPairingCodeLength];
    esp_fill_random(bytes, sizeof(bytes));
    for (size_t i = 0; i < kPairingCodeLength; ++i) {
        snapshot.code += kPairingCodeAlphabet[bytes[i] % (sizeof(kPairingCodeAlphabet) - 1)];
    }
    snapshot.expiresAt = now + kPairingCodeTtlMs;
    return snapshot;
}
#endif
