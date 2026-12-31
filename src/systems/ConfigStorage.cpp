/**
 * @description: 配置存储系统实现
 * @author: kerwincui
 * @copyright: FastBee All rights reserved.
 * @date: 2025-12-02 17:32:23
 *
 * 优化说明：
 *  1. 单例由裸指针改为局部静态实例（Meyers' Singleton），线程安全且无内存泄漏
 *  2. 所有 Serial.println 替换为 LoggerSystem 调用
 *  3. isFileSystemOK() 不再重复 begin()，改为检测挂载状态
 *  4. formatFileSystem() / listConfigFiles() 使用 LOG 宏统一输出
 */

#include "systems/ConfigStorage.h"
#include "systems/ProtocolConfigGuard.h"
#include "systems/ConfigMigrationStorage.h"
#include "network/ProtocolConfigValidation.h"
#include "systems/LoggerSystem.h"
#include "core/FeatureFlags.h"
#include "utils/SharedJsonSerializer.h"
#include <LittleFS.h>
#include <core/SystemConstants.h>
#include <cerrno>
#include <cstring>
#if !FASTBEE_USE_PSRAM && (FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_IMU_ICM42670P || FASTBEE_ENABLE_LIDAR_MS200)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {
bool verifyJsonFile(const String& path, JsonDocument* out = nullptr,
                    ConfigStorage::JsonLoad* failure = nullptr, size_t maxReadBytes = 0) {
    using Result = ConfigStorage::JsonLoad;
    if (failure) *failure = Result::Unavailable;
    errno = 0;
    File file = LittleFS.open(path, FILE_READ);
    if (!file) {
        // exists() also opens the file on ESP32 and can fail for the same
        // reason. Only a confirmed absent path allows backup replacement.
        if (failure && errno == ENOENT) *failure = Result::Missing;
        return false;
    }
    if (maxReadBytes && (!file.setBufferSize(128) || file.size() > maxReadBytes)) {
        file.close();
        return false;
    }
    // Parse with the caller's allocator so ownership can be transferred without
    // a second DOM. Keep the caller's valid document intact on parse/OOM failure.
    JsonDocument parsed(out ? out->allocator() : JsonDocument().allocator());
    errno = 0;
    DeserializationError error = deserializeJson(parsed, file);
    if (failure && error && errno != EIO && errno != ENOMEM &&
        error != DeserializationError::NoMemory && error != DeserializationError::TooDeep) {
        // EOF before the advertised end of the file is a read failure.
        if (error == DeserializationError::InvalidInput || file.position() == file.size()) {
            *failure = Result::Invalid;
        }
    }
    file.close();
    if (error) return false;
    if (out) swap(*out, parsed);
    return true;
}

// Raw serialized values can contain invalid JSON or hide extra nesting. Use
// only public DOM types and bound recursion to the parser's original limit.
// Exceptional sources retain the original full parse before byte comparison.
bool requiresParsedJsonValidation(JsonVariantConst value, uint8_t remaining = ARDUINOJSON_DEFAULT_NESTING_LIMIT) {
    if (value.is<JsonArrayConst>()) {
        if (remaining == 0) return true;
        for (JsonVariantConst child : value.as<JsonArrayConst>()) {
            if (requiresParsedJsonValidation(child, remaining - 1)) return true;
        }
        return false;
    }
    if (value.is<JsonObjectConst>()) {
        if (remaining == 0) return true;
        for (JsonPairConst child : value.as<JsonObjectConst>()) {
            if (requiresParsedJsonValidation(child.value(), remaining - 1)) return true;
        }
        return false;
    }
    return !(value.isNull() || value.is<bool>() || value.is<double>() || value.is<const char*>());
}

// Verify the complete serialized generation without allocating a second DOM.
// The source is borrowed synchronously and stays alive through the rename.
struct JsonFileCompareWriter {
    File& file;
    uint8_t buffer[128];
    size_t index = 0;
    size_t available = 0;
    bool matched = true;

    size_t write(uint8_t byte) {
        if (!matched) return 0;
        if (index == available) {
            available = file.read(buffer, sizeof(buffer));
            index = 0;
            if (available > sizeof(buffer)) {
                matched = false;
                return 0;
            }
        }
        if (index == available || buffer[index++] != byte) {
            matched = false;
            return 0;
        }
        return 1;
    }

    size_t write(const uint8_t* bytes, size_t size) {
        size_t count = 0;
        while (count < size && write(bytes[count])) ++count;
        return count;
    }

    bool complete() {
        return matched && index == available && file.read() < 0;
    }
};

bool verifySerializedJsonFile(const String& path, const JsonDocument& source) {
    if (source.overflowed()) return false;
    if (requiresParsedJsonValidation(source.as<JsonVariantConst>()) && !verifyJsonFile(path)) return false;
    File file = LittleFS.open(path, FILE_READ);
    if (!file) return false;
    const size_t expected = measureJson(source);
    if (file.size() != expected) {
        file.close();
        return false;
    }
    JsonFileCompareWriter writer{file, {}};
    const size_t verified = FastBee::serializeJsonShared(source.as<JsonVariantConst>(), writer);
    const bool valid = verified == expected && writer.complete();
    file.close();
    return valid;
}

