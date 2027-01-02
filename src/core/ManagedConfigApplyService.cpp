#include "core/ManagedConfigApplyService.h"
#include "core/FeatureFlags.h"

#if FASTBEE_ENABLE_MCP_CONFIG || defined(UNIT_TEST)

#include <algorithm>
#include <new>

#include "systems/ConfigStorage.h"
#include "systems/ConfigTransaction.h"
#include "core/ManagedExtendedSectionValidation.h"
#include "core/ScreenCandidateDependencies.h"
#include "network/ProtocolConfigValidation.h"
#include "protocols/MqttSecureIntent.h"

#ifndef UNIT_TEST
#include "core/MemoryBudget.h"
#include "core/FastBeeFramework.h"
#include "core/PeripheralManager.h"
#include "core/PeriphExecManager.h"
#include "core/PeriphExecConfigValidation.h"
#include "core/RuleScript.h"
#if FASTBEE_ENABLE_RULE_SCRIPT
#include "core/RuleScriptConfigValidation.h"
#include "core/RuleScriptManager.h"
#include "core/RuleScriptResources.h"
#endif
#include "core/RuntimeFeatureManager.h"
#include "core/ScreenPanelManager.h"
#if FASTBEE_SCREEN_DESKTOP_EDIT
#include "screen/ScreenPhotoConfig.h"
#endif
#include "core/AiConfig.h"
#include "network/ManagedNetworkConfigValidation.h"
#include "network/NetworkManager.h"
#include "peripherals/drivers/IRRemoteDriver.h"
#include "peripherals/drivers/RFLearnDriver.h"
#include "protocols/RemoteResourceManager.h"
#include "protocols/RemoteResourceModel.h"
#include "network/ProtocolSecret.h"
#include "network/DeviceConfigValidation.h"
#include "protocols/ProtocolManager.h"
#include "systems/ConfigMigrationModbus.h"
#include "systems/ConfigMigrationJsonDocument.h"
#include "systems/ConfigMigrationValidation.h"
#include "systems/ConfigStorage.h"
#include "utils/PsramJsonDocument.h"
#include <LittleFS.h>
#endif

namespace FastBee {
namespace {

// Only the local camera feature route coordinates task shutdown with persistence.
// A managed snapshot may repeat the saved choice, or omit it for a partial edit.
bool managedCameraAllowed(JsonVariantConst row, bool current) {
    return row.isUnbound() || (row.is<JsonObjectConst>() && row.size() == 1 &&
           row["enabled"].is<bool>() && row["enabled"].as<bool>() == current);
}

bool managedMqttProtected(JsonVariantConst mqtt) {
    if (mqtt.isUnbound()) return false;
    return !mqttProtectionValid(mqtt) ||
           (!mqtt["enabled"].isUnbound() && !mqtt["enabled"].is<bool>()) ||
           mqttDisabledByMemory(mqtt) || (mqtt["downgraded_by_memory"] | false);
}

// Protected records may travel unchanged with an unrelated Modbus operation.
// A remote replacement must neither erase nor manufacture local protection.
bool managedMqttUpdateAllowed(JsonVariantConst current, JsonVariantConst next) {
    if (!managedMqttProtected(current) && !managedMqttProtected(next)) return true;
    return mqttProtectionValid(next) && next["enabled"].is<bool>() &&
           current["enabled"].is<bool>() && current == next;
}

bool fail(JsonDocument& output, const char* code, String& error, const char* detail = nullptr) {
    output.clear();
    output["success"] = false;
    output["code"] = code;
    error = detail ? detail : code;
    output["error"] = error;
    return false;
}

#ifndef UNIT_TEST
class MigrationWorkerBudget {
    bool suspended_ = false;
    bool optionalSuspended_ = false;
    bool mqttStopped_ = false;
public:
    MigrationWorkerBudget() {
#if FASTBEE_ENABLE_PERIPH_EXEC
        if (MemoryBudget::dram8Free() < 40960) {
            suspended_ = PeriphExecManager::getInstance().suspendWorkersForMemory();
            optionalSuspended_ = PeripheralManager::getInstance().suspendOptionalForMemory() > 0;
#if FASTBEE_ENABLE_MQTT
            FastBeeFramework* fw = FastBeeFramework::getInstance();
            ProtocolManager* protocols = fw ? fw->getProtocolManager() : nullptr;
            if (protocols) mqttStopped_ = protocols->suspendMQTTForMigration();
#endif
        }
#endif
    }
    ~MigrationWorkerBudget() {
#if FASTBEE_ENABLE_PERIPH_EXEC
        if (optionalSuspended_) PeripheralManager::getInstance().restoreOptionalAfterMemory();
        if (suspended_) PeriphExecManager::getInstance().resumeWorkersAfterMemory();
#if FASTBEE_ENABLE_MQTT
        if (mqttStopped_) {
            FastBeeFramework* fw = FastBeeFramework::getInstance();
            ProtocolManager* protocols = fw ? fw->getProtocolManager() : nullptr;
            if (protocols) protocols->resumeMQTTAfterMigration();
        }
#endif
#endif
    }
    MigrationWorkerBudget(const MigrationWorkerBudget&) = delete;
    MigrationWorkerBudget& operator=(const MigrationWorkerBudget&) = delete;
};
#endif

bool maskedSecret(JsonVariantConst value) {
    const char* text = value.as<const char*>();
    if (!text) return false;
    const size_t length = std::strlen(text);
    if (length < 3) return false;
    for (size_t i = 0; i < length; ++i) if (text[i] != '*') return false;
    return true;
}

bool secretsMaskedRecursive(JsonVariantConst value, const char* const* secrets, size_t count) {
    if (!count) return true;
    if (value.is<JsonObjectConst>()) {
        for (JsonPairConst field : value.as<JsonObjectConst>()) {
            for (size_t i = 0; i < count; ++i) {
                if (field.key() == secrets[i] && !maskedSecret(field.value())) return false;
            }
            if (!secretsMaskedRecursive(field.value(), secrets, count)) return false;
        }
    } else if (value.is<JsonArrayConst>()) {
        for (JsonVariantConst child : value.as<JsonArrayConst>()) {
            if (!secretsMaskedRecursive(child, secrets, count)) return false;
        }
    }
    return true;
}

bool configuredMarker(JsonString key, const char* const* secrets, size_t count) {
    constexpr char suffix[] = "Configured";
    constexpr size_t length = sizeof(suffix) - 1;
    if (key.size() < length) return false;
    const size_t prefix = key.size() - length;
    if (std::memcmp(key.c_str() + prefix, suffix, length)) return false;
    if (key == "secretConfigured") return true;
    for (size_t i = 0; i < count; ++i) {
        if (std::strlen(secrets[i]) == prefix && !std::memcmp(key.c_str(), secrets[i], prefix)) return true;
    }
    return false;
}

void stripConfiguredRecursive(JsonVariant value, const char* const* secrets, size_t count) {
    JsonObject object = value.as<JsonObject>();
    if (!object.isNull()) {
        // Advance past the key/value pair before releasing its slots. Do not
        // allocate strings or a removal list at every level of the document.
        for (auto it = object.begin(); it != object.end();) {
            auto field = it;
            ++it;
            if (configuredMarker(field->key(), secrets, count)) object.remove(field);
            else stripConfiguredRecursive(field->value(), secrets, count);
        }
    } else {
        for (JsonVariant child : value.as<JsonArray>()) stripConfiguredRecursive(child, secrets, count);
    }
}

int sectionRank(const char* section) {
    if (!std::strcmp(section, "features")) return 0;
    if (!std::strcmp(section, "peripherals")) return 1;
    if (!std::strcmp(section, "protocol") || !std::strcmp(section, "modbus")) return 2;
    if (!std::strcmp(section, "ruleScripts")) return 3;
    if (!std::strcmp(section, "periphExec")) return 4;
    if (!std::strcmp(section, "screenPanel")) return 5;
    if (!std::strcmp(section, "weather")) return 6;
    if (!std::strcmp(section, "irKeys")) return 7;
    if (!std::strcmp(section, "rfKeys")) return 8;
    if (!std::strcmp(section, "sdRecorder")) return 9;
    if (!std::strcmp(section, "device")) return 10;
    return 5;
}

#ifndef UNIT_TEST
String storageFileRevision(const String& path) {
    String selected;
    for (size_t candidate = 0; candidate < 2; ++candidate) {
        const String pathCandidate = candidate == 0 ? path : path + ".bak";
        File file = LittleFS.open(pathCandidate, FILE_READ);
        if (!file || file.size() > ManagedConfigApplyService::kMaxAggregateBytes) {
            file.close();
            continue;
        }
        JsonDocument filter;
        filter.to<JsonObject>();
        JsonDocument projected;
        const DeserializationError parseError = deserializeJson(
            projected, file, DeserializationOption::Filter(filter));
        file.close();
        if (parseError || !projected.is<JsonObject>()) continue;
        selected = pathCandidate;
        break;
    }
    if (selected.isEmpty()) return "";

    return ManagedConfigRevision::sha256File(selected);
}
#endif

struct SnapshotValue {
    ManagedConfigSectionAdapter* adapter = nullptr;
    JsonDocument value;
    String hash;
};

bool readConsistentValues(const std::vector<ManagedConfigSectionAdapter*>& adapters,
                          const std::vector<String>& selected,
                          std::vector<SnapshotValue>& values, String& error) {
    size_t aggregate = 0;
    values.clear();
    values.reserve(selected.empty() ? adapters.size() : selected.size());
    for (auto* adapter : adapters) {
        if (!selected.empty() && std::find(selected.begin(), selected.end(),
                                          String(adapter->section())) == selected.end()) continue;
        SnapshotValue entry;
        entry.adapter = adapter;
#ifndef UNIT_TEST
        entry.value = FastBee::makeJsonDocument();
#endif
        if (!adapter->readRedacted(entry.value, error) || entry.value.overflowed() ||
            !entry.value.is<JsonObject>()) {
            error = String(adapter->section()) + ":" + (error.isEmpty() ? String("CONFIG_READ_FAILED") : error);
            return false;
        }
        const size_t bytes = measureJson(entry.value);
        if (bytes > ManagedConfigApplyService::kMaxAggregateBytes - aggregate) {
            error = "QUOTA_EXCEEDED";
            return false;
        }
        aggregate += bytes;
        entry.hash = adapter->revision(entry.value, error);
        if (entry.hash.length() != 64) {
            error = "CONFIG_READ_FAILED";
            return false;
        }
        values.push_back(std::move(entry));
    }
    for (const auto& requested : selected) {
        bool found = false;
        for (const auto& entry : values) found = found || requested == entry.adapter->section();
        if (!found) {
            error = "INVALID_ARGUMENT";
            return false;
        }
    }
    return true;
}

String revisionFromValues(const std::vector<SnapshotValue>& values) {
    std::vector<std::pair<String, String>> hashes;
    hashes.reserve(values.size());
    for (const auto& entry : values) hashes.emplace_back(entry.adapter->section(), entry.hash);
    return ManagedConfigRevision::globalRevision(hashes);
}

} // namespace

#ifndef UNIT_TEST
namespace {

void redactSecrets(JsonVariant value, const std::vector<const char*>& secrets) {
    if (secrets.empty()) return;
    if (value.is<JsonObject>()) {
        std::vector<std::pair<String, bool>> configured;
        for (JsonPair field : value.as<JsonObject>()) {
            for (const char* secret : secrets) {
                if (std::strcmp(field.key().c_str(), secret)) continue;
                const bool present = std::strlen(field.value() | "") > 0;
                field.value().set(present ? FastBee::ProtocolSecret::MASK : "");
                configured.emplace_back(String(secret) + "Configured", present);
            }
            redactSecrets(field.value(), secrets);
        }
        for (const auto& item : configured) value[item.first] = item.second;
    } else if (value.is<JsonArray>()) {
        for (JsonVariant child : value.as<JsonArray>()) redactSecrets(child, secrets);
    }
}

void restoreMaskedSecrets(JsonVariant candidate, JsonVariantConst current,
                          const std::vector<const char*>& secrets) {
    if (candidate.is<JsonObject>()) {
        for (JsonPair field : candidate.as<JsonObject>()) {
            for (const char* secret : secrets) {
                if (field.key() == secret && maskedSecret(field.value())) {
                    field.value().set(current[field.key()]);
                }
            }
            restoreMaskedSecrets(field.value(), current[field.key()], secrets);
        }
    } else if (candidate.is<JsonArray>()) {
        size_t index = 0;
        for (JsonVariant child : candidate.as<JsonArray>()) {
            restoreMaskedSecrets(child, current[index++], secrets);
        }
    }
}

bool jsonSubset(JsonVariantConst expected, JsonVariantConst actual) {
    if (expected.is<JsonObjectConst>()) {
        if (!actual.is<JsonObjectConst>()) return false;
        for (JsonPairConst field : expected.as<JsonObjectConst>()) {
            if (!jsonSubset(field.value(), actual[field.key()])) return false;
        }
        return true;
    }
    if (expected.is<JsonArrayConst>()) {
        if (!actual.is<JsonArrayConst>() || expected.size() != actual.size()) return false;
        size_t index = 0;
        for (JsonVariantConst child : expected.as<JsonArrayConst>()) {
            if (!jsonSubset(child, actual[index++])) return false;
        }
        return true;
    }
    return expected == actual;
}

class StorageSectionAdapter : public ManagedConfigSectionAdapter {
public:
    StorageSectionAdapter(const char* name, const char* path, bool readOnly,
                          std::vector<const char*> dependencies,
                          std::vector<const char*> secrets)
        : name_(name), path_(path), readOnly_(readOnly),
          dependencies_(std::move(dependencies)), secrets_(std::move(secrets)) {}

    const char* section() const override { return name_; }
    uint32_t schemaVersion() const override { return 1; }
    bool readOnly() const override { return readOnly_; }

    bool readRedacted(JsonDocument& output, String& error) override {
        if (!readRaw(output, error)) return false;
        redactSecrets(output.as<JsonVariant>(), secrets_);
        return !output.overflowed();
    }

    String revision(JsonVariantConst value, String& error) override {
        if (secrets_.empty() && !path_.isEmpty()) {
            const String rawRevision = storageFileRevision(path_);
            if (!rawRevision.isEmpty()) return rawRevision;
        }
        return ManagedConfigSectionAdapter::revision(value, error);
    }

    String revision(String& error) override {
        if (secrets_.empty() && !path_.isEmpty()) {
            const String rawRevision = storageFileRevision(path_);
            if (!rawRevision.isEmpty()) return rawRevision;
        }
        return ManagedConfigSectionAdapter::revision(error);
    }

    bool validate(JsonVariantConst candidate, String& error) override {
        if (!candidate.is<JsonObjectConst>()) {
            error = "CONFIG_OBJECT_REQUIRED";
            return false;
        }
        for (JsonPairConst field : candidate.as<JsonObjectConst>()) {
            if (String(field.key().c_str()).endsWith("Configured")) {
                error = "CONFIG_DERIVED_FIELD";
                return false;
            }
        }
        return validateSection(candidate, error);
    }

    bool preflight(JsonVariantConst candidate, ManagedPreflightResult& result,
                   String& error) override {
        result = ManagedPreflightResult();
        return preflightSection(candidate, result, error);
    }

    ManagedAdapterApplyResult apply(JsonVariantConst candidate, String& error) override {
        return applySection(candidate, error);
    }

