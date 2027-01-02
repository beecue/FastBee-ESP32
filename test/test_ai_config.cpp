#include <unity.h>
#include <Arduino.h>
#include <ArduinoJson.h>

#include "core/AiConfig.h"
#include "../src/core/AiConfig.cpp"

namespace {

void test_provider_url_and_model_validation() {
    AiConfig config;
    String error;
    config.baseUrl = "https://api.deepseek.com";
    config.model = "deepseek-chat";
    config.apiKey = "secret-key";
    TEST_ASSERT_TRUE(AiConfigStore::validateProvider(config, error));
    config.baseUrl = "https://api.deepseek.com/v1";
    TEST_ASSERT_TRUE(AiConfigStore::validateProvider(config, error));

    const char* invalid[] = {
        "http://api.deepseek.com", "https://user:pass@api.deepseek.com",
        "https://api.deepseek.com/v1/chat/completions?key=secret",
        "https://api.deepseek.com/v1#fragment", "https://api.deepseek.com/other"
    };
    for (const char* url : invalid) {
        config.baseUrl = url;
        TEST_ASSERT_FALSE(AiConfigStore::validateProvider(config, error));
        TEST_ASSERT_TRUE(error.indexOf("secret-key") < 0);
    }
    config.baseUrl = "https://api.deepseek.com";
    config.model = "";
    TEST_ASSERT_FALSE(AiConfigStore::validateProvider(config, error));
}

void test_mcp_is_optional_and_provider_key_is_never_serialized() {
    AiConfig config;
    String error;
    TEST_ASSERT_TRUE(AiConfigStore::validateMcpBaseUrl("", error));
    TEST_ASSERT_TRUE(AiConfigStore::validateMcpBaseUrl("https://mcp.example.test", error));
    TEST_ASSERT_TRUE(AiConfigStore::validateMcpBaseUrl("http://127.0.0.1:8090", error));
    TEST_ASSERT_TRUE(AiConfigStore::validateMcpBaseUrl("http://localhost:8090", error));
    TEST_ASSERT_TRUE(AiConfigStore::validateMcpBaseUrl("http://localhost:000080", error));
    TEST_ASSERT_TRUE(AiConfigStore::validateMcpBaseUrl("http://localhost:8090//", error));
    TEST_ASSERT_FALSE(AiConfigStore::validateMcpBaseUrl("http://mcp.example.test", error));
    TEST_ASSERT_FALSE(AiConfigStore::validateMcpBaseUrl("http://192.168.5.24:8090", error));
    TEST_ASSERT_FALSE(AiConfigStore::validateMcpBaseUrl("http://127.0.0.1.evil.test:8090", error));
    TEST_ASSERT_FALSE(AiConfigStore::validateMcpBaseUrl("https://u:p@mcp.example.test", error));
    config.apiKey = "never-return-this";
    JsonDocument doc;
    AiConfigStore::writePublicJson(config, doc.to<JsonObject>(), true, false, "user_disabled");
    String json;
    serializeJson(doc, json);
    TEST_ASSERT_TRUE(doc["apiKeyConfigured"].as<bool>());
    TEST_ASSERT_TRUE(doc["enabled"].as<bool>());
    TEST_ASSERT_FALSE(doc["active"].as<bool>());
    TEST_ASSERT_EQUAL_STRING("user_disabled", doc["runtimeReason"].as<const char*>());
    TEST_ASSERT_TRUE(json.indexOf("never-return-this") < 0);
    TEST_ASSERT_TRUE(json.indexOf("apiKey\"") < 0);
}

void test_provider_and_mcp_limits_are_bounded() {
    AiConfig config;
    String error;
    config.baseUrl = "https://api.deepseek.com";
    config.model = "deepseek-chat";
    config.apiKey = String(std::string(257, 'x'));
    TEST_ASSERT_FALSE(AiConfigStore::validateProvider(config, error));
    TEST_ASSERT_FALSE(AiConfigStore::validateMcpBaseUrl(String("https://") + String(std::string(300, 'a')), error));
}

void test_stored_json_defaults_and_explicit_local_mode_are_preserved() {
    AiConfig config;
    TEST_ASSERT_EQUAL_STRING("https://ca.fastbee.cn", config.mcpBaseUrl.c_str());

    JsonDocument missing;
    TEST_ASSERT_TRUE(AiConfigStore::readStoredJson(missing, config));
    TEST_ASSERT_EQUAL_STRING("https://ca.fastbee.cn", config.mcpBaseUrl.c_str());

    JsonDocument local;
    local["mcpBaseUrl"] = "";
    TEST_ASSERT_TRUE(AiConfigStore::readStoredJson(local, config));
    TEST_ASSERT_EQUAL_STRING("", config.mcpBaseUrl.c_str());
    JsonDocument localStored;
    AiConfigStore::writeStoredJson(config, localStored.to<JsonObject>());
    TEST_ASSERT_EQUAL_STRING("", localStored["mcpBaseUrl"].as<const char*>());

    JsonDocument custom;
    custom["mcpBaseUrl"] = "https://mcp.example.test";
    TEST_ASSERT_TRUE(AiConfigStore::readStoredJson(custom, config));
    TEST_ASSERT_EQUAL_STRING("https://mcp.example.test", config.mcpBaseUrl.c_str());
    JsonDocument customStored;
    AiConfigStore::writeStoredJson(config, customStored.to<JsonObject>());
    TEST_ASSERT_EQUAL_STRING("https://mcp.example.test", customStored["mcpBaseUrl"].as<const char*>());

    config.apiKey = "never-return-this";
    JsonDocument publicDoc;
    AiConfigStore::writePublicJson(config, publicDoc.to<JsonObject>(), true, true, "");
    String publicJson;
    serializeJson(publicDoc, publicJson);
    TEST_ASSERT_TRUE(publicJson.indexOf("never-return-this") < 0);
    TEST_ASSERT_TRUE(publicJson.indexOf("apiKey\"") < 0);
}

void test_device_json_round_trip_preserves_ai_and_device_fields() {
    JsonDocument device;
    device["deviceId"] = "device-preserved";
    device["ai"]["baseUrl"] = "https://ai.nested.example";
    device["ai"]["apiKey"] = "nested-secret";
    device["ai"]["model"] = "nested-model";
    device["ai"]["mcpBaseUrl"] = "https://mcp.nested.example";
    device["ai"]["onlineAssistantUrl"] = "https://www.fastbee.cn/doc/ai-assistant.html";
    device["ai"]["useCloudAssistant"] = true;

    AiConfig loaded;
    TEST_ASSERT_TRUE(AiConfigStore::readDeviceJson(device, loaded));
    TEST_ASSERT_EQUAL_STRING("https://ai.nested.example", loaded.baseUrl.c_str());
    TEST_ASSERT_EQUAL_STRING("nested-secret", loaded.apiKey.c_str());
    TEST_ASSERT_EQUAL_STRING("nested-model", loaded.model.c_str());
    TEST_ASSERT_TRUE(loaded.useCloudAssistant);

    JsonDocument saved;
    saved["deviceName"] = "device-name-preserved";
    saved["developerModeEnabled"] = true;
    AiConfigStore::writeDeviceJson(loaded, saved);
    TEST_ASSERT_EQUAL_STRING("device-name-preserved", saved["deviceName"].as<const char*>());
    TEST_ASSERT_TRUE(saved["developerModeEnabled"].as<bool>());
    TEST_ASSERT_EQUAL_STRING("nested-secret", saved["ai"]["apiKey"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("https://mcp.nested.example", saved["ai"]["mcpBaseUrl"].as<const char*>());
}

void test_online_entry_defaults_compatibility_and_mode_privacy() {
    AiConfig config;
    String error;
    TEST_ASSERT_EQUAL_STRING("https://www.fastbee.cn/doc/ai-assistant.html", config.onlineAssistantUrl.c_str());
    TEST_ASSERT_FALSE(config.useCloudAssistant);

    // 旧 ai.json 缺少新字段仍按新默认兼容读取，秘密与其他配置原样保留
    JsonDocument legacy;
    legacy["version"] = 1;
    legacy["baseUrl"] = "https://api.deepseek.com";
    legacy["apiKey"] = "legacy-secret";
    legacy["model"] = "deepseek-chat";
    legacy["mcpBaseUrl"] = "https://mcp.example.test";
    TEST_ASSERT_TRUE(AiConfigStore::readStoredJson(legacy, config));
    TEST_ASSERT_EQUAL_STRING("https://www.fastbee.cn/doc/ai-assistant.html", config.onlineAssistantUrl.c_str());
    TEST_ASSERT_FALSE(config.useCloudAssistant);
    TEST_ASSERT_EQUAL_STRING("legacy-secret", config.apiKey.c_str());
    TEST_ASSERT_EQUAL_STRING("https://mcp.example.test", config.mcpBaseUrl.c_str());

    // 显式云模式与自定义在线页可以保存并原样回写，模式保存不丢秘密
    JsonDocument cloud;
    cloud["baseUrl"] = "https://api.deepseek.com";
    cloud["apiKey"] = "legacy-secret";
    cloud["model"] = "deepseek-chat";
    cloud["mcpBaseUrl"] = "https://mcp.example.test";
    cloud["useCloudAssistant"] = true;
    cloud["onlineAssistantUrl"] = "https://ai.internal.example/assistant";
    TEST_ASSERT_TRUE(AiConfigStore::readStoredJson(cloud, config));
    TEST_ASSERT_TRUE(config.useCloudAssistant);
    JsonDocument stored;
    AiConfigStore::writeStoredJson(config, stored.to<JsonObject>());
    TEST_ASSERT_TRUE(stored["useCloudAssistant"].as<bool>());
    TEST_ASSERT_EQUAL_STRING("https://ai.internal.example/assistant", stored["onlineAssistantUrl"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("legacy-secret", stored["apiKey"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("https://mcp.example.test", stored["mcpBaseUrl"].as<const char*>());

    // 公开 JSON 暴露非秘密在线入口字段，绝不包含 apiKey
    JsonDocument publicDoc;
    AiConfigStore::writePublicJson(config, publicDoc.to<JsonObject>(), true, true, "");
    String publicJson;
    serializeJson(publicDoc, publicJson);
    TEST_ASSERT_TRUE(publicDoc["useCloudAssistant"].as<bool>());
    TEST_ASSERT_EQUAL_STRING("https://ai.internal.example/assistant", publicDoc["onlineAssistantUrl"].as<const char*>());
    TEST_ASSERT_TRUE(publicJson.indexOf("legacy-secret") < 0);
    TEST_ASSERT_TRUE(publicJson.indexOf("apiKey\"") < 0);

    // 在线入口地址按既有 HTTPS 安全校验，非法值整体失败关闭
    TEST_ASSERT_TRUE(AiConfigStore::validateOnlineAssistantUrl("https://www.fastbee.cn/doc/ai-assistant.html", error));
    TEST_ASSERT_FALSE(AiConfigStore::validateOnlineAssistantUrl("", error));
    TEST_ASSERT_FALSE(AiConfigStore::validateOnlineAssistantUrl("http://www.fastbee.cn/doc/ai-assistant.html", error));
    TEST_ASSERT_FALSE(AiConfigStore::validateOnlineAssistantUrl("https://user:pass@fastbee.cn/doc/ai-assistant.html", error));
    JsonDocument bad;
    bad["onlineAssistantUrl"] = "http://evil.example/assistant";
    TEST_ASSERT_FALSE(AiConfigStore::readStoredJson(bad, config));
}

} // namespace

void test_ai_config_group() {
    RUN_TEST(test_provider_url_and_model_validation);
    RUN_TEST(test_mcp_is_optional_and_provider_key_is_never_serialized);
    RUN_TEST(test_provider_and_mcp_limits_are_bounded);
    RUN_TEST(test_stored_json_defaults_and_explicit_local_mode_are_preserved);
    RUN_TEST(test_device_json_round_trip_preserves_ai_and_device_fields);
    RUN_TEST(test_online_entry_defaults_compatibility_and_mode_privacy);
}