// Commit a verified temporary file while retaining the previous generation.
// If power is lost after staging the primary, the next load uses .bak.
bool atomicReplaceFromTmp(const String& tmpPath, const String& filename,
                          const JsonDocument* expected = nullptr) {
    if (!LittleFS.exists(tmpPath) ||
        !(expected ? verifySerializedJsonFile(tmpPath, *expected) : verifyJsonFile(tmpPath))) return false;

    const String backupPath = filename + ".bak";
    const bool hadPrimary = LittleFS.exists(filename);
    LittleFS.remove(backupPath);
    if (hadPrimary && !LittleFS.rename(filename, backupPath)) {
        LittleFS.remove(tmpPath);
        return false;
    }
    if (LittleFS.rename(tmpPath, filename)) return true;

    if (hadPrimary) LittleFS.rename(backupPath, filename);
    LittleFS.remove(tmpPath);
    return false;
}
}  // namespace

// ── 单例（Meyers' Singleton，无裸指针，线程安全）────────────────────────────
ConfigStorage& ConfigStorage::getInstance() {
    static ConfigStorage instance;
    return instance;
}

bool ConfigStorage::isInitialized() {
    return getInstance()._initialized;
}

// ── 构造 / 内部初始化 ────────────────────────────────────────────────────────

ConfigStorage::ConfigStorage() = default;

bool ConfigStorage::initializeInternal() {
    if (_initialized) return true;

    if (!prefs.begin(Storage::PREFERENCES_NAMESPACE, false)) {
        LOG_ERROR("ConfigStorage: Failed to initialize Preferences");
        return false;
    }

    // Do not auto-format here. A transient mount failure or damaged metadata
    // must not erase the primary and backup configuration generations.
    if (!LittleFS.begin(false)) {
        LOG_ERROR("ConfigStorage: Failed to mount LittleFS; explicit recovery required");
        return false;
    }

    // 确保必要目录存在（首次启动或文件系统格式化后自动创建）
    if (!FastBee::ConfigMigration::recoverAtBoot()) {
        LOG_ERROR("ConfigStorage: Migration recovery unconfirmed; configuration loading blocked");
        return false;
    }

    const char* requiredDirs[] = {
        "/config",
#if FASTBEE_ENABLE_FILE_LOGGING || FASTBEE_ENABLE_LOG_VIEWER
        "/logs",
#endif
        "/www"
    };
    for (const char* dir : requiredDirs) {
        if (!LittleFS.exists(dir)) {
            LittleFS.mkdir(dir);
        }
    }

#if FASTBEE_ENABLE_STORAGE_CACHE
    if (!_cacheMutex) {
        _cacheMutex = xSemaphoreCreateMutex();
    }
#endif

    _initialized = true;
    LOG_INFO("ConfigStorage: Initialized");
    return true;
}

// ── NVS 键值接口 ─────────────────────────────────────────────────────────────

bool ConfigStorage::saveString(const String& key, const String& value) {
    return prefs.putString(key.c_str(), value) > 0;
}

String ConfigStorage::readString(const String& key, const String& defaultValue) {
    return prefs.getString(key.c_str(), defaultValue);
}

bool ConfigStorage::saveInt(const String& key, int value) {
    return prefs.putInt(key.c_str(), value) > 0;
}

int ConfigStorage::readInt(const String& key, int defaultValue) {
    return prefs.getInt(key.c_str(), defaultValue);
}

bool ConfigStorage::saveBool(const String& key, bool value) {
    return prefs.putBool(key.c_str(), value) > 0;
}

bool ConfigStorage::readBool(const String& key, bool defaultValue) {
    return prefs.getBool(key.c_str(), defaultValue);
}

bool ConfigStorage::removeKey(const String& key) {
    return prefs.remove(key.c_str());
}

// ── JSON 文件接口 ─────────────────────────────────────────────────────────────

bool ConfigStorage::saveJSONConfig(const String& filename, const JsonDocument& config) {
    std::lock_guard<std::recursive_mutex> transaction(transactionMutex());
    FastBee::ProtocolConfigGuard guard(filename == FileSystem::PROTOCOL_CONFIG_FILE);
    return guard && saveJSONConfigImpl(filename, config);
}

bool ConfigStorage::saveImportedJSONConfig(const String& filename, const JsonDocument& config) {
    std::lock_guard<std::recursive_mutex> transaction(transactionMutex());
    FastBee::ProtocolConfigGuard guard(filename == FileSystem::PROTOCOL_CONFIG_FILE);
    return guard && saveJSONConfigImpl(filename, config, true);
}

