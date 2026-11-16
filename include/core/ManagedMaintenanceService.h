#pragma once

#include <Arduino.h>
#include <ArduinoJson.h>
#include <functional>
#include <mutex>
#include <vector>

#include "core/Sha256.h"

namespace FastBee {

struct ManagedMaintenanceHooks {
    std::function<String()> currentRevision;
    std::function<unsigned long()> nowMillis;
    std::function<bool(String&)> restart;
    std::function<bool(const String&, const String&, const String&, String&)> accountUpdate;
    std::function<bool(const String&, String&)> accountUnlock;
    std::function<bool(const String&, String&)> factoryReset;
    std::function<bool(const String&, const String&, const String&, String&)> output;
    std::function<bool(size_t, String&)> otaBegin;
    std::function<size_t(const uint8_t*, size_t, String&)> otaWrite;
    std::function<bool(String&)> otaEnd;
    std::function<void()> otaCancel;
};

class ManagedMaintenanceService {
public:
    static constexpr size_t kMaxHistory = 4;
    static constexpr size_t kMaxFirmwareBytes = 16 * 1024 * 1024;
    // UPLOAD_REQUIRED 上传停滞超时：超时转 UNKNOWN 并取消 OTA 会话，不自动重试。
    static constexpr uint32_t kOtaUploadStallTimeoutMs = 120000;

    void setHooks(const ManagedMaintenanceHooks& hooks) { hooks_ = hooks; }
    bool execute(JsonVariantConst request, JsonDocument& output, String& error, void* requestContext = nullptr);
    void* requestContext() const { return requestContext_; }
    bool writeOta(const String& operationId, size_t index, const uint8_t* data, size_t len, bool final,
                  JsonDocument& output, String& error);
    JsonDocument operation(const String& operationId);

    static String approvalHash(const String& operationId, const String& action, const String& target,
                               JsonVariantConst parameters, const String& currentRevision, const String& channel);

private:
    struct OperationRecord {
        String id;
        String action;
        String target;
        String approval;
        String state;
        String error;
        bool accepted = false;
        bool persisted = false;
        bool readback = false;
        bool observed = false;
        bool physicalConfirmed = false;
        bool pendingRestart = false;
        size_t expectedBytes = 0;
        size_t receivedBytes = 0;
        String expectedSha256;
        Sha256 sha256;
        bool otaStarted = false;
        bool otaActive = false;
        uint32_t lastOtaProgressMs = 0;
    };

    mutable std::mutex mutex_;
    ManagedMaintenanceHooks hooks_;
    std::vector<OperationRecord> operations_;
    void* requestContext_ = nullptr;

    OperationRecord* find(const String& operationId);
    const OperationRecord* find(const String& operationId) const;
    JsonDocument view(const OperationRecord& operation) const;
    void executionView(const OperationRecord& operation, JsonDocument& output, String& error);
    bool fail(JsonDocument& output, String& error, const char* code);
    uint32_t nowMs() const;
    bool expireOtaUploadIfStalled(OperationRecord& operation);
    static bool validRequest(JsonVariantConst request, String& error);
};

} // namespace FastBee
