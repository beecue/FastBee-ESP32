#include <unity.h>
#include <Arduino.h>
#include <ArduinoJson.h>

#include "core/ManagedMaintenanceService.h"
#include "../src/core/ManagedMaintenanceService.cpp"

namespace {

JsonDocument parse(const char* text) {
    JsonDocument document;
    deserializeJson(document, text);
    return document;
}

struct Fixture {
    FastBee::ManagedMaintenanceService service;
    int restartCalls = 0;
    int accountCalls = 0;
    int outputCalls = 0;
    int factoryCalls = 0;
    int otaBeginCalls = 0;
    int otaEndCalls = 0;
    int otaCancelCalls = 0;
    bool outputAccepted = true;
    String revision = "rev-1";
    unsigned long now = 1000;
    std::vector<uint8_t> firmware;

    Fixture() {
        FastBee::ManagedMaintenanceHooks hooks;
        hooks.currentRevision = [this] { return revision; };
        hooks.nowMillis = [this] { return now; };
        hooks.restart = [this](String& error) { ++restartCalls; return true; };
        hooks.accountUpdate = [this](const String&, const String& current, const String& next, String& error) {
            ++accountCalls;
            return current == "old-secret" && next == "new-secret";
        };
        hooks.accountUnlock = [this](const String&, String& error) { return true; };
        hooks.factoryReset = [this](const String& password, String& error) {
            ++factoryCalls;
            if (password == "partial-secret") error = "OUTCOME_UNKNOWN";
            else if (password != "old-secret") error = "Current password verification failed";
            return password == "old-secret";
        };
        hooks.output = [this](const String&, const String&, const String&, String& error) {
            ++outputCalls;
            if (!outputAccepted) error = "CONTROL_TARGET_UNKNOWN";
            return outputAccepted;
        };
        hooks.otaBegin = [this](size_t size, String& error) { ++otaBeginCalls; return size == 4; };
        hooks.otaWrite = [this](const uint8_t* data, size_t len, String& error) {
            firmware.insert(firmware.end(), data, data + len);
            return len;
        };
        hooks.otaEnd = [this](String& error) { ++otaEndCalls; return true; };
        hooks.otaCancel = [this] { ++otaCancelCalls; };
        service.setHooks(hooks);
    }

    void executeOtaUpload(const char* operationId, JsonDocument& output, String& error) {
        JsonDocument input = request(operationId, "OTA_UPLOAD", "test.bin",
            "{\"fileName\":\"test.bin\",\"sizeBytes\":4,\"sha256\":\"9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08\"}",
            "DEVICE_BROWSER");
        TEST_ASSERT_TRUE(service.execute(input, output, error));
        TEST_ASSERT_EQUAL_STRING("UPLOAD_REQUIRED", output["state"].as<const char*>());
    }