bool ConfigStorage::saveJSONConfigImpl(const String& filename, const JsonDocument& config, bool forceImmediate) {
    if (filename == FileSystem::PROTOCOL_CONFIG_FILE) {
        String validationError;
        if (!FastBee::validateProtocolConfigDocument(config, validationError)) return false;
    }
    if (config.overflowed()) return false;
    if (!_initialized && !initializeInternal()) return false;
#if FASTBEE_ENABLE_STORAGE_CACHE
    // 判断是否为关键配置（需立即写入）
    bool isCritical = (filename.indexOf("device") >= 0 || filename.indexOf("protocol") >= 0 || filename.indexOf("network") >= 0 ||
                       filename.indexOf("users") >= 0 || filename.indexOf("auth") >= 0 ||
                       filename.indexOf("features") >= 0);

    // Serialize the immediate commit with cache readers, deferred flushes and
    // other saves. Publishing a candidate before a failed write makes a later
    // load observe a generation that was never committed to disk.
    CacheLock lock(_cacheMutex);
    if (!lock) return false;
    if (!forceImmediate && !isCritical && updateCacheEntry(filename, config, 0)) {
        ConfigCacheEntry* entry = findInCache(filename);
        if (entry) {
            entry->dirty = true;
            entry->debounceUntil = millis() + 3000;
        }
        return true;  // Noncritical small documents retain debounced writes.
    }

    // Critical files never enter the cache before commit. Oversized documents
    // also preserve a previous dirty generation until this write succeeds.
    bool result = flushToDisk(filename, config);
    if (result) {
        ConfigCacheEntry* entry = findInCache(filename);
        if (entry) {
            entry->dirty = false;
            entry->rawJson = "";
            entry->lastLoadTime = 0;
        }
    }
    return result;
#else
    // 未启用缓存：原子写入（临时文件 + rename 覆盖）
    (void)forceImmediate;
    String tmpPath = filename + ".tmp";
    File file = LittleFS.open(tmpPath, FILE_WRITE);
    if (!file) {
        char buf[64];
        snprintf(buf, sizeof(buf), "ConfigStorage: Cannot open %s for write", tmpPath.c_str());
        LOG_ERROR(buf);
        return false;
    }

    const size_t expected = measureJson(config);
    size_t written = serializeJson(config, file);
    file.flush();
    file.close();
    if (written != expected || !verifySerializedJsonFile(tmpPath, config)) {
        LittleFS.remove(tmpPath);
        return false;
    }
    return atomicReplaceFromTmp(tmpPath, filename, &config);
#endif
}

bool ConfigStorage::saveFactoryJSONConfig(const String& filename, const char* jsonContent) {
    std::lock_guard<std::recursive_mutex> transaction(transactionMutex());
    FastBee::ProtocolConfigGuard guard(filename == FileSystem::PROTOCOL_CONFIG_FILE);
    if (!guard) return false;
    if (!_initialized && !initializeInternal()) return false;
    if (!jsonContent || jsonContent[0] == '\0') return false;

    JsonDocument parsed;
    if (deserializeJson(parsed, jsonContent)) {
        LOG_ERRORF("ConfigStorage: Invalid factory JSON for %s", filename.c_str());
        return false;
    }
    if (filename == FileSystem::PROTOCOL_CONFIG_FILE) {
        String validationError;
        if (!FastBee::validateProtocolConfigDocument(parsed, validationError)) {
            LOG_ERRORF("ConfigStorage: Invalid factory protocol config: %s", validationError.c_str());
            return false;
        }
    }

#if FASTBEE_ENABLE_STORAGE_CACHE
    // Factory reset supersedes pending debounced writes.  Remove the entry
    // without flushing it, otherwise stale user data can overwrite defaults.
    {
        CacheLock lock(_cacheMutex);
        if (!lock) return false;
        ConfigCacheEntry* entry = findInCache(filename);
        if (entry) {
            entry->dirty = false;
            const size_t index = static_cast<size_t>(entry - _cache);
            if (index < _cacheSize - 1) {
                _cache[index] = std::move(_cache[_cacheSize - 1]);
            }
            --_cacheSize;
        }
    }
#endif

    const String stagedPath = filename + ".factory.tmp";
    if (LittleFS.exists(stagedPath) && !LittleFS.remove(stagedPath)) return false;

    File file = LittleFS.open(stagedPath, FILE_WRITE);
    if (!file) return false;
    const size_t expected = measureJson(parsed);
    const size_t written = serializeJson(parsed, file);
    file.flush();
    file.close();
    if (written != expected || !verifyJsonFile(stagedPath)) {
        LittleFS.remove(stagedPath);
        return false;
    }
    if (!atomicReplaceFromTmp(stagedPath, filename)) return false;

    bool historyRemoved = true;
    const String backupPath = filename + ".bak";
    const String tmpPath = filename + ".tmp";
    if (LittleFS.exists(backupPath) && !LittleFS.remove(backupPath)) historyRemoved = false;
    if (LittleFS.exists(tmpPath) && !LittleFS.remove(tmpPath)) historyRemoved = false;
    if (!verifyJsonFile(filename)) historyRemoved = false;
    return historyRemoved;
}

bool ConfigStorage::deleteJSONConfigGenerations(const String& filename) {
    std::lock_guard<std::recursive_mutex> transaction(transactionMutex());
    FastBee::ProtocolConfigGuard guard(filename == FileSystem::PROTOCOL_CONFIG_FILE);
    if (!guard) return false;
    if (!_initialized && !initializeInternal()) return false;

#if FASTBEE_ENABLE_STORAGE_CACHE
    {
        CacheLock lock(_cacheMutex);
        if (!lock) return false;
        ConfigCacheEntry* entry = findInCache(filename);
        if (entry) {
            entry->dirty = false;
            const size_t index = static_cast<size_t>(entry - _cache);
            if (index < _cacheSize - 1) {
                _cache[index] = std::move(_cache[_cacheSize - 1]);
            }
            --_cacheSize;
        }
    }
#endif

    bool removed = true;
    const String paths[] = {
        filename,
        filename + ".bak",
        filename + ".tmp",
        filename + ".factory.tmp"
    };
    for (const String& path : paths) {
        if (LittleFS.exists(path) && !LittleFS.remove(path)) removed = false;
    }
    return removed;
}

