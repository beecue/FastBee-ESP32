#include <Arduino.h>
#include <ArduinoJson.h>
#include <cassert>
#include <map>
#include <mutex>
#include <string>

#define CONFIGSTORAGE_H

struct FakeLittleFS {
    std::map<std::string, std::string> files;
    bool exists(const String& path) const { return files.count(path.c_str()) != 0; }
} LittleFS;

struct ConfigStorage {
    bool failSave = false;
    bool failDelete = false;
    int deletes = 0;
    static ConfigStorage& getInstance() { static ConfigStorage storage; return storage; }
    static std::recursive_mutex& transactionMutex() { static std::recursive_mutex mutex; return mutex; }
    bool loadJSONConfig(const String& path, JsonDocument& output) {
        const auto found = LittleFS.files.find(path.c_str());
        if (found == LittleFS.files.end()) return false;
        return !deserializeJson(output, found->second);
    }
    bool saveJSONConfig(const String& path, const JsonDocument& source) {
        if (failSave) return false;
        std::string serialized;
        serializeJson(source, serialized);
        LittleFS.files[path.c_str()] = serialized;
        return true;
    }
    bool deleteJSONConfigGenerations(const String& path) {
        ++deletes;
        if (failDelete) return false;
        for (const String& suffix : {String(""), String(".bak"), String(".tmp"), String(".factory.tmp")}) {
            LittleFS.files.erase((path + suffix).c_str());
        }
        return true;
    }
};

#include "../../../src/core/AiConfig.cpp"

namespace {

void put(const char* path, const char* json) { LittleFS.files[path] = json; }
JsonDocument read(const char* path) {
    JsonDocument document;
    assert(!deserializeJson(document, LittleFS.files[path]));
    return document;
}
void reset() {
    LittleFS.files.clear();
    ConfigStorage::getInstance() = {};
}

void merged_device_wins_over_legacy() {
    reset();
    put("/config/device.json", R"({"deviceId":"merged-device","ai":{"baseUrl":"https://nested.example","model":"nested-model","apiKey":"nested-key"}})");
    put("/config/ai.json", R"({"baseUrl":"https://legacy.example","model":"legacy-model","apiKey":"legacy-key"})");
    AiConfigStore store;
    AiConfig config;
    String error;
    assert(store.load(config, error));
    assert(config.baseUrl == "https://nested.example");
    assert(config.model == "nested-model");
    assert(config.apiKey == "nested-key");
}

void legacy_mode_save_migrates_and_deletes_old_generations() {
    reset();
    put("/config/ai.json", R"({"baseUrl":"https://api.deepseek.com","model":"deepseek-chat","apiKey":"legacy-key"})");
    put("/config/ai.json.bak", R"({"apiKey":"old-backup"})");
    AiConfigStore store;
    String error;
    assert(store.saveAssistantMode(true, error));
    const auto device = read("/config/device.json");
    assert(device["ai"]["useCloudAssistant"].as<bool>());
    assert(device["ai"]["apiKey"] == "legacy-key");
    assert(!LittleFS.exists("/config/ai.json"));
    assert(!LittleFS.exists("/config/ai.json.bak"));
    assert(ConfigStorage::getInstance().deletes == 1);
}

void merged_update_preserves_device_and_secret_fields() {
    reset();
    put("/config/device.json", R"({"deviceId":"preserved-device","deviceName":"preserved-name","ai":{"baseUrl":"https://api.deepseek.com","model":"deepseek-chat","apiKey":"preserved-key","useCloudAssistant":false}})");
    AiConfigStore store;
    String error;
    assert(store.saveMcpBaseUrl("https://mcp.updated.example", error));
    const auto device = read("/config/device.json");
    assert(device["deviceId"] == "preserved-device");
    assert(device["deviceName"] == "preserved-name");
    assert(device["ai"]["apiKey"] == "preserved-key");
    assert(device["ai"]["mcpBaseUrl"] == "https://mcp.updated.example");
}

void failed_merge_preserves_original_device_and_legacy() {
    reset();
    const std::string original = R"({"deviceId":"original-device","ai":{"model":"original-model","apiKey":"original-key"}})";
    put("/config/device.json", original.c_str());
    put("/config/ai.json", R"({"apiKey":"legacy-key"})");
    ConfigStorage::getInstance().failSave = true;
    AiConfigStore store;
    String error;
    assert(!store.saveAssistantMode(true, error));
    assert(error == "AI_CONFIG_SAVE_FAILED");
    assert(LittleFS.files["/config/device.json"] == original);
    assert(LittleFS.exists("/config/ai.json"));
    assert(ConfigStorage::getInstance().deletes == 0);
}

void delete_failure_does_not_misreport_committed_merge() {
    reset();
    put("/config/device.json", R"({"deviceId":"committed-device","ai":{"model":"deepseek-chat","apiKey":"committed-key"}})");
    put("/config/ai.json", R"({"apiKey":"legacy-key"})");
    ConfigStorage::getInstance().failDelete = true;
    AiConfigStore store;
    String error;
    assert(store.saveAssistantMode(true, error));
    const auto device = read("/config/device.json");
    assert(device["deviceId"] == "committed-device");
    assert(device["ai"]["useCloudAssistant"].as<bool>());
    assert(device["ai"]["apiKey"] == "committed-key");
    assert(LittleFS.exists("/config/ai.json"));
}

void unreadable_existing_device_blocks_overwrite() {
    reset();
    put("/config/device.json", "{broken");
    put("/config/ai.json", R"({"model":"legacy-model","apiKey":"legacy-key"})");
    AiConfigStore store;
    AiConfig config;
    String error;
    assert(store.load(config, error));
    assert(config.model == "legacy-model");
    assert(!store.saveAssistantMode(true, error));
    assert(error == "AI_CONFIG_SAVE_FAILED");
    assert(LittleFS.files["/config/device.json"] == "{broken");
    assert(LittleFS.exists("/config/ai.json"));
}

} // namespace

int main() {
    merged_device_wins_over_legacy();
    legacy_mode_save_migrates_and_deletes_old_generations();
    merged_update_preserves_device_and_secret_fields();
    failed_merge_preserves_original_device_and_legacy();
    delete_failure_does_not_misreport_committed_merge();
    unreadable_existing_device_blocks_overwrite();
    return 0;
}