    bool readback(JsonVariantConst expected, String& error) override {
        JsonDocument actual;
        JsonDocument wanted;
        if (!readRedacted(actual, error) || !wanted.set(expected)) {
            error = "READBACK_FAILED";
            return false;
        }
        FastBee::stripManagedSecretReadbackFields(wanted.as<JsonVariant>(), secrets_.data(), secrets_.size());
        FastBee::stripManagedSecretReadbackFields(actual.as<JsonVariant>(), secrets_.data(), secrets_.size());
        if (!jsonSubset(wanted, actual)) {
            error = "READBACK_MISMATCH";
            return false;
        }
        return true;
    }

    const char* const* dependencies(size_t& count) const override {
        count = dependencies_.size();
        return dependencies_.empty() ? nullptr : dependencies_.data();
    }

    const char* const* secretFields(size_t& count) const override {
        count = secrets_.size();
        return secrets_.empty() ? nullptr : secrets_.data();
    }

    bool readPlain(JsonDocument& output, String& error) override { return readRaw(output, error); }

protected:
    virtual bool validateSection(JsonVariantConst, String&) { return true; }
    virtual bool preflightSection(JsonVariantConst, ManagedPreflightResult&, String&) {
        return true;
    }

    virtual bool readRaw(JsonDocument& output, String& error) {
        output.clear();
        if (!path_.isEmpty() &&
            (LittleFS.exists(path_.c_str()) || LittleFS.exists((path_ + ".bak").c_str()))) {
            if (!ConfigStorage::getInstance().loadJSONConfig(path_, output) ||
                !output.is<JsonObject>()) {
                error = "CONFIG_READ_FAILED";
                return false;
            }
        } else {
            setDefault(output);
        }
        return !output.overflowed();
    }

    bool readRawProjection(JsonDocument& output, JsonDocument& filter, String& error) {
        output.clear();
        if (path_.isEmpty() ||
            (!LittleFS.exists(path_.c_str()) && !LittleFS.exists((path_ + ".bak").c_str()))) {
            setDefault(output);
            return !output.overflowed();
        }
        for (size_t candidate = 0; candidate < 2; ++candidate) {
            const String pathCandidate = candidate == 0 ? path_ : path_ + ".bak";
            File file = LittleFS.open(pathCandidate, FILE_READ);
            if (!file) continue;
            const DeserializationError parseError = deserializeJson(
                output, file, DeserializationOption::Filter(filter));
            file.close();
            if (!parseError && output.is<JsonObject>() && !output.overflowed()) return true;
            output.clear();
        }
        error = "CONFIG_READ_FAILED";
        return false;
    }

    virtual ManagedAdapterApplyResult applySection(JsonVariantConst candidate, String& error) {
        JsonDocument document;
        if (!document.set(candidate) ||
            !ConfigStorage::getInstance().saveImportedJSONConfig(path_, document)) {
            return {ManagedAdapterApplyStatus::SaveFailed, false, "SAVE_FAILED"};
        }
        return {ManagedAdapterApplyStatus::Persisted, false, ""};
    }

    virtual void setDefault(JsonDocument& output) { output.to<JsonObject>(); }

    const char* name_;
    String path_;
    bool readOnly_;
    std::vector<const char*> dependencies_;
    std::vector<const char*> secrets_;
};

class FeatureAdapter final : public StorageSectionAdapter {
public:
    FeatureAdapter() : StorageSectionAdapter("features", "/config/features.json", false,
                                             {}, {}) {}

    // MCP replaces the full baseline, including members that the local UI
    // never edits. Record the exact dependent values before graph validation
    // and before retaining the expected document for readback/recovery.
    static bool normalizeCandidate(JsonDocument& document, String& error) {
        auto& manager = RuntimeFeatureManager::instance();
        RuntimeFeatureManager::UserConfigSnapshot next;
        if (!manager.previewUserConfig(document, next)) {
            error = "MIGRATION_FEATURE_UNAVAILABLE";
            return false;
        }
        JsonObject rows = document["features"].as<JsonObject>();
        for (size_t i = 0; i < manager.featureCount(); ++i) {
            const auto& meta = *manager.getFeatureAt(i);
            if (!meta.compiled || !meta.dependsOn) continue;
            const bool current = manager.isUserEnabled(meta.key);
            const bool effective = next.enabled(i);
            const JsonVariantConst requested = rows[meta.key]["enabled"];
            if (requested.isUnbound() ? current == effective : requested.as<bool>() == effective) continue;
            // Only normalize a carried-over value. Never silently accept a
            // conflicting request to enable a child with its parent off.
            if (!requested.isUnbound() && requested.as<bool>() != current) {
                error = "MIGRATION_FEATURE_UNAVAILABLE";
                return false;
            }
            rows[meta.key]["enabled"] = effective;
        }
        if (!document.overflowed()) return true;
        error = "CONFIG_MEMORY_PRESSURE";
        return false;
    }

    bool readback(JsonVariantConst expected, String& error) override {
        JsonDocument wanted;
        if (!wanted.set(expected)) {
            error = "READBACK_FAILED";
            return false;
        }
        stripFeatureGenerationMetadata(wanted.as<JsonVariant>());
        return StorageSectionAdapter::readback(wanted, error);
    }
protected:
    void setDefault(JsonDocument& output) override {
        output["version"] = 1;
        output["features"].to<JsonObject>();
    }

    bool validateSection(JsonVariantConst candidate, String& error) override {
        if (candidate["version"] != 1 || !candidate["features"].is<JsonObjectConst>()) {
            error = "MIGRATION_FEATURE_SCHEMA";
            return false;
        }
        auto& manager = RuntimeFeatureManager::instance();
        if (!managedCameraAllowed(candidate["features"]["camera"],
                                  manager.isUserEnabled("camera") || manager.matchesDormantCameraChoice(true))) {
            error = "CAMERA_LOCAL_CONFIG_REQUIRED";
            return false;
        }
        for (JsonPairConst row : candidate["features"].as<JsonObjectConst>()) {
            const RuntimeFeatureManager::FeatureMeta* metadata = nullptr;
            for (size_t i = 0; i < manager.featureCount(); ++i) {
                if (!std::strcmp(manager.getFeatureAt(i)->key, row.key().c_str())) {
                    metadata = manager.getFeatureAt(i);
                    break;
                }
            }
            if (row.key().size() != std::strlen(row.key().c_str()) ||
                !row.value().is<JsonObjectConst>() || row.value().size() != 1 || !row.value()["enabled"].is<bool>()) {
                error = "MIGRATION_FEATURE_UNKNOWN";
                return false;
            }
            if (!metadata) {
                if (!std::strcmp(row.key().c_str(), "camera") &&
                    manager.matchesDormantCameraChoice(row.value()["enabled"].as<bool>())) continue;
                if (manager.matchesDormantRadioChoice(row.key().c_str(), row.value()["enabled"].as<bool>())) continue;
                if (manager.matchesDormantExtensionChoice(row.key().c_str(), row.value()["enabled"].as<bool>())) continue;
                error = "MIGRATION_FEATURE_UNKNOWN";
                return false;
            }
            const bool changed = row.value()["enabled"].as<bool>() != manager.isUserEnabled(metadata->key);
            if (changed && manager.isLocalExtension(metadata->key)) {
                error = "LOCAL_CONFIG_REQUIRED";
                return false;
            }
#if FASTBEE_ENABLE_WIFI_CSI
            if (changed && !std::strcmp(metadata->key, "wifiCsi")) {
                error = "WIFI_CSI_LOCAL_CONFIG_REQUIRED";
                return false;
            }
#elif FASTBEE_ENABLE_ESP_NOW
            if (changed && !std::strcmp(metadata->key, "espNow")) {
                error = "ESP_NOW_LOCAL_CONFIG_REQUIRED";
                return false;
            }
#endif
            if (changed && (!metadata->compiled || (!metadata->displayName && metadata->dependsOn &&
                    !candidate["features"][metadata->dependsOn]["enabled"].is<bool>()))) {
                error = "MIGRATION_FEATURE_UNAVAILABLE";
                return false;
            }
        }
        return true;
    }

    // Probe the same live document that apply needs. Future device buffers may
    // live in PSRAM, and retiring owners may still hold their entire allocation.
    static bool prepareFeatureWrite(JsonVariantConst candidate, JsonDocument& document) {
        return document.set(candidate) &&
               MemoryBudget::dram8Free() >= MemoryBudget::GUARD8_SEVERE_DRAM_FREE &&
               MemoryBudget::dram8Largest() >= MemoryBudget::GUARD8_SEVERE_LARGEST_BLOCK;
    }

    bool preflightSection(JsonVariantConst candidate, ManagedPreflightResult& result,
                          String& error) override {
        JsonDocument requested;
        if (!prepareFeatureWrite(candidate, requested)) {
            error = "CONFIG_MEMORY_PRESSURE";
            result.allowed = false;
            result.error = error;
            return false;
        }
        result.pendingRestart = true;
        return true;
    }

    ManagedAdapterApplyResult applySection(JsonVariantConst candidate, String& error) override {
        JsonDocument document;
        if (!prepareFeatureWrite(candidate, document)) {
            return {ManagedAdapterApplyStatus::SaveFailed, false, "CONFIG_MEMORY_PRESSURE"};
        }
        auto& manager = RuntimeFeatureManager::instance();
        // Rollback also enters the adapter directly. Recheck local-only and
        // unavailable choices against the current snapshot before saving.
        if (!validateSection(candidate, error) || !normalizeCandidate(document, error)) {
            return {ManagedAdapterApplyStatus::Rejected, false, error};
        }
        RuntimeFeatureManager::UserConfigSnapshot previous;
        const auto saved = manager.updateAndSave(document, &previous);
        if (saved != RuntimeFeatureManager::ConfigUpdateResult::SAVED) {
            error = saved == RuntimeFeatureManager::ConfigUpdateResult::NO_VALID_ENTRIES
                ? "INVALID_ARGUMENT" : "SAVE_FAILED";
            return {ManagedAdapterApplyStatus::SaveFailed, true, error};
        }
        return {ManagedAdapterApplyStatus::PendingRestart, true, ""};
    }
};

class PeripheralAdapter final : public StorageSectionAdapter {
public:
    PeripheralAdapter() : StorageSectionAdapter("peripherals", PERIPHERAL_CONFIG_FILE, false,
                                                 {"features"}, {}) {}
protected:
    void setDefault(JsonDocument& output) override { output["peripherals"].to<JsonArray>(); }

    bool validateSection(JsonVariantConst candidate, String& error) override {
        if (candidate.size() != 1 || !candidate["peripherals"].is<JsonArrayConst>() ||
            measureJson(candidate) > 24 * 1024) {
            error = "CONFIG_IMPORT_SCHEMA_OR_SIZE";
            return false;
        }
        return true;
    }

    bool preflightSection(JsonVariantConst candidate, ManagedPreflightResult& result,
                          String& error) override {
        JsonDocument document;
        std::vector<PeripheralConfig> graph;
#if FASTBEE_ENABLE_UART_FRAMES
        reviewVersion_ = 0;
#endif
        std::unique_ptr<PreflightResult> review(new (std::nothrow) PreflightResult);
        if (!document.set(candidate) || !review) {
            error = "CONFIG_MEMORY_PRESSURE";
            result.allowed = false;
            return false;
        }
        PreflightContext context;
        auto& manager = PeripheralManager::getInstance();
        if (!manager.prepareConfigurationImport(document, graph, context, *review, error)) {
            result.allowed = false;
            result.error = error;
            return false;
        }
#if FASTBEE_ENABLE_UART_FRAMES
        // A managed snapshot may echo the same active binding only. The
        // shared importer has already checked identity, pins and frame fields.
        auto& features = RuntimeFeatureManager::instance();
        for (const auto& item : graph) {
            if (!item.enabled || item.type != PeripheralType::UART || !item.params.uart.frame.mode) continue;
            if (!features.isUserEnabled("uartFrames") ||
                (item.params.uart.frame.mode == FastBee::UartFrames::LoRa && !features.isUserEnabled("loraUart"))) {
                result.allowed = false;
                error = "MIGRATION_PERIPHERAL_FEATURE_DISABLED";
                result.error = error;
                return false;
            }
        }
#endif
        reviewVersion_ = manager.getConfigurationReviewVersion();
        result.pendingRestart = true;
        return true;
    }

    ManagedAdapterApplyResult applySection(JsonVariantConst candidate, String& error) override {
        JsonDocument document;
        if (!document.set(candidate) || !reviewVersion_ ||
            !PeripheralManager::getInstance().commitConfigurationImport(document, reviewVersion_, error)) {
            if (error.isEmpty()) error = "SAVE_FAILED";
            return {ManagedAdapterApplyStatus::SaveFailed, true, error};
        }
        return {ManagedAdapterApplyStatus::PendingRestart, true, ""};
    }

private:
    uint64_t reviewVersion_ = 0;
};

class ProtocolAdapter final : public StorageSectionAdapter {
public:
    ProtocolAdapter() : StorageSectionAdapter("protocol", FileSystem::PROTOCOL_CONFIG_FILE, false,
                                               {"peripherals"},
                                               {"password", "mqttSecret", "authCode", "apiKey", "authHeader"}) {}
    void setManager(ProtocolManager* manager) { manager_ = manager; }

    bool writeSecret(const String& secretRef, const String& value, String& error) override {
        const char* field = nullptr;
        if (secretRef == "protocol.mqtt.password") field = "password";
        else if (secretRef == "protocol.mqtt.mqttSecret") field = "mqttSecret";
        else if (secretRef == "protocol.mqtt.authCode") field = "authCode";
        else {
            error = "CAPABILITY_UNSUPPORTED";
            return false;
        }
        JsonDocument document;
        if (!readRaw(document, error)) return false;
        document["mqtt"][field] = value;
        if (!validateProtocolConfigDocument(document, error)) return false;
        if (!ConfigStorage::getInstance().saveProtocolConfig(document)) {
            error = "SAVE_FAILED";
            return false;
        }
        if (manager_ && !managedMqttProtected(document["mqtt"])) manager_->requestMqttRestartAsync();
        return true;
    }

    String revision(JsonVariantConst, String& error) override { return revision(error); }

    String revision(String& error) override {
        static const char* const parts[] = {"version", "mqtt", "modbusRtu"};
        std::vector<std::pair<String, String>> hashes;
        for (const char* part : parts) {
            JsonDocument filter;
            filter[part] = true;
            JsonDocument value;
            if (!readRawProjection(value, filter, error)) return "";
            redactSecrets(value.as<JsonVariant>(), secrets_);
            const String hash = ManagedConfigRevision::sectionHash(value);
            if (hash.length() != 64) return "";
            hashes.emplace_back(part, hash);
        }
        return ManagedConfigRevision::globalRevision(hashes);
    }

protected:
    bool validateSection(JsonVariantConst candidate, String& error) override {
        return validateProtocolConfigDocument(candidate, error);
    }

