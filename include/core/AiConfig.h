#ifndef AI_CONFIG_H
#define AI_CONFIG_H

#include <Arduino.h>
#include <ArduinoJson.h>

struct AiConfig {
    String baseUrl = "https://api.deepseek.com";
    String apiKey;
    String model = "deepseek-chat";
    String mcpBaseUrl = "https://ca.fastbee.cn";
    String onlineAssistantUrl = "https://www.fastbee.cn/doc/ai-assistant.html";
    bool useCloudAssistant = false;
};

class AiConfigStore {
public:
    bool load(AiConfig& out, String& error);
    bool saveProvider(const AiConfig& next, String& error);
    bool saveMcpBaseUrl(const String& baseUrl, String& error);
    bool saveAssistantMode(bool useCloudAssistant, String& error);
    static bool readStoredJson(JsonVariantConst source, AiConfig& out);
    static void writeStoredJson(const AiConfig& config, JsonObject output);
    static bool readDeviceJson(const JsonDocument& source, AiConfig& out);
    static void writeDeviceJson(const AiConfig& config, JsonDocument& output);
    static bool validateProvider(const AiConfig& config, String& error);
    static bool validateMcpBaseUrl(const String& baseUrl, String& error);
    static bool validateOnlineAssistantUrl(const String& baseUrl, String& error);
    static void writePublicJson(const AiConfig& config, JsonObject output,
                                bool enabled, bool active, const String& runtimeReason);
};

#endif
