#ifndef MANAGED_CONFIG_APPLY_SERVICE_H
#define MANAGED_CONFIG_APPLY_SERVICE_H

#include <Arduino.h>
#include <ArduinoJson.h>
#include <mutex>
#include <vector>

#include "core/ManagedConfigRevision.h"

class ProtocolManager;
class FBNetworkManager;

namespace FastBee {

inline void stripFeatureGenerationMetadata(JsonVariant value) {
    if (value.is<JsonObject>()) value.remove("updatedAt");
}

struct ManagedPreflightResult {
    bool allowed = true;
    bool pendingRestart = false;
    String error;
};

enum class ManagedAdapterApplyStatus : uint8_t {
    Persisted,
    PendingRestart,
    SaveFailed,
    Unknown,
    Rejected,
};

struct ManagedAdapterApplyResult {
    ManagedAdapterApplyStatus status = ManagedAdapterApplyStatus::Rejected;
    bool pendingRestart = false;
    String error;
};

class ManagedConfigSectionAdapter {
public:
    virtual ~ManagedConfigSectionAdapter() = default;
    virtual const char* section() const = 0;
    virtual uint32_t schemaVersion() const = 0;
    virtual bool readRedacted(JsonDocument& output, String& error) = 0;
    virtual String revision(JsonVariantConst value, String&) {
        return ManagedConfigRevision::sectionHash(value);
    }
    virtual String revision(String& error) {
        JsonDocument value;
        if (!readRedacted(value, error) || value.overflowed() || !value.is<JsonObject>()) {
            if (error.isEmpty()) error = "CONFIG_READ_FAILED";
            return "";
        }
        return revision(value, error);
    }
    virtual bool validate(JsonVariantConst candidate, String& error) = 0;
    virtual bool preflight(JsonVariantConst candidate, ManagedPreflightResult& result,
                           String& error) = 0;
    virtual bool preflightGraph(JsonVariantConst candidate, JsonVariantConst,
                                ManagedPreflightResult& result, String& error) {
        return preflight(candidate, result, error);
    }
    virtual ManagedAdapterApplyResult apply(JsonVariantConst candidate, String& error) = 0;
    virtual bool readback(JsonVariantConst expected, String& error) = 0;
    virtual const char* const* dependencies(size_t& count) const = 0;
    virtual const char* const* secretFields(size_t& count) const = 0;
    virtual bool readOnly() const { return false; }
    /**
     * 读取未脱敏的当前值（仅限受控秘密恢复路径，如连接测试暂存与协议应用；
     * 默认回落到脱敏读——无秘密分节两者等价）。
     */
    virtual bool readPlain(JsonDocument& output, String& error) { return readRedacted(output, error); }
    virtual bool writeSecret(const String& secretRef, const String& value, String& error) {
        (void)secretRef;
        (void)value;
        (void)error;
        return false;
    }
};

class ManagedConfigApplyService {
public:
    static constexpr size_t kMaxAdapters = 16;
    static constexpr size_t kMaxRequestBodyBytes = 32768;
    static constexpr size_t kMaxSnapshotResultBytes = 96 * 1024;
    static constexpr size_t kMaxOperations = 8;
    static constexpr size_t kMaxOperationHistory = 8;
    static constexpr size_t kMaxAggregateBytes = 96 * 1024;
    static constexpr size_t kMaxHistoryBytes = 96 * 1024;

    explicit ManagedConfigApplyService(bool registerDefaults = true);
    ~ManagedConfigApplyService();

    ManagedConfigApplyService(const ManagedConfigApplyService&) = delete;
    ManagedConfigApplyService& operator=(const ManagedConfigApplyService&) = delete;

    bool registerAdapter(ManagedConfigSectionAdapter* adapter);
    bool capabilities(JsonDocument& output, String& error, bool metadataOnly = false);
    bool snapshot(const std::vector<String>& sections, JsonDocument& output, String& error);
    bool preflight(JsonDocument& request, JsonDocument& output, String& error);
    String apply(JsonDocument& request, JsonDocument& output, String& error);
    bool operation(const String& operationId, JsonDocument& output, String& error);
    bool recoverOperation(const String& operationId, JsonDocument& output, String& error);
    String rollback(JsonVariantConst request, JsonDocument& output, String& error);
    bool storeSecret(const String& secretRef, const String& value,
                     const String& idempotencyKey, String& error);