    bool preflightGraph(JsonVariantConst candidate, JsonVariantConst graph,
                        ManagedPreflightResult& result, String& error) override {
        result = ManagedPreflightResult();
        const auto rtu = candidate["modbusRtu"].as<JsonObjectConst>();
        if (rtu.isNull() || !rtu["enabled"].is<bool>()) {
            JsonDocument filter, existing;
            filter["modbusRtu"] = true;
            if (!readRawProjection(existing, filter, error) ||
                candidate["modbusRtu"] != existing["modbusRtu"].as<JsonVariantConst>()) {
                if (error.isEmpty()) error = "MODBUS_EXPLICIT_ENABLE_REQUIRED";
                result.allowed = false;
                result.error = error;
                return false;
            }
        }
        if (!(rtu["enabled"] | false)) return true;
        const bool serving = rtu["mode"] == "slave";
        auto& features = RuntimeFeatureManager::instance();
        const RuntimeFeatureManager::FeatureMeta* modbus = nullptr;
        for (size_t i = 0; i < features.featureCount(); ++i) {
            if (!std::strcmp(features.getFeatureAt(i)->key, "modbus")) {
                modbus = features.getFeatureAt(i);
                break;
            }
        }
        const bool featureEnabled = graph["features"]["features"]["modbus"]["enabled"] == true;
        const String peripheralId = rtu["peripheralId"] | "";
        bool uartEnabled = false;
        for (JsonObjectConst peripheral : graph["peripherals"]["peripherals"].as<JsonArrayConst>()) {
            if (peripheral["id"] == peripheralId && peripheral["type"] == static_cast<int>(PeripheralType::UART) &&
                peripheral["enabled"] == true && (peripheral["params"]["frameMode"] | 0) == 0)
                uartEnabled = true;
        }
        if (!modbus || !modbus->compiled || !featureEnabled || !uartEnabled ||
            (serving && (!FASTBEE_MODBUS_SLAVE_ENABLE ||
             graph["features"]["features"]["modbusSlave"]["enabled"] != true))) {
            error = "MIGRATION_PROTOCOL_UART_MISSING";
            result.allowed = false;
            result.error = error;
            return false;
        }
        return true;
    }

    ManagedAdapterApplyResult applySection(JsonVariantConst candidate, String& error) override {
        JsonDocument document;
        JsonDocument current;
        if (!document.set(candidate) || !readRaw(current, error)) {
            error = error.isEmpty() ? String("SAVE_FAILED") : error;
            return {ManagedAdapterApplyStatus::SaveFailed, false, error};
        }
        restoreMaskedSecrets(document.as<JsonVariant>(), current, secrets_);
        if (!managedMqttUpdateAllowed(current["mqtt"], document["mqtt"])) {
            error = "MQTT_LOCAL_CONFIG_REQUIRED";
            return {ManagedAdapterApplyStatus::Rejected, false, error};
        }
        const auto before = current["modbusRtu"].as<JsonVariantConst>();
        const auto after = document["modbusRtu"].as<JsonVariantConst>();
        const bool changed = before != after;
        // A missing protocol section can cause section recovery to load an old
        // backup. Require an explicit disabled profile instead of deleting it.
        if (changed && (!after.is<JsonObjectConst>() || !after["enabled"].is<bool>())) {
            error = "MODBUS_EXPLICIT_ENABLE_REQUIRED";
            return {ManagedAdapterApplyStatus::Rejected, false, error};
        }
        // This adapter carries no explicit role confirmation. Do not reactivate
        // dormant commands or publish a new observation to a physical bus.
        if (changed && ((before["mode"] == "slave" && after["mode"] != "slave") ||
                        (after["mode"] == "slave" && (after["enabled"] | true)))) {
            error = "MODBUS_LOCAL_ROLE_REQUIRED";
            return {ManagedAdapterApplyStatus::Rejected, false, error};
        }
#if FASTBEE_ENABLE_MODBUS && FASTBEE_MODBUS_SLAVE_ENABLE
        if (changed) {
            if (!manager_) error = "MODBUS_ROLE_CHANGE_BUSY";
            if (!manager_ || !manager_->persistModbusChange(document, error))
                return {error == "SAVE_FAILED" ? ManagedAdapterApplyStatus::SaveFailed :
                        ManagedAdapterApplyStatus::Rejected, false, error};
        } else
#endif
        if (document.overflowed() ||
            !ConfigStorage::getInstance().saveProtocolConfig(document)) {
            error = "SAVE_FAILED";
            return {ManagedAdapterApplyStatus::SaveFailed, false, error};
        }
        if (manager_) {
            if (!managedMqttProtected(document["mqtt"])) manager_->requestMqttRestartAsync();
#if FASTBEE_ENABLE_MODBUS && !FASTBEE_MODBUS_SLAVE_ENABLE
            if (changed) {
                const bool queued = (document["modbusRtu"]["enabled"] | false)
                    ? manager_->restartModbusDeferred() : manager_->requestModbusStopAsync();
                if (!queued) return {ManagedAdapterApplyStatus::PendingRestart, true, ""};
            }
#endif
        }
        return {ManagedAdapterApplyStatus::Persisted, false, ""};
    }

private:
    ProtocolManager* manager_ = nullptr;
};

class RuleScriptAdapter final : public StorageSectionAdapter {
public:
    RuleScriptAdapter() : StorageSectionAdapter("ruleScripts", RULE_SCRIPT_CONFIG_FILE, !FASTBEE_ENABLE_RULE_SCRIPT,
                                                 {"protocol"}, {}) {}
protected:
    void setDefault(JsonDocument& output) override { output["rules"].to<JsonArray>(); }

    bool readRaw(JsonDocument& output, String& error) override {
        if (!StorageSectionAdapter::readRaw(output, error)) return false;
        if (output["rules"].isNull()) output["rules"].to<JsonArray>();
        return !output.overflowed();
    }

#if FASTBEE_ENABLE_RULE_SCRIPT
    bool validateSection(JsonVariantConst candidate, String& error) override {
        if (measureJson(candidate) > RuleScriptImportMaxBytes) {
            error = "CONFIG_IMPORT_SCHEMA_OR_SIZE";
            return false;
        }
        RuleScriptMap<String, RuleScript> parsed;
        return parseRuleScriptImport<RuleScript, String>(candidate, parsed, error);
    }

    bool preflightSection(JsonVariantConst candidate, ManagedPreflightResult& result,
                          String& error) override {
        if (!ruleScriptCandidateMemory<RuleScriptMap<String, RuleScript>>(candidate, true)) {
            error = "MIGRATION_RULE_SCRIPT_MEMORY";
            result.allowed = false;
            result.error = error;
            return false;
        }
        return true;
    }

    ManagedAdapterApplyResult applySection(JsonVariantConst candidate, String& error) override {
        JsonDocument document;
        if (!document.set(candidate) ||
            !RuleScriptManager::getInstance().importConfiguration(document, error)) {
            if (error.isEmpty()) error = "SAVE_FAILED";
            return {ManagedAdapterApplyStatus::SaveFailed, false, error};
        }
        return {ManagedAdapterApplyStatus::Persisted, false, ""};
    }
#else
    // Retain the stored revision and snapshot, but never fall through to
    // StorageSectionAdapter's generic file writer without the rule validator.
    ManagedAdapterApplyResult applySection(JsonVariantConst, String& error) override {
        error = "CAPABILITY_UNSUPPORTED";
        return {ManagedAdapterApplyStatus::Rejected, false, error};
    }
#endif
};

class PeriphExecAdapter : public StorageSectionAdapter {
public:
    PeriphExecAdapter() : StorageSectionAdapter("periphExec", PERIPH_EXEC_CONFIG_FILE, false,
                                                 {"ruleScripts"}, {}) {}
protected:
    void setDefault(JsonDocument& output) override { output["rules"].to<JsonArray>(); }

    bool validateSection(JsonVariantConst candidate, String& error) override {
        if (!candidate["rules"].is<JsonArrayConst>() ||
            measureJson(candidate) > PeriphExecConfig::kMaxBytes) {
            error = "CONFIG_IMPORT_SCHEMA_OR_SIZE";
            return false;
        }
        return true;
    }

    ManagedAdapterApplyResult applySection(JsonVariantConst candidate, String& error) override {
        const size_t bytes = measureJson(candidate);
        if (!bytes || bytes > ConfigMigration::MaxFileBytes) {
            error = "QUOTA_EXCEEDED";
            return {ManagedAdapterApplyStatus::Rejected, true, error};
        }
        ConfigMigration::Guard guard;
        if (!guard) {
            error = "OPERATION_IN_PROGRESS";
            return {ManagedAdapterApplyStatus::Rejected, true, error};
        }
        ConfigMigration::Storage storage;
        ConfigMigration::Selection selected[] = {{3, static_cast<uint32_t>(bytes)}};
        const String session = ManagedConfigRevision::sectionHash(candidate).substring(0, 32);
        if (session.length() != 32 || !storage.begin(session.c_str(), selected, 1, error)) {
            if (error.isEmpty()) error = "MIGRATION_SLOT_OCCUPIED";
            return {ManagedAdapterApplyStatus::Rejected, true, error};
        }
        String content;
        content.reserve(bytes);
        const bool appended = serializeJson(candidate, content) == bytes &&
            storage.appendText(session.c_str(), 3, content, error);
        bool imported = false;
        if (appended) {
            const String staged = ConfigMigration::Storage::slotPath(3, ConfigMigration::Slot::Candidate);
            imported = PeriphExecManager::getInstance().importConfigurationFile(staged.c_str(), error);
        }
        String discardError;
        const bool discarded = storage.discard(session.c_str(), discardError);
        if (!imported) {
            if (!appended && error.isEmpty()) error = "SAVE_FAILED";
            if (!discarded) error = "OUTCOME_UNKNOWN";
            return {discarded ? ManagedAdapterApplyStatus::SaveFailed : ManagedAdapterApplyStatus::Unknown,
                    true, error};
        }
        if (!discarded) {
            error = discardError.isEmpty() ? String("OUTCOME_UNKNOWN") : discardError;
            return {ManagedAdapterApplyStatus::Unknown, true, error};
        }
        return {ManagedAdapterApplyStatus::PendingRestart, true, ""};
    }
};

class UnavailableExtendedAdapter : public StorageSectionAdapter {
public:
    explicit UnavailableExtendedAdapter(const char* section)
        : StorageSectionAdapter(section, "", true, {}, {}) {}

protected:
    void setDefault(JsonDocument& output) override {
        if (name_ == "screenPanel") {
            output["version"] = 1;
            output["pages"].to<JsonArray>();
            output["cards"].to<JsonArray>();
        } else if (name_ == "weather") {
            output["remoteChannels"].to<JsonArray>();
            output["weatherSources"].to<JsonArray>();
        } else if (name_ == "sdRecorder") {
            output["rules"].to<JsonArray>();
        } else {
            output["keys"].to<JsonArray>();
        }
    }
};

#if FASTBEE_ENABLE_SCREEN_PANEL
class ScreenPanelAdapter final : public StorageSectionAdapter {
public:
    explicit ScreenPanelAdapter(const char* section = "screenPanel")
        : StorageSectionAdapter(section, ScreenPanelManager::CONFIG_FILE, false,
                                {"peripherals", "periphExec"}, {}) {}
protected:
    bool readRaw(JsonDocument& output, String& error) override {
        uint32_t revision = 0;
        bool persisted = false;
        if (!ScreenPanelManager::instance().copyConfig(output, revision, persisted)) {
            error = "CONFIG_READ_FAILED";
            return false;
        }
#if FASTBEE_SCREEN_DESKTOP_EDIT
        return FastBee::Screen::projectPhoto(output);
#else
        return !output.overflowed();
#endif
    }

#if FASTBEE_SCREEN_DESKTOP_EDIT
    bool resolvePhoto(JsonVariantConst input, JsonDocument& layout, uint32_t& revision, String& error) {
        JsonDocument current;
        bool persisted;
        if (!ScreenPanelManager::instance().copyConfig(current, revision, persisted) || !layout.set(input)) {
            error = "CONFIG_READ_FAILED";
            return false;
        }
        if (!FastBee::Screen::restoreLocalPhoto(layout, current.as<JsonVariantConst>())) {
            error = "SCREEN_LOCAL_BACKGROUND_REQUIRED";
            return false;
        }
        return true;
    }
#endif

    bool validateSection(JsonVariantConst candidate, String& error) override {
#if FASTBEE_SCREEN_DESKTOP_EDIT
        JsonDocument layout;
        uint32_t revision;
        if (!resolvePhoto(candidate, layout, revision, error)) return false;
        candidate = layout.as<JsonVariantConst>();
#endif
        JsonDocument normalized;
        return ScreenPanelManager::instance().validateCandidate(candidate, normalized, error);
    }

    ManagedAdapterApplyResult applySection(JsonVariantConst candidate, String& error) override {
        uint32_t revision = ScreenPanelManager::instance().revision();
#if FASTBEE_SCREEN_DESKTOP_EDIT
        JsonDocument layout;
        if (!resolvePhoto(candidate, layout, revision, error))
            return {ManagedAdapterApplyStatus::SaveFailed, false, error};
        candidate = layout.as<JsonVariantConst>();
#endif
        const auto saved = ScreenPanelManager::instance().saveConfig(candidate, revision, error);
        if (saved != ScreenPanelManager::SaveResult::SAVED) {
            if (error.isEmpty()) error = saved == ScreenPanelManager::SaveResult::REVISION_CONFLICT
                ? "CONFIG_REVISION_CONFLICT" : "SAVE_FAILED";
            return {ManagedAdapterApplyStatus::SaveFailed, false, error};
        }
        return {ManagedAdapterApplyStatus::Persisted, false, ""};
    }
};
#else
using ScreenPanelAdapter = UnavailableExtendedAdapter;
#endif

#if FASTBEE_ENABLE_REMOTE_RESOURCES
class WeatherAdapter final : public StorageSectionAdapter {
public:
    explicit WeatherAdapter(const char* section = "weather")
        : StorageSectionAdapter(section, "", false, {}, {"apiKey"}) {}

    bool readPlain(JsonDocument& output, String& error) override {
        JsonObject root = output.to<JsonObject>();
        RemoteResourceManager::instance().getConfigPlain(root);
        return !output.overflowed();
    }

    bool writeSecret(const String& secretRef, const String& value, String& error) override {
        if (!secretRef.startsWith("weather.sources.") || !secretRef.endsWith(".apiKey")) {
            error = "CAPABILITY_UNSUPPORTED";
            return false;
        }
        const String id = secretRef.substring(16, secretRef.length() - 7);
        if (id.isEmpty()) {
            error = "CAPABILITY_UNSUPPORTED";
            return false;
        }
        JsonDocument document;
        if (!readPlain(document, error)) return false;
        bool found = false;
        for (JsonObject source : document["weatherSources"].as<JsonArray>()) {
            if (source["id"] == id) {
                source["apiKey"] = value;
                found = true;
            }
        }
        if (!found) {
            error = "CAPABILITY_UNSUPPORTED";
            return false;
        }
        JsonDocument revision;
        RemoteResourceManager::instance().getScreenWeather(revision.to<JsonObject>());
        document["expectedWeatherRevision"] = revision["revision"].as<uint32_t>();
        return RemoteResourceManager::instance().saveConfig(document, error);
    }

protected:
    bool readRaw(JsonDocument& output, String& error) override {
        JsonObject root = output.to<JsonObject>();
        RemoteResourceManager::instance().getConfig(root);
        output.remove("capabilities");
        (void)error;
        return !output.overflowed();
    }

    bool validateSection(JsonVariantConst candidate, String& error) override {
        std::string validation;
        const bool valid = RemoteResourceModel::validate(candidate, validation);
        if (!valid) error = validation.c_str();
        return valid;
    }

