#include "core/ManagedMaintenanceService.h"

#include "core/FeatureFlags.h"
#include "core/ManagedConfigRevision.h"

#if (FASTBEE_ENABLE_MCP_CONFIG && FASTBEE_ENABLE_MCP_MAINTENANCE) || defined(UNIT_TEST)

namespace FastBee {
namespace {

String text(JsonVariantConst object, const char* key) {
    const char* value = object[key].as<const char*>();
    return value == nullptr ? String() : String(value);
}

String hexDigest(const uint8_t digest[32]) {
    static const char hex[] = "0123456789abcdef";
    char output[65];
    for (size_t i = 0; i < 32; ++i) {
        output[i * 2] = hex[digest[i] >> 4];
        output[i * 2 + 1] = hex[digest[i] & 15];
    }
    output[64] = 0;
    return String(output);
}

bool exactKeys(JsonVariantConst parameters, const char* const* keys, size_t count) {
    if (!parameters.is<JsonObjectConst>() || parameters.size() != count) return false;
    for (size_t i = 0; i < count; ++i) {
        if (parameters[keys[i]].isNull()) return false;
    }
    return true;
}

} // namespace

String ManagedMaintenanceService::approvalHash(const String& operationId, const String& action,
        const String& target, JsonVariantConst parameters, const String& currentRevision, const String& channel) {
    JsonDocument request;
    request["action"] = action;
    request["target"] = target;
    request["parameters"].set(parameters);
    request["currentRevision"] = currentRevision;
    request["channel"] = channel;
    std::string canonical;
    if (!ManagedConfigRevision::canonicalJson(request, canonical)) return String();
    return ManagedConfigRevision::sha256(std::string("fastbee-mcp-maintenance-v1\n") + operationId.c_str()
        + "\n" + canonical);
}

bool ManagedMaintenanceService::validRequest(JsonVariantConst request, String& error) {
    if (!request.is<JsonObjectConst>()) {
        error = "INVALID_ARGUMENT";
        return false;
    }
    const String operationId = text(request, "operationId");
    const String action = text(request, "action");
    const String target = text(request, "target");
    const String revision = text(request, "currentRevision");
    const String channel = text(request, "channel");
    if (operationId.isEmpty() || operationId.length() > 64 || target.isEmpty() || target.length() > 64
        || revision.isEmpty() || revision.length() > 128 || (channel != "ADMIN" && channel != "DEVICE_BROWSER")) {
        error = "INVALID_ARGUMENT";
        return false;
    }
    static const char* const actions[] = {"OTA_UPLOAD", "RESTART", "FACTORY_RESET", "ACCOUNT_UPDATE",
        "ACCOUNT_UNLOCK", "OUTPUT_COMMAND"};
    bool actionValid = false;
    for (const char* candidate : actions) if (action == candidate) actionValid = true;
    if (!actionValid) {
        error = "INVALID_ARGUMENT";
        return false;
    }
    if ((action == "OTA_UPLOAD" || action == "FACTORY_RESET" || action == "ACCOUNT_UPDATE"
        || action == "ACCOUNT_UNLOCK") && channel != "DEVICE_BROWSER") {
        error = "DEVICE_BROWSER_REQUIRED";
        return false;
    }
    JsonVariantConst parameters = request["parameters"];
    if (action == "OTA_UPLOAD") {
        static const char* const keys[] = {"fileName", "sizeBytes", "sha256"};
        const String sha = text(parameters, "sha256");
        if (!exactKeys(parameters, keys, 3) || target != text(parameters, "fileName")
            || !parameters["sizeBytes"].is<uint32_t>() || parameters["sizeBytes"].as<uint32_t>() == 0
            || parameters["sizeBytes"].as<uint32_t>() > kMaxFirmwareBytes || sha.length() != 64) {
            error = "INVALID_ARGUMENT";
            return false;
        }
        for (size_t i = 0; i < sha.length(); ++i) {
            const char c = sha[i];
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
                error = "INVALID_ARGUMENT";
                return false;
            }
        }
    } else if (action == "FACTORY_RESET") {
        static const char* const keys[] = {"currentSecretRef"};
        if (!exactKeys(parameters, keys, 1) || text(parameters, "currentSecretRef") != "account.currentPassword") {
            error = "INVALID_ARGUMENT";
            return false;
        }
    } else if (action == "ACCOUNT_UPDATE") {
        static const char* const keys[] = {"currentSecretRef", "newSecretRef"};
        if (!exactKeys(parameters, keys, 2) || text(parameters, "currentSecretRef") != "account.currentPassword"
            || text(parameters, "newSecretRef") != "account.newPassword") {
            error = "INVALID_ARGUMENT";
            return false;
        }
    } else if (action == "OUTPUT_COMMAND") {
        static const char* const keys[] = {"command", "value"};
        const String command = text(parameters, "command");
        if (!exactKeys(parameters, keys, 2)
            || (command != "SET" && command != "TOGGLE" && command != "MODBUS_WRITE")
            || !parameters["value"].is<double>()) {
            error = "INVALID_ARGUMENT";
            return false;
        }
    } else if (!exactKeys(parameters, nullptr, 0)) {
        error = "INVALID_ARGUMENT";
        return false;
    }
    return true;
}

