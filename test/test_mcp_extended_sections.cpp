#include <unity.h>
#include <Arduino.h>
#include <ArduinoJson.h>

#include "core/ManagedExtendedSectionValidation.h"

namespace {

JsonDocument parse(const char* text) {
    JsonDocument document;
    deserializeJson(document, text);
    return document;
}

void test_ir_and_rf_key_patches_are_strictly_validated() {
    JsonDocument normalized;
    String error;
    JsonDocument ir = parse("{\"keys\":[{\"name\":\"power\",\"code\":\"0x3039\",\"protocol\":\"NEC\"}]}");
    TEST_ASSERT_TRUE(FastBee::validateExtendedKeyPatch(ir, true, normalized, error));
    TEST_ASSERT_EQUAL_STRING("0x00003039", normalized["keys"][0]["code"]);

    JsonDocument duplicate = parse("{\"keys\":[{\"name\":\"power\",\"code\":\"0x1\"},"
                                   "{\"name\":\"power\",\"code\":\"0x2\"}]}");
    TEST_ASSERT_FALSE(FastBee::validateExtendedKeyPatch(duplicate, true, normalized, error));
    TEST_ASSERT_EQUAL_STRING("DUPLICATE_KEY", error.c_str());

    JsonDocument wrongType = parse("{\"keys\":[{\"name\":\"power\",\"code\":12345}]}");
    TEST_ASSERT_FALSE(FastBee::validateExtendedKeyPatch(wrongType, true, normalized, error));

    JsonDocument rf = parse("{\"keys\":[{\"name\":\"power\",\"code\":\"0x3039\",\"bits\":24,\"pulse\":350}]}");
    TEST_ASSERT_TRUE(FastBee::validateExtendedKeyPatch(rf, false, normalized, error));
    TEST_ASSERT_EQUAL(24, normalized["keys"][0]["bits"].as<int>());
    rf["keys"][0]["pulse"] = 1;
    TEST_ASSERT_FALSE(FastBee::validateExtendedKeyPatch(rf, false, normalized, error));
}

void test_ir_keys_projection_uses_persisted_config_without_runtime_driver() {
    JsonDocument projected;
    String error;
    JsonDocument missing = parse("{\"rules\":[]}");
    TEST_ASSERT_TRUE(FastBee::projectIrKeysConfig(missing, projected, error));
    TEST_ASSERT_EQUAL(0, projected["keys"].size());

    JsonDocument source = parse("{\"irKeys\":[{\"name\":\"power\",\"code\":\"0x3039\",\"protocol\":\"NEC\"}],\"rules\":[]}");
    TEST_ASSERT_TRUE(FastBee::projectIrKeysConfig(source, projected, error));
    TEST_ASSERT_EQUAL(1, projected["keys"].size());
    TEST_ASSERT_EQUAL_STRING("power", projected["keys"][0]["name"]);

    JsonDocument wrongType = parse("{\"irKeys\":{},\"rules\":[]}");
    TEST_ASSERT_FALSE(FastBee::projectIrKeysConfig(wrongType, projected, error));
    TEST_ASSERT_EQUAL_STRING("IR_KEYS_SOURCE_INVALID", error.c_str());
}

void test_rf_keys_projection_uses_persisted_config_without_runtime_driver() {
    JsonDocument projected;
    String error;
    TEST_ASSERT_TRUE(FastBee::projectRfKeysConfig(JsonVariantConst(), projected, error));
    TEST_ASSERT_EQUAL(0, projected["keys"].size());

    JsonDocument source = parse("[{\"name\":\"power\",\"code\":\"0x3039\",\"bits\":24,\"pulse\":350}]");
    TEST_ASSERT_TRUE(FastBee::projectRfKeysConfig(source, projected, error));
    TEST_ASSERT_EQUAL(1, projected["keys"].size());
    TEST_ASSERT_EQUAL_STRING("power", projected["keys"][0]["name"]);

    JsonDocument wrongType = parse("{}");
    TEST_ASSERT_FALSE(FastBee::projectRfKeysConfig(wrongType, projected, error));
    TEST_ASSERT_EQUAL_STRING("RF_KEYS_SOURCE_INVALID", error.c_str());
}

void test_sd_recorder_projection_and_update_preserve_unrelated_rules() {
    JsonDocument source = parse("{\"irKeys\":[],\"rules\":["
        "{\"id\":\"sd-1\",\"enabled\":true,\"actions\":[{\"actionType\":40,"
        "\"actionValue\":\"{\\\"sourceRef\\\":\\\"temperature\\\",\\\"sampleSec\\\":5,\\\"maxAgeSec\\\":30,"
        "\\\"flushSec\\\":10,\\\"fileKiB\\\":16,\\\"fileCount\\\":4}\"}]},"
        "{\"id\":\"ordinary\",\"enabled\":false,\"actions\":[{\"actionType\":1,\"actionValue\":\"keep\"}]}]}");
    JsonDocument projected;
    String error;
    TEST_ASSERT_TRUE(FastBee::projectSdRecorderConfig(source, projected, error));
    TEST_ASSERT_EQUAL(1, projected["rules"].size());
    TEST_ASSERT_EQUAL_STRING("sd-1", projected["rules"][0]["ruleId"]);
    TEST_ASSERT_EQUAL_STRING("temperature", projected["rules"][0]["sourceRef"]);
    TEST_ASSERT_EQUAL(16, projected["rules"][0]["fileKiB"].as<int>());

    JsonDocument patch = parse("{\"rules\":[{\"ruleId\":\"sd-1\",\"sourceRef\":\"humidity\","
        "\"sampleSec\":10,\"maxAgeSec\":60,\"flushSec\":5,\"fileKiB\":8,\"fileCount\":2}]}");
    JsonDocument updated;
    TEST_ASSERT_TRUE(FastBee::applySdRecorderConfig(source, patch, updated, error));
    TEST_ASSERT_EQUAL_STRING("ordinary", updated["rules"][1]["id"]);
    TEST_ASSERT_EQUAL_STRING("keep", updated["rules"][1]["actions"][0]["actionValue"]);
    JsonDocument action = parse(updated["rules"][0]["actions"][0]["actionValue"]);
    TEST_ASSERT_EQUAL_STRING("humidity", action["sourceRef"]);
    TEST_ASSERT_EQUAL(10, action["sampleSec"].as<int>());
    TEST_ASSERT_EQUAL(2, action["fileCount"].as<int>());
}

void test_sd_recorder_rejects_invalid_or_unrelated_changes_without_mutating_source() {
    JsonDocument source = parse("{\"rules\":[{\"id\":\"ordinary\",\"actions\":[{\"actionType\":1}]}]}");
    JsonDocument patch = parse("{\"rules\":[{\"ruleId\":\"ordinary\",\"sourceRef\":\"temperature\","
        "\"sampleSec\":5,\"maxAgeSec\":30,\"flushSec\":10,\"fileKiB\":16,\"fileCount\":4}]}");
    JsonDocument updated;
    String error;
    TEST_ASSERT_FALSE_MESSAGE(FastBee::applySdRecorderConfig(source, patch, updated, error), error.c_str());
    TEST_ASSERT_EQUAL_STRING("SD_RECORD_RULE_UNSUPPORTED", error.c_str());
    TEST_ASSERT_TRUE(updated.isNull());

    JsonDocument projected;
    TEST_ASSERT_TRUE(FastBee::projectSdRecorderConfig(source, projected, error));
    TEST_ASSERT_EQUAL(0, projected["rules"].size());
}

void test_projection_filters_validate_json_without_unrelated_fields() {
    static const char json[] = "{\"irKeys\":[{\"name\":\"power\"}],\"rules\":["
        "{\"id\":\"sd-1\",\"enabled\":true,\"trigger\":{\"type\":1},"
        "\"actions\":[{\"actionType\":40,\"actionValue\":\"{}\",\"targetPeriphId\":\"sd\"}]},"
        "{\"id\":\"ordinary\",\"enabled\":false,\"actions\":[{\"actionType\":1,\"actionValue\":\"keep\"}]}]}";
    JsonDocument filter;
    JsonObject rule = filter["rules"].add<JsonObject>();
    rule["id"] = true;
    rule["enabled"] = true;
    JsonObject action = rule["actions"].add<JsonObject>();
    action["actionType"] = true;
    action["actionValue"] = true;
    JsonDocument source;
    TEST_ASSERT_FALSE(deserializeJson(source, json, DeserializationOption::Filter(filter)));
    TEST_ASSERT_TRUE(source["rules"][0]["trigger"].isNull());
    TEST_ASSERT_TRUE(source["rules"][0]["actions"][0]["targetPeriphId"].isNull());
    TEST_ASSERT_TRUE(source["irKeys"].isNull());
    TEST_ASSERT_EQUAL_STRING("keep", source["rules"][1]["actions"][0]["actionValue"]);

    JsonDocument emptyFilter;
    emptyFilter.to<JsonObject>();
    JsonDocument projected;
    TEST_ASSERT_FALSE(deserializeJson(projected, json, DeserializationOption::Filter(emptyFilter)));
    TEST_ASSERT_TRUE(projected.is<JsonObject>());
    TEST_ASSERT_EQUAL(0, projected.size());
}

void test_secret_references_are_not_persistent_readback_fields() {
    JsonDocument expected = parse("{\"model\":\"deepseek-chat\",\"secretRef\":\"ai.apiKey\","
        "\"nested\":{\"secretRef\":\"network.staPassword\",\"enabled\":true}}");
    FastBee::stripManagedSecretReferences(expected.as<JsonVariant>());
    TEST_ASSERT_FALSE(expected.containsKey("secretRef"));
    TEST_ASSERT_FALSE(expected["nested"].containsKey("secretRef"));
    TEST_ASSERT_EQUAL_STRING("deepseek-chat", expected["model"]);
    TEST_ASSERT_TRUE(expected["nested"]["enabled"]);
}

void test_secret_values_and_configured_flags_are_not_readback_fields() {
    JsonDocument expected = parse("{\"connectTimeout\":21000,\"staPassword\":\"********\","
        "\"staPasswordConfigured\":true,\"secretConfigured\":true,"
        "\"nested\":{\"apiKey\":\"********\",\"apiKeyConfigured\":true,\"enabled\":true}}");
    static const char* const secrets[] = {"staPassword", "apiKey"};
    FastBee::stripManagedSecretReadbackFields(expected.as<JsonVariant>(), secrets, 2);
    TEST_ASSERT_TRUE(expected["staPassword"].isNull());
    TEST_ASSERT_TRUE(expected["staPasswordConfigured"].isNull());
    TEST_ASSERT_TRUE(expected["secretConfigured"].isNull());
    TEST_ASSERT_TRUE(expected["nested"]["apiKey"].isNull());
    TEST_ASSERT_TRUE(expected["nested"]["apiKeyConfigured"].isNull());
    TEST_ASSERT_EQUAL(21000, expected["connectTimeout"].as<int>());
    TEST_ASSERT_TRUE(expected["nested"]["enabled"]);
}

} // namespace

void test_mcp_extended_sections_group() {
    RUN_TEST(test_secret_references_are_not_persistent_readback_fields);
    RUN_TEST(test_secret_values_and_configured_flags_are_not_readback_fields);
    RUN_TEST(test_ir_and_rf_key_patches_are_strictly_validated);
    RUN_TEST(test_ir_keys_projection_uses_persisted_config_without_runtime_driver);
    RUN_TEST(test_rf_keys_projection_uses_persisted_config_without_runtime_driver);
    RUN_TEST(test_sd_recorder_projection_and_update_preserve_unrelated_rules);
    RUN_TEST(test_sd_recorder_rejects_invalid_or_unrelated_changes_without_mutating_source);
    RUN_TEST(test_projection_filters_validate_json_without_unrelated_fields);
}