    ManagedAdapterApplyResult applySection(JsonVariantConst candidate, String& error) override {
        JsonDocument document;
        JsonDocument current;
        if (!document.set(candidate) || !readPlain(current, error)) {
            if (error.isEmpty()) error = "SAVE_FAILED";
            return {ManagedAdapterApplyStatus::SaveFailed, false, error};
        }
        for (JsonObject source : document["weatherSources"].as<JsonArray>()) {
            if (!maskedSecret(source["apiKey"])) continue;
            bool restored = false;
            for (JsonObjectConst previous : current["weatherSources"].as<JsonArrayConst>()) {
                if (source["id"] != previous["id"]) continue;
                source["apiKey"] = previous["apiKey"];
                restored = true;
                break;
            }
            if (!restored) return {ManagedAdapterApplyStatus::SaveFailed, false, "SECRET_REQUIRED"};
        }
        JsonDocument revision;
        RemoteResourceManager::instance().getScreenWeather(revision.to<JsonObject>());
        document["expectedWeatherRevision"] = revision["revision"].as<uint32_t>();
        if (document.overflowed() || !RemoteResourceManager::instance().saveConfig(document, error)) {
            if (error.isEmpty()) error = "SAVE_FAILED";
            return {ManagedAdapterApplyStatus::SaveFailed, false, error};
        }
        return {ManagedAdapterApplyStatus::Persisted, false, ""};
    }
};
#else
using WeatherAdapter = UnavailableExtendedAdapter;
#endif

class KeyStorageAdapter : public StorageSectionAdapter {
public:
    KeyStorageAdapter(const char* name, bool infrared)
        : StorageSectionAdapter(name, "", false, {}, {}), infrared_(infrared) {}

    bool readback(JsonVariantConst expected, String& error) override {
        JsonDocument actual;
        JsonDocument wanted;
        if (!readRedacted(actual, error) || !wanted.set(expected)) {
            error = "READBACK_FAILED";
            return false;
        }
        JsonDocument normalizedActual;
        JsonDocument normalizedExpected;
        if (!FastBee::validateExtendedKeyPatch(actual, infrared_, normalizedActual, error) ||
            !FastBee::validateExtendedKeyPatch(wanted, infrared_, normalizedExpected, error)) {
            error = "READBACK_MISMATCH";
            return false;
        }
        if (!jsonSubset(normalizedExpected, normalizedActual)) {
            error = "READBACK_MISMATCH";
            return false;
        }
        return true;
    }

protected:
    virtual bool readKeys(JsonDocument& output, String& error) = 0;
    virtual bool replaceKeys(const String& jsonArray, String& error) = 0;

    bool readRaw(JsonDocument& output, String& error) override { return readKeys(output, error); }

    void setDefault(JsonDocument& output) override { output["keys"].to<JsonArray>(); }

    bool validateSection(JsonVariantConst candidate, String& error) override {
        JsonDocument normalized;
        return FastBee::validateExtendedKeyPatch(candidate, infrared_, normalized, error);
    }

    ManagedAdapterApplyResult applySection(JsonVariantConst candidate, String& error) override {
        String json;
        if (!serializeJson(candidate["keys"], json)) {
            error = "SAVE_FAILED";
            return {ManagedAdapterApplyStatus::SaveFailed, false, error};
        }
        if (!replaceKeys(json, error)) {
            if (error.isEmpty()) error = "SAVE_FAILED";
            return {ManagedAdapterApplyStatus::SaveFailed, false, error};
        }
        return {ManagedAdapterApplyStatus::Persisted, false, ""};
    }

    const bool infrared_;
};

#if FASTBEE_ENABLE_IR_REMOTE
class IrKeysAdapter final : public KeyStorageAdapter {
public:
    explicit IrKeysAdapter(const char* section = "irKeys") : KeyStorageAdapter(section, true) {
        path_ = PERIPH_EXEC_CONFIG_FILE;
    }
protected:
    bool readKeys(JsonDocument& output, String& error) override {
        JsonDocument filter;
        filter["irKeys"] = true;
        JsonDocument source;
        if (!readRawProjection(source, filter, error)) return false;
        return FastBee::projectIrKeysConfig(source, output, error);
    }

    bool replaceKeys(const String& jsonArray, String& error) override {
        return IRRemoteDriver::getInstance().replaceKeys(jsonArray, error);
    }
};
#else
using IrKeysAdapter = UnavailableExtendedAdapter;
#endif

#if FASTBEE_ENABLE_RF_LEARN
class RfKeysAdapter final : public KeyStorageAdapter {
public:
    explicit RfKeysAdapter(const char* section = "rfKeys") : KeyStorageAdapter(section, false) {}
protected:
    bool readKeys(JsonDocument& output, String& error) override {
        constexpr const char* path = "/config/rf_keys.json";
        if (!LittleFS.exists(path)) {
            output["keys"].to<JsonArray>();
            return !output.overflowed();
        }
        JsonDocument source;
        if (!ConfigStorage::getInstance().loadJSONConfig(path, source)) {
            error = "CONFIG_READ_FAILED";
            return false;
        }
        return FastBee::projectRfKeysConfig(source, output, error);
    }

    bool replaceKeys(const String& jsonArray, String& error) override {
        return RFLearnDriver::getInstance().replaceKeys(jsonArray, error);
    }
};
#else
using RfKeysAdapter = UnavailableExtendedAdapter;
#endif

class SdRecorderAdapter final : public PeriphExecAdapter {
public:
    explicit SdRecorderAdapter(const char* section = "sdRecorder") { name_ = section; }

protected:
    bool readRaw(JsonDocument& output, String& error) override {
        JsonDocument filter;
        JsonObject rule = filter["rules"].add<JsonObject>();
        rule["id"] = true;
        rule["enabled"] = true;
        JsonObject action = rule["actions"].add<JsonObject>();
        action["actionType"] = true;
        action["actionValue"] = true;
        JsonDocument source;
        if (!readRawProjection(source, filter, error)) return false;
        return FastBee::projectSdRecorderConfig(source, output, error);
    }

    void setDefault(JsonDocument& output) override { output["rules"].to<JsonArray>(); }

    bool validateSection(JsonVariantConst candidate, String& error) override {
        JsonDocument source;
        JsonDocument updated;
        if (!StorageSectionAdapter::readRaw(source, error)) return false;
        return FastBee::applySdRecorderConfig(source, candidate, updated, error);
    }

    ManagedAdapterApplyResult applySection(JsonVariantConst candidate, String& error) override {
        JsonDocument source;
        JsonDocument updated;
        if (!StorageSectionAdapter::readRaw(source, error) ||
            !FastBee::applySdRecorderConfig(source, candidate, updated, error)) {
            if (error.isEmpty()) error = "SAVE_FAILED";
            return {ManagedAdapterApplyStatus::SaveFailed, true, error};
        }
        return PeriphExecAdapter::applySection(updated, error);
    }
};

class NetworkAdapter final : public StorageSectionAdapter {
public:
    NetworkAdapter() : StorageSectionAdapter("network", FileSystem::NETWORK_CONFIG_FILE, false, {},
                       {"password", "staPassword", "wifiPassword", "apPassword", "enterprisePassword", "pin"}) {}

    void setManager(FBNetworkManager* manager) { manager_ = manager; }

    bool writeSecret(const String& secretRef, const String& value, String& error) override {
        JsonDocument document;
        if (!readRaw(document, error)) return false;
        if (secretRef == "network.staPassword") document["staPassword"] = value;
        else if (secretRef == "network.apPassword") document["apPassword"] = value;
        else if (secretRef.startsWith("network.networks.")) {
            const int separator = secretRef.indexOf('.', 17);
            if (separator < 0 || secretRef.substring(separator + 1) != "password") {
                error = "CAPABILITY_UNSUPPORTED";
                return false;
            }
            const String indexText = secretRef.substring(17, separator);
            for (char c : indexText) if (!isdigit(static_cast<unsigned char>(c))) {
                error = "CAPABILITY_UNSUPPORTED";
                return false;
            }
            const size_t index = static_cast<size_t>(indexText.toInt());
            if (index >= document["networks"].size()) {
                error = "CAPABILITY_UNSUPPORTED";
                return false;
            }
            document["networks"][index]["password"] = value;
        } else {
            error = "CAPABILITY_UNSUPPORTED";
            return false;
        }
        return apply(document, error);
    }

protected:
    bool validateSection(JsonVariantConst candidate, String& error) override {
        WiFiConfig config;
        return FastBee::parseManagedNetworkConfig(candidate, config, error);
    }

    bool preflightSection(JsonVariantConst candidate, ManagedPreflightResult& result,
                          String& error) override {
        WiFiConfig config;
        if (!FastBee::parseManagedNetworkConfig(candidate, config, error)) {
            result.allowed = false;
            result.error = error;
            return false;
        }
        result.pendingRestart = true;
        return true;
    }

    ManagedAdapterApplyResult applySection(JsonVariantConst candidate, String& error) override {
        JsonDocument document;
        JsonDocument current;
        if (!document.set(candidate) || !readRaw(current, error)) {
            if (error.isEmpty()) error = "SAVE_FAILED";
            return {ManagedAdapterApplyStatus::SaveFailed, true, error};
        }
        restoreMaskedSecrets(document.as<JsonVariant>(), current, secrets_);
        WiFiConfig config;
        if (!FastBee::parseManagedNetworkConfig(document, config, error) || !manager_) {
            if (error.isEmpty()) error = "DEVICE_CHANNEL_UNAVAILABLE";
            return {ManagedAdapterApplyStatus::SaveFailed, true, error};
        }
        String resourceError;
        if (!manager_->updateConfig(config, true, &resourceError)) {
            error = resourceError.isEmpty() ? String("SAVE_FAILED") : resourceError;
            return {ManagedAdapterApplyStatus::SaveFailed, true, error};
        }
        return {ManagedAdapterApplyStatus::PendingRestart, true, ""};
    }

private:
    bool apply(JsonDocument& document, String& error) {
        WiFiConfig config;
        if (!FastBee::parseManagedNetworkConfig(document, config, error) || !manager_) {
            if (error.isEmpty()) error = "DEVICE_CHANNEL_UNAVAILABLE";
            return false;
        }
        String resourceError;
        if (!manager_->updateConfig(config, true, &resourceError)) {
            error = resourceError.isEmpty() ? String("SAVE_FAILED") : resourceError;
            return false;
        }
        return true;
    }

    FBNetworkManager* manager_ = nullptr;
};

#if FASTBEE_ENABLE_AI
class AiKeyAdapter final : public StorageSectionAdapter {
public:
    explicit AiKeyAdapter(const char* section = "aiKey")
        : StorageSectionAdapter(section, "", false, {}, {"apiKey"}) {}

    bool writeSecret(const String& secretRef, const String& value, String& error) override {
        if (secretRef != "ai.apiKey") {
            error = "CAPABILITY_UNSUPPORTED";
            return false;
        }
        AiConfig config;
        AiConfigStore store;
        if (!store.load(config, error)) return false;
        config.apiKey = value;
        return store.saveProvider(config, error);
    }

protected:
    void setDefault(JsonDocument& output) override {
        output["available"] = false;
        output["secretConfigured"] = false;
    }

    bool readRaw(JsonDocument& output, String& error) override {
        AiConfig config;
        AiConfigStore store;
        if (!store.load(config, error)) return false;
        output["available"] = true;
        output["baseUrl"] = config.baseUrl;
        output["model"] = config.model;
        output["mcpBaseUrl"] = config.mcpBaseUrl;
        output["apiKey"] = config.apiKey;
        output["secretConfigured"] = !config.apiKey.isEmpty();
        return !output.overflowed();
    }

    bool readPlain(JsonDocument& output, String& error) override { return readRaw(output, error); }

    bool validateSection(JsonVariantConst candidate, String& error) override {
        AiConfig config;
        AiConfigStore store;
        config.baseUrl = candidate["baseUrl"] | config.baseUrl;
        config.model = candidate["model"] | config.model;
        config.mcpBaseUrl = candidate["mcpBaseUrl"] | config.mcpBaseUrl;
        config.apiKey = candidate["apiKey"] | "";
        return store.validateProvider(config, error) && store.validateMcpBaseUrl(config.mcpBaseUrl, error);
    }

    ManagedAdapterApplyResult applySection(JsonVariantConst candidate, String& error) override {
        JsonDocument current;
        if (!readPlain(current, error)) return {ManagedAdapterApplyStatus::SaveFailed, false, error};
        JsonDocument document;
        if (!document.set(candidate)) return {ManagedAdapterApplyStatus::SaveFailed, false, "SAVE_FAILED"};
        restoreMaskedSecrets(document.as<JsonVariant>(), current, secrets_);
        AiConfig config;
        config.baseUrl = document["baseUrl"] | config.baseUrl;
        config.model = document["model"] | config.model;
        if (document["mcpBaseUrl"].is<String>()) {
            config.mcpBaseUrl = document["mcpBaseUrl"].as<String>();
        } else if (current["mcpBaseUrl"].is<String>()) {
            config.mcpBaseUrl = current["mcpBaseUrl"].as<String>();
        }
        config.apiKey = document["apiKey"] | "";
        AiConfigStore store;
        if (!store.saveProvider(config, error)) {
            if (error.isEmpty()) error = "SAVE_FAILED";
            return {ManagedAdapterApplyStatus::SaveFailed, false, error};
        }
        return {ManagedAdapterApplyStatus::Persisted, false, ""};
    }
};
#else
using AiKeyAdapter = UnavailableExtendedAdapter;
#endif

/**
 * 设备信息分节（可写）：只允许展示/时间/日志字段经 MCP 草案变更；身份、产品、
 * 账号绑定与开发者模式必须与当前值一致（生产 DeviceConfigValidation 契约）。
 * 嵌套 AI Key 在快照中移除，应用设备字段时保留目标 AI 子对象。
 */
class DeviceAdapter final : public StorageSectionAdapter {
public:
    DeviceAdapter() : StorageSectionAdapter("device", FileSystem::DEVICE_CONFIG_FILE, false, {}, {}) {}
    bool readRedacted(JsonDocument& output, String& error) override {
        if (!readRaw(output, error)) return false;
        FastBee::redactDeviceConfigSecrets(output.as<JsonObject>());
        return !output.overflowed();
    }
protected:
    void setDefault(JsonDocument& output) override { output.to<JsonObject>(); }

    bool validateSection(JsonVariantConst candidate, String& error) override {
        JsonDocument current;
        if (!readRaw(current, error)) return false;
        FastBee::redactDeviceConfigSecrets(current.as<JsonObject>());
        const char* validation = FastBee::validateDeviceSectionCandidate(
            candidate.as<JsonObjectConst>(), current.as<JsonObjectConst>());
        if (validation) {
            error = validation;
            return false;
        }
        return true;
    }