    /**
     * 有界 MQTT 连接测试钩子（生产由 MqttRouteHandler 的暂存/恢复生命周期实现）：
     * starter 暂存候选并触发一次性受控重建，返回测试 ID；reader 按测试 ID 读取
     * finished/connected 等状态。测试永不持久化候选，秘密只来自设备本地配置。
     */
    typedef bool (*MqttTestStarter)(JsonVariantConst mqttCandidate, String& testId, String& error);
    typedef bool (*MqttTestStatusReader)(const String& testId, JsonObject result, String& error);

    bool mqttTest(JsonVariantConst request, JsonDocument& output, String& error);
    bool mqttTestStatus(const String& testId, JsonDocument& output, String& error);
    void setMqttTestHooks(MqttTestStarter starter, MqttTestStatusReader reader) {
        mqttTestStarter_ = starter;
        mqttTestStatusReader_ = reader;
    }

#ifndef UNIT_TEST
    void setProtocolManager(ProtocolManager* manager);
    void setNetworkManager(FBNetworkManager* manager);
#endif

private:
    struct Candidate {
        ManagedConfigSectionAdapter* adapter = nullptr;
        JsonDocument value;
        String sectionBaseRevision;
        bool deletion = false;
    };

    struct StepRecord {
        String section;
        String state = "PENDING";
        bool accepted = false;
        bool persisted = false;
        bool readback = false;
        bool observed = false;
        bool physicalConfirmed = false;
        bool pendingRestart = false;
        String error;
        JsonDocument previous;
        JsonDocument expected;
    };

    struct OperationRecord {
        String id;
        String idempotencyKey;
        String requestHash;
        String parentOperationId;
        String state;
        String error;
        bool manualRecoveryRequired = false;
        bool readbackRequired = false;
        bool pendingRestart = false;
        bool rollback = false;
        size_t recoveryBytes = 0;
        bool snapshotsRetired = false;
        size_t stepCount = 0;
        StepRecord steps[kMaxOperations];
    };

    struct SecretRecord {
        String key;
        String requestHash;
    };

    mutable std::mutex mutex_;
    std::vector<ManagedConfigSectionAdapter*> adapters_;
    std::vector<OperationRecord> operations_;
    std::vector<SecretRecord> secrets_;
    uint32_t nextOperation_ = 1;
    size_t historyBytes_ = 0;
    bool initialized_ = true;
    String globalRevisionCache_;
    String unresolvedOperationId_;
    String manualRecoveryOperationId_;
    MqttTestStarter mqttTestStarter_ = nullptr;
    MqttTestStatusReader mqttTestStatusReader_ = nullptr;
    struct DefaultAdapters;
    DefaultAdapters* defaults_ = nullptr;

    ManagedConfigSectionAdapter* adapter(const String& section) const;
    String currentRevision(String* error = nullptr);
    String currentSectionRevision(ManagedConfigSectionAdapter& adapter, String& error) const;
    bool readValue(ManagedConfigSectionAdapter& adapter, JsonDocument& output,
                   String& error) const;
    bool parseCandidates(JsonVariantConst operations, std::vector<Candidate>& candidates,
                         JsonDocument& output, String& error);
    bool buildCandidate(Candidate& candidate, JsonVariantConst patch, JsonDocument& output,
                        String& error);
    bool checkCandidate(Candidate& candidate, JsonDocument& output, String& error);
    bool buildCandidateGraph(const std::vector<Candidate>& candidates, JsonDocument& graph,
                             String& error);
    bool reviewMigrationCandidates(JsonDocument& request, std::vector<Candidate>& candidates,
                                   JsonDocument& protocolDocument, JsonDocument& output, String& error,
                                   bool rebuildCandidates);
    bool combinedPreflight(JsonDocument& request, std::vector<Candidate>& candidates,
                           JsonDocument& protocolDocument, JsonDocument& output, String& error,
                           bool rebuildCandidates);
    bool checkUnknownGate(JsonDocument& output, String& error) const;
    bool checkManualRecoveryGate(JsonDocument& output, String& error,
                                 const String& allowedOperationId = "") const;
    void orderCandidates(std::vector<Candidate>& candidates, bool reverse) const;
    bool checkRevision(const Candidate& candidate, String& error) const;
    OperationRecord* findIdempotency(const String& key);
    OperationRecord* findOperation(const String& id);
    String newOperationId(const String& key, const String& requestHash);
    void serializeOperation(const OperationRecord& operation, JsonDocument& output) const;
    void pruneOperationHistory();
    void clearCandidates(std::vector<Candidate>& candidates);
    void clearDefaults();
#ifndef UNIT_TEST
    void registerDefaultAdapters();
#endif
};

} // namespace FastBee

#endif // MANAGED_CONFIG_APPLY_SERVICE_H
