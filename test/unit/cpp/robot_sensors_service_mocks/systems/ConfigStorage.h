#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>
#include <esp_heap_caps.h>
#include <cassert>
#include <mutex>

class ConfigStorage {
public:
    enum class JsonLoad { Ok, Missing, Invalid, Unavailable };
    static ConfigStorage& getInstance() { static ConfigStorage storage; return storage; }
    static std::recursive_mutex& transactionMutex() { static std::recursive_mutex lock; return lock; }
    std::string primary;
    bool failWrite = false, failReadback = false, unavailable = false;
    unsigned writes = 0;
    unsigned reads = 0;
    size_t readPressure = 0;
#if !FASTBEE_USE_PSRAM
    using StreamDecoder = JsonLoad (*)(void*, int (*)(void*), void*);
    JsonLoad readBoundedStream(const String&, size_t, StreamDecoder, void*);
    bool _initialized = true, _cacheMutex = false, dirty = false;
    bool failClose = false, grow = false, failStat = false;
    unsigned streamReads = 0, backupReads = 0, openHandles = 0;
    size_t openLowDrop = 0;
    size_t shortAt = SIZE_MAX, chunk = 64;
    std::string backup;
    struct CacheLock {
        bool busy;
        CacheLock(bool blocked, bool tryOnly) : busy(blocked) { assert(tryOnly); }
        explicit operator bool() const { return !busy; }
    };
    ConfigStorage* findInCache(const String&) { return this; }
#endif

    JsonLoad loadJSONConfigChecked(const String& path, JsonDocument& out, bool populateCache = true,
                                   size_t maxReadBytes = 0) {
        ++reads;
        assert(!populateCache && maxReadBytes == 2048);
        assert(path == "/config/robot-sensors.json");
        if (unavailable || primary.size() > maxReadBytes) return JsonLoad::Unavailable;
        if (primary.empty()) return JsonLoad::Missing;
        // Inject pressure only while the parser is allocating. A sample
        // taken after ConfigStorage returns cannot detect this low point.
        assert(freeInternal >= readPressure);
        freeInternal -= readPressure;
        const auto error = deserializeJson(out, primary);
        freeInternal += readPressure;
        if (error) return JsonLoad::Invalid;
        return JsonLoad::Ok;
    }
    bool saveImportedJSONConfig(const String& path, const JsonDocument& value) {
        assert(path == "/config/robot-sensors.json" && !value.overflowed() && value["dryRun"].isUnbound());
        if (failWrite) return false;
        primary.clear();
        serializeJson(value, primary);
        ++writes;
        unavailable = failReadback;
        return true;
    }
};