    ManagedAdapterApplyResult applySection(JsonVariantConst candidate, String& error) override {
        JsonDocument document;
        JsonDocument current;
        if (!document.set(candidate) || !readRaw(current, error)) {
            if (error.isEmpty()) error = "SAVE_FAILED";
            return {ManagedAdapterApplyStatus::SaveFailed, false, error};
        }
        if (current["ai"].is<JsonObject>()) document["ai"].set(current["ai"]);
        else FastBee::redactDeviceConfigSecrets(document.as<JsonObject>());
        if (document.overflowed() ||
            !ConfigStorage::getInstance().saveImportedJSONConfig(path_, document)) {
            error = "SAVE_FAILED";
            return {ManagedAdapterApplyStatus::SaveFailed, false, error};
        }
        return {ManagedAdapterApplyStatus::Persisted, false, ""};
    }
};

} // namespace

struct ManagedConfigApplyService::DefaultAdapters {
    FeatureAdapter features;
    PeripheralAdapter peripherals;
    ProtocolAdapter protocol;
    RuleScriptAdapter ruleScripts;
    PeriphExecAdapter periphExec;
    ScreenPanelAdapter screenPanel{"screenPanel"};
    WeatherAdapter weather{"weather"};
    IrKeysAdapter irKeys{"irKeys"};
    RfKeysAdapter rfKeys{"rfKeys"};
    SdRecorderAdapter sdRecorder{"sdRecorder"};
    NetworkAdapter network;
    AiKeyAdapter aiKey{"aiKey"};
    DeviceAdapter device;
};

void ManagedConfigApplyService::registerDefaultAdapters() {
    registerAdapter(&defaults_->features);
    registerAdapter(&defaults_->peripherals);
    registerAdapter(&defaults_->protocol);
    registerAdapter(&defaults_->ruleScripts);
    registerAdapter(&defaults_->periphExec);
    registerAdapter(&defaults_->screenPanel);
    registerAdapter(&defaults_->weather);
    registerAdapter(&defaults_->irKeys);
    registerAdapter(&defaults_->rfKeys);
    registerAdapter(&defaults_->sdRecorder);
    registerAdapter(&defaults_->network);
    registerAdapter(&defaults_->aiKey);
    registerAdapter(&defaults_->device);
}
#else
struct ManagedConfigApplyService::DefaultAdapters {};
#endif

ManagedConfigApplyService::ManagedConfigApplyService(bool registerDefaults) {
    adapters_.reserve(kMaxAdapters);
#ifndef UNIT_TEST
    initialized_ = registerDefaults;
    if (registerDefaults) {
        defaults_ = new (std::nothrow) DefaultAdapters();
        if (defaults_) registerDefaultAdapters();
        initialized_ = defaults_ && adapters_.size() == 13;
    }
#else
    initialized_ = true;
    (void)registerDefaults;
#endif
}

ManagedConfigApplyService::~ManagedConfigApplyService() {
    clearDefaults();
}

void ManagedConfigApplyService::clearDefaults() {
#ifndef UNIT_TEST
    delete defaults_;
    defaults_ = nullptr;
#endif
}

bool ManagedConfigApplyService::registerAdapter(ManagedConfigSectionAdapter* adapterValue) {
    if (!adapterValue || adapters_.size() >= kMaxAdapters || adapter(adapterValue->section())) {
        return false;
    }
    adapters_.push_back(adapterValue);
    return adapters_.back() == adapterValue;
}

ManagedConfigSectionAdapter* ManagedConfigApplyService::adapter(const String& section) const {
    for (auto* candidate : adapters_) {
        if (section == candidate->section()) return candidate;
    }
    return nullptr;
}

bool ManagedConfigApplyService::readValue(ManagedConfigSectionAdapter& adapterValue,
                                          JsonDocument& output, String& error) const {
    output.clear();
    if (!adapterValue.readRedacted(output, error) || output.overflowed() ||
        !output.is<JsonObject>()) {
        output.clear();
        if (error.isEmpty()) error = "CONFIG_READ_FAILED";
        return false;
    }
    return true;
}

String ManagedConfigApplyService::currentSectionRevision(
    ManagedConfigSectionAdapter& adapterValue, String& error) const {
    return adapterValue.revision(error);
}

String ManagedConfigApplyService::currentRevision(String* error) {
    std::vector<std::pair<String, String>> hashes;
    hashes.reserve(adapters_.size());
    for (auto* adapterValue : adapters_) {
        String readError;
        const String hash = currentSectionRevision(*adapterValue, readError);
        if (hash.length() != 64) {
            if (error) *error = readError.isEmpty() ? String("CONFIG_READ_FAILED") : readError;
            return "";
        }
        hashes.emplace_back(adapterValue->section(), hash);
    }
    return ManagedConfigRevision::globalRevision(hashes);
}

bool ManagedConfigApplyService::capabilities(JsonDocument& output, String& error, bool metadataOnly) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::lock_guard<std::recursive_mutex> transaction(FastBee::ConfigTransaction::mutex());
    output.clear();
    if (!initialized_) return fail(output, "DEVICE_CHANNEL_UNAVAILABLE", error, "MCP adapter allocation failed");
    std::vector<std::pair<String, String>> hashes;
    hashes.reserve(adapters_.size());
    for (auto* adapterValue : adapters_) {
        String readError;
        const String hash = currentSectionRevision(*adapterValue, readError);
        if (hash.length() != 64) {
            const String detail = String(adapterValue->section()) + ":" +
                (readError.isEmpty() ? String("CONFIG_READ_FAILED") : readError);
            return fail(output, "DEVICE_CHANNEL_UNAVAILABLE", error, detail.c_str());
        }
        hashes.emplace_back(adapterValue->section(), hash);
    }
    const String revision = ManagedConfigRevision::globalRevision(hashes);
    if (revision.isEmpty()) return fail(output, "DEVICE_CHANNEL_UNAVAILABLE", error, "CONFIG_READ_FAILED");
    globalRevisionCache_ = revision;
    output["success"] = true;
    output["schemaVersion"] = 1;
    output["compiled"] = true;
    output["runtimeAvailable"] = true;
    output["revision"] = revision;
    JsonObject limits = output["limits"].to<JsonObject>();
    limits["maxApplyBodyBytes"] = kMaxRequestBodyBytes;
    limits["maxSnapshotResultBytes"] = kMaxSnapshotResultBytes;
    limits["maxOperations"] = kMaxOperations;
    if (metadataOnly) output["mcpConfigBridge"] = FASTBEE_ENABLE_MCP_CONFIG != 0;
    // Pairing needs only the two managed adapters, never section hashes or configuration rows.
    JsonObject sections = output[metadataOnly ? "reviewSections" : "sections"].to<JsonObject>();
    for (size_t index = 0; index < adapters_.size(); ++index) {
        auto* adapterValue = adapters_[index];
        if (metadataOnly && strcmp(adapterValue->section(), "peripherals") != 0 &&
            strcmp(adapterValue->section(), "periphExec") != 0) continue;
        JsonObject row = sections[adapterValue->section()].to<JsonObject>();
        row["schemaVersion"] = adapterValue->schemaVersion();
        row["readOnly"] = adapterValue->readOnly();
        row["preflightAdapter"] = String(adapterValue->section()) + ".preflight.v1";
        row["readbackAdapter"] = String(adapterValue->section()) + ".readback.v1";
        if (metadataOnly) continue;
        row["hash"] = hashes[index].second;
        row["revision"] = hashes[index].second;
        size_t count = 0;
        const char* const* dependencies = adapterValue->dependencies(count);
        JsonArray dependencyRows = row["dependencies"].to<JsonArray>();
        for (size_t i = 0; i < count; ++i) dependencyRows.add(dependencies[i]);
        const char* const* secrets = adapterValue->secretFields(count);
        JsonArray secretRows = row["secretFields"].to<JsonArray>();
        for (size_t i = 0; i < count; ++i) secretRows.add(secrets[i]);
    }
    return !output.overflowed() || fail(output, "QUOTA_EXCEEDED", error, "CAPACITY");
}

bool ManagedConfigApplyService::checkUnknownGate(JsonDocument& output, String& error) const {
    if (unresolvedOperationId_.isEmpty()) return false;
    output.clear();
    output["success"] = false;
    output["code"] = "OUTCOME_UNKNOWN";
    output["error"] = "OUTCOME_UNKNOWN";
    output["operationId"] = unresolvedOperationId_;
    output["readbackRequired"] = true;
    error = "OUTCOME_UNKNOWN";
    return true;
}

bool ManagedConfigApplyService::checkManualRecoveryGate(JsonDocument& output, String& error,
                                                         const String& allowedOperationId) const {
    if (manualRecoveryOperationId_.isEmpty() || manualRecoveryOperationId_ == allowedOperationId) {
        return false;
    }
    output.clear();
    output["success"] = false;
    output["code"] = "MANUAL_RECOVERY_REQUIRED";
    output["error"] = "MANUAL_RECOVERY_REQUIRED";
    output["operationId"] = manualRecoveryOperationId_;
    output["manualRecoveryRequired"] = true;
    error = "MANUAL_RECOVERY_REQUIRED";
    return true;
}

bool ManagedConfigApplyService::snapshot(const std::vector<String>& selected,
                                         JsonDocument& output, String& error) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::lock_guard<std::recursive_mutex> transaction(FastBee::ConfigTransaction::mutex());
    output.clear();
    if (!initialized_) return fail(output, "DEVICE_CHANNEL_UNAVAILABLE", error, "MCP adapter allocation failed");
    for (const auto& requested : selected) {
        if (!adapter(requested)) return fail(output, "INVALID_ARGUMENT", error, "Unknown configuration section");
    }
    std::vector<SnapshotValue> values;
    if (selected.empty()) {
        if (!readConsistentValues(adapters_, {}, values, error)) {
            return fail(output, error == "QUOTA_EXCEEDED" ? "QUOTA_EXCEEDED" :
                        error == "INVALID_ARGUMENT" ? "INVALID_ARGUMENT" : "DEVICE_CHANNEL_UNAVAILABLE",
                        error, error.c_str());
        }
        globalRevisionCache_ = revisionFromValues(values);
    }
    else {
        if (globalRevisionCache_.isEmpty()) {
            globalRevisionCache_ = currentRevision(&error);
            if (globalRevisionCache_.isEmpty()) {
                return fail(output, "DEVICE_CHANNEL_UNAVAILABLE", error,
                            error.isEmpty() ? "CONFIG_READ_FAILED" : error.c_str());
            }
        }
        if (!readConsistentValues(adapters_, selected, values, error)) {
            return fail(output, error == "QUOTA_EXCEEDED" ? "QUOTA_EXCEEDED" :
                        error == "INVALID_ARGUMENT" ? "INVALID_ARGUMENT" : "DEVICE_CHANNEL_UNAVAILABLE",
                        error, error.c_str());
        }
    }
    const String revision = globalRevisionCache_;
    if (revision.isEmpty()) return fail(output, "DEVICE_CHANNEL_UNAVAILABLE", error, "CONFIG_READ_FAILED");
    output["success"] = true;
    output["revision"] = revision;
    JsonObject sections = output["sections"].to<JsonObject>();
    for (auto& entry : values) {
        auto* adapterValue = entry.adapter;
        if (!selected.empty() && std::find(selected.begin(), selected.end(),
                                          String(adapterValue->section())) == selected.end()) continue;
        JsonObject row = sections[adapterValue->section()].to<JsonObject>();
        row["schemaVersion"] = adapterValue->schemaVersion();
        row["readOnly"] = adapterValue->readOnly();
        row["preflightAdapter"] = String(adapterValue->section()) + ".preflight.v1";
        row["readbackAdapter"] = String(adapterValue->section()) + ".readback.v1";
        const bool copied = row["value"].set(entry.value);
        row["hash"] = entry.hash;
        row["revision"] = entry.hash;
        if (copied && !output.overflowed()) {
            entry.value.clear();
            entry.hash.clear();
        }
        size_t count = 0;
        const char* const* dependencies = adapterValue->dependencies(count);
        JsonArray dependencyRows = row["dependencies"].to<JsonArray>();
        for (size_t i = 0; i < count; ++i) dependencyRows.add(dependencies[i]);
        const char* const* secrets = adapterValue->secretFields(count);
        JsonArray secretRows = row["secretFields"].to<JsonArray>();
        for (size_t i = 0; i < count; ++i) secretRows.add(secrets[i]);
    }
    values.clear();
    return !output.overflowed() || fail(output, "QUOTA_EXCEEDED", error, "CAPACITY");
}

bool ManagedConfigApplyService::buildCandidate(Candidate& candidate, JsonVariantConst patch,
                                               JsonDocument& output, String& error) {
#ifndef UNIT_TEST
    candidate.value = FastBee::makeJsonDocument();
#endif
    if (!readValue(*candidate.adapter, candidate.value, error)) {
        return fail(output, "DEVICE_CHANNEL_UNAVAILABLE", error, error.c_str());
    }
    size_t secretCount = 0;
    const char* const* secrets = candidate.adapter->secretFields(secretCount);
    stripConfiguredRecursive(candidate.value.as<JsonVariant>(), secrets, secretCount);
    if (!secretsMaskedRecursive(patch, secrets, secretCount)) {
        return fail(output, "SECRET_REQUIRED", error,
                    "Secret values must use the one-time secret channel");
    }
    bool retainCamera = false;
    bool cameraEnabled = false;
    if (!std::strcmp(candidate.adapter->section(), "features") && !patch["features"].isUnbound()) {
        const JsonVariantConst prior = candidate.value["features"]["camera"];
        const JsonVariantConst requested = patch["features"]["camera"];
        cameraEnabled = prior["enabled"] | false;
        if (!patch["features"].is<JsonObjectConst>() || !managedCameraAllowed(prior, cameraEnabled) ||
            !managedCameraAllowed(requested, cameraEnabled)) {
            return fail(output, "INVALID_ARGUMENT", error, "CAMERA_LOCAL_CONFIG_REQUIRED");
        }
        retainCamera = !prior.isUnbound() && requested.isUnbound();
    }
    if (!std::strcmp(candidate.adapter->section(), "protocol") && !patch["mqtt"].isUnbound()) {
        if (!managedMqttUpdateAllowed(candidate.value["mqtt"], patch["mqtt"])) {
            return fail(output, "INVALID_ARGUMENT", error, "MQTT_LOCAL_CONFIG_REQUIRED");
        }
        if (!mqttQosUpdateAllowed(patch["mqtt"], candidate.value["mqtt"])) {
            return fail(output, "INVALID_ARGUMENT", error, "MQTT_QOS_UNSUPPORTED");
        }
    }
    for (JsonPairConst field : patch.as<JsonObjectConst>()) {
        candidate.value[field.key()] = field.value();
    }
    if (retainCamera) candidate.value["features"]["camera"]["enabled"] = cameraEnabled;
    if (candidate.value.overflowed()) return fail(output, "QUOTA_EXCEEDED", error, "CAPACITY");
#ifndef UNIT_TEST
    if (!std::strcmp(candidate.adapter->section(), "features") &&
        (!candidate.adapter->validate(candidate.value, error) ||
         !FeatureAdapter::normalizeCandidate(candidate.value, error))) {
        return fail(output, "INVALID_ARGUMENT", error, error.c_str());
    }
#endif
    return true;
}

bool ManagedConfigApplyService::checkCandidate(Candidate& candidate, JsonDocument& output,
                                               String& error) {
    if (!candidate.adapter->validate(candidate.value, error)) {
        return fail(output, "INVALID_ARGUMENT", error, error.isEmpty() ? "INVALID_ARGUMENT" : error.c_str());
    }
    return true;
}