bool ConfigStorage::loadJSONConfig(const String& filename, JsonDocument& config) {
    std::lock_guard<std::recursive_mutex> transaction(transactionMutex());
    FastBee::ProtocolConfigGuard guard(filename == FileSystem::PROTOCOL_CONFIG_FILE);
    return guard && loadJSONConfigImpl(filename, config);
}

#if !FASTBEE_USE_PSRAM && (FASTBEE_ENABLE_ROBOT_BATTERY || FASTBEE_ENABLE_IMU_ICM42670P || FASTBEE_ENABLE_LIDAR_MS200)
ConfigStorage::JsonLoad ConfigStorage::readBoundedStream(const String& filename, size_t limit,
                                                        StreamDecoder decoder, void* context) {
    std::unique_lock<std::recursive_mutex> transaction(transactionMutex(), std::try_to_lock);
    if (!transaction || !_initialized || !limit || !decoder || filename.length() <= 8 ||
        std::strncmp(filename.c_str(), "/config/", 8) ||
        std::strlen(filename.c_str()) != filename.length() || std::strchr(filename.c_str() + 8, '/') ||
        std::strstr(filename.c_str(), "..") || filename == FileSystem::PROTOCOL_CONFIG_FILE)
        return JsonLoad::Unavailable;
#if FASTBEE_ENABLE_STORAGE_CACHE
    {
        CacheLock lock(_cacheMutex, true);
        if (!lock) return JsonLoad::Unavailable;
        // An immediate commit invalidates the cache. Never read an older
        // disk generation ahead of a pending debounced write.
        auto* entry = findInCache(filename);
        if (entry && entry->dirty) return JsonLoad::Unavailable;
    }
#endif
    // Use the existing mount via VFS. Avoid fopen's stdio buffer and a
    // second FileImpl allocation while the recovery task owns its stack.
    const char* mount = LittleFS.mountpoint();
    if (!mount || !*mount) return JsonLoad::Unavailable;
    char path[96];
    const size_t prefix = std::strlen(mount);
    if (prefix + filename.length() + sizeof(".bak") > sizeof(path)) return JsonLoad::Unavailable;
    std::memcpy(path, mount, prefix);
    std::memcpy(path + prefix, filename.c_str(), filename.length() + 1);
    struct Input {
        int fd;
        size_t size = 0, used = 0, count = 0, index = 0;
        bool failed = false;
        uint8_t buffer[64];
        static int next(void* ptr) {
            auto& in = *static_cast<Input*>(ptr);
            if (in.failed || in.used == in.size) return -1;
            if (in.index == in.count) {
                const size_t left = in.size - in.used;
                const auto n = ::read(in.fd, in.buffer, left < sizeof(in.buffer) ? left : sizeof(in.buffer));
                if (n <= 0) {
                    in.failed = true;
                    return -1;
                }
                in.index = 0;
                in.count = size_t(n);
            }
            ++in.used;
            return in.buffer[in.index++];
        }
    };
    auto readOne = [&]() {
        Input input{};
        errno = 0;
        input.fd = ::open(path, O_RDONLY);
        if (input.fd < 0) return errno == ENOENT ? JsonLoad::Missing : JsonLoad::Unavailable;
        struct stat st{};
        auto result = JsonLoad::Unavailable;
        if (::fstat(input.fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size >= 0 &&
            static_cast<uint64_t>(st.st_size) <= limit) {
            input.size = size_t(st.st_size);
            result = decoder(context, Input::next, &input);
            // A short read, growing file or incomplete decode never counts
            // as a valid primary or evidence authorizing backup recovery.
            if (input.failed || input.used != input.size || ::read(input.fd, input.buffer, 1) != 0)
                result = JsonLoad::Unavailable;
        }
        if (::close(input.fd) != 0) return JsonLoad::Unavailable;
        return result;
    };
    const auto primary = readOne();
    if (primary != JsonLoad::Missing && primary != JsonLoad::Invalid) return primary;
    std::memcpy(path + prefix + filename.length(), ".bak", sizeof(".bak"));
    const auto backup = readOne();
    return backup == JsonLoad::Missing ? primary : backup;
}
#endif

ConfigStorage::JsonLoad ConfigStorage::loadJSONConfigChecked(const String& filename, JsonDocument& config,
                                                            bool populateCache, size_t maxReadBytes) {
    std::lock_guard<std::recursive_mutex> transaction(transactionMutex());
    FastBee::ProtocolConfigGuard guard(filename == FileSystem::PROTOCOL_CONFIG_FILE);
    JsonLoad failure = JsonLoad::Unavailable;
    return guard && loadJSONConfigImpl(filename, config, &failure, populateCache, maxReadBytes)
               ? JsonLoad::Ok : failure;
}

bool ConfigStorage::loadJSONConfigImpl(const String& filename, JsonDocument& config, JsonLoad* failure,
                                       [[maybe_unused]] bool populateCache, size_t maxReadBytes) {
    if (failure) *failure = JsonLoad::Unavailable;
    if (!_initialized && !initializeInternal()) return false;
#if FASTBEE_ENABLE_STORAGE_CACHE
    // 1. 查询缓存（加锁）
    {
        CacheLock lock(_cacheMutex, maxReadBytes != 0);
        if (maxReadBytes && !lock) return false;  // Cannot rule out a pending write.
        if (lock) {
            ConfigCacheEntry* entry = findInCache(filename);
            if (entry && entry->rawJson.length() > 0 && entry->lastLoadTime > 0) {
                // 读己之写：dirty 条目（debounce 待写入）本身就是最新数据，
                // 磁盘上还是旧版本，跳过 mtime 检查直接命中；否则会读回旧数据
                // 并在 updateCacheEntry 中用旧数据覆盖待写入的新配置（写丢失）
                bool cacheFresh = entry->dirty;
                if (!cacheFresh) {
                    // 检查文件是否被外部修改
                    File checkFile = LittleFS.open(filename, FILE_READ);
                    if (checkFile) {
                        time_t fileTime = checkFile.getLastWrite();
                        checkFile.close();
                        cacheFresh = (fileTime <= entry->fileModifyTime);
                    }
                }
                if (cacheFresh) {
                    if (maxReadBytes && entry->rawJson.length() > maxReadBytes) return false;
                    // 缓存命中：从 rawJson 反序列化到调用方 Doc
                    // （相比旧实现 config = *entry->cachedDoc 的 DOM 深拷贝，
                    //   绕行缓存是小文件 <=4KB，临时峰值几乎可忽）
                    JsonDocument parsed(config.allocator());
                    DeserializationError err = deserializeJson(parsed, entry->rawJson.c_str(), entry->rawJson.length());
                    if (!err) {
                        swap(config, parsed);
                        entry->accessCount++;
                        return true;
                    }
                    // Never discard pending writes or read an older generation on OOM.
                    if (entry->dirty || err == DeserializationError::NoMemory) return false;
                    // 缓存文本损坏，清除后走文件 I/O
                    entry->rawJson = "";
                    entry->lastLoadTime = 0;
                    entry->dirty = false;
                }
            }
        }
    }
#endif

    // 文件 I/O（不需要锁）。主槽损坏或缺失时回退到上一代备份。
    String loadPath = filename;
    if (!filename.length() || loadPath.length() != filename.length()) return false;
    bool recoveredFromBackup = false;
    JsonLoad primary;
    if (!verifyJsonFile(loadPath, &config, &primary, maxReadBytes)) {
        if (primary == JsonLoad::Unavailable) return false;
        loadPath = filename + ".bak";
        if (loadPath.length() != filename.length() + 4) return false;
        JsonLoad backup;
        if (!verifyJsonFile(loadPath, &config, &backup, maxReadBytes)) {
            if (backup == JsonLoad::Unavailable) return false;
            if (failure) *failure = (primary == JsonLoad::Missing && backup == JsonLoad::Missing)
                ? JsonLoad::Missing : JsonLoad::Invalid;
            LOG_ERRORF("ConfigStorage: No valid primary or backup JSON for %s", filename.c_str());
            return false;
        }
        recoveredFromBackup = true;
        LOG_WARNINGF("ConfigStorage: Recovered %s from backup slot", filename.c_str());
    }

#if FASTBEE_ENABLE_STORAGE_CACHE
    time_t modTime = 0;
    if (populateCache) {
        File metadataFile = LittleFS.open(loadPath, FILE_READ);
        if (metadataFile) {
            modTime = metadataFile.getLastWrite();
            metadataFile.close();
        }
    }
#endif

    // Restore the recovered generation as primary so the next save cannot
    // rotate a corrupt primary over the last known-good backup.
    if (recoveredFromBackup) {
        LittleFS.remove(filename);
        if (!LittleFS.rename(loadPath, filename)) {
            LOG_ERRORF("ConfigStorage: Failed to restore recovered primary %s", filename.c_str());
            // A subsequent migration must not rotate over the only valid copy.
            if (failure) return false;
        }
    }

#if FASTBEE_ENABLE_STORAGE_CACHE
    // 更新缓存（加锁）；大文件会被 updateCacheEntry 内部跳过
    if (populateCache) {
        CacheLock lock(_cacheMutex);
        if (lock) {
            updateCacheEntry(filename, config, modTime);
        }
    }
#endif

    return true;
}

// ── 特定配置快捷接口 ─────────────────────────────────────────────────────────

bool ConfigStorage::compareExchangeMqttConfig(JsonVariantConst expected, JsonVariantConst desired) {
    std::lock_guard<std::recursive_mutex> transaction(transactionMutex());
    if (!expected.is<JsonObjectConst>() || !desired.is<JsonObjectConst>()) return false;
    FastBee::ProtocolConfigGuard guard;
    if (!guard) return false;
    JsonDocument current;
    if (!loadJSONConfigImpl(FileSystem::PROTOCOL_CONFIG_FILE, current)) return false;
    if (current["mqtt"].as<JsonVariantConst>() != expected) return false;
    current["mqtt"] = desired;
    if (current.overflowed()) return false;
    return saveJSONConfigImpl(FileSystem::PROTOCOL_CONFIG_FILE, current);
}

bool ConfigStorage::saveNetworkConfig(const JsonDocument& config)   { return saveJSONConfig(FileSystem::NETWORK_CONFIG_FILE,   config); }
bool ConfigStorage::loadNetworkConfig(JsonDocument& config)         { return loadJSONConfig(FileSystem::NETWORK_CONFIG_FILE,   config); }
bool ConfigStorage::saveUserConfig(const JsonDocument& config)      { return saveJSONConfig(FileSystem::USER_CONFIG_FILE,      config); }
bool ConfigStorage::loadUserConfig(JsonDocument& config)            { return loadJSONConfig(FileSystem::USER_CONFIG_FILE,      config); }
bool ConfigStorage::saveProtocolConfig(const JsonDocument& config)  { return saveJSONConfig(FileSystem::PROTOCOL_CONFIG_FILE,  config); }
bool ConfigStorage::loadProtocolConfig(JsonDocument& config)        { return loadJSONConfig(FileSystem::PROTOCOL_CONFIG_FILE,  config); }

// 使用 ArduinoJson Filter 仅反序列化 protocol.json 的单个顶层子节点
// 优势：堆峰值从 ~15KB 降至对应子节点实际体积（如 mqtt ~3KB, coap/tcp/http <0.5KB）
// 注意：普通读取直接过滤主文件。只有确认缺失或损坏后才完整校验备份
bool ConfigStorage::loadProtocolSection(const String& section, JsonDocument& outDoc) {
    return loadConfigSection(FileSystem::PROTOCOL_CONFIG_FILE, section, outDoc);
}

// 通用分段加载：从任意 JSON 文件中仅反序列化指定顶层 section
// 使用 ArduinoJson Filter 机制，堆峰值仅为对应子节点实际体积，而非整文件
bool ConfigStorage::loadConfigSection(const char* filename, const String& section, JsonDocument& outDoc) {
    std::lock_guard<std::recursive_mutex> transaction(transactionMutex());
    if (!filename || !*filename || !section.length() || section == "*") return false;
    const String primaryPath(filename);
    if (primaryPath.length() != strlen(filename)) return false;
    const bool protocol = primaryPath == FileSystem::PROTOCOL_CONFIG_FILE;
    FastBee::ProtocolConfigGuard guard(protocol);
    if (!guard || (!_initialized && !initializeInternal())) return false;

    JsonDocument filter(outDoc.allocator()), parsed(outDoc.allocator());
    if (!filter[section].set(true) || filter.overflowed()) return false;
    auto publish = [&]() {
        if (parsed.overflowed() || !parsed[section].is<JsonObjectConst>()) return false;
        swap(outDoc, parsed);
        return true;
    };

#if FASTBEE_ENABLE_STORAGE_CACHE
    // A pending write is the authoritative generation, even if it omits this section.
    CacheLock lock(_cacheMutex);
    if (!lock) return false;
    ConfigCacheEntry* entry = findInCache(primaryPath);
    if (entry && entry->dirty) {
        return !deserializeJson(parsed, entry->rawJson.c_str(), entry->rawJson.length(),
                                DeserializationOption::Filter(filter)) && publish();
    }
#endif

    auto readFile = [&](const String& path) -> JsonLoad {
        errno = 0;
        File file = LittleFS.open(path, FILE_READ);
        if (!file) return errno == ENOENT ? JsonLoad::Missing : JsonLoad::Unavailable;

        // Even InvalidInput can mean a short read, for example after a minus sign.
        struct Reader {
            File& file;
            size_t left;
            bool failed;
            int read() {
                if (!left) return -1;
                const int c = file.read();
                if (c < 0) {
                    failed = true;
                    return -1;
                }
                --left;
                return c;
            }
        };
        errno = 0;
        Reader input{file, file.size(), false};
        const auto error = deserializeJson(parsed, input, DeserializationOption::Filter(filter));
        bool trailing = false;
        while (!error && input.left) {
            const int c = input.read();
            if (c < 0) break;
            if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
                trailing = true;
                break;
            }
        }
        // A stale stat can understate the length. Never promote a truncated view of either slot.
        const bool extraBytes = !input.left && file.read() >= 0;
        const bool unavailable = input.failed || extraBytes || errno == EIO || errno == ENOMEM || parsed.overflowed()
            || error == DeserializationError::NoMemory || error == DeserializationError::TooDeep;
        file.close();
        if (unavailable) return JsonLoad::Unavailable;
        return error || trailing ? JsonLoad::Invalid : JsonLoad::Ok;
    };

    const auto primary = readFile(primaryPath);
    if (primary == JsonLoad::Ok) return publish();
    if (primary == JsonLoad::Unavailable) return false;

    // Only the recovery path may allocate a full document. A true root filter
    // validates all siblings, including fields skipped by the normal section read.
    if (!filter.set(true)) return false;
    if (primary == JsonLoad::Invalid && readFile(primaryPath) != JsonLoad::Invalid) return false;
    const String backupPath = primaryPath + ".bak";
    if (backupPath.length() != primaryPath.length() + 4 || readFile(backupPath) != JsonLoad::Ok ||
        !parsed[section].is<JsonObjectConst>()) return false;
    String validationError;
    if (protocol && !FastBee::validateProtocolConfigDocument(parsed, validationError)) return false;

    JsonDocument recovered(outDoc.allocator());
    if (!recovered[section].set(parsed[section].as<JsonObjectConst>()) || recovered.overflowed()) return false;
    // A failed replacement must leave the backup and the caller's document intact.
    if (!LittleFS.rename(backupPath, primaryPath)) {
        LOG_ERRORF("ConfigStorage: Failed to restore recovered primary %s", filename);
        return false;
    }
#if FASTBEE_ENABLE_STORAGE_CACHE
    if (entry) {
        entry->rawJson = "";
        entry->lastLoadTime = 0;
    }
#endif
    swap(outDoc, recovered);
    LOG_WARNINGF("ConfigStorage: Recovered %s from backup slot", filename);
    return true;
}