bool ManagedMaintenanceService::fail(JsonDocument& output, String& error, const char* code) {
    error = code;
    output.clear();
    output["success"] = false;
    output["error"] = code;
    return false;
}

ManagedMaintenanceService::OperationRecord* ManagedMaintenanceService::find(const String& operationId) {
    for (auto& operation : operations_) if (operation.id == operationId) return &operation;
    return nullptr;
}

const ManagedMaintenanceService::OperationRecord* ManagedMaintenanceService::find(const String& operationId) const {
    for (const auto& operation : operations_) if (operation.id == operationId) return &operation;
    return nullptr;
}

uint32_t ManagedMaintenanceService::nowMs() const {
    return static_cast<uint32_t>(hooks_.nowMillis ? hooks_.nowMillis() : millis());
}

bool ManagedMaintenanceService::expireOtaUploadIfStalled(OperationRecord& operation) {
    if (operation.action != "OTA_UPLOAD" || operation.state != "UPLOAD_REQUIRED") return false;
    // 无符号差值对 millis() 计数回绕安全；超时只转 UNKNOWN（只读恢复），不自动重试。
    if (nowMs() - operation.lastOtaProgressMs < kOtaUploadStallTimeoutMs) return false;
    if (operation.otaActive && hooks_.otaCancel) hooks_.otaCancel();
    operation.otaActive = false;
    operation.state = "UNKNOWN";
    operation.error = "OUTCOME_UNKNOWN";
    return true;
}

JsonDocument ManagedMaintenanceService::view(const OperationRecord& operation) const {
    JsonDocument output;
    output["success"] = true;
    output["operationId"] = operation.id;
    output["state"] = operation.state;
    if (!operation.error.isEmpty()) output["error"] = operation.error;
    JsonObject step = output["steps"].to<JsonArray>().add<JsonObject>();
    step["section"] = "maintenance";
    step["state"] = operation.state == "UPLOAD_REQUIRED" ? "PENDING" : operation.state;
    step["accepted"] = operation.accepted;
    step["persisted"] = operation.persisted;
    step["readback"] = operation.readback;
    step["observed"] = operation.observed;
    step["physicalConfirmed"] = operation.physicalConfirmed;
    step["pendingRestart"] = operation.pendingRestart;
    if (!operation.error.isEmpty()) step["error"] = operation.error;
    return output;
}

JsonDocument ManagedMaintenanceService::operation(const String& operationId) {
    std::lock_guard<std::mutex> lock(mutex_);
    const OperationRecord* found = find(operationId);
    if (found == nullptr) {
        JsonDocument missing;
        missing["success"] = false;
        missing["error"] = "OPERATION_NOT_FOUND";
        return missing;
    }
    return view(*found);
}