bool ManagedConfigApplyService::parseCandidates(JsonVariantConst operations,
                                                std::vector<Candidate>& candidates,
                                                JsonDocument& output, String& error) {
    if (!operations.is<JsonArrayConst>() || operations.size() == 0) {
        return fail(output, "INVALID_ARGUMENT", error, "operations must be a non-empty array");
    }
    if (operations.size() > kMaxOperations || measureJson(operations) > 32768) {
        return fail(output, "QUOTA_EXCEEDED", error, "Too many configuration operations");
    }
    size_t aggregate = 0;
    candidates.clear();
    candidates.reserve(operations.size());
    for (JsonObjectConst row : operations.as<JsonArrayConst>()) {
        for (JsonPairConst field : row) {
            const String key = field.key().c_str();
            if (key != "section" && key != "schemaVersion" && key != "patch" &&
                key != "baseRevision" && key != "delete") {
                return fail(output, "INVALID_ARGUMENT", error, "Unknown operation field");
            }
        }
        const char* section = row["section"].as<const char*>();
        if (!section || row["section"].as<JsonString>().size() != std::strlen(section)) {
            return fail(output, "INVALID_ARGUMENT", error, "Invalid section");
        }
        ManagedConfigSectionAdapter* adapterValue = adapter(section);
        if (!adapterValue) return fail(output, "INVALID_ARGUMENT", error, "Unknown section");
        if (adapterValue->readOnly()) {
            return fail(output, "CAPABILITY_UNSUPPORTED", error, "Section is read-only");
        }
        if (!row["schemaVersion"].is<uint32_t>() ||
            row["schemaVersion"].as<uint32_t>() != adapterValue->schemaVersion()) {
            return fail(output, "SCHEMA_VERSION_UNSUPPORTED", error, "Unsupported schema version");
        }
        if (!row["patch"].is<JsonObjectConst>()) {
            return fail(output, "INVALID_ARGUMENT", error, "patch must be an object");
        }
        for (const auto& existing : candidates) {
            if (!std::strcmp(existing.adapter->section(), section)) {
                return fail(output, "INVALID_ARGUMENT", error, "Duplicate section");
            }
        }
        Candidate candidate;
        candidate.adapter = adapterValue;
        candidate.sectionBaseRevision = row["baseRevision"].as<const char*>() ?: "";
        candidate.deletion = row["delete"] | false;
        if (!buildCandidate(candidate, row["patch"], output, error)) {
            clearCandidates(candidates);
            return false;
        }
        const size_t bytes = measureJson(candidate.value);
        if (bytes > kMaxAggregateBytes - aggregate) {
            clearCandidates(candidates);
            candidate.value.clear();
            return fail(output, "QUOTA_EXCEEDED", error, "Aggregate candidate budget exceeded");
        }
        aggregate += bytes;
        candidates.push_back(std::move(candidate));
        if (candidates.back().adapter != adapterValue) {
            return fail(output, "QUOTA_EXCEEDED", error, "CAPACITY");
        }
    }
    orderCandidates(candidates, false);
    for (auto& candidate : candidates) {
        if (candidate.deletion) {
            orderCandidates(candidates, true);
            break;
        }
    }
    return true;
}

void ManagedConfigApplyService::orderCandidates(std::vector<Candidate>& candidates,
                                                bool reverse) const {
    for(size_t i=1;i<candidates.size();++i){
        Candidate candidate=std::move(candidates[i]);
        const int rank=sectionRank(candidate.adapter->section());
        size_t position=i;
        while(position>0){
            const int previousRank=sectionRank(candidates[position-1].adapter->section());
            if(reverse?rank<=previousRank:rank>=previousRank)break;
            candidates[position]=std::move(candidates[position-1]);--position;
        }
        candidates[position]=std::move(candidate);
    }
}

bool ManagedConfigApplyService::buildCandidateGraph(const std::vector<Candidate>& candidates,
                                                     JsonDocument& graph, String& error) {
    std::vector<SnapshotValue> current;
    if (!readConsistentValues(adapters_, {"features", "peripherals"}, current, error)) return false;
    graph.clear();
    graph["features"].to<JsonObject>();
    graph["peripherals"].to<JsonObject>();
    auto overlay = [&graph](const char* section, const JsonDocument& value) {
        if (!std::strcmp(section, "features") || !std::strcmp(section, "peripherals")) {
            graph[section].set(value);
        }
    };
    for (const auto& entry : current) overlay(entry.adapter->section(), entry.value);
    for (const auto& candidate : candidates) overlay(candidate.adapter->section(), candidate.value);
    return !graph.overflowed();
}

bool ManagedConfigApplyService::reviewMigrationCandidates(JsonDocument& request,
                                                          std::vector<Candidate>& candidates,
                                                          JsonDocument& protocolDocument,
                                                          JsonDocument& output, String& error,
                                                          bool rebuildCandidates) {
#ifndef UNIT_TEST
    ConfigMigration::Selection selected[4]{};
    size_t selectedCount = 0;
    struct StagedCandidate {
        ManagedConfigSectionAdapter* adapter;
        String sectionBaseRevision;
        bool deletion;
    };
    std::vector<StagedCandidate> stagedCandidates;
    for (const auto& candidate : candidates) {
        const char* name = candidate.adapter->section();
        int file = -1;
        if (!std::strcmp(name, "features")) file = 1;
        else if (!std::strcmp(name, "peripherals")) file = 2;
        else if (!std::strcmp(name, "periphExec")) file = 3;
        else if (!std::strcmp(name, "ruleScripts")) file = 4;
        if (file < 0) continue;
        const size_t bytes = measureJson(candidate.value);
        if (!bytes || bytes > ConfigMigration::MaxFileBytes) {
            return fail(output, "QUOTA_EXCEEDED", error, "MIGRATION_CONFIG_SIZE");
        }
        selected[selectedCount] = {static_cast<uint32_t>(file), static_cast<uint32_t>(bytes)};
        stagedCandidates.push_back({candidate.adapter, candidate.sectionBaseRevision, candidate.deletion});
        ++selectedCount;
    }
    if (selectedCount) {
        MigrationWorkerBudget workerBudget;
        ConfigMigration::Guard guard;
        if (!guard) return fail(output, "OPERATION_IN_PROGRESS", error, "MIGRATION_SLOT_OCCUPIED");
        ConfigMigration::Storage storage;
        const String session = ManagedConfigRevision::sha256(
            std::string(currentRevision().c_str()) + std::to_string(nextOperation_)).substring(0, 32);
        if (session.length() != 32 || !storage.begin(session.c_str(), selected, selectedCount, error)) {
            return fail(output, "OPERATION_IN_PROGRESS", error,
                        error.isEmpty() ? "MIGRATION_SLOT_OCCUPIED" : error.c_str());
        }
        bool staged = true;
        size_t index = 0;
        for (const auto& candidate : candidates) {
            const char* name = candidate.adapter->section();
            if (std::strcmp(name, "features") && std::strcmp(name, "peripherals") &&
                std::strcmp(name, "periphExec") && std::strcmp(name, "ruleScripts")) continue;
            String content;
            const size_t expected = measureJson(candidate.value);
            content.reserve(expected);
            if (serializeJson(candidate.value, content) != expected ||
                !storage.appendText(session.c_str(), selected[index].fileId, content, error)) {
                staged = false;
                break;
            }
            ++index;
        }
        ConfigMigration::Manifest manifest;
        JsonDocument report;
        bool valid = staged && storage.inspect(session.c_str(), manifest, error);
        if (valid) {
            std::vector<Candidate> retainedCandidates;
            for (auto& candidate : candidates) {
                const char* name = candidate.adapter->section();
                const bool staged = !std::strcmp(name, "features") || !std::strcmp(name, "peripherals") ||
                    !std::strcmp(name, "periphExec") || !std::strcmp(name, "ruleScripts");
                if (staged) candidate.value.clear();
                else retainedCandidates.push_back(std::move(candidate));
            }
            candidates.swap(retainedCandidates);
            request.clear();
            protocolDocument.clear();
            ConfigMigration::ReviewContext review;
            review.report = &report;
            review.preserveManagedFeatureIntent = true;
            valid = ConfigMigration::validateGraph(manifest, &review, error);
        }
        if (valid && rebuildCandidates) {
            for (size_t i = 0; i < selectedCount && valid; ++i) {
                const String path = ConfigMigration::Storage::slotPath(selected[i].fileId, ConfigMigration::Slot::Candidate);
                File input = LittleFS.open(path, FILE_READ);
                if (!input) {
                    valid = false;
                    error = "MIGRATION_CONFIG_JSON";
                    break;
                }
                JsonDocument document;
                const auto parsed = deserializeJson(document, input);
                if (parsed || document.overflowed()) {
                    valid = false;
                    error = "MIGRATION_CONFIG_JSON";
                    break;
                }
                Candidate candidate;
                candidate.adapter = stagedCandidates[i].adapter;
                candidate.sectionBaseRevision = stagedCandidates[i].sectionBaseRevision;
                candidate.deletion = stagedCandidates[i].deletion;
                if (!buildCandidate(candidate, document, output, error)) {
                    valid = false;
                    break;
                }
                candidates.push_back(std::move(candidate));
            }
            if (valid) {
                bool reverse = false;
                for (const auto& candidate : candidates) reverse = reverse || candidate.deletion;
                orderCandidates(candidates, reverse);
            }
        }
        String discardError;
        const bool discarded = storage.discard(session.c_str(), discardError);
        if (!valid || !discarded) {
            output.clear();
            output["success"] = false;
            output["allowed"] = false;
            output["code"] = discarded ? "PREFLIGHT_FAILED" : "DEVICE_CHANNEL_UNAVAILABLE";
            output["error"] = discarded ? error : discardError;
            if (!report.isNull()) output["report"].set(report);
            error = output["error"].as<const char*>();
            return false;
        }
        if (!report.isNull()) output["report"].set(report);
    }
#endif
    return true;
}

bool ManagedConfigApplyService::combinedPreflight(JsonDocument& request,
                                                  std::vector<Candidate>& candidates,
                                                  JsonDocument& protocolDocument,
                                                  JsonDocument& output, String& error,
                                                  bool rebuildCandidates) {
    const size_t operationCount = candidates.size();
    bool pendingRestart = false;
    // Inspect the complete batch before the migration workspace releases the staged sections.
    for (const auto& panel : candidates) {
#ifndef UNIT_TEST
        // Preview discards staged sections. Check the feature write budget
        // before that happens. Applying rebuilds and checks it again below.
        if (!rebuildCandidates && !std::strcmp(panel.adapter->section(), "features")) {
            ManagedPreflightResult result;
            if (!panel.adapter->preflight(panel.value, result, error) || !result.allowed) {
                return fail(output, "PREFLIGHT_FAILED", error, error.c_str());
            }
            pendingRestart = result.pendingRestart;
        }
#endif
        if (std::strcmp(panel.adapter->section(), "screenPanel")) continue;
#if FASTBEE_ENABLE_SCREEN_PANEL || defined(UNIT_TEST)
        for (const auto& other : candidates) {
            const char* section = other.adapter->section();
            const bool rules = !std::strcmp(section, "periphExec");
            if (!rules && std::strcmp(section, "peripherals")) continue;
            JsonDocument prior;
            if (!readValue(*other.adapter, prior, error) ||
                !FastBee::Screen::dependenciesReady(panel.value, rules, prior, other.value)) {
                return fail(output, "PREFLIGHT_FAILED", error, "SCREEN_BINDINGS_REQUIRE_REFRESH");
            }
        }
#else
        // The unavailable adapter is read-only. Fail closed even for an unexpected candidate.
        return fail(output, "CAPABILITY_UNSUPPORTED", error, "Section is read-only");
#endif
    }
    if (!reviewMigrationCandidates(request, candidates, protocolDocument, output, error, rebuildCandidates)) {
        return false;
    }
    JsonDocument graph;
    if (!buildCandidateGraph(candidates, graph, error)) {
        return fail(output, "DEVICE_CHANNEL_UNAVAILABLE", error, error.c_str());
    }
    for (auto& candidate : candidates) {
        if (!checkCandidate(candidate, output, error)) return false;
        ManagedPreflightResult result;
        if (!candidate.adapter->preflightGraph(candidate.value, graph, result, error) || !result.allowed) {
            output.clear();
            output["success"] = false;
            output["allowed"] = false;
            output["code"] = "PREFLIGHT_FAILED";
            output["error"] = result.error.isEmpty() ? error : result.error;
            error = output["error"].as<const char*>();
            return false;
        }
        pendingRestart = pendingRestart || result.pendingRestart;
    }
    output["allowed"] = true;
    if (pendingRestart) output["pendingRestart"] = true;
    output["operations"] = operationCount;
    output["activation"] = "managed";
    output["persisted"] = false;
    return true;
}

bool ManagedConfigApplyService::preflight(JsonDocument& request, JsonDocument& output,
                                          String& error) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::lock_guard<std::recursive_mutex> transaction(FastBee::ConfigTransaction::mutex());
    output.clear();
    if (!initialized_) return fail(output, "DEVICE_CHANNEL_UNAVAILABLE", error, "MCP adapter allocation failed");
#ifdef UNIT_TEST
    JsonDocument protocolDocument;
#else
    ConfigMigration::MigrationJsonDocument protocolDocument;
#endif
    std::vector<Candidate> candidates;
    if (!parseCandidates(request["operations"], candidates, output, error)) return false;
    if (!request["baseRevision"].isNull()) {
        const String expected = request["baseRevision"].as<const char*>() ?: "";
        String revisionError;
        if (expected != currentRevision(&revisionError)) {
            clearCandidates(candidates);
            return fail(output, "CONFIG_REVISION_CONFLICT", error,
                        revisionError.isEmpty() ? "Configuration changed" : revisionError.c_str());
        }
    }
    for (const auto& candidate : candidates) {
        if (!checkRevision(candidate, error)) {
            clearCandidates(candidates);
            return fail(output, "CONFIG_REVISION_CONFLICT", error, error.c_str());
        }
    }
    const bool allowed = combinedPreflight(request, candidates, protocolDocument, output, error, false);
    if (allowed) output["success"] = true;
    clearCandidates(candidates);
    return allowed;
}

bool ManagedConfigApplyService::checkRevision(const Candidate& candidate, String& error) const {
    if (candidate.sectionBaseRevision.isEmpty()) return true;
    const String current = currentSectionRevision(*candidate.adapter, error);
    return current == candidate.sectionBaseRevision;
}

ManagedConfigApplyService::OperationRecord* ManagedConfigApplyService::findIdempotency(
    const String& key) {
    for (auto& item : operations_) if (item.idempotencyKey == key) return &item;
    return nullptr;
}

ManagedConfigApplyService::OperationRecord* ManagedConfigApplyService::findOperation(
    const String& id) {
    for (auto& item : operations_) if (item.id == id) return &item;
    return nullptr;
}

String ManagedConfigApplyService::newOperationId(const String& key, const String& requestHash) {
    std::string identity = key.c_str();
    identity.push_back('\n');
    identity += requestHash.c_str();
    identity.push_back('\n');
    identity += std::to_string(nextOperation_++);
    const String hash = ManagedConfigRevision::sha256(identity);
    return hash.isEmpty() ? String() : String("mcp-") + hash.substring(0, 24);
}

void ManagedConfigApplyService::serializeOperation(const OperationRecord& record,
                                                   JsonDocument& output) const {
    output.clear();
    output["success"] = record.state != "FAILED" && record.state != "UNKNOWN";
    output["operationId"] = record.id;
    if (!record.parentOperationId.isEmpty()) output["parentOperationId"] = record.parentOperationId;
    output["state"] = record.state;
    output["manualRecoveryRequired"] = record.manualRecoveryRequired;
    output["readbackRequired"] = record.readbackRequired;
    output["pendingRestart"] = record.pendingRestart;
    if (!record.error.isEmpty()) {
        output["code"] = record.error;
        output["error"] = record.error;
    }
    JsonArray steps = output["steps"].to<JsonArray>();
    for (size_t i = 0; i < record.stepCount; ++i) {
        const StepRecord& source = record.steps[i];
        JsonObject row = steps.add<JsonObject>();
        row["section"] = source.section;
        row["state"] = source.state;
        row["accepted"] = source.accepted;
        row["persisted"] = source.persisted;
        row["readback"] = source.readback;
        row["observed"] = source.observed;
        row["physicalConfirmed"] = source.physicalConfirmed;
        row["pendingRestart"] = source.pendingRestart;
        if (!source.error.isEmpty()) row["error"] = source.error;
    }
}