// ── IConfigStorage 接口实现 ──────────────────────────────────────────────────

bool ConfigStorage::initialize() {
    return initializeInternal();
}

bool ConfigStorage::saveConfig(const String& key, const String& value) {
    return saveString(key, value);
}

String ConfigStorage::readConfig(const String& key, const String& defaultValue) {
    return readString(key, defaultValue);
}

bool ConfigStorage::deleteConfig(const String& key) {
    return removeKey(key);
}

bool ConfigStorage::hasConfig(const String& key) {
    return prefs.isKey(key.c_str());
}

// ── 文件系统管理 ─────────────────────────────────────────────────────────────

bool ConfigStorage::isFileSystemOK() {
    // 已挂载时 totalBytes() > 0
    return (LittleFS.totalBytes() > 0);
}

bool ConfigStorage::formatFileSystem() {
    FastBee::ProtocolConfigGuard guard;
    if (!guard) return false;
    LOG_WARNING("ConfigStorage: Formatting file system...");
    bool result = LittleFS.format();
    if (result) {
        LittleFS.begin(true);
        LOG_INFO("ConfigStorage: File system formatted");
    } else {
        LOG_ERROR("ConfigStorage: Format failed");
    }
    return result;
}

void ConfigStorage::listConfigFiles() {
    File root = LittleFS.open("/");
    if (!root) {
        LOG_ERROR("ConfigStorage: Cannot open root directory");
        return;
    }

    LOG_INFO("ConfigStorage: File list:");
    File file = root.openNextFile();
    while (file) {
        char buf[80];
        snprintf(buf, sizeof(buf), "  %s  (%u bytes)", file.name(), (unsigned)file.size());
        LOG_INFO(buf);
        file = root.openNextFile();
    }
}