    static JsonDocument request(const char* operationId, const char* action, const char* target,
                                const char* parametersJson, const char* channel = "ADMIN");
};

String approval(const char* operationId, const char* action, const char* target,
                const char* parametersJson, const char* channel = "ADMIN") {
    JsonDocument parameters;
    deserializeJson(parameters, parametersJson);
    return FastBee::ManagedMaintenanceService::approvalHash(operationId, action, target, parameters,
        "rev-1", channel);
}

JsonDocument Fixture::request(const char* operationId, const char* action, const char* target,
                              const char* parametersJson, const char* channel) {
    JsonDocument document;
    document["operationId"] = operationId;
    document["action"] = action;
    document["target"] = target;
    document["currentRevision"] = "rev-1";
    document["channel"] = channel;
    document["deviceIdempotencyKey"] = operationId;
    JsonDocument parameters;
    deserializeJson(parameters, parametersJson);
    document["parameters"].set(parameters);
    document["approvalHash"] = approval(operationId, action, target, parametersJson, channel);
    return document;
}

void test_maintenance_requires_matching_approval_revision_and_idempotency() {
    Fixture fixture;
    JsonDocument output;
    String error;
    JsonDocument input = Fixture::request("op-restart", "RESTART", "device", "{}");
    input["approvalHash"] = "0000000000000000000000000000000000000000000000000000000000000000";
    TEST_ASSERT_FALSE(fixture.service.execute(input, output, error));
    TEST_ASSERT_EQUAL_STRING("CONFIRMATION_REQUIRED", error.c_str());

    input["approvalHash"] = approval("op-restart", "RESTART", "device", "{}");
    TEST_ASSERT_TRUE(fixture.service.execute(input, output, error));
    TEST_ASSERT_EQUAL_STRING("SUCCEEDED", output["state"].as<const char*>());
    TEST_ASSERT_TRUE(output["steps"][0]["accepted"].as<bool>());
    TEST_ASSERT_FALSE(output["steps"][0]["observed"].as<bool>());
    TEST_ASSERT_TRUE(fixture.service.execute(input, output, error));
    TEST_ASSERT_EQUAL(1, fixture.restartCalls);

    input["target"] = "other";
    // 修改 target 后必须按真实契约为改后 target 重算一次性确认哈希，才能真正进入
    // 幂等冲突分支；否则校验顺序会先落在 CONFIRMATION_REQUIRED。
    input["approvalHash"] = approval("op-restart", "RESTART", "other", "{}");
    TEST_ASSERT_FALSE(fixture.service.execute(input, output, error));
    TEST_ASSERT_EQUAL_STRING("IDEMPOTENCY_CONFLICT", error.c_str());
    fixture.revision = "rev-2";
    JsonDocument second = Fixture::request("op-restart-2", "RESTART", "device", "{}");
    TEST_ASSERT_FALSE(fixture.service.execute(second, output, error));
    TEST_ASSERT_EQUAL_STRING("CONFIG_REVISION_CONFLICT", error.c_str());
    TEST_ASSERT_EQUAL(1, fixture.restartCalls);
}

void test_maintenance_consumes_account_secrets_without_persisting_them() {
    Fixture fixture;
    JsonDocument output;
    String error;
    JsonDocument input = Fixture::request("op-account", "ACCOUNT_UPDATE", "admin",
        "{\"currentSecretRef\":\"account.currentPassword\",\"newSecretRef\":\"account.newPassword\"}",
        "DEVICE_BROWSER");
    input["secretValues"]["currentPassword"] = "old-secret";
    input["secretValues"]["newPassword"] = "new-secret";
    TEST_ASSERT_TRUE(fixture.service.execute(input, output, error));
    TEST_ASSERT_EQUAL(1, fixture.accountCalls);
    // 账号写成功：accepted/persisted 为 true，但不得以 accepted 伪造 readback。
    TEST_ASSERT_TRUE(output["steps"][0]["accepted"].as<bool>());
    TEST_ASSERT_TRUE(output["steps"][0]["persisted"].as<bool>());
    TEST_ASSERT_FALSE(output["steps"][0]["readback"].as<bool>());
    String serialized;
    serializeJson(fixture.service.operation("op-account"), serialized);
    TEST_ASSERT_NULL(strstr(serialized.c_str(), "old-secret"));
    TEST_ASSERT_NULL(strstr(serialized.c_str(), "new-secret"));

    JsonDocument unlock = Fixture::request("op-unlock", "ACCOUNT_UNLOCK", "admin", "{}", "DEVICE_BROWSER");
    TEST_ASSERT_TRUE(fixture.service.execute(unlock, output, error));
    TEST_ASSERT_TRUE(output["steps"][0]["accepted"].as<bool>());
    TEST_ASSERT_TRUE(output["steps"][0]["persisted"].as<bool>());
    TEST_ASSERT_FALSE(output["steps"][0]["readback"].as<bool>());

    JsonDocument factory = Fixture::request("op-factory", "FACTORY_RESET", "device",
        "{\"currentSecretRef\":\"account.currentPassword\"}", "DEVICE_BROWSER");
    factory["secretValues"]["currentPassword"] = "old-secret";
    int contextMarker = 0;
    TEST_ASSERT_TRUE(fixture.service.execute(factory, output, error, &contextMarker));
    TEST_ASSERT_EQUAL_PTR(&contextMarker, fixture.service.requestContext());
    TEST_ASSERT_TRUE(fixture.service.execute(factory, output, error));
    TEST_ASSERT_EQUAL(1, fixture.factoryCalls);
}

void test_maintenance_ota_enforces_offset_size_digest_and_late_chunks() {
    Fixture fixture;
    JsonDocument output;
    String error;
    fixture.executeOtaUpload("op-ota", output, error);
    const uint8_t text[] = {'t', 'e', 's', 't'};
    TEST_ASSERT_FALSE(fixture.service.writeOta("op-ota", 1, text, 1, false, output, error));
    TEST_ASSERT_EQUAL_STRING("OTA_OFFSET_CONFLICT", error.c_str());
    TEST_ASSERT_TRUE(fixture.service.writeOta("op-ota", 0, text, 4, true, output, error));
    TEST_ASSERT_EQUAL_STRING("SUCCEEDED", output["state"].as<const char*>());
    TEST_ASSERT_EQUAL(1, fixture.otaBeginCalls);
    TEST_ASSERT_EQUAL(1, fixture.otaEndCalls);
    TEST_ASSERT_FALSE(fixture.service.writeOta("op-ota", 4, text, 1, true, output, error));
    TEST_ASSERT_EQUAL_STRING("OTA_OPERATION_CONFLICT", error.c_str());
}

void test_maintenance_ota_stall_timeout_expires_unknown_and_unblocks() {
    Fixture fixture;
    JsonDocument output;
    String error;
    fixture.executeOtaUpload("op-ota-stall", output, error);
    const uint8_t text[] = {'t', 'e', 's', 't'};
    TEST_ASSERT_TRUE(fixture.service.writeOta("op-ota-stall", 0, text, 2, false, output, error));
    fixture.now += FastBee::ManagedMaintenanceService::kOtaUploadStallTimeoutMs;
    JsonDocument restart = Fixture::request("op-restart-after-stall", "RESTART", "device", "{}");
    TEST_ASSERT_TRUE(fixture.service.execute(restart, output, error));
    TEST_ASSERT_EQUAL(1, fixture.restartCalls);
    JsonDocument stalled = fixture.service.operation("op-ota-stall");
    TEST_ASSERT_EQUAL_STRING("UNKNOWN", stalled["state"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("OUTCOME_UNKNOWN", stalled["error"].as<const char*>());
    TEST_ASSERT_EQUAL(1, fixture.otaCancelCalls);
    // 不自动重试：超时后补写只报冲突，不恢复上传。
    TEST_ASSERT_FALSE(fixture.service.writeOta("op-ota-stall", 2, text, 2, true, output, error));
    TEST_ASSERT_EQUAL_STRING("OTA_OPERATION_CONFLICT", error.c_str());
}

void test_maintenance_ota_stall_before_first_chunk_expires_without_cancel() {
    Fixture fixture;
    JsonDocument output;
    String error;
    fixture.executeOtaUpload("op-ota-idle", output, error);
    fixture.now += FastBee::ManagedMaintenanceService::kOtaUploadStallTimeoutMs;
    JsonDocument restart = Fixture::request("op-restart-after-idle", "RESTART", "device", "{}");
    TEST_ASSERT_TRUE(fixture.service.execute(restart, output, error));
    JsonDocument stalled = fixture.service.operation("op-ota-idle");
    TEST_ASSERT_EQUAL_STRING("UNKNOWN", stalled["state"].as<const char*>());
    TEST_ASSERT_EQUAL(0, fixture.otaBeginCalls);
    TEST_ASSERT_EQUAL(0, fixture.otaCancelCalls);
}

void test_maintenance_ota_stall_timeout_is_millis_wraparound_safe() {
    Fixture fixture;
    JsonDocument output;
    String error;
    const uint32_t start = UINT32_MAX - 1000U;
    fixture.now = static_cast<unsigned long>(start);
    fixture.executeOtaUpload("op-ota-wrap", output, error);
    const uint8_t text[] = {'t', 'e', 's', 't'};
    TEST_ASSERT_TRUE(fixture.service.writeOta("op-ota-wrap", 0, text, 2, false, output, error));
    // 计数回绕后仍在停滞窗口内：上传继续占用，后续维护被拒。
    fixture.now = static_cast<unsigned long>(
        start + FastBee::ManagedMaintenanceService::kOtaUploadStallTimeoutMs / 2);
    JsonDocument restart = Fixture::request("op-restart-in-window", "RESTART", "device", "{}");
    TEST_ASSERT_FALSE(fixture.service.execute(restart, output, error));
    TEST_ASSERT_EQUAL_STRING("OPERATION_IN_PROGRESS", error.c_str());
    TEST_ASSERT_EQUAL(0, fixture.restartCalls);
    // 回绕后越过停滞窗口：按回绕安全 elapsed 判定超时。
    fixture.now = static_cast<unsigned long>(
        start + FastBee::ManagedMaintenanceService::kOtaUploadStallTimeoutMs);
    TEST_ASSERT_TRUE(fixture.service.execute(restart, output, error));
    TEST_ASSERT_EQUAL(1, fixture.restartCalls);
    JsonDocument stalled = fixture.service.operation("op-ota-wrap");
    TEST_ASSERT_EQUAL_STRING("UNKNOWN", stalled["state"].as<const char*>());
    TEST_ASSERT_EQUAL(1, fixture.otaCancelCalls);
}

void test_maintenance_ota_final_size_mismatch_cancels_and_unblocks() {
    Fixture fixture;
    JsonDocument output;
    String error;
    fixture.executeOtaUpload("op-ota-short", output, error);
    const uint8_t text[] = {'t', 'e', 's', 't'};
    TEST_ASSERT_FALSE(fixture.service.writeOta("op-ota-short", 0, text, 2, true, output, error));
    TEST_ASSERT_EQUAL_STRING("OTA_SIZE_CONFLICT", error.c_str());
    TEST_ASSERT_EQUAL(1, fixture.otaCancelCalls);
    JsonDocument finished = fixture.service.operation("op-ota-short");
    TEST_ASSERT_EQUAL_STRING("FAILED", finished["state"].as<const char*>());
    JsonDocument restart = Fixture::request("op-restart-after-short", "RESTART", "device", "{}");
    TEST_ASSERT_TRUE(fixture.service.execute(restart, output, error));
    TEST_ASSERT_EQUAL(1, fixture.restartCalls);
}

void test_maintenance_output_never_claims_physical_confirmation() {
    Fixture fixture;
    JsonDocument output;
    String error;
    JsonDocument input = Fixture::request("op-output", "OUTPUT_COMMAND", "relay-1",
        "{\"command\":\"SET\",\"value\":1}");
    TEST_ASSERT_TRUE(fixture.service.execute(input, output, error));
    TEST_ASSERT_EQUAL(1, fixture.outputCalls);
    TEST_ASSERT_FALSE(output["steps"][0]["physicalConfirmed"].as<bool>());
    TEST_ASSERT_FALSE(output["steps"][0]["observed"].as<bool>());
}

void test_maintenance_failures_are_explicit_but_operations_remain_readable() {
    Fixture fixture;
    fixture.outputAccepted = false;
    JsonDocument output;
    String error;
    JsonDocument rejected = Fixture::request("op-missing-output", "OUTPUT_COMMAND", "missing",
        "{\"command\":\"SET\",\"value\":1}");
    TEST_ASSERT_FALSE(fixture.service.execute(rejected, output, error));
    TEST_ASSERT_FALSE(output["success"].as<bool>());
    TEST_ASSERT_EQUAL_STRING("CONTROL_TARGET_UNKNOWN", error.c_str());
    JsonDocument operation = fixture.service.operation("op-missing-output");
    TEST_ASSERT_TRUE(operation["success"].as<bool>());
    TEST_ASSERT_EQUAL_STRING("FAILED", operation["state"].as<const char*>());

    JsonDocument wrongPassword = Fixture::request("op-factory-wrong-password", "FACTORY_RESET", "device",
        "{\"currentSecretRef\":\"account.currentPassword\"}", "DEVICE_BROWSER");
    wrongPassword["secretValues"]["currentPassword"] = "wrong-secret";
    TEST_ASSERT_FALSE(fixture.service.execute(wrongPassword, output, error));
    TEST_ASSERT_EQUAL_STRING("FACTORY_RESET_FAILED", error.c_str());
    TEST_ASSERT_EQUAL_STRING("FACTORY_RESET_FAILED", output["error"].as<const char*>());

    JsonDocument partialReset = Fixture::request("op-factory-partial", "FACTORY_RESET", "device",
        "{\"currentSecretRef\":\"account.currentPassword\"}", "DEVICE_BROWSER");
    partialReset["secretValues"]["currentPassword"] = "partial-secret";
    TEST_ASSERT_FALSE(fixture.service.execute(partialReset, output, error));
    TEST_ASSERT_EQUAL_STRING("OUTCOME_UNKNOWN", error.c_str());
    TEST_ASSERT_EQUAL_STRING("UNKNOWN", output["state"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("OUTCOME_UNKNOWN", output["error"].as<const char*>());

    fixture.executeOtaUpload("op-bad-sha", output, error);
    const uint8_t wrong[] = {'f', 'a', 'i', 'l'};
    TEST_ASSERT_FALSE(fixture.service.writeOta("op-bad-sha", 0, wrong, sizeof(wrong), true, output, error));
    TEST_ASSERT_FALSE(output["success"].as<bool>());
    TEST_ASSERT_EQUAL_STRING("OTA_SHA256_CONFLICT", error.c_str());
    operation = fixture.service.operation("op-bad-sha");
    TEST_ASSERT_TRUE(operation["success"].as<bool>());
    TEST_ASSERT_EQUAL_STRING("FAILED", operation["state"].as<const char*>());
}

} // namespace

void test_mcp_maintenance_group() {
    RUN_TEST(test_maintenance_requires_matching_approval_revision_and_idempotency);
    RUN_TEST(test_maintenance_consumes_account_secrets_without_persisting_them);
    RUN_TEST(test_maintenance_ota_enforces_offset_size_digest_and_late_chunks);
    RUN_TEST(test_maintenance_ota_stall_timeout_expires_unknown_and_unblocks);
    RUN_TEST(test_maintenance_ota_stall_before_first_chunk_expires_without_cancel);
    RUN_TEST(test_maintenance_ota_stall_timeout_is_millis_wraparound_safe);
    RUN_TEST(test_maintenance_ota_final_size_mismatch_cancels_and_unblocks);
    RUN_TEST(test_maintenance_output_never_claims_physical_confirmation);
    RUN_TEST(test_maintenance_failures_are_explicit_but_operations_remain_readable);
}