void ManagedConfigApplyService::pruneOperationHistory() {
    int latestSuccessfulApply = -1;
    for (size_t i = 0; i < operations_.size(); ++i) {
        if (!operations_[i].rollback && operations_[i].state == "SUCCEEDED") {
            latestSuccessfulApply = static_cast<int>(i);
        }
    }
    for (size_t i = 0; i < operations_.size(); ++i) {
        OperationRecord& record = operations_[i];
        if (static_cast<int>(i) == latestSuccessfulApply || record.snapshotsRetired ||
            record.state == "APPLYING" || record.state == "ROLLING_BACK" ||
            record.state == "UNKNOWN" || record.manualRecoveryRequired || record.readbackRequired) {
            continue;
        }
        bool hasPersistedSteps = false;
        for (size_t step = 0; step < record.stepCount; ++step) {
            hasPersistedSteps = hasPersistedSteps || record.steps[step].persisted;
        }
        if (hasPersistedSteps && record.state != "SUCCEEDED" && record.state != "ROLLED_BACK") {
            continue;
        }
        if (record.state != "SUCCEEDED" && record.state != "FAILED" && record.state != "ROLLED_BACK") {
            continue;
        }
        for (size_t step = 0; step < record.stepCount; ++step) {
            record.steps[step].previous.clear();
            record.steps[step].expected.clear();
        }
        record.snapshotsRetired = true;
        historyBytes_ = record.recoveryBytes >= historyBytes_ ? 0 : historyBytes_ - record.recoveryBytes;
        record.recoveryBytes = 0;
    }
}

String ManagedConfigApplyService::apply(JsonDocument& request, JsonDocument& output,
                                        String& error) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::lock_guard<std::recursive_mutex> transaction(FastBee::ConfigTransaction::mutex());
    output.clear();
    globalRevisionCache_.clear();
    std::vector<Candidate> candidates;
    if (!parseCandidates(request["operations"], candidates, output, error)) return output["code"].as<const char*>();
    const String baseRevision = request["baseRevision"].as<const char*>() ?: "";
    const String draftId = request["draftId"].as<const char*>() ?: "";
    const String key = request["idempotencyKey"].as<const char*>() ?: "";
    const String approval = request["approvalHash"].as<const char*>() ?: "";
    if (baseRevision.isEmpty() || draftId.isEmpty() || draftId.length() > 64 ||
        key.isEmpty() || key.length() > 80 || approval.isEmpty()) {
        clearCandidates(candidates);
        fail(output, "INVALID_ARGUMENT", error, "Invalid apply envelope");
        return output["code"].as<const char*>();
    }
    std::string requestMaterial = baseRevision.c_str();
    requestMaterial.push_back('\n');
    requestMaterial += draftId.c_str();
    requestMaterial.push_back('\n');
    std::string canonicalOperations;
    if (!ManagedConfigRevision::canonicalJson(request["operations"], canonicalOperations)) {
        clearCandidates(candidates);
        fail(output, "INVALID_ARGUMENT", error, "Invalid operations");
        return output["code"].as<const char*>();
    }
    requestMaterial += canonicalOperations;
    const String requestHash = ManagedConfigRevision::sha256(requestMaterial);
    if (OperationRecord* existing = findIdempotency(key)) {
        serializeOperation(*existing, output);
        clearCandidates(candidates);
        if (existing->requestHash != requestHash) {
            fail(output, "IDEMPOTENCY_CONFLICT", error, "Idempotency key reused with another draft");
            return output["code"].as<const char*>();
        }
        error = existing->error;
        return error;
    }
    if (!initialized_) {
        clearCandidates(candidates);
        fail(output, "DEVICE_CHANNEL_UNAVAILABLE", error, "MCP adapter allocation failed");
        return output["code"].as<const char*>();
    }
    if (checkUnknownGate(output, error) || checkManualRecoveryGate(output, error)) {
        clearCandidates(candidates);
        return error;
    }
    const String expectedApproval = ManagedConfigRevision::approvalHash(
        baseRevision, draftId, request["operations"]);
    if (expectedApproval.isEmpty() || approval != expectedApproval) {
        clearCandidates(candidates);
        fail(output, "CONFIRMATION_REQUIRED", error, "Approval does not match draft and revision");
        return output["code"].as<const char*>();
    }
    String revisionError;
    if (baseRevision != currentRevision(&revisionError)) {
        clearCandidates(candidates);
        fail(output, "CONFIG_REVISION_CONFLICT", error,
             revisionError.isEmpty() ? "Configuration changed" : revisionError.c_str());
        return output["code"].as<const char*>();
    }
    for (const auto& candidate : candidates) {
        if (!checkRevision(candidate, error)) {
            clearCandidates(candidates);
            fail(output, "CONFIG_REVISION_CONFLICT", error, error.c_str());
            return output["code"].as<const char*>();
        }
    }
    JsonDocument preflightResult;
#ifdef UNIT_TEST
    JsonDocument protocolDocument;
#else
    ConfigMigration::MigrationJsonDocument protocolDocument;
#endif
    if (!combinedPreflight(request, candidates, protocolDocument, preflightResult, error, true)) {
        const String code = preflightResult["code"].as<const char*>();
        output.clear();
        output.set(preflightResult);
        clearCandidates(candidates);
        return code;
    }
    size_t operationBytes = 0;
    for (const auto& candidate : candidates) operationBytes += 2 * measureJson(candidate.value);
    if (operations_.size() >= kMaxOperationHistory || operationBytes > kMaxHistoryBytes - historyBytes_) {
        clearCandidates(candidates);
        fail(output, "QUOTA_EXCEEDED", error, "Operation history is full");
        return output["code"].as<const char*>();
    }

    OperationRecord record;
    record.id = newOperationId(key, requestHash);
    record.idempotencyKey = key;
    record.requestHash = requestHash;
    record.state = "APPLYING";
    record.recoveryBytes = operationBytes;
    record.stepCount = candidates.size();
    if (record.id.isEmpty()) {
        clearCandidates(candidates);
        fail(output, "QUOTA_EXCEEDED", error, "Operation ID allocation failed");
        return output["code"].as<const char*>();
    }
    operations_.push_back(std::move(record));
    historyBytes_ += operationBytes;
    OperationRecord* stored = &operations_.back();
    String resultCode;
    for (size_t i = 0; i < candidates.size(); ++i) {
        StepRecord& step = stored->steps[i];
        step.section = candidates[i].adapter->section();
#ifndef UNIT_TEST
        step.previous = FastBee::makeJsonDocument();
        step.expected = FastBee::makeJsonDocument();
#endif
        if (!step.expected.set(candidates[i].value)) {
            operations_.pop_back();
            historyBytes_ -= operationBytes;
            clearCandidates(candidates);
            fail(output, "QUOTA_EXCEEDED", error, "Recovery snapshot allocation failed");
            return output["code"].as<const char*>();
        }
        if (!readValue(*candidates[i].adapter, step.previous, error)) {
            step.state = "UNKNOWN";
            step.error = "READBACK_REQUIRED";
            stored->state = "UNKNOWN";
            stored->readbackRequired = true;
            stored->manualRecoveryRequired = i > 0;
            stored->error = "OUTCOME_UNKNOWN";
            resultCode = stored->error;
            break;
        }
        step.state = "APPLYING";
        step.accepted = true;
        ManagedAdapterApplyResult applied = candidates[i].adapter->apply(candidates[i].value, error);
        step.pendingRestart = applied.pendingRestart;
        stored->pendingRestart = stored->pendingRestart || applied.pendingRestart;
        if (applied.status == ManagedAdapterApplyStatus::Rejected) {
            step.accepted = false;
            step.state = "FAILED";
            step.error = applied.error.isEmpty() ? String("APPLY_REJECTED") : applied.error;
            stored->state = "FAILED";
            stored->error = step.error;
            resultCode = stored->error;
            break;
        }
        if (applied.status == ManagedAdapterApplyStatus::SaveFailed) {
            step.state = "FAILED";
            step.error = applied.error.isEmpty() ? String("SAVE_FAILED") : applied.error;
            stored->state = "FAILED";
            stored->error = step.error;
            resultCode = stored->error;
            for (size_t prior = 0; prior < i; ++prior) {
                stored->manualRecoveryRequired = stored->manualRecoveryRequired || stored->steps[prior].persisted;
            }
            break;
        }
        if (applied.status == ManagedAdapterApplyStatus::Unknown) {
            step.state = "UNKNOWN";
            step.error = "OUTCOME_UNKNOWN";
            stored->readbackRequired = true;
            String readbackError;
            if (candidates[i].adapter->readback(candidates[i].value, readbackError)) {
                step.state = "SUCCEEDED";
                step.persisted = true;
                step.readback = true;
                step.error = "";
                stored->readbackRequired = false;
                continue;
            }
            stored->state = "UNKNOWN";
            stored->manualRecoveryRequired = true;
            stored->error = "OUTCOME_UNKNOWN";
            resultCode = stored->error;
            break;
        }
        step.persisted = true;
        String readbackError;
        if (!candidates[i].adapter->readback(candidates[i].value, readbackError)) {
            step.state = "UNKNOWN";
            step.error = readbackError.isEmpty() ? String("READBACK_MISMATCH") : readbackError;
            stored->state = "UNKNOWN";
            stored->readbackRequired = true;
            stored->manualRecoveryRequired = true;
            stored->error = "OUTCOME_UNKNOWN";
            resultCode = stored->error;
            break;
        }
        step.readback = true;
        step.state = "SUCCEEDED";
    }
    if (resultCode.isEmpty()) {
        stored->state = "SUCCEEDED";
        stored->error = "";
    } else if (stored->state == "UNKNOWN") {
        stored->error = "OUTCOME_UNKNOWN";
        unresolvedOperationId_ = stored->id;
    } else if (stored->manualRecoveryRequired) {
        manualRecoveryOperationId_ = stored->id;
    }
    pruneOperationHistory();
    serializeOperation(*stored, output);
    clearCandidates(candidates);
    error = resultCode;
    return resultCode;
}

bool ManagedConfigApplyService::operation(const String& operationId, JsonDocument& output,
                                          String& error) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::lock_guard<std::recursive_mutex> transaction(FastBee::ConfigTransaction::mutex());
    OperationRecord* record = findOperation(operationId);
    if (!record) return fail(output, "OPERATION_NOT_FOUND", error, "Operation is unavailable in this boot");
    serializeOperation(*record, output);
    return true;
}

bool ManagedConfigApplyService::recoverOperation(const String& operationId,
                                                 JsonDocument& output, String& error) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::lock_guard<std::recursive_mutex> transaction(FastBee::ConfigTransaction::mutex());
    output.clear();
    OperationRecord* record = findOperation(operationId);
    if (!record) return fail(output, "OPERATION_NOT_FOUND", error, "Operation is unavailable in this boot");
    if (record->state != "UNKNOWN") {
        serializeOperation(*record, output);
        error = "INVALID_ARGUMENT";
        output["code"] = error;
        return false;
    }
    bool proven = true;
    bool knownFailure = false;
    String failureCode;
    for (size_t i = 0; i < record->stepCount; ++i) {
        StepRecord& step = record->steps[i];
        if (step.state == "FAILED") {
            knownFailure = true;
            if (failureCode.isEmpty()) failureCode = step.error;
        }
        if (step.state != "UNKNOWN") continue;
        ManagedConfigSectionAdapter* adapterValue = adapter(step.section);
        String readbackError;
        if (!adapterValue || !adapterValue->readback(step.expected, readbackError)) {
            proven = false;
            break;
        }
        step.persisted = true;
        step.readback = true;
        step.state = "SUCCEEDED";
        step.error = "";
    }
    bool complete = proven;
    for (size_t i = 0; i < record->stepCount; ++i) {
        if (record->steps[i].state != "SUCCEEDED") {
            complete = false;
            break;
        }
    }
    if (complete) {
        if (record->rollback) {
            record->state = "ROLLED_BACK";
            record->error = "";
            if (OperationRecord* parent = findOperation(record->parentOperationId)) {
                parent->state = "ROLLED_BACK";
                parent->manualRecoveryRequired = false;
            }
        } else {
            record->state = "SUCCEEDED";
            record->error = "";
        }
        record->readbackRequired = false;
        record->manualRecoveryRequired = false;
        unresolvedOperationId_.clear();
        if (manualRecoveryOperationId_ == record->id) manualRecoveryOperationId_.clear();
    } else if (proven) {
        record->state = "FAILED";
        record->error = failureCode.isEmpty()
            ? String(record->rollback ? "PARTIAL_ROLLBACK" : "PARTIAL_APPLY") : failureCode;
        record->readbackRequired = false;
        record->manualRecoveryRequired = true;
        unresolvedOperationId_.clear();
        manualRecoveryOperationId_ = record->id;
        error = record->error;
    } else {
        record->state = "UNKNOWN";
        record->error = "OUTCOME_UNKNOWN";
        record->readbackRequired = true;
        record->manualRecoveryRequired = true;
        unresolvedOperationId_ = record->id;
        manualRecoveryOperationId_ = record->id;
        error = record->error;
    }
    pruneOperationHistory();
    serializeOperation(*record, output);
    return proven;
}

