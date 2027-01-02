#include "core/FeatureFlags.h"
#if FASTBEE_ENABLE_AI || FASTBEE_ENABLE_MCP_CONFIG || defined(UNIT_TEST)
#include "core/AiConfig.h"

#include <cstring>

#ifndef UNIT_TEST
#include "systems/ConfigStorage.h"
#endif

namespace {
constexpr const char* kDeviceConfigPath = "/config/device.json";
constexpr const char* kLegacyAiConfigPath = "/config/ai.json";

bool validHttpsUrl(const String& value, bool provider, String& error) {
    if (value.isEmpty() || value.length() > 256 || !value.startsWith("https://") ||
        value.indexOf('@') >= 0 || value.indexOf('?') >= 0 || value.indexOf('#') >= 0 ||
        value.indexOf(' ') >= 0 || value.indexOf('\r') >= 0 || value.indexOf('\n') >= 0) {
        error = "AI_INVALID_URL";
        return false;
    }
    const String rest = value.substring(8);
    const int slash = rest.indexOf('/');
    const String host = slash < 0 ? rest : rest.substring(0, slash);
    const String path = slash < 0 ? String() : rest.substring(slash);
    if (host.isEmpty() || host.startsWith(".") || host.endsWith(".") ||
        host.indexOf("..") >= 0 || host.indexOf('\\') >= 0) {
        error = "AI_INVALID_URL";
        return false;
    }
    if (provider && !path.isEmpty() && path != "/" && path != "/v1") {
        error = "AI_INVALID_PROVIDER_PATH";
        return false;
    }
    return true;
}
}

bool AiConfigStore::validateProvider(const AiConfig& config, String& error) {
    error = "";
    if (!validHttpsUrl(config.baseUrl, true, error)) return false;
    if (config.model.isEmpty() || config.model.length() > 64 || config.apiKey.length() > 256 ||
        config.model.indexOf('\r') >= 0 || config.model.indexOf('\n') >= 0) {
        error = "AI_INVALID_PROVIDER_CONFIG";
        return false;
    }
    for (size_t i = 0; i < config.apiKey.length(); ++i) {
        const uint8_t ch = static_cast<uint8_t>(config.apiKey[i]);
        if (ch < 0x20 || ch == 0x7f) {
            error = "AI_INVALID_PROVIDER_CONFIG";
            return false;
        }
    }
    return true;
}

bool validLoopbackHttpUrl(const String& value) {
    if (value.length() > 256 || !value.startsWith("http://") ||
        value.indexOf('@') >= 0 || value.indexOf('?') >= 0 || value.indexOf('#') >= 0 ||
        value.indexOf(' ') >= 0 || value.indexOf('\r') >= 0 || value.indexOf('\n') >= 0) {
        return false;
    }
    String rest = value.substring(7);
    while (rest.endsWith("/")) rest = rest.substring(0, rest.length() - 1);
    const int slash = rest.indexOf('/');
    const String authority = slash < 0 ? rest : rest.substring(0, slash);
    if (slash >= 0 && rest.substring(slash) != "/") return false;
    const int colon = authority.lastIndexOf(':');
    const String host = colon < 0 ? authority : authority.substring(0, colon);
    if (host != "127.0.0.1" && host != "localhost") return false;
    if (colon < 0) return true;
    const String port = authority.substring(colon + 1);
    if (port.isEmpty()) return false;
    for (size_t i = 0; i < port.length(); ++i) {
        if (!isdigit(static_cast<unsigned char>(port[i]))) return false;
    }
    const long number = port.toInt();
    return number >= 1 && number <= 65535;
}

bool AiConfigStore::validateMcpBaseUrl(const String& baseUrl, String& error) {
    error = "";
    if (baseUrl.isEmpty()) return true;
    return validHttpsUrl(baseUrl, false, error) || validLoopbackHttpUrl(baseUrl);
}

bool AiConfigStore::validateOnlineAssistantUrl(const String& baseUrl, String& error) {
    error = "";
    return validHttpsUrl(baseUrl, false, error);
}

void AiConfigStore::writePublicJson(const AiConfig& config, JsonObject output,
                                    bool enabled, bool active, const String& runtimeReason) {
    output["enabled"] = enabled;
    output["baseUrl"] = config.baseUrl;
    output["model"] = config.model;
    output["apiKeyConfigured"] = !config.apiKey.isEmpty();
    output["mcpBaseUrl"] = config.mcpBaseUrl;
    output["onlineAssistantUrl"] = config.onlineAssistantUrl;
    output["useCloudAssistant"] = config.useCloudAssistant;
    output["active"] = active;
    output["runtimeReason"] = runtimeReason;
}