bool ConfigStorage::deleteConfigFile(const String& filename) {
    std::lock_guard<std::recursive_mutex> transaction(transactionMutex());
    FastBee::ProtocolConfigGuard guard(filename == FileSystem::PROTOCOL_CONFIG_FILE);
    if (!guard) return false;
#if FASTBEE_ENABLE_STORAGE_CACHE
    // 删除文件时也清除对应缓存（不 flush）
    {
        CacheLock lock(_cacheMutex);
        if (lock) {
            ConfigCacheEntry* entry = findInCache(filename);
            if (entry) {
                entry->dirty = false;  // 不需要 flush，文件将被删除
                size_t idx = entry - _cache;
                if (idx < _cacheSize - 1) {
                    _cache[idx] = std::move(_cache[_cacheSize - 1]);
                }
                _cacheSize--;
            }
        }
    }
#endif
    return LittleFS.remove(filename);
}

// ── 缓存辅助方法 ──────────────────────────────────────────────────────────────

#if FASTBEE_ENABLE_STORAGE_CACHE

ConfigStorage::ConfigCacheEntry* ConfigStorage::findInCache(const String& filename) {
    for (size_t i = 0; i < _cacheSize; i++) {
        if (_cache[i].filename == filename) {
            return &_cache[i];
        }
    }
    return nullptr;
}

