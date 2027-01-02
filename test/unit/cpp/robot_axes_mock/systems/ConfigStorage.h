#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>
#include <cassert>
#include <mutex>
#include <string>

// Model checked reads and atomic replacement, including a lost commit reply.
class ConfigStorage {
public:
    enum class JsonLoad { Ok, Missing, Invalid, Unavailable };
    static ConfigStorage& getInstance() { static ConfigStorage store; return store; }
    static std::recursive_mutex& transactionMutex() { static std::recursive_mutex mutex; return mutex; }

    JsonLoad loadJSONConfigChecked(const String& path, JsonDocument& out) {
        const bool axes = path == "/config/robot-axes.json";
        assert(axes || path == "/config/robot.json");
        if (axes && unavailable) return JsonLoad::Unavailable;
        const auto& text = axes ? primary : chassis;
        if (text.empty()) return JsonLoad::Missing;
        return deserializeJson(out, text) ? JsonLoad::Invalid : JsonLoad::Ok;
    }

    bool saveImportedJSONConfig(const String& path, const JsonDocument& doc) {
        assert(path == "/config/robot-axes.json" && !doc.overflowed() && measureJson(doc) <= 2048);
        ++attempts;
        if (failCommit) return false;
        primary.clear();
        serializeJson(doc, primary);
        if (loseReadback) unavailable = true;
        return true;
    }
    unsigned attempts = 0;
    bool failCommit = false, unavailable = false, loseReadback = false;
    std::string primary, chassis;
};