String ManagedConfigApplyService::rollback(JsonVariantConst request, JsonDocument& output,
                                           String& error) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::lock_guard<std::recursive_mutex> transaction(FastBee::ConfigTransaction::mutex());
    output.clear();
    globalRevisionCache_.clear();
    const String id = request["operationId"].as<const char*>() ?: "";
    const String key = request["idempotencyKey"].as<const char*>() ?: "";
    const String approval = request["approvalHash"].as<const char*>() ?: "";
    if (id.isEmpty() || key.isEmpty() || key.length() > 80 || approval.isEmpty()) {
        fail(output, "INVALID_ARGUMENT", error, "Invalid rollback envelope");
        return output["code"].as<const char*>();
    }
    const String requestHash = ManagedConfigRevision::sha256(std::string("rollback\n") + id.c_str() + "\n" + key.c_str());
    if (OperationRecord* existing = findIdempotency(key)) {
        if (existing->requestHash != requestHash) {
            fail(output, "IDEMPOTENCY_CONFLICT", error, "Idempotency key reused");
            return output["code"].as<const char*>();
        }
        serializeOperation(*existing, output);
        error = existing->error;
        return error;
    }
    if (!initialized_) {
        fail(output, "DEVICE_CHANNEL_UNAVAILABLE", error, "MCP adapter allocation failed");
        return output["code"].as<const char*>();
    }
    if (checkUnknownGate(output, error) || checkManualRecoveryGate(output, error, id)) return error;
    OperationRecord* original = findOperation(id);
    if (!original) {
        fail(output, "OPERATION_NOT_FOUND", error, "Operation is unavailable in this boot");
        return output["code"].as<const char*>();
    }
    if (original->snapshotsRetired) {
        fail(output, "CAPABILITY_UNSUPPORTED", error, "ROLLBACK_SNAPSHOT_RETIRED");
        return output["code"].as<const char*>();
    }
    if (original->state == "UNKNOWN" || original->state == "APPLYING" || original->state == "ROLLING_BACK") {
        serializeOperation(*original, output);
        output["code"] = "OUTCOME_UNKNOWN";
        error = "OUTCOME_UNKNOWN";
        return error;
    }
    String revisionError;
    const String current = currentRevision(&revisionError);
    const String expected = ManagedConfigRevision::rollbackApprovalHash(id, current);
    if (expected.isEmpty() || approval != expected) {
        fail(output, "CONFIRMATION_REQUIRED", error, "Rollback approval does not match current revision");
        return output["code"].as<const char*>();
    }
    if (operations_.size() >= kMaxOperationHistory) {
        fail(output, "QUOTA_EXCEEDED", error, "Operation history is full");
        return output["code"].as<const char*>();
    }
    std::vector<Candidate> restore;
    for (size_t i = original->stepCount; i-- > 0;) {
        StepRecord& prior = original->steps[i];
        if (!prior.persisted) continue;
        ManagedConfigSectionAdapter* adapterValue = adapter(prior.section);
        if (!adapterValue) {
            fail(output, "CAPABILITY_UNSUPPORTED", error, "Rollback adapter unavailable");
            return output["code"].as<const char*>();
        }
        size_t secretCount = 0;
        const char* const* secrets = adapterValue->secretFields(secretCount);
        stripConfiguredRecursive(prior.previous.as<JsonVariant>(), secrets, secretCount);
        Candidate candidate;
        candidate.adapter = adapterValue;
        if (!candidate.value.set(prior.previous)) {
            fail(output, "QUOTA_EXCEEDED", error, "Rollback candidate allocation failed");
            return output["code"].as<const char*>();
        }
        restore.push_back(std::move(candidate));
    }
    JsonDocument graph;
    if (!buildCandidateGraph(restore, graph, error)) {
        fail(output, "DEVICE_CHANNEL_UNAVAILABLE", error, error.c_str());
        return output["code"].as<const char*>();
    }
    for (auto& candidate : restore) {
        ManagedPreflightResult review;
        if (!candidate.adapter->preflightGraph(candidate.value, graph, review, error) || !review.allowed) {
            fail(output, "PREFLIGHT_FAILED", error, error.isEmpty() ? "Rollback preflight failed" : error.c_str());
            return output["code"].as<const char*>();
        }
    }
    size_t rollbackBytes = 0;
    for (const auto& candidate : restore) rollbackBytes += 2 * measureJson(candidate.value);
    if (rollbackBytes > kMaxHistoryBytes - historyBytes_) {
        fail(output, "QUOTA_EXCEEDED", error, "Operation history is full");
        return output["code"].as<const char*>();
    }
    OperationRecord rollbackRecord;
    rollbackRecord.id = newOperationId(key, requestHash);
    rollbackRecord.idempotencyKey = key;
    rollbackRecord.requestHash = requestHash;
    rollbackRecord.parentOperationId = id;
    rollbackRecord.state = "ROLLING_BACK";
    rollbackRecord.rollback = true;
    rollbackRecord.recoveryBytes = rollbackBytes;
    rollbackRecord.stepCount = restore.size();
    for (size_t i = 0; i < restore.size(); ++i) {
        rollbackRecord.steps[i].section = restore[i].adapter->section();
        rollbackRecord.steps[i].state = "PENDING";
    }
    operations_.push_back(std::move(rollbackRecord));
    historyBytes_ += rollbackBytes;
    OperationRecord* rollback = &operations_.back();
    original = findOperation(id);
    String resultCode;
    size_t rollbackIndex = 0;
    for (size_t i = original->stepCount; i-- > 0;) {
        StepRecord& prior = original->steps[i];
        if (!prior.persisted) continue;
        StepRecord& step = rollback->steps[rollbackIndex++];
        step.section = prior.section;
        step.accepted = true;
        step.state = "APPLYING";
        step.expected.set(prior.previous);
        ManagedConfigSectionAdapter* adapterValue = adapter(prior.section);
#ifndef UNIT_TEST
        step.previous = FastBee::makeJsonDocument();
#endif
        if (!readValue(*adapterValue, step.previous, error)) {
            step.state = "UNKNOWN";
            step.error = "READBACK_REQUIRED";
            rollback->state = "UNKNOWN";
            rollback->manualRecoveryRequired = true;
            rollback->readbackRequired = true;
            rollback->error = "OUTCOME_UNKNOWN";
            resultCode = rollback->error;
            break;
        }
        ManagedAdapterApplyResult applied = adapterValue->apply(prior.previous, error);
        step.pendingRestart = prior.pendingRestart || applied.pendingRestart;
        rollback->pendingRestart = rollback->pendingRestart || step.pendingRestart;
        if (applied.status == ManagedAdapterApplyStatus::SaveFailed ||
            applied.status == ManagedAdapterApplyStatus::Rejected ||
            applied.status == ManagedAdapterApplyStatus::Unknown) {
            step.state = applied.status == ManagedAdapterApplyStatus::Unknown ? "UNKNOWN" : "FAILED";
            step.error = applied.error;
            rollback->state = applied.status == ManagedAdapterApplyStatus::Unknown ? "UNKNOWN" : "FAILED";
            rollback->manualRecoveryRequired = true;
            rollback->readbackRequired = applied.status == ManagedAdapterApplyStatus::Unknown;
            rollback->error = applied.status == ManagedAdapterApplyStatus::Unknown ? "OUTCOME_UNKNOWN" : step.error;
            resultCode = rollback->error;
            break;
        }
        step.persisted = true;
        if (!adapterValue->readback(prior.previous, error)) {
            step.state = "UNKNOWN";
            rollback->state = "UNKNOWN";
            rollback->readbackRequired = true;
            rollback->manualRecoveryRequired = true;
            rollback->error = "OUTCOME_UNKNOWN";
            resultCode = rollback->error;
            break;
        }
        step.readback = true;
        step.state = "SUCCEEDED";
    }
    if (resultCode.isEmpty()) {
        rollback->state = "ROLLED_BACK";
        original->state = "ROLLED_BACK";
        original->manualRecoveryRequired = false;
        if (manualRecoveryOperationId_ == original->id) {
            manualRecoveryOperationId_.clear();
            if (original->rollback) {
                OperationRecord* parent = findOperation(original->parentOperationId);
                if (parent && parent->manualRecoveryRequired) manualRecoveryOperationId_ = parent->id;
            }
        }
    } else if (rollback->state == "UNKNOWN") {
        unresolvedOperationId_ = rollback->id;
        manualRecoveryOperationId_ = rollback->id;
    } else if (rollback->manualRecoveryRequired) {
        manualRecoveryOperationId_ = rollback->id;
    }
    pruneOperationHistory();
    serializeOperation(*rollback, output);
    error = resultCode;
    return resultCode;
}

bool ManagedConfigApplyService::storeSecret(const String& secretRef, const String& value,
                                            const String& idempotencyKey, String& error) {
    if (secretRef.length() > 96 || value.length() > 1024 || secretRef.isEmpty() ||
        idempotencyKey.isEmpty() || idempotencyKey.length() > 80) {
        error = "INVALID_ARGUMENT";
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    std::lock_guard<std::recursive_mutex> transaction(FastBee::ConfigTransaction::mutex());
    globalRevisionCache_.clear();
    const String requestHash = ManagedConfigRevision::sha256(
        std::string(secretRef.c_str()) + "\n" + value.c_str());
    for (const auto& record : secrets_) {
        if (record.key != idempotencyKey) continue;
        if (record.requestHash != requestHash) {
            error = "IDEMPOTENCY_CONFLICT";
            return false;
        }
        return true;
    }
    JsonDocument gate;
    if (!initialized_) {
        error = "DEVICE_CHANNEL_UNAVAILABLE";
        return false;
    }
    if (checkUnknownGate(gate, error) || checkManualRecoveryGate(gate, error)) return false;
    const int separator = secretRef.indexOf('.');
    if (separator <= 0) {
        error = "INVALID_ARGUMENT";
        return false;
    }
    if (secrets_.size() >= kMaxOperationHistory) {
        error = "QUOTA_EXCEEDED";
        return false;
    }
    ManagedConfigSectionAdapter* adapterValue = adapter(secretRef.substring(0, separator));
    if (!adapterValue || !adapterValue->writeSecret(secretRef, value, error)) {
        if (error.isEmpty()) error = "CAPABILITY_UNSUPPORTED";
        return false;
    }
    secrets_.push_back({idempotencyKey, requestHash});
    return true;
}

bool ManagedConfigApplyService::mqttTest(JsonVariantConst request, JsonDocument& output, String& error) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::lock_guard<std::recursive_mutex> transaction(FastBee::ConfigTransaction::mutex());
    output.clear();
    globalRevisionCache_.clear();
    if (!initialized_) return fail(output, "DEVICE_CHANNEL_UNAVAILABLE", error, "MCP adapter allocation failed");
    // 连接测试会临时暂存候选配置：存在结果不明/人工恢复屏障时禁止执行
    if (checkUnknownGate(output, error) || checkManualRecoveryGate(output, error)) return false;
    if (!request.is<JsonObjectConst>()) return fail(output, "INVALID_ARGUMENT", error, "request must be an object");
    for (JsonPairConst field : request.as<JsonObjectConst>()) {
        const String key = field.key().c_str();
        if (key != "draftId" && key != "baseRevision" && key != "operations") {
            return fail(output, "INVALID_ARGUMENT", error, "Unknown test field");
        }
    }
    const char* draftId = request["draftId"] | "";
    if (!*draftId || std::strlen(draftId) > 40) {
        return fail(output, "INVALID_ARGUMENT", error, "Invalid draftId");
    }
    const char* baseRevision = request["baseRevision"] | "";
    if (!*baseRevision) return fail(output, "INVALID_ARGUMENT", error, "Invalid baseRevision");
    const String current = currentRevision(&error);
    if (current.isEmpty()) return fail(output, "DEVICE_CHANNEL_UNAVAILABLE", error, error.c_str());
    if (current != baseRevision) {
        return fail(output, "CONFIG_REVISION_CONFLICT", error, "CONFIG_REVISION_CONFLICT");
    }
    std::vector<Candidate> candidates;
    if (!parseCandidates(request["operations"], candidates, output, error)) return false;
    Candidate* protocol = nullptr;
    for (auto& candidate : candidates) {
        if (!std::strcmp(candidate.adapter->section(), "protocol")) {
            protocol = &candidate;
            continue;
        }
        clearCandidates(candidates);
        return fail(output, "INVALID_ARGUMENT", error, "MQTT test accepts only protocol operations");
    }
    if (!protocol || protocol->deletion) {
        clearCandidates(candidates);
        return fail(output, "INVALID_ARGUMENT", error, "protocol candidate required");
    }
    if (!checkCandidate(*protocol, output, error)) {
        clearCandidates(candidates);
        return false;
    }
    JsonVariantConst mqtt = protocol->value["mqtt"];
    if (!mqtt.is<JsonObjectConst>()) {
        clearCandidates(candidates);
        return fail(output, "INVALID_ARGUMENT", error, "MQTT subtree missing");
    }
    if (!mqttMayStart(mqtt) || managedMqttProtected(mqtt)) {
        clearCandidates(candidates);
        return fail(output, "INVALID_ARGUMENT", error, "MQTT disabled in candidate");
    }
    // 秘密只来自设备本地配置：候选中的掩码秘密用当前值恢复，云端值绝不直接使用
    size_t secretCount = 0;
    const char* const* secrets = protocol->adapter->secretFields(secretCount);
    JsonDocument currentConfig;
    if (!protocol->adapter->readPlain(currentConfig, error)) {
        clearCandidates(candidates);
        return fail(output, "DEVICE_CHANNEL_UNAVAILABLE", error, error.c_str());
    }
    if (managedMqttProtected(currentConfig["mqtt"])) {
        clearCandidates(candidates);
        return fail(output, "INVALID_ARGUMENT", error, "MQTT_LOCAL_CONFIG_REQUIRED");
    }
    JsonDocument staged;
    if (!staged.set(mqtt)) {
        clearCandidates(candidates);
        return fail(output, "QUOTA_EXCEEDED", error, "CAPACITY");
    }
    // mqtt 子树的秘密字段均为顶层键：仅掩码形态回填设备当前值
    for (size_t i = 0; i < secretCount; ++i) {
        JsonVariant field = staged[secrets[i]];
        if (maskedSecret(field)) {
            field.set(currentConfig["mqtt"][secrets[i]]);
        }
    }
    if (staged.overflowed()) {
        clearCandidates(candidates);
        return fail(output, "QUOTA_EXCEEDED", error, "CAPACITY");
    }
    if (!mqttTestStarter_) {
        clearCandidates(candidates);
        return fail(output, "CAPABILITY_UNSUPPORTED", error, "MQTT test mechanism unavailable");
    }
    String testId;
    if (!mqttTestStarter_(staged.as<JsonVariantConst>(), testId, error)) {
        clearCandidates(candidates);
        const String starterError = error;
        const char* code = starterError == "OPERATION_IN_PROGRESS" ? "OPERATION_IN_PROGRESS"
            : starterError == "SAVE_FAILED" ? "SAVE_FAILED" : "DEVICE_CHANNEL_UNAVAILABLE";
        return fail(output, code, error,
                    starterError.isEmpty() ? "MQTT test start failed" : starterError.c_str());
    }
    clearCandidates(candidates);
    output["success"] = true;
    JsonObject data = output["data"].to<JsonObject>();
    data["started"] = true;
    data["testId"] = testId;
    // 有界窗口：连接成功或超时后由暂存/恢复生命周期自动恢复原配置，不自动重连循环
    data["timeoutMs"] = 20000;
    data["bounded"] = true;
    return !output.overflowed() || fail(output, "QUOTA_EXCEEDED", error, "CAPACITY");
}

bool ManagedConfigApplyService::mqttTestStatus(const String& testId, JsonDocument& output, String& error) {
    std::lock_guard<std::mutex> lock(mutex_);
    output.clear();
    if (!initialized_) return fail(output, "DEVICE_CHANNEL_UNAVAILABLE", error, "MCP adapter allocation failed");
    if (testId.isEmpty() || testId.length() > 64) {
        return fail(output, "INVALID_ARGUMENT", error, "Invalid testId");
    }
    if (!mqttTestStatusReader_) {
        return fail(output, "CAPABILITY_UNSUPPORTED", error, "MQTT test status unavailable");
    }
    output["success"] = true;
    JsonObject data = output["data"].to<JsonObject>();
    if (!mqttTestStatusReader_(testId, data, error)) {
        const String code = error.isEmpty() ? String("DEVICE_CHANNEL_UNAVAILABLE") : error;
        return fail(output, code.c_str(), error, error.c_str());
    }
    return !output.overflowed() || fail(output, "QUOTA_EXCEEDED", error, "CAPACITY");
}

void ManagedConfigApplyService::clearCandidates(std::vector<Candidate>& candidates) {
    for (auto& candidate : candidates) candidate.value.clear();
    candidates.clear();
}

#ifndef UNIT_TEST
void ManagedConfigApplyService::setProtocolManager(ProtocolManager* manager) {
    if (defaults_) defaults_->protocol.setManager(manager);
}

void ManagedConfigApplyService::setNetworkManager(FBNetworkManager* manager) {
    if (defaults_) defaults_->network.setManager(manager);
}
#endif

} // namespace FastBee

#endif // FASTBEE_ENABLE_MCP_CONFIG || UNIT_TEST