void ManagedMaintenanceService::executionView(const OperationRecord& operation, JsonDocument& output, String& error) {
    output = view(operation);
    if (operation.state == "FAILED" || operation.state == "UNKNOWN") {
        output["success"] = false;
        error = operation.error;
    }
}

bool ManagedMaintenanceService::execute(JsonVariantConst request, JsonDocument& output, String& error,
        void* requestContext) {
    std::lock_guard<std::mutex> lock(mutex_);
    requestContext_ = requestContext;
    if (!validRequest(request, error)) return fail(output, error, error.isEmpty() ? "INVALID_ARGUMENT" : error.c_str());
    const String operationId = text(request, "operationId");
    const String action = text(request, "action");
    const String target = text(request, "target");
    const String revision = text(request, "currentRevision");
    const String channel = text(request, "channel");
    const String expectedApproval = approvalHash(operationId, action, target, request["parameters"], revision, channel);
    if (expectedApproval.isEmpty() || expectedApproval != text(request, "approvalHash")) {
        return fail(output, error, "CONFIRMATION_REQUIRED");
    }
    if (OperationRecord* existing = find(operationId)) {
        if (existing->approval != expectedApproval) return fail(output, error, "IDEMPOTENCY_CONFLICT");
        executionView(*existing, output, error);
        return existing->state != "FAILED";
    }
    if (hooks_.currentRevision && hooks_.currentRevision() != revision) {
        return fail(output, error, "CONFIG_REVISION_CONFLICT");
    }
    for (auto& operation : operations_) {
        expireOtaUploadIfStalled(operation);
        if (operation.state == "UPLOAD_REQUIRED" || operation.state == "APPLYING") {
            return fail(output, error, "OPERATION_IN_PROGRESS");
        }
    }
    if (operations_.size() >= kMaxHistory) operations_.erase(operations_.begin());
    OperationRecord record;
    record.id = operationId;
    record.action = action;
    record.target = target;
    record.approval = expectedApproval;
    record.state = "APPLYING";
    operations_.push_back(std::move(record));
    OperationRecord* current = find(operationId);
    bool accepted = false;
    String actionError;
    if (action == "RESTART") {
        accepted = hooks_.restart && hooks_.restart(actionError);
        current->pendingRestart = accepted;
    } else if (action == "FACTORY_RESET") {
        const String password = text(request["secretValues"], "currentPassword");
        accepted = !password.isEmpty() && hooks_.factoryReset && hooks_.factoryReset(password, actionError);
        current->persisted = accepted;
        current->pendingRestart = accepted;
    } else if (action == "ACCOUNT_UPDATE") {
        const String currentPassword = text(request["secretValues"], "currentPassword");
        const String newPassword = text(request["secretValues"], "newPassword");
        accepted = !currentPassword.isEmpty() && !newPassword.isEmpty() && hooks_.accountUpdate
            && hooks_.accountUpdate(target, currentPassword, newPassword, actionError);
        current->persisted = accepted;
    } else if (action == "ACCOUNT_UNLOCK") {
        accepted = hooks_.accountUnlock && hooks_.accountUnlock(target, actionError);
        current->persisted = accepted;
    } else if (action == "OUTPUT_COMMAND") {
        const String command = text(request["parameters"], "command");
        String value;
        serializeJson(request["parameters"]["value"], value);
        accepted = hooks_.output && hooks_.output(target, command, value, actionError);
    } else if (action == "OTA_UPLOAD") {
        current->expectedBytes = request["parameters"]["sizeBytes"].as<size_t>();
        current->expectedSha256 = text(request["parameters"], "sha256");
        current->lastOtaProgressMs = nowMs();
        current->state = "UPLOAD_REQUIRED";
        executionView(*current, output, error);
        return true;
    }
    current->accepted = accepted;
    const bool factoryPartial = action == "FACTORY_RESET" && actionError == "OUTCOME_UNKNOWN";
    current->state = accepted ? "SUCCEEDED" : factoryPartial ? "UNKNOWN" : "FAILED";
    current->error = accepted ? String()
        : factoryPartial ? String("OUTCOME_UNKNOWN")
        : action == "FACTORY_RESET" ? String("FACTORY_RESET_FAILED")
        : (actionError.isEmpty() ? String("MAINTENANCE_REJECTED") : actionError);
    executionView(*current, output, error);
    return accepted;
}

