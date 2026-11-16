#include <unity.h>
#include <Arduino.h>
#include <ArduinoJson.h>

#include "network/ManagedNetworkConfigValidation.h"

bool NetworkUtils::isValidSSID(const String& ssid) {
    return ssid.length() <= 32;
}

namespace FastBee {
bool validateNetworkResourceConfig(const WiFiConfig&, String& error) {
    error = "";
    return true;
}
}

namespace {

JsonDocument parse(const char* text) {
    JsonDocument document;
    deserializeJson(document, text);
    return document;
}

void test_network_candidate_parses_existing_fields_and_preserves_masked_secrets() {
    JsonDocument candidate = parse("{\"mode\":1,\"staSSID\":\"office\",\"staPassword\":\"********\","
        "\"apPassword\":\"********\",\"networks\":[{\"ssid\":\"backup\",\"password\":\"********\",\"priority\":1}],"
        "\"cellular\":{\"txPin\":39,\"rxPin\":40,\"pwrPin\":38,\"baudRate\":115200,\"apn\":\"CMNET\"}}");
    WiFiConfig config;
    String error;
    TEST_ASSERT_TRUE(FastBee::parseManagedNetworkConfig(candidate, config, error));
    TEST_ASSERT_EQUAL_STRING("office", config.staSSID.c_str());
    TEST_ASSERT_EQUAL_STRING("********", config.staPassword.c_str());
    TEST_ASSERT_EQUAL_STRING("********", config.networks[0].password.c_str());
    TEST_ASSERT_EQUAL_STRING("CMNET", config.cellular.apn.c_str());
}

void test_network_candidate_rejects_unknown_fields_and_too_many_networks() {
    JsonDocument unknown = parse("{\"callbackUrl\":\"https://invalid.example\"}");
    WiFiConfig config;
    String error;
    TEST_ASSERT_FALSE(FastBee::parseManagedNetworkConfig(unknown, config, error));
    TEST_ASSERT_EQUAL_STRING("NETWORK_FIELD_UNSUPPORTED", error.c_str());

    JsonDocument tooMany = parse("{\"networks\":["
        "{\"ssid\":\"a\"},{\"ssid\":\"b\"},{\"ssid\":\"c\"},{\"ssid\":\"d\"}]}");
    TEST_ASSERT_FALSE(FastBee::parseManagedNetworkConfig(tooMany, config, error));
    TEST_ASSERT_EQUAL_STRING("NETWORK_COUNT_INVALID", error.c_str());
}

void test_network_candidate_rejects_invalid_resource_pins() {
    JsonDocument invalid = parse("{\"ethernet\":{\"spiMosi\":11,\"spiMiso\":13,\"spiSck\":12,"
        "\"csPin\":47,\"rstPin\":48,\"intPin\":-2}}");
    WiFiConfig config;
    String error;
    TEST_ASSERT_FALSE(FastBee::parseManagedNetworkConfig(invalid, config, error));
}

} // namespace

void test_mcp_network_ai_group() {
    RUN_TEST(test_network_candidate_parses_existing_fields_and_preserves_masked_secrets);
    RUN_TEST(test_network_candidate_rejects_unknown_fields_and_too_many_networks);
    RUN_TEST(test_network_candidate_rejects_invalid_resource_pins);
}