bool ConfigStorage::evictLRUEntry() {
    if (_cacheSize == 0) return false;

    // 找到访问次数最少的非 dirty 条目
    size_t minIdx = 0;
    uint8_t minCount = 255;
    bool foundClean = false;
    for (size_t i = 0; i < _cacheSize; i++) {
        if (!_cache[i].dirty && _cache[i].accessCount < minCount) {
            minCount = _cache[i].accessCount;
            minIdx = i;
            foundClean = true;
        }
    }

    // 如果没有干净的条目，找访问次数最少的 dirty 条目
    if (!foundClean) {
        minCount = 255;
        for (size_t i = 0; i < _cacheSize; i++) {
            if (_cache[i].accessCount < minCount) {
                minCount = _cache[i].accessCount;
                minIdx = i;
            }
        }
    }

    // 如果找到的条目是 dirty 的，先 flush（直接用 rawJson，避免重序列化）
    if (_cache[minIdx].dirty && _cache[minIdx].rawJson.length() > 0 &&
        !flushRawToDisk(_cache[minIdx].filename, _cache[minIdx].rawJson)) {
        LOG_ERRORF("ConfigStorage: Refusing to evict unsaved cache entry %s",
                   _cache[minIdx].filename.c_str());
        return false;
    }

    // 移除：将最后一个条目移到被淘汰的位置
    if (minIdx < _cacheSize - 1) {
        _cache[minIdx] = std::move(_cache[_cacheSize - 1]);
    }
    _cacheSize--;
    return true;
}

