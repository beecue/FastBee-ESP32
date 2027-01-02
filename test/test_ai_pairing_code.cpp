#include <unity.h>
#include <Arduino.h>
#include <cstring>

namespace {

// Native 确定性桩：模拟 esp_fill_random，可选择固定字节序列验证字符表映射
uint8_t g_fixedBytes[16];
size_t g_fixedLength = 0;
uint8_t g_patternSeed = 0;

} // namespace

void esp_fill_random(void* buf, size_t len) {
    uint8_t* out = static_cast<uint8_t*>(buf);
    if (g_fixedLength > 0) {
        for (size_t i = 0; i < len; ++i) out[i] = g_fixedBytes[i % g_fixedLength];
        return;
    }
    for (size_t i = 0; i < len; ++i) out[i] = static_cast<uint8_t>(g_patternSeed + i * 7 + 1);
    g_patternSeed += 11;
}

#include "core/AiPairingCode.h"
#include "../src/core/AiPairingCode.cpp"

namespace {

const char* kExpectedAlphabet = "ABCDEFGHJKMNPQRSTUVWXYZ23456789";

void useFixedBytes(const uint8_t* bytes, size_t length) {
    memcpy(g_fixedBytes, bytes, length);
    g_fixedLength = length;
}

void usePattern() {
    g_fixedLength = 0;
}

void test_length_charset_and_five_minute_expiry() {
    usePattern();
    g_patternSeed = 0;
    const uint32_t now = 123456789;
    AiPairingCodeSnapshot snapshot = generateAiPairingCode(now);
    TEST_ASSERT_EQUAL_UINT32(10, snapshot.code.length());
    TEST_ASSERT_EQUAL_UINT32(now + 5 * 60 * 1000, snapshot.expiresAt);
    for (size_t i = 0; i < snapshot.code.length(); ++i) {
        TEST_ASSERT_NOT_NULL(strchr(kExpectedAlphabet, snapshot.code[i]));
    }
}

void test_alphabet_excludes_confusing_characters() {
    // 字符表固定排除 0/1/I/L/O；生成结果只能来自该表
    TEST_ASSERT_EQUAL(31, strlen(kExpectedAlphabet));
    for (const char* forbidden = "01ILO"; *forbidden; ++forbidden) {
        TEST_ASSERT_NULL(strchr(kExpectedAlphabet, *forbidden));
    }
    const uint8_t extreme[10] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    useFixedBytes(extreme, sizeof(extreme));
    AiPairingCodeSnapshot snapshot = generateAiPairingCode(0);
    TEST_ASSERT_EQUAL_UINT32(10, snapshot.code.length());
    for (size_t i = 0; i < snapshot.code.length(); ++i) {
        TEST_ASSERT_NOT_NULL(strchr(kExpectedAlphabet, snapshot.code[i]));
    }
}

void test_byte_to_alphabet_mapping_is_direct_modulo() {
    const uint8_t bytes[10] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    useFixedBytes(bytes, sizeof(bytes));
    AiPairingCodeSnapshot snapshot = generateAiPairingCode(1000);
    TEST_ASSERT_EQUAL_STRING("ABCDEFGHJK", snapshot.code.c_str());
    TEST_ASSERT_EQUAL_UINT32(1000 + 5 * 60 * 1000, snapshot.expiresAt);
    // 255 % 31 = 7 → 'H'
    const uint8_t high[1] = {0xFF};
    useFixedBytes(high, 1);
    AiPairingCodeSnapshot highSnapshot = generateAiPairingCode(0);
    TEST_ASSERT_EQUAL_STRING("HHHHHHHHHH", highSnapshot.code.c_str());
}

void test_expiry_wraps_safely_at_millis_overflow() {
    usePattern();
    const uint32_t now = 0xFFFFF000;
    AiPairingCodeSnapshot snapshot = generateAiPairingCode(now);
    TEST_ASSERT_EQUAL_UINT32(now + 5 * 60 * 1000, snapshot.expiresAt);
}

void test_consecutive_codes_differ_with_fresh_entropy() {
    usePattern();
    g_patternSeed = 3;
    AiPairingCodeSnapshot first = generateAiPairingCode(0);
    AiPairingCodeSnapshot second = generateAiPairingCode(0);
    TEST_ASSERT_TRUE(first.code != second.code);
}

} // namespace

void test_ai_pairing_code_group() {
    RUN_TEST(test_length_charset_and_five_minute_expiry);
    RUN_TEST(test_alphabet_excludes_confusing_characters);
    RUN_TEST(test_byte_to_alphabet_mapping_is_direct_modulo);
    RUN_TEST(test_expiry_wraps_safely_at_millis_overflow);
    RUN_TEST(test_consecutive_codes_differ_with_fresh_entropy);
}