bool AiConfigStore::readStoredJson(JsonVariantConst source, AiConfig& out) {
    AiConfig loaded;
    if (!source["baseUrl"].isNull()) loaded.baseUrl = String(source["baseUrl"].as<const char*>());
    if (!source["apiKey"].isNull()) loaded.apiKey = String(source["apiKey"].as<const char*>());
    if (!source["model"].isNull()) loaded.model = String(source["model"].as<const char*>());
    if (!source["mcpBaseUrl"].isNull()) loaded.mcpBaseUrl = String(source["mcpBaseUrl"].as<const char*>());
    if (!source["onlineAssistantUrl"].isNull()) {
        loaded.onlineAssistantUrl = String(source["onlineAssistantUrl"].as<const char*>());
    }
    if (!source["useCloudAssistant"].isNull()) {
        loaded.useCloudAssistant = source["useCloudAssistant"].as<bool>() == true;
    }
    String error;
    if (!validateProvider(loaded, error) || !validateMcpBaseUrl(loaded.mcpBaseUrl, error) ||
        !validateOnlineAssistantUrl(loaded.onlineAssistantUrl, error)) return false;
    out = loaded;
    return true;
}

void AiConfigStore::writeStoredJson(const AiConfig& config, JsonObject output) {
    output["version"] = 1;
    output["baseUrl"] = config.baseUrl;
    output["apiKey"] = config.apiKey;
    output["model"] = config.model;
    output["mcpBaseUrl"] = config.mcpBaseUrl;
    output["onlineAssistantUrl"] = config.onlineAssistantUrl;
    output["useCloudAssistant"] = config.useCloudAssistant;
}

bool AiConfigStore::readDeviceJson(const JsonDocument& source, AiConfig& out) {
    return readStoredJson(source["ai"].as<JsonVariantConst>(), out);
}

void AiConfigStore::writeDeviceJson(const AiConfig& config, JsonDocument& output) {
    writeStoredJson(config, output["ai"].to<JsonObject>());
}

#ifndef UNIT_TEST
namespace {
bool saveMergedAiConfig(const AiConfig& config, String& error) {
    std::lock_guard<std::recursive_mutex> transaction(ConfigStorage::transactionMutex());
    JsonDocument device;
    if (LittleFS.exists(kDeviceConfigPath) &&
        (!ConfigStorage::getInstance().loadJSONConfig(kDeviceConfigPath, device) ||
         !device.is<JsonObject>())) {
        error = "AI_CONFIG_SAVE_FAILED";
        return false;
    }
    AiConfigStore::writeDeviceJson(config, device);
    if (!ConfigStorage::getInstance().saveJSONConfig(kDeviceConfigPath, device)) {
        error = "AI_CONFIG_SAVE_FAILED";
        return false;
    }
    ConfigStorage::getInstance().deleteJSONConfigGenerations(kLegacyAiConfigPath);
    error = "";
    return true;
}

bool updateStoredAiConfig(const String* mcpBaseUrl, bool useCloudAssistant, bool changeMode, String& error) {
    std::lock_guard<std::recursive_mutex> transaction(ConfigStorage::transactionMutex());
    AiConfigStore store;
    AiConfig current;
    if (!store.load(current, error)) return false;
    if (mcpBaseUrl) current.mcpBaseUrl = *mcpBaseUrl;
    if (changeMode) current.useCloudAssistant = useCloudAssistant;
    if (!AiConfigStore::validateProvider(current, error) ||
        !AiConfigStore::validateMcpBaseUrl(current.mcpBaseUrl, error) ||
        !AiConfigStore::validateOnlineAssistantUrl(current.onlineAssistantUrl, error)) return false;
    return saveMergedAiConfig(current, error);
}
}
#endif

bool AiConfigStore::load(AiConfig& out, String& error) {
#ifdef UNIT_TEST
    (void)out;
    error = "AI_STORAGE_UNAVAILABLE";
    return false;
#else
    std::lock_guard<std::recursive_mutex> transaction(ConfigStorage::transactionMutex());
    JsonDocument device;
    if (ConfigStorage::getInstance().loadJSONConfig(kDeviceConfigPath, device) &&
        device["ai"].is<JsonObject>()) {
        if (!readDeviceJson(device, out)) {
            error = "AI_INVALID_URL";
            return false;
        }
        error = "";
        return true;
    }
    JsonDocument legacy;
    if (ConfigStorage::getInstance().loadJSONConfig(kLegacyAiConfigPath, legacy) &&
        !readStoredJson(legacy, out)) {
        error = "AI_INVALID_URL";
        return false;
    }
    error = "";
    return true;
#endif
}

bool AiConfigStore::saveProvider(const AiConfig& next, String& error) {
    if (!validateProvider(next, error)) return false;
    if (!validateMcpBaseUrl(next.mcpBaseUrl, error)) return false;
    if (!validateOnlineAssistantUrl(next.onlineAssistantUrl, error)) return false;
#ifdef UNIT_TEST
    error = "AI_STORAGE_UNAVAILABLE";
    return false;
#else
    return saveMergedAiConfig(next, error);
#endif
}

bool AiConfigStore::saveMcpBaseUrl(const String& baseUrl, String& error) {
    if (!validateMcpBaseUrl(baseUrl, error)) return false;
#ifdef UNIT_TEST
    error = "AI_STORAGE_UNAVAILABLE";
    return false;
#else
    return updateStoredAiConfig(&baseUrl, false, false, error);
#endif
}

bool AiConfigStore::saveAssistantMode(bool useCloudAssistant, String& error) {
#ifdef UNIT_TEST
    error = "AI_STORAGE_UNAVAILABLE";
    return false;
#else
    return updateStoredAiConfig(nullptr, useCloudAssistant, true, error);
#endif
}
#endif
