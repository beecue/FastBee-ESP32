#include <unity.h>
#include <cstring>
#include "network/SerialProvisionParser.h"
#include "../../src/network/SerialProvisionParser.cpp"

static SerialProvisionPayload payload;

static void test_valid_wpa_frame() {
    const char* frame = "{\"fastbee\":\"serial-provision-v1\",\"op\":\"wifi.provision\","
        "\"requestId\":\"0123456789abcdef\",\"ssid\":\"Office\",\"password\":\"secret\"}";
    TEST_ASSERT_TRUE(parseSerialProvisionFrame(frame, std::strlen(frame), payload));
    TEST_ASSERT_EQUAL_STRING("0123456789abcdef", payload.requestId);
    TEST_ASSERT_EQUAL_STRING("Office", payload.ssid);
    TEST_ASSERT_EQUAL_STRING("secret", payload.password);
}

static void test_hello_frame() {
    const char* frame = "{\"fastbee\":\"serial-provision-v1\",\"op\":\"hello\","
        "\"requestId\":\"aaaaaaaaaaaaaaaa\"}";
    TEST_ASSERT_TRUE(parseSerialProvisionFrame(frame, std::strlen(frame), payload));
    TEST_ASSERT_TRUE(payload.hello);
    TEST_ASSERT_EQUAL_STRING("aaaaaaaaaaaaaaaa", payload.requestId);
}

static void test_open_network_and_log_lines_are_safe() {
    const char* frame = "{\"fastbee\":\"serial-provision-v1\",\"op\":\"wifi.provision\","
        "\"requestId\":\"0123456789abcdef\",\"ssid\":\"OpenNet\"}";
    TEST_ASSERT_TRUE(parseSerialProvisionFrame(frame, std::strlen(frame), payload));
    TEST_ASSERT_EQUAL_STRING("", payload.password);
}

static void test_invalid_envelope_and_secret_shapes_rejected() {
    const char* wrong = "{\"fastbee\":\"serial-provision-v1\",\"op\":\"other\",\"requestId\":\"0123456789abcdef\",\"ssid\":\"x\"}";
    TEST_ASSERT_FALSE(parseSerialProvisionFrame(wrong, std::strlen(wrong), payload));
    const char* noId = "{\"fastbee\":\"serial-provision-v1\",\"op\":\"wifi.provision\",\"ssid\":\"x\"}";
    TEST_ASSERT_FALSE(parseSerialProvisionFrame(noId, std::strlen(noId), payload));
    const char* shortId = "{\"fastbee\":\"serial-provision-v1\",\"op\":\"wifi.provision\",\"requestId\":\"abc\",\"ssid\":\"x\"}";
    TEST_ASSERT_FALSE(parseSerialProvisionFrame(shortId, std::strlen(shortId), payload));
    const char* longPassword = "{\"fastbee\":\"serial-provision-v1\",\"op\":\"wifi.provision\","
        "\"requestId\":\"0123456789abcdef\",\"ssid\":\"x\",\"password\":\""
        "0123456789012345678901234567890123456789012345678901234567890123456789\"}";
    TEST_ASSERT_FALSE(parseSerialProvisionFrame(longPassword, std::strlen(longPassword), payload));
    char oversized[520];
    std::memset(oversized, 'x', sizeof(oversized));
    TEST_ASSERT_FALSE(parseSerialProvisionFrame(oversized, sizeof(oversized), payload));
}

void test_serial_provisioning_group() {
    RUN_TEST(test_valid_wpa_frame);
    RUN_TEST(test_hello_frame);
    RUN_TEST(test_open_network_and_log_lines_are_safe);
    RUN_TEST(test_invalid_envelope_and_secret_shapes_rejected);
}