bool ConfigStorage::updateCacheEntry(const String& filename, const JsonDocument& doc, time_t modTime) {
    // 先估测序列化后的大小，超阈值直接不缓存。
    // measureJson 只遍历 DOM 不分配新内存，开销很小。
    const size_t estSize = measureJson(doc);
    if (estSize > CACHE_MAX_FILE_BYTES) {
        // 大文件绕过缓存。不要在这里淘汰同名 dirty 条目；调用方只有在
        // 新内容成功直写磁盘后才能使旧缓存失效。
        return false;
    }

    String serialized;
    serialized.reserve(estSize + 16);
    const size_t written = serializeJson(doc, serialized);
    if (written != estSize) return false;

    ConfigCacheEntry* entry = findInCache(filename);
    if (entry && entry->dirty && modTime != 0) {
        // load 回填路径（modTime!=0）不得用磁盘旧数据覆盖 debounce 待写入的
        // 新配置，否则后续 flush 会把旧数据写回磁盘造成写丢失
        return true;
    }
    if (!entry) {
        // 缓存已满，淘汰一个
        if (_cacheSize >= MAX_CONFIG_CACHE_ENTRIES) {
            if (!evictLRUEntry()) return false;
        }
        entry = &_cache[_cacheSize++];
        entry->filename = filename;
        entry->accessCount = 0;
    }
    // Only replace the cached generation after serialization succeeded.
    entry->rawJson = std::move(serialized);
    entry->lastLoadTime = millis();
    entry->fileModifyTime = modTime;
    entry->accessCount++;
    return true;
}

bool ConfigStorage::flushToDisk(const String& filename, const JsonDocument& config) {
    if (config.overflowed()) return false;
    // 原子写：先写临时文件再 rename 覆盖，断电时保留旧版本而非半截文件
    String tmpPath = filename + ".tmp";
    File file = LittleFS.open(tmpPath, FILE_WRITE);
    if (!file) {
        char buf[64];
        snprintf(buf, sizeof(buf), "ConfigStorage: Cannot open %s for write", tmpPath.c_str());
        LOG_ERROR(buf);
        return false;
    }
    const size_t expected = measureJson(config);
    size_t written = serializeJson(config, file);
    file.flush();
    file.close();
    if (written != expected || !verifySerializedJsonFile(tmpPath, config)) {
        LittleFS.remove(tmpPath);
        return false;
    }
    return atomicReplaceFromTmp(tmpPath, filename, &config);
}

bool ConfigStorage::flushRawToDisk(const String& filename, const String& rawJson) {
    String tmpPath = filename + ".tmp";
    File file = LittleFS.open(tmpPath, FILE_WRITE);
    if (!file) {
        char buf[64];
        snprintf(buf, sizeof(buf), "ConfigStorage: Cannot open %s for write", tmpPath.c_str());
        LOG_ERROR(buf);
        return false;
    }
    size_t written = file.print(rawJson);
    file.close();
    if (written != rawJson.length() || !verifyJsonFile(tmpPath)) {
        LittleFS.remove(tmpPath);
        return false;
    }
    return atomicReplaceFromTmp(tmpPath, filename);
}

void ConfigStorage::flushDirtyEntries(bool force) {
    CacheLock lock(_cacheMutex);
    if (!lock) return;

    unsigned long now = millis();
    for (size_t i = 0; i < _cacheSize; i++) {
        // 有符号差值比较兼容 millis 回绕（debounceUntil = millis()+3000 可能溢出）
        if (_cache[i].dirty && (force || (long)(now - _cache[i].debounceUntil) >= 0) &&
            _cache[i].rawJson.length() > 0) {
            if (flushRawToDisk(_cache[i].filename, _cache[i].rawJson)) {
                _cache[i].dirty = false;
                _cache[i].fileModifyTime = 0; // 下次 load 时会刷新
            }
        }
    }
}

void ConfigStorage::clearCache() {
    CacheLock lock(_cacheMutex);
    if (!lock) return;

    size_t retained = 0;
    for (size_t i = 0; i < _cacheSize; i++) {
        const bool flushFailed = _cache[i].dirty && _cache[i].rawJson.length() > 0 &&
                                 !flushRawToDisk(_cache[i].filename, _cache[i].rawJson);
        if (flushFailed) {
            LOG_ERRORF("ConfigStorage: Retaining unsaved cache entry %s",
                       _cache[i].filename.c_str());
            if (retained != i) _cache[retained] = std::move(_cache[i]);
            retained++;
            continue;
        }
        _cache[i].rawJson = "";
        _cache[i].filename = "";
    }
    _cacheSize = retained;
}

void ConfigStorage::clearCache(const String& filename) {
    CacheLock lock(_cacheMutex);
    if (!lock) return;

    ConfigCacheEntry* entry = findInCache(filename);
    if (entry) {
        if (entry->dirty && entry->rawJson.length() > 0 &&
            !flushRawToDisk(entry->filename, entry->rawJson)) {
            LOG_ERRORF("ConfigStorage: Retaining unsaved cache entry %s", entry->filename.c_str());
            return;
        }
        // 移除条目
        size_t idx = entry - _cache;
        if (idx < _cacheSize - 1) {
            _cache[idx] = std::move(_cache[_cacheSize - 1]);
        }
        _cacheSize--;
    }
}

#endif // FASTBEE_ENABLE_STORAGE_CACHE
