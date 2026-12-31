#pragma once

#include <ArduinoJson.h>
#include <cassert>
#include <mutex>
#include <string>

using String = std::string;

// Simulate the commit boundary only. No local filesystem or device operations.
class ConfigStorage {
public:
    enum class JsonLoad { Ok, Missing, Invalid, Unavailable };
    static ConfigStorage& getInstance() {
        static ConfigStorage instance;
        return instance;
    }
    static std::recursive_mutex& transactionMutex() {
        static std::recursive_mutex mutex;
        return mutex;
    }

    JsonLoad loadJSONConfigChecked(const String& path, JsonDocument& document) {
        std::lock_guard<std::recursive_mutex> lock(transactionMutex());
        assert(path == "/config/robot.json");
        ++reads;
        if (state != JsonLoad::Ok) return state;
        const auto error = deserializeJson(document, primary);
        if (error == DeserializationError::NoMemory) return JsonLoad::Unavailable;
        return error ? JsonLoad::Invalid : JsonLoad::Ok;
    }

    bool saveImportedJSONConfig(const String& path, const JsonDocument& document) {
        std::lock_guard<std::recursive_mutex> lock(transactionMutex());
        assert(path == "/config/robot.json" && !document.overflowed());
        ++attempts;
        if (failCommit) return false;
        primary.clear();
        serializeJson(document, primary);
        state = JsonLoad::Ok;
        ++writes;
        return true;
    }

    JsonLoad state = JsonLoad::Missing;
    String primary;
    bool failCommit = false;
    unsigned reads = 0, writes = 0, attempts = 0;
};