bool ManagedMaintenanceService::writeOta(const String& operationId, size_t index, const uint8_t* data,
        size_t len, bool final, JsonDocument& output, String& error) {
    std::lock_guard<std::mutex> lock(mutex_);
    OperationRecord* current = find(operationId);
    if (current != nullptr) expireOtaUploadIfStalled(*current);
    if (current == nullptr || current->action != "OTA_UPLOAD" || current->state != "UPLOAD_REQUIRED") {
        return fail(output, error, "OTA_OPERATION_CONFLICT");
    }
    if (index != current->receivedBytes) return fail(output, error, "OTA_OFFSET_CONFLICT");
    if (data == nullptr && len > 0) return fail(output, error, "INVALID_ARGUMENT");
    if (len > current->expectedBytes - current->receivedBytes) return fail(output, error, "OTA_SIZE_EXCEEDED");
    if (!current->otaStarted) {
        String beginError;
        if (!hooks_.otaBegin || !hooks_.otaBegin(current->expectedBytes, beginError)) {
            current->state = "FAILED";
            current->error = beginError.isEmpty() ? String("OTA_BEGIN_FAILED") : beginError;
            executionView(*current, output, error);
            return false;
        }
        current->otaStarted = true;
        current->otaActive = true;
        current->sha256 = Sha256();
    }
    if (len > 0) {
        String writeError;
        const size_t written = hooks_.otaWrite ? hooks_.otaWrite(data, len, writeError) : 0;
        if (written != len) {
            if (hooks_.otaCancel) hooks_.otaCancel();
            current->otaActive = false;
            current->state = "UNKNOWN";
            current->error = "OUTCOME_UNKNOWN";
            executionView(*current, output, error);
            return false;
        }
        current->sha256.update(data, len);
        current->receivedBytes += len;
    }
    current->lastOtaProgressMs = nowMs();
    if (!final) {
        executionView(*current, output, error);
        return true;
    }
    if (current->receivedBytes != current->expectedBytes) {
        // final 尺寸不符：已写入的分片必须取消 OTA 会话，不得滞留 UPLOAD_REQUIRED。
        if (hooks_.otaCancel) hooks_.otaCancel();
        current->otaActive = false;
        current->state = "FAILED";
        current->error = "OTA_SIZE_CONFLICT";
        error = "OTA_SIZE_CONFLICT";
        executionView(*current, output, error);
        return false;
    }
    uint8_t digest[32];
    Sha256 completed = current->sha256;
    completed.finish(digest);
    if (hexDigest(digest) != current->expectedSha256) {
        if (hooks_.otaCancel) hooks_.otaCancel();
        current->otaActive = false;
        current->state = "FAILED";
        current->error = "OTA_SHA256_CONFLICT";
        executionView(*current, output, error);
        return false;
    }
    String endError;
    const bool ended = hooks_.otaEnd && hooks_.otaEnd(endError);
    current->otaActive = false;
    current->accepted = ended;
    current->persisted = ended;
    current->pendingRestart = ended;
    current->state = ended ? "SUCCEEDED" : "UNKNOWN";
    current->error = ended ? String() : (endError.isEmpty() ? String("OUTCOME_UNKNOWN") : endError);
    executionView(*current, output, error);
    return ended;
}

} // namespace FastBee

#endif
