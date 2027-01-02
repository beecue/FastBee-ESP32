#include <unity.h>
#include <Arduino.h>
#include <ArduinoJson.h>
#include <atomic>
#include <fstream>
#include <thread>
#include <vector>

#include "core/ManagedConfigRevision.h"
#include "core/ManagedConfigApplyService.h"
#include "network/ProtocolConfigValidation.h"
#include "network/DeviceConfigValidation.h"
#include "network/SameOrigin.h"
#include "../src/utils/SharedJsonSerializer.cpp"
#include "../src/core/ManagedConfigRevision.cpp"
#include "../src/core/ManagedConfigApplyService.cpp"

#ifndef TEST_ASSERT_NOT_EQUAL_STRING
#define TEST_ASSERT_NOT_EQUAL_STRING(expected, actual) \
    TEST_ASSERT_TRUE_MESSAGE(std::strcmp((expected), (actual)) != 0, "Strings must differ")
#endif

namespace {

JsonDocument parse(const char* text) {
    JsonDocument document;
    deserializeJson(document, text);
    return document;
}

class FakeAdapter : public FastBee::ManagedConfigSectionAdapter {
public:
    FakeAdapter(const char* name, uint32_t schema = 1, bool readOnly = false)
        : name_(name), schema_(schema), readOnly_(readOnly) { state_.to<JsonObject>(); }

    const char* section() const override { return name_.c_str(); }
    uint32_t schemaVersion() const override { return schema_; }
    bool readOnly() const override { return readOnly_; }

    bool readRedacted(JsonDocument& output, String& error) override {
        ++readCalls;
        if (failRead) {
            error = "READ_FAILED";
            return false;
        }
        output.clear();
        if (!output.set(state_)) {
            error = "READ_FAILED";
            return false;
        }
        for (const char* field : secretFields_) {
            if (!output[field].isNull()) {
                const bool configured = std::strlen(output[field] | "") > 0;
                output[field] = configured ? "********" : "";
                output[String(field) + "Configured"] = configured;
            }
        }
        return true;
    }

    bool validate(JsonVariantConst candidate, String& error) override {
        if (!candidate.is<JsonObjectConst>()) {
            error = "INVALID_ARGUMENT";
            return false;
        }
        for (JsonPairConst field : candidate.as<JsonObjectConst>()) {
            if (String(field.key().c_str()).startsWith("unknown")) {
                error = "INVALID_ARGUMENT";
                return false;
            }
        }
        return true;
    }

    bool preflight(JsonVariantConst candidate, FastBee::ManagedPreflightResult& result,
                   String& error) override {
        ++preflightCalls;
        result = FastBee::ManagedPreflightResult();
        if (candidate["resourceFail"] == true) {
            result.allowed = false;
            result.error = "RESOURCE_EXHAUSTED";
            error = result.error;
            return false;
        }
        result.pendingRestart = candidate["pendingRestart"] == true;
        return true;
    }

    bool preflightGraph(JsonVariantConst candidate, JsonVariantConst graph,
                        FastBee::ManagedPreflightResult& result, String& error) override {
        if (name_ == "protocol" && candidate["modbusRtu"]["enabled"] == true) {
            const bool featureEnabled = graph["features"]["features"]["modbus"]["enabled"] == true;
            const String uartId = candidate["modbusRtu"]["peripheralId"] | "";
            bool uartEnabled = false;
            for (JsonObjectConst peripheral : graph["peripherals"]["peripherals"].as<JsonArrayConst>()) {
                if (peripheral["id"] == uartId && peripheral["type"] == 1 && peripheral["enabled"] == true) {
                    uartEnabled = true;
                }
            }
            if (!featureEnabled || !uartEnabled) {
                result.allowed = false;
                result.error = "MIGRATION_PROTOCOL_UART_MISSING";
                error = result.error;
                return false;
            }
        }
        return preflight(candidate, result, error);
    }

    FastBee::ManagedAdapterApplyResult apply(JsonVariantConst candidate,
                                              String& error) override {
        ++applyCalls;
        lastOrder->push_back(name_);
        if (candidate["applyUnknown"] == true) {
            return {FastBee::ManagedAdapterApplyStatus::Unknown, false, "OUTCOME_UNKNOWN"};
        }
        if (candidate["saveFail"] == true) {
            return {FastBee::ManagedAdapterApplyStatus::SaveFailed, false, "SAVE_FAILED"};
        }
        if (candidate["readbackMismatch"] == true) {
            mismatchNextReadback = true;
        }
        JsonDocument secrets;
        for (const char* field : secretFields_) secrets[field] = state_[field];
        state_.clear();
        state_.set(candidate);
        for (const char* field : secretFields_) {
            if (state_[field] == "********") state_[field] = secrets[field];
        }
        const bool restart = candidate["pendingRestart"] == true;
        if (unknownAfterSuccessfulCalls > 0 && applyCalls > unknownAfterSuccessfulCalls && !unknownOnceConsumed) {
            unknownOnceConsumed = true;
            mismatchNextReadback = true;
            return {FastBee::ManagedAdapterApplyStatus::Unknown, restart, "OUTCOME_UNKNOWN"};
        }
        if (candidate["applyUnknownPersisted"] == true) {
            if (candidate["deferUnknownReadback"] == true) mismatchNextReadback = true;
            return {FastBee::ManagedAdapterApplyStatus::Unknown, restart, "OUTCOME_UNKNOWN"};
        }
        return {restart ? FastBee::ManagedAdapterApplyStatus::PendingRestart
                        : FastBee::ManagedAdapterApplyStatus::Persisted,
                restart, ""};
    }

    bool readback(JsonVariantConst expected, String& error) override {
        ++readbackCalls;
        if (mismatchNextReadback) {
            mismatchNextReadback = false;
            error = "READBACK_MISMATCH";
            return false;
        }
        JsonDocument actual;
        readRedacted(actual, error);
        for (JsonPairConst field : expected.as<JsonObjectConst>()) {
            if (String(field.key().c_str()).endsWith("Configured")) continue;
            if (secretFields_.end() != std::find(secretFields_.begin(), secretFields_.end(),
                                                String(field.key().c_str()))) continue;
            if (actual[field.key()] != field.value()) {
                error = "READBACK_MISMATCH";
                return false;
            }
        }
        return true;
    }

    const char* const* dependencies(size_t& count) const override {
        count = dependencies_.size();
        return dependencies_.empty() ? nullptr : dependencies_.data();
    }

    const char* const* secretFields(size_t& count) const override {
        count = secretFields_.size();
        return secretFields_.empty() ? nullptr : secretFields_.data();
    }

    bool writeSecret(const String& secretRef, const String& value, String& error) override {
        (void)secretRef;
        (void)value;
        (void)error;
        ++secretCalls;
        return true;
    }

    bool readPlain(JsonDocument& output, String& error) override {
        output.clear();
        if (!output.set(state_)) {
            error = "READ_FAILED";
            return false;
        }
        if (protectOnPlainRead) output["mqtt"]["disabled_by_memory"] = true;
        return true;
    }

    String name_;
    uint32_t schema_;
    bool readOnly_;
    JsonDocument state_;
    std::vector<String> order;
    std::vector<const char*> dependencies_;
    std::vector<String> secretFieldsStorage;
    std::vector<const char*> secretFields_;
    int preflightCalls = 0;
    int applyCalls = 0;
    int readbackCalls = 0;
    int secretCalls = 0;
    int readCalls = 0;
    bool failRead = false;
    bool protectOnPlainRead = false;
    int unknownAfterSuccessfulCalls = 0;
    bool unknownOnceConsumed = false;
    bool mismatchNextReadback = false;
    std::vector<String>* lastOrder = nullptr;
};

struct Fixture {
    Fixture() : service(false) {
        for (FakeAdapter* adapter : {&features, &peripherals, &protocol, &rules, &exec, &network, &ai, &device}) {
            adapter->lastOrder = &order;
            service.registerAdapter(adapter);
        }
        features.dependencies_ = {};
        peripherals.dependencies_ = {"features"};
        protocol.dependencies_ = {"peripherals"};
        rules.dependencies_ = {"protocol"};
        exec.dependencies_ = {"ruleScripts"};
        network.state_["ssid"] = "lab";
        network.state_["password"] = "do-not-read";
        network.secretFields_ = {"password"};
        ai.state_["secretConfigured"] = true;
        protocol.state_["password"] = "mqtt-secret";
        protocol.state_["server"] = "mqtt.local";
        protocol.secretFields_ = {"password"};
        device.state_["deviceId"] = "FBE001122334455";
        device.state_["deviceName"] = "fastbee";
    }

    FastBee::ManagedConfigApplyService service;
    std::vector<String> order;
    FakeAdapter features{"features"};
    FakeAdapter peripherals{"peripherals"};
    FakeAdapter protocol{"protocol"};
    FakeAdapter rules{"ruleScripts"};
    FakeAdapter exec{"periphExec"};
    FakeAdapter network{"network", 1, true};
    FakeAdapter ai{"aiKey", 1, true};
    FakeAdapter device{"device"};
};

String revision(Fixture& fixture) {
    JsonDocument snapshot;
    String error;
    if (!fixture.service.snapshot({}, snapshot, error)) return "";
    return snapshot["revision"].as<const char*>();
}

JsonDocument applyBody(Fixture& fixture, const char* operations,
                       const char* key = "key-1", const char* draft = "draft-1") {
    JsonDocument body;
    body["draftId"] = draft;
    body["baseRevision"] = revision(fixture);
    body["operations"].set(parse(operations));
    body["idempotencyKey"] = key;
    body["approvalHash"] = FastBee::ManagedConfigRevision::approvalHash(
        body["baseRevision"].as<const char*>(), body["draftId"].as<const char*>(), body["operations"]);
    return body;
}

void test_preflight_removes_only_exact_configured_markers_recursively() {
    const char* fields[] = {"password", "apiKey"};
    JsonDocument document = parse(R"({
        "secretConfigured":true,"passwordConfigured":false,"apiKeyConfigured":true,
        "password":"***","passwordConfiguredExtra":true,"otherConfigured":true,
        "nested":[{"secretConfigured":true,"apiKeyConfigured":false,"enabled":true},
                  {"passwordConfigured":true,"configured":false,"secretRef":"ref"},7]
    })");
    FastBee::stripConfiguredRecursive(document.as<JsonVariant>(), fields, 2);
    TEST_ASSERT_FALSE(document.overflowed());
    TEST_ASSERT_EQUAL_UINT(4, document.size());
    TEST_ASSERT_EQUAL_STRING("***", document["password"].as<const char*>());
    TEST_ASSERT_TRUE(document["passwordConfiguredExtra"].as<bool>());
    TEST_ASSERT_TRUE(document["otherConfigured"].as<bool>());
    TEST_ASSERT_EQUAL_UINT(1, document["nested"][0].size());
    TEST_ASSERT_TRUE(document["nested"][0]["enabled"].as<bool>());
    TEST_ASSERT_EQUAL_UINT(2, document["nested"][1].size());
    TEST_ASSERT_EQUAL_STRING("ref", document["nested"][1]["secretRef"].as<const char*>());
    TEST_ASSERT_TRUE(document["nested"][1]["configured"].is<bool>());
    TEST_ASSERT_EQUAL_INT(7, document["nested"][2].as<int>());

    document.clear();
    document["passwordConfigured"] = true;
    document["secretConfigured"] = false;
    FastBee::stripConfiguredRecursive(document.as<JsonVariant>(), nullptr, 0);
    TEST_ASSERT_TRUE(document["passwordConfigured"].as<bool>());
    TEST_ASSERT_TRUE(document["secretConfigured"].isUnbound());
}

void test_revision_canonical_and_content_derived() {
    JsonDocument first = parse("{\"b\":2,\"a\":{\"z\":1,\"y\":true}}");
    JsonDocument reordered = parse("{\"a\":{\"y\":true,\"z\":1},\"b\":2}");
    const String hashA = FastBee::ManagedConfigRevision::sectionHash(first);
    const String hashB = FastBee::ManagedConfigRevision::sectionHash(reordered);
    TEST_ASSERT_EQUAL_STRING(hashA.c_str(), hashB.c_str());
    TEST_ASSERT_EQUAL(64, hashA.length());
    reordered["b"] = 3;
    TEST_ASSERT_NOT_EQUAL_STRING(hashA.c_str(), FastBee::ManagedConfigRevision::sectionHash(reordered).c_str());
    TEST_ASSERT_EQUAL_STRING("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
                             FastBee::ManagedConfigRevision::sha256("abc").c_str());

    const String changedHash = FastBee::ManagedConfigRevision::sectionHash(reordered);
    std::vector<std::pair<String, String>> sections{{"protocol", hashB}, {"features", hashA}};
    const String globalA = FastBee::ManagedConfigRevision::globalRevision(sections);
    TEST_ASSERT_EQUAL(64, globalA.length());
    sections[0].second = changedHash;
    const String globalB = FastBee::ManagedConfigRevision::globalRevision(sections);
    TEST_ASSERT_EQUAL(64, globalB.length());
    TEST_ASSERT_NOT_EQUAL_STRING(globalA.c_str(), globalB.c_str());
}

// 跨端浮点 canonical JSON 契约：与云端 ConfigSectionRegistry.canonicalJsonForApproval 对齐
void test_canonical_json_uses_arduinojson_double_formatting() {
    JsonDocument doc;
    doc["integer"] = 1;
    doc["one"] = 1.0;
    doc["tenth"] = 0.1;
    doc["tiny"] = 1e-7;
    doc["large"] = 1e7;
    doc["scaleFactor"] = 0.001;
    doc["many"] = 123.456789123;
    doc["small"] = 0.000123456789123;
    doc["float"] = 0.1f;

    std::string canonical;
    TEST_ASSERT_TRUE(FastBee::ManagedConfigRevision::canonicalJson(doc, canonical));
    TEST_ASSERT_EQUAL_STRING(
        "{\"float\":0.1,\"integer\":1,\"large\":1e7,\"many\":123.4567891,\"one\":1,"
        "\"scaleFactor\":0.001,\"small\":0.000123457,\"tenth\":0.1,\"tiny\":1e-7}",
        canonical.c_str());

    // approvalHash 必须对相同 operation 集合稳定（base/draft 不同时会变）
    const String hashA = FastBee::ManagedConfigRevision::approvalHash("rev-a", "draft-1", doc);
    const String hashB = FastBee::ManagedConfigRevision::approvalHash("rev-a", "draft-1", doc);
    TEST_ASSERT_EQUAL_STRING(hashA.c_str(), hashB.c_str());
    TEST_ASSERT_EQUAL(64, hashA.length());
}

void test_revision_shared_writer_matches_direct_json_bytes() {
    // Already sorted at every level, so direct ArduinoJson output is the oracle.
    JsonDocument doc;
    doc["alpha"] = "中文 \"quote\" \\ newline\n\t";
    auto values = doc["values"].to<JsonArray>();
    values.add(nullptr);
    values.add(false);
    values.add(-123456789);
    values.add(1e-7);
    values.add<JsonObject>()["z"] = "end";
    TEST_ASSERT_FALSE(doc.overflowed());
    std::string direct;
    const size_t written = serializeJson(doc, direct);
    TEST_ASSERT_TRUE(written > 0 && written == direct.size());
    std::string actual = "prefix:";
    TEST_ASSERT_TRUE(FastBee::ManagedConfigRevision::canonicalJson(doc, actual));
    TEST_ASSERT_TRUE(actual == "prefix:" + direct);
    const String section = FastBee::ManagedConfigRevision::sectionHash(doc);
    TEST_ASSERT_EQUAL_STRING(FastBee::ManagedConfigRevision::sha256(direct).c_str(), section.c_str());

    // globalRevision appends the quoted section name to a nonempty buffer.
    const char* label = "panel\"\\\n";
    JsonDocument name;
    TEST_ASSERT_TRUE(name.set(label));
    std::string quoted;
    TEST_ASSERT_TRUE(serializeJson(name, quoted) > 0);
    const std::string expected = "fastbee-managed-config-v1\n" + quoted + "=" + section.c_str() + "\n";
    const String revision = FastBee::ManagedConfigRevision::globalRevision({{label, section}});
    TEST_ASSERT_EQUAL_STRING(FastBee::ManagedConfigRevision::sha256(expected).c_str(), revision.c_str());

    // Preserve the rejection of keys whose escaped length differs.
    JsonDocument invalid;
    invalid["bad\"key"] = true;
    actual.clear();
    TEST_ASSERT_FALSE(FastBee::ManagedConfigRevision::canonicalJson(invalid, actual));
}

void test_revision_adapter_can_hash_without_dom_read() {
    class RawRevisionAdapter final : public FakeAdapter {
    public:
        RawRevisionAdapter() : FakeAdapter("raw") {}
        String revision(String&) override {
            String value;
            value.reserve(64);
            for (size_t i = 0; i < 64; ++i) value += 'a';
            return value;
        }
    };

    RawRevisionAdapter adapter;
    adapter.failRead = true;
    FastBee::ManagedConfigApplyService service(false);
    TEST_ASSERT_TRUE(service.registerAdapter(&adapter));
    JsonDocument capabilities;
    String error;
    TEST_ASSERT_TRUE(service.capabilities(capabilities, error));
    TEST_ASSERT_EQUAL(0, adapter.readCalls);
    JsonDocument metadata;
    TEST_ASSERT_TRUE(service.capabilities(metadata, error, true));
    TEST_ASSERT_TRUE(metadata["sections"].isNull());
    TEST_ASSERT_TRUE(metadata["reviewSections"]["raw"].isNull());
    TEST_ASSERT_EQUAL_STRING(capabilities["revision"], metadata["revision"]);
    TEST_ASSERT_TRUE(capabilities["sections"].is<JsonObject>());
    TEST_ASSERT_EQUAL(capabilities["limits"]["maxOperations"].as<int>(),
                      metadata["limits"]["maxOperations"].as<int>());
    TEST_ASSERT_EQUAL(0, adapter.readCalls);
    FakeAdapter peripherals("peripherals"), rules("periphExec");
    TEST_ASSERT_TRUE(service.registerAdapter(&peripherals));
    TEST_ASSERT_TRUE(service.registerAdapter(&rules));
    TEST_ASSERT_TRUE(service.capabilities(metadata, error, true));
    TEST_ASSERT_TRUE(metadata["sections"].isNull());
    TEST_ASSERT_TRUE(metadata["mcpConfigBridge"].is<bool>());
    TEST_ASSERT_EQUAL(2, metadata["reviewSections"].size());
    for (const char* name : {"peripherals", "periphExec"}) {
        auto section = metadata["reviewSections"][name].as<JsonObjectConst>();
        TEST_ASSERT_EQUAL(4, section.size());
        TEST_ASSERT_EQUAL(1, section["schemaVersion"].as<int>());
        TEST_ASSERT_FALSE(section["readOnly"] | true);
        TEST_ASSERT_EQUAL_STRING((String(name) + ".preflight.v1").c_str(), section["preflightAdapter"]);
        TEST_ASSERT_EQUAL_STRING((String(name) + ".readback.v1").c_str(), section["readbackAdapter"]);
    }
}

void test_snapshot_is_redacted_and_read_only_sections_cannot_apply() {
    Fixture fixture;
    JsonDocument snapshot;
    String error;
    TEST_ASSERT_TRUE(fixture.service.snapshot({}, snapshot, error));
    TEST_ASSERT_EQUAL_STRING("********", snapshot["sections"]["network"]["value"]["password"]);
    TEST_ASSERT_TRUE(snapshot["sections"]["network"]["value"]["passwordConfigured"]);
    TEST_ASSERT_TRUE(snapshot["sections"]["network"]["readOnly"]);
    TEST_ASSERT_TRUE(snapshot["sections"]["aiKey"]["readOnly"]);
    TEST_ASSERT_EQUAL_STRING("********", snapshot["sections"]["protocol"]["value"]["password"]);
    TEST_ASSERT_EQUAL(64, std::strlen(snapshot["revision"].as<const char*>()));

    JsonDocument second;
    TEST_ASSERT_TRUE(fixture.service.snapshot({}, second, error));
    TEST_ASSERT_EQUAL_STRING(snapshot["revision"], second["revision"]);
    fixture.protocol.state_["server"] = "changed.local";
    TEST_ASSERT_NOT_EQUAL(snapshot["revision"].as<const char*>(), revision(fixture).c_str());

    JsonDocument body = applyBody(fixture, "[{\"section\":\"network\",\"schemaVersion\":1,\"patch\":{\"ssid\":\"new\"}}]");
    JsonDocument result;
    TEST_ASSERT_EQUAL_STRING("CAPABILITY_UNSUPPORTED", fixture.service.apply(body, result, error).c_str());
    TEST_ASSERT_EQUAL(0, fixture.network.applyCalls);
}

void test_unknown_section_field_and_schema_are_rejected_before_side_effects() {
    Fixture fixture;
    String error;
    JsonDocument result;
    struct Case { const char* operations; const char* code; };
    for (const auto& item : std::vector<Case>{
             {"[{\"section\":\"missing\",\"schemaVersion\":1,\"patch\":{}}]", "INVALID_ARGUMENT"},
             {"[{\"section\":\"features\",\"schemaVersion\":99,\"patch\":{}}]", "SCHEMA_VERSION_UNSUPPORTED"},
             {"[{\"section\":\"features\",\"schemaVersion\":1,\"patch\":{\"unknownField\":1}}]", "INVALID_ARGUMENT"},
             {"[{\"section\":\"features\",\"schemaVersion\":1,\"patch\":{},\"unexpected\":true}]", "INVALID_ARGUMENT"}}) {
        JsonDocument body = applyBody(fixture, item.operations);
        TEST_ASSERT_EQUAL_STRING(item.code, fixture.service.apply(body, result, error).c_str());
    }
    TEST_ASSERT_EQUAL(0, fixture.features.applyCalls);
}

void test_preflight_is_side_effect_free_and_reports_resource_failure() {
    Fixture fixture;
    JsonDocument request;
    request["operations"].set(parse("[{\"section\":\"features\",\"schemaVersion\":1,\"patch\":{\"enabled\":true}}]"));
    JsonDocument result;
    String error;
    TEST_ASSERT_TRUE(fixture.service.preflight(request, result, error));
    TEST_ASSERT_TRUE(result["allowed"]);
    TEST_ASSERT_EQUAL(1, fixture.features.preflightCalls);
    TEST_ASSERT_EQUAL(0, fixture.features.applyCalls);
    TEST_ASSERT_EQUAL(0, fixture.features.readbackCalls);

    request["operations"][0]["patch"]["resourceFail"] = true;
    TEST_ASSERT_FALSE(fixture.service.preflight(request, result, error));
    TEST_ASSERT_EQUAL_STRING("PREFLIGHT_FAILED", result["code"]);
    TEST_ASSERT_EQUAL(0, fixture.features.applyCalls);
}

void test_preflight_graph_ignores_unrelated_section_read_failures() {
    Fixture fixture;
    for (FakeAdapter* adapter : {&fixture.protocol, &fixture.rules, &fixture.exec,
                                 &fixture.network, &fixture.ai, &fixture.device}) {
        adapter->failRead = true;
    }
    JsonDocument request;
    request["operations"].set(parse("[{\"section\":\"features\",\"schemaVersion\":1,\"patch\":{\"enabled\":true}}]"));
    JsonDocument result;
    String error;
    TEST_ASSERT_TRUE(fixture.service.preflight(request, result, error));
    TEST_ASSERT_TRUE(result["allowed"]);
    TEST_ASSERT_EQUAL(1, fixture.features.preflightCalls);
    for (FakeAdapter* adapter : {&fixture.protocol, &fixture.rules, &fixture.exec,
                                 &fixture.network, &fixture.ai, &fixture.device}) {
        TEST_ASSERT_EQUAL(0, adapter->readCalls);
    }
}

void test_global_and_section_revision_conflicts_block_all_writes() {
    Fixture fixture;
    JsonDocument body = applyBody(fixture, "[{\"section\":\"features\",\"schemaVersion\":1,\"patch\":{\"enabled\":true}}]");
    body["baseRevision"] = "stale";
    body["approvalHash"] = FastBee::ManagedConfigRevision::approvalHash(
        body["baseRevision"].as<const char*>(), body["draftId"].as<const char*>(), body["operations"]);
    JsonDocument result;
    String error;
    TEST_ASSERT_EQUAL_STRING("CONFIG_REVISION_CONFLICT", fixture.service.apply(body, result, error).c_str());

    body = applyBody(fixture, "[{\"section\":\"features\",\"schemaVersion\":1,\"baseRevision\":\"stale-section\",\"patch\":{\"enabled\":true}}]");
    TEST_ASSERT_EQUAL_STRING("CONFIG_REVISION_CONFLICT", fixture.service.apply(body, result, error).c_str());
    TEST_ASSERT_EQUAL(0, fixture.features.applyCalls);
}

void test_approval_hash_is_bound_to_draft_and_operations() {
    Fixture fixture;
    JsonDocument body = applyBody(fixture, "[{\"section\":\"features\",\"schemaVersion\":1,\"patch\":{\"enabled\":true}}]");
    body["approvalHash"] = "00";
    JsonDocument result;
    String error;
    TEST_ASSERT_EQUAL_STRING("CONFIRMATION_REQUIRED", fixture.service.apply(body, result, error).c_str());
    body["operations"][0]["patch"]["enabled"] = false;
    body["approvalHash"] = FastBee::ManagedConfigRevision::approvalHash(
        body["baseRevision"].as<const char*>(), "another-draft", body["operations"]);
    TEST_ASSERT_EQUAL_STRING("CONFIRMATION_REQUIRED", fixture.service.apply(body, result, error).c_str());
    TEST_ASSERT_EQUAL(0, fixture.features.applyCalls);
}

void test_duplicate_and_concurrent_idempotency_return_original_operation() {
    Fixture fixture;
    JsonDocument body = applyBody(fixture, "[{\"section\":\"features\",\"schemaVersion\":1,\"patch\":{\"enabled\":true}}]");
    JsonDocument first;
    String error;
    TEST_ASSERT_TRUE(fixture.service.apply(body, first, error).isEmpty());
    TEST_ASSERT_EQUAL_STRING("SUCCEEDED", first["state"]);
    const String operationId = first["operationId"].as<const char*>();
    JsonDocument duplicate;
    TEST_ASSERT_TRUE(fixture.service.apply(body, duplicate, error).isEmpty());
    TEST_ASSERT_EQUAL_STRING(operationId.c_str(), duplicate["operationId"]);
    TEST_ASSERT_EQUAL(1, fixture.features.applyCalls);

    std::atomic<int> ready{0};
    std::atomic<bool> start{false};
    std::thread workers[2];
    for (int i = 0; i < 2; ++i) {
        workers[i] = std::thread([&]() {
            ++ready;
            while (!start.load()) std::this_thread::yield();
            JsonDocument output;
            String threadError;
            fixture.service.apply(body, output, threadError);
        });
    }
    while (ready.load() < 2) std::this_thread::yield();
    start = true;
    workers[0].join();
    workers[1].join();
    TEST_ASSERT_EQUAL(1, fixture.features.applyCalls);

    body["operations"][0]["patch"]["enabled"] = false;
    body["approvalHash"] = FastBee::ManagedConfigRevision::approvalHash(
        body["baseRevision"].as<const char*>(), body["draftId"].as<const char*>(), body["operations"]);
    TEST_ASSERT_EQUAL_STRING("IDEMPOTENCY_CONFLICT", fixture.service.apply(body, duplicate, error).c_str());
}

void test_multi_section_operations_use_declared_dependency_order() {
    Fixture fixture;
    JsonDocument body = applyBody(fixture,
        "[{\"section\":\"periphExec\",\"schemaVersion\":1,\"patch\":{\"enabled\":false}},"
        "{\"section\":\"features\",\"schemaVersion\":1,\"patch\":{\"enabled\":true}},"
        "{\"section\":\"peripherals\",\"schemaVersion\":1,\"patch\":{\"count\":1}},"
        "{\"section\":\"protocol\",\"schemaVersion\":1,\"patch\":{\"server\":\"new\"}},"
        "{\"section\":\"ruleScripts\",\"schemaVersion\":1,\"patch\":{\"enabled\":false}}]");
    JsonDocument result;
    String error;
    TEST_ASSERT_TRUE(fixture.service.apply(body, result, error).isEmpty());
    const char* expected[] = {"features", "peripherals", "protocol", "ruleScripts", "periphExec"};
    TEST_ASSERT_EQUAL(5, fixture.order.size());
    for (size_t i = 0; i < 5; ++i) TEST_ASSERT_EQUAL_STRING(expected[i], fixture.order[i].c_str());
    TEST_ASSERT_EQUAL(5, result["steps"].size());
}

void test_feature_peripheral_rule_failures_do_not_replay_writes() {
    for (const char* fault : {"resourceFail", "saveFail", "readbackMismatch"}) {
        Fixture fixture;
        String operations = "[{\"section\":\"periphExec\",\"schemaVersion\":1,\"patch\":{\"";
        operations += fault;
        operations += "\":true}},{\"section\":\"peripherals\",\"schemaVersion\":1,\"patch\":{\"count\":1}},"
                      "{\"section\":\"features\",\"schemaVersion\":1,\"patch\":{\"enabled\":true}}]";
        JsonDocument request = applyBody(fixture, operations.c_str());
        JsonDocument result;
        String error;
        const String code = fixture.service.apply(request, result, error);
        if (!strcmp(fault, "resourceFail")) {
            TEST_ASSERT_EQUAL_STRING("PREFLIGHT_FAILED", code.c_str());
            TEST_ASSERT_TRUE(fixture.order.empty());
            continue;
        }
        TEST_ASSERT_EQUAL(3, fixture.order.size());
        TEST_ASSERT_TRUE(result["steps"][0]["persisted"] && result["steps"][1]["persisted"]);
        TEST_ASSERT_TRUE(result["manualRecoveryRequired"]);
        if (!strcmp(fault, "readbackMismatch")) {
            TEST_ASSERT_EQUAL_STRING("OUTCOME_UNKNOWN", code.c_str());
            TEST_ASSERT_TRUE(result["steps"][2]["persisted"]);
            TEST_ASSERT_FALSE(result["steps"][2]["readback"]);
            TEST_ASSERT_TRUE(result["readbackRequired"]);
            fixture.service.apply(request, result, error);
            TEST_ASSERT_EQUAL(3, fixture.order.size());
            continue;
        }
        TEST_ASSERT_EQUAL_STRING("SAVE_FAILED", code.c_str());
        TEST_ASSERT_FALSE(result["steps"][2]["persisted"]);
        fixture.peripherals.unknownAfterSuccessfulCalls = 1;
        JsonDocument rollback;
        rollback["operationId"] = result["operationId"];
        rollback["idempotencyKey"] = "rollback-resource";
        rollback["approvalHash"] = FastBee::ManagedConfigRevision::rollbackApprovalHash(
            rollback["operationId"].as<const char*>(), revision(fixture));
        TEST_ASSERT_EQUAL_STRING("OUTCOME_UNKNOWN", fixture.service.rollback(rollback, result, error).c_str());
        TEST_ASSERT_TRUE(result["readbackRequired"] && result["manualRecoveryRequired"]);
        TEST_ASSERT_EQUAL(2, fixture.peripherals.applyCalls);
        TEST_ASSERT_EQUAL(1, fixture.features.applyCalls);
        TEST_ASSERT_EQUAL(1, fixture.exec.applyCalls);
    }
}

void test_save_failure_preserves_partial_facts_and_requires_explicit_rollback() {
    Fixture fixture;
    JsonDocument body = applyBody(fixture,
        "[{\"section\":\"features\",\"schemaVersion\":1,\"patch\":{\"enabled\":true}},"
        "{\"section\":\"peripherals\",\"schemaVersion\":1,\"patch\":{\"saveFail\":true}}]");
    JsonDocument result;
    String error;
    TEST_ASSERT_EQUAL_STRING("SAVE_FAILED", fixture.service.apply(body, result, error).c_str());
    TEST_ASSERT_EQUAL_STRING("FAILED", result["state"]);
    TEST_ASSERT_TRUE(result["manualRecoveryRequired"]);
    TEST_ASSERT_TRUE(result["steps"][0]["persisted"]);
    TEST_ASSERT_FALSE(result["steps"][1]["persisted"]);
    TEST_ASSERT_EQUAL(1, fixture.features.applyCalls);

    JsonDocument rollback;
    rollback["operationId"] = result["operationId"];
    rollback["idempotencyKey"] = "rollback-1";
    rollback["approvalHash"] = "bad";
    JsonDocument rollbackResult;
    TEST_ASSERT_EQUAL_STRING("CONFIRMATION_REQUIRED", fixture.service.rollback(rollback, rollbackResult, error).c_str());
    TEST_ASSERT_EQUAL(1, fixture.features.applyCalls);
    rollback["approvalHash"] = FastBee::ManagedConfigRevision::rollbackApprovalHash(
        rollback["operationId"].as<const char*>(), revision(fixture));
    TEST_ASSERT_TRUE(fixture.service.rollback(rollback, rollbackResult, error).isEmpty());
    TEST_ASSERT_EQUAL_STRING("ROLLED_BACK", rollbackResult["state"]);
    TEST_ASSERT_EQUAL(2, fixture.features.applyCalls);
}

void test_unknown_apply_uses_single_readback_and_never_replays() {
    Fixture fixture;
    JsonDocument body = applyBody(fixture,
        "[{\"section\":\"features\",\"schemaVersion\":1,\"patch\":{\"applyUnknown\":true}}]");
    JsonDocument result;
    String error;
    TEST_ASSERT_EQUAL_STRING("OUTCOME_UNKNOWN", fixture.service.apply(body, result, error).c_str());
    TEST_ASSERT_EQUAL_STRING("UNKNOWN", result["state"]);
    TEST_ASSERT_TRUE(result["readbackRequired"]);
    TEST_ASSERT_EQUAL(1, fixture.features.applyCalls);
    TEST_ASSERT_EQUAL(1, fixture.features.readbackCalls);
    JsonDocument duplicate;
    TEST_ASSERT_EQUAL_STRING("OUTCOME_UNKNOWN", fixture.service.apply(body, duplicate, error).c_str());
    TEST_ASSERT_EQUAL(1, fixture.features.applyCalls);
    TEST_ASSERT_EQUAL(1, fixture.features.readbackCalls);
}

void test_readback_mismatch_is_unknown_and_pending_restart_is_not_observed() {
    Fixture fixture;
    JsonDocument result;
    String error;
    JsonDocument mismatch = applyBody(fixture,
        "[{\"section\":\"features\",\"schemaVersion\":1,\"patch\":{\"readbackMismatch\":true}}]", "key-mismatch");
    TEST_ASSERT_EQUAL_STRING("OUTCOME_UNKNOWN", fixture.service.apply(mismatch, result, error).c_str());
    TEST_ASSERT_EQUAL_STRING("UNKNOWN", result["state"]);

    Fixture pendingFixture;
    JsonDocument pending = applyBody(pendingFixture,
        "[{\"section\":\"peripherals\",\"schemaVersion\":1,\"patch\":{\"pendingRestart\":true}}]", "key-pending");
    TEST_ASSERT_TRUE(pendingFixture.service.apply(pending, result, error).isEmpty());
    TEST_ASSERT_TRUE(result["pendingRestart"]);
    TEST_ASSERT_TRUE(result["steps"][0]["pendingRestart"]);
    TEST_ASSERT_FALSE(result["steps"][0]["observed"]);
    TEST_ASSERT_FALSE(result["steps"][0]["physicalConfirmed"]);
}

void test_new_boot_has_no_replayable_operation_or_automatic_rollback() {
    Fixture fixture;
    JsonDocument body = applyBody(fixture,
        "[{\"section\":\"features\",\"schemaVersion\":1,\"patch\":{\"applyUnknown\":true}}]");
    JsonDocument result;
    String error;
    fixture.service.apply(body, result, error);
    const int applyCalls = fixture.features.applyCalls;
    const int readbackCalls = fixture.features.readbackCalls;

    FastBee::ManagedConfigApplyService afterRestart(false);
    afterRestart.registerAdapter(&fixture.features);
    JsonDocument lookup;
    TEST_ASSERT_FALSE(afterRestart.operation(result["operationId"].as<const char*>(), lookup, error));
    TEST_ASSERT_EQUAL(applyCalls, fixture.features.applyCalls);
    TEST_ASSERT_EQUAL(readbackCalls, fixture.features.readbackCalls);
}

void test_protocol_candidate_semantics_are_validated() {
    JsonDocument valid = parse(
        "{\"version\":1,\"mqtt\":{\"enabled\":true,\"scheme\":\"mqtts\",\"port\":8883,"
        "\"keepAlive\":60,\"publishTopics\":[],\"subscribeTopics\":[]},"
        "\"modbusRtu\":{\"enabled\":true,\"mode\":\"master\",\"transferType\":0,"
        "\"master\":{\"tasks\":[{\"slaveAddress\":1,\"functionCode\":3,\"quantity\":2,"
        "\"mappings\":[{\"regOffset\":0,\"dataType\":0,\"sensorId\":\"temperature\"}]}],\"devices\":[]}},"
        "\"coap\":{\"enabled\":false}}");
    String error;
    TEST_ASSERT_TRUE(FastBee::validateProtocolConfigDocument(valid, error));
    JsonDocument invalid = parse("{\"mqtt\":{\"scheme\":\"http\",\"port\":0}}");
    TEST_ASSERT_FALSE(FastBee::validateProtocolConfigDocument(invalid, error));
    invalid = parse("{\"mqtt\":{\"enabled\":\"true\",\"scheme\":\"mqtt\",\"port\":1883}}");
    TEST_ASSERT_FALSE(FastBee::validateProtocolConfigDocument(invalid, error));
    invalid = parse("{\"modbusRtu\":{\"transferType\":2}}");
    TEST_ASSERT_FALSE(FastBee::validateProtocolConfigDocument(invalid, error));
    invalid = parse("{\"modbusRtu\":{\"master\":{\"tasks\":[{\"functionCode\":9}]}}}");
    TEST_ASSERT_FALSE(FastBee::validateProtocolConfigDocument(invalid, error));
    invalid = parse("{\"coap\":true}");
    TEST_ASSERT_FALSE(FastBee::validateProtocolConfigDocument(invalid, error));
}

void test_protocol_weather_sections_are_validated() {
    JsonDocument valid = parse(
        "{\"version\":1,\"mqtt\":{},\"modbusRtu\":{},\"remoteChannels\":[],"
        "\"weatherSources\":[{\"id\":\"home_weather\",\"provider\":\"seniverse\",\"enabled\":true,"
        "\"location\":\"qujing\",\"intervalSeconds\":1800}],"
        "\"screenWeatherVersion\":1,\"screenWeatherRevision\":2,"
        "\"screenWeatherMigration\":{\"required\":false}}");
    String error;
    TEST_ASSERT_TRUE(FastBee::validateProtocolConfigDocument(valid, error));
    JsonDocument invalid = parse("{\"weatherSource\":[]}");
    TEST_ASSERT_FALSE(FastBee::validateProtocolConfigDocument(invalid, error));
    invalid = parse("{\"remoteChannels\":{},\"weatherSources\":[]}");
    TEST_ASSERT_FALSE(FastBee::validateProtocolConfigDocument(invalid, error));
    invalid = parse("{\"weatherSources\":{}}");
    TEST_ASSERT_FALSE(FastBee::validateProtocolConfigDocument(invalid, error));
    invalid = parse("{\"screenWeatherVersion\":\"1\",\"screenWeatherRevision\":1}");
    TEST_ASSERT_FALSE(FastBee::validateProtocolConfigDocument(invalid, error));
    invalid = parse("{\"screenWeatherVersion\":1,\"screenWeatherRevision\":\"2\"}");
    TEST_ASSERT_FALSE(FastBee::validateProtocolConfigDocument(invalid, error));
    invalid = parse("{\"screenWeatherMigration\":true}");
    TEST_ASSERT_FALSE(FastBee::validateProtocolConfigDocument(invalid, error));
}

void test_unknown_gates_writes_until_readonly_recovery_proves_outcome() {
    Fixture fixture;
    JsonDocument body = applyBody(fixture,
        "[{\"section\":\"features\",\"schemaVersion\":1,\"patch\":{\"applyUnknownPersisted\":true,\"deferUnknownReadback\":true}}]",
        "unknown-gate");
    JsonDocument result;
    String error;
    TEST_ASSERT_EQUAL_STRING("OUTCOME_UNKNOWN", fixture.service.apply(body, result, error).c_str());
    const String operationId = result["operationId"].as<const char*>();
    JsonDocument later = applyBody(fixture,
        "[{\"section\":\"peripherals\",\"schemaVersion\":1,\"patch\":{\"enabled\":true}}]",
        "after-unknown");
    TEST_ASSERT_EQUAL_STRING("OUTCOME_UNKNOWN", fixture.service.apply(later, result, error).c_str());
    TEST_ASSERT_EQUAL(0, fixture.peripherals.applyCalls);
    TEST_ASSERT_FALSE(fixture.service.storeSecret("protocol.mqtt.password", "new-secret", "secret-1", error));
    TEST_ASSERT_EQUAL(0, fixture.protocol.secretCalls);

    TEST_ASSERT_TRUE(fixture.service.recoverOperation(operationId, result, error));
    TEST_ASSERT_EQUAL_STRING("SUCCEEDED", result["state"]);
    TEST_ASSERT_TRUE(fixture.service.storeSecret("protocol.mqtt.password", "new-secret", "secret-1", error));
    TEST_ASSERT_EQUAL(1, fixture.protocol.secretCalls);
    TEST_ASSERT_TRUE(fixture.service.storeSecret("protocol.mqtt.password", "new-secret", "secret-1", error));
    TEST_ASSERT_EQUAL(1, fixture.protocol.secretCalls);
    TEST_ASSERT_TRUE(fixture.service.apply(later, result, error).isEmpty());
    TEST_ASSERT_EQUAL(1, fixture.peripherals.applyCalls);
}

void test_unresolved_unknown_remains_blocked_when_readback_does_not_match() {
    Fixture fixture;
    JsonDocument body = applyBody(fixture,
        "[{\"section\":\"features\",\"schemaVersion\":1,\"patch\":{\"applyUnknown\":true}}]",
        "unknown-unresolved");
    JsonDocument result;
    String error;
    fixture.service.apply(body, result, error);
    const String operationId = result["operationId"].as<const char*>();
    TEST_ASSERT_FALSE(fixture.service.recoverOperation(operationId, result, error));
    TEST_ASSERT_EQUAL_STRING("UNKNOWN", result["state"]);
    TEST_ASSERT_FALSE(fixture.service.storeSecret("protocol.mqtt.password", "new-secret", "secret-2", error));
    TEST_ASSERT_EQUAL(0, fixture.protocol.secretCalls);
}

void test_cross_section_preflight_uses_candidate_dependency_graph() {
    Fixture fixture;
    const char* operations =
        "[{\"section\":\"periphExec\",\"schemaVersion\":1,\"patch\":{\"enabled\":false}},"
        "{\"section\":\"protocol\",\"schemaVersion\":1,\"patch\":{\"modbusRtu\":{\"enabled\":true,\"mode\":\"master\",\"peripheralId\":\"uart-candidate\"}}},"
        "{\"section\":\"features\",\"schemaVersion\":1,\"patch\":{\"features\":{\"modbus\":{\"enabled\":true}}}},"
        "{\"section\":\"peripherals\",\"schemaVersion\":1,\"patch\":{\"peripherals\":[{\"id\":\"uart-candidate\",\"type\":1,\"enabled\":true}]}}]";
    JsonDocument body = applyBody(fixture, operations, "candidate-graph");
    JsonDocument result;
    String error;
    TEST_ASSERT_TRUE(fixture.service.apply(body, result, error).isEmpty());

    Fixture missing;
    JsonDocument blocked = applyBody(missing,
        "[{\"section\":\"protocol\",\"schemaVersion\":1,\"patch\":{\"modbusRtu\":{\"enabled\":true,\"mode\":\"master\",\"peripheralId\":\"uart-candidate\"}}}]",
        "candidate-graph-missing");
    TEST_ASSERT_EQUAL_STRING("PREFLIGHT_FAILED", missing.service.apply(blocked, result, error).c_str());
    TEST_ASSERT_EQUAL(0, missing.protocol.applyCalls);
}

class ChangingAdapter final : public FakeAdapter {
public:
    ChangingAdapter() : FakeAdapter("features") { state_["value"] = 0; }
    bool readRedacted(JsonDocument& output, String& error) override {
        state_["value"] = state_["value"].as<int>() + 1;
        return FakeAdapter::readRedacted(output, error);
    }
};

void test_snapshot_hashes_and_values_share_one_consistent_read_set() {
    FastBee::ManagedConfigApplyService service(false);
    ChangingAdapter changing;
    service.registerAdapter(&changing);
    JsonDocument snapshot;
    String error;
    TEST_ASSERT_TRUE(service.snapshot({}, snapshot, error));
    std::vector<std::pair<String, String>> hashes;
    hashes.emplace_back("features", snapshot["sections"]["features"]["hash"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING(FastBee::ManagedConfigRevision::globalRevision(hashes).c_str(),
                             snapshot["revision"].as<const char*>());
}

void test_aggregate_candidate_budget_rejects_before_any_write() {
    Fixture fixture;
    JsonDocument body = applyBody(fixture, "[]", "aggregate-budget");
    JsonArray operations = body["operations"].as<JsonArray>();
    for (const char* section : {"features", "peripherals", "protocol", "ruleScripts"}) {
        JsonObject row = operations.add<JsonObject>();
        row["section"] = section;
        row["schemaVersion"] = 1;
        row["patch"]["blob"] = std::string(25000, 'x');
    }
    body["approvalHash"] = FastBee::ManagedConfigRevision::approvalHash(
        body["baseRevision"].as<const char*>(), body["draftId"].as<const char*>(), operations);
    JsonDocument result;
    String error;
    TEST_ASSERT_EQUAL_STRING("QUOTA_EXCEEDED", fixture.service.apply(body, result, error).c_str());
    TEST_ASSERT_EQUAL(0, fixture.features.applyCalls);
    TEST_ASSERT_EQUAL(0, fixture.peripherals.applyCalls);
    TEST_ASSERT_EQUAL(0, fixture.protocol.applyCalls);
    TEST_ASSERT_EQUAL(0, fixture.rules.applyCalls);
}

void test_rollback_propagates_pending_restart() {
    Fixture fixture;
    JsonDocument body = applyBody(fixture,
        "[{\"section\":\"features\",\"schemaVersion\":1,\"patch\":{\"pendingRestart\":true}}]",
        "restart-original");
    JsonDocument result;
    String error;
    TEST_ASSERT_TRUE(fixture.service.apply(body, result, error).isEmpty());
    const String originalId = result["operationId"].as<const char*>();
    JsonDocument rollback;
    rollback["operationId"] = originalId;
    rollback["idempotencyKey"] = "restart-rollback";
    rollback["approvalHash"] = FastBee::ManagedConfigRevision::rollbackApprovalHash(
        originalId, revision(fixture));
    TEST_ASSERT_TRUE(fixture.service.rollback(rollback, result, error).isEmpty());
    TEST_ASSERT_EQUAL_STRING(originalId.c_str(), result["parentOperationId"]);
    TEST_ASSERT_TRUE(result["pendingRestart"]);
    TEST_ASSERT_TRUE(result["steps"][0]["pendingRestart"]);
}

void test_rollback_unknown_recovers_to_rolled_back_without_replay() {
    Fixture fixture;
    fixture.features.unknownAfterSuccessfulCalls = 1;
    JsonDocument body = applyBody(fixture,
        "[{\"section\":\"features\",\"schemaVersion\":1,\"patch\":{\"pendingRestart\":true}}]",
        "rollback-unknown-original");
    JsonDocument result;
    String error;
    TEST_ASSERT_TRUE(fixture.service.apply(body, result, error).isEmpty());
    const String originalId = result["operationId"].as<const char*>();
    JsonDocument rollback;
    rollback["operationId"] = originalId;
    rollback["idempotencyKey"] = "rollback-unknown";
    rollback["approvalHash"] = FastBee::ManagedConfigRevision::rollbackApprovalHash(
        originalId, revision(fixture));
    TEST_ASSERT_EQUAL_STRING("OUTCOME_UNKNOWN", fixture.service.rollback(rollback, result, error).c_str());
    const String rollbackId = result["operationId"].as<const char*>();
    const int applyCalls = fixture.features.applyCalls;
    TEST_ASSERT_FALSE(fixture.service.recoverOperation(rollbackId, result, error));
    TEST_ASSERT_EQUAL_STRING("UNKNOWN", result["state"]);
    TEST_ASSERT_TRUE(fixture.service.recoverOperation(rollbackId, result, error));
    TEST_ASSERT_EQUAL_STRING("ROLLED_BACK", result["state"]);
    TEST_ASSERT_EQUAL(applyCalls, fixture.features.applyCalls);
}

void test_recovery_requires_every_apply_step_succeeded() {
    Fixture fixture;
    JsonDocument body = applyBody(fixture,
        "[{\"section\":\"features\",\"schemaVersion\":1,\"patch\":{\"applyUnknownPersisted\":true,\"deferUnknownReadback\":true}},"
        "{\"section\":\"peripherals\",\"schemaVersion\":1,\"patch\":{\"enabled\":true}}]",
        "partial-recovery");
    JsonDocument result;
    String error;
    TEST_ASSERT_EQUAL_STRING("OUTCOME_UNKNOWN", fixture.service.apply(body, result, error).c_str());
    const String operationId = result["operationId"].as<const char*>();
    TEST_ASSERT_TRUE(fixture.service.recoverOperation(operationId, result, error));
    TEST_ASSERT_EQUAL_STRING("FAILED", result["state"]);
    TEST_ASSERT_TRUE(result["manualRecoveryRequired"]);
    TEST_ASSERT_FALSE(result["readbackRequired"]);
    TEST_ASSERT_EQUAL_STRING("PENDING", result["steps"][1]["state"]);
    TEST_ASSERT_EQUAL(0, fixture.peripherals.applyCalls);
}

void test_rollback_recovery_requires_every_step_succeeded() {
    Fixture fixture;
    fixture.peripherals.unknownAfterSuccessfulCalls = 1;
    JsonDocument body = applyBody(fixture,
        "[{\"section\":\"features\",\"schemaVersion\":1,\"patch\":{\"enabled\":true}},"
        "{\"section\":\"peripherals\",\"schemaVersion\":1,\"patch\":{\"enabled\":true}}]",
        "partial-rollback-recovery");
    JsonDocument result;
    String error;
    TEST_ASSERT_TRUE(fixture.service.apply(body, result, error).isEmpty());
    const String originalId = result["operationId"].as<const char*>();
    JsonDocument rollback;
    rollback["operationId"] = originalId;
    rollback["idempotencyKey"] = "partial-rollback";
    rollback["approvalHash"] = FastBee::ManagedConfigRevision::rollbackApprovalHash(
        originalId, revision(fixture));
    TEST_ASSERT_EQUAL_STRING("OUTCOME_UNKNOWN", fixture.service.rollback(rollback, result, error).c_str());
    const String rollbackId = result["operationId"].as<const char*>();
    TEST_ASSERT_FALSE(fixture.service.recoverOperation(rollbackId, result, error));
    TEST_ASSERT_EQUAL_STRING("UNKNOWN", result["state"]);
    TEST_ASSERT_TRUE(result["manualRecoveryRequired"]);
    TEST_ASSERT_EQUAL_STRING("PENDING", result["steps"][1]["state"]);
    TEST_ASSERT_EQUAL(1, fixture.features.applyCalls);
    JsonDocument original;
    TEST_ASSERT_TRUE(fixture.service.operation(originalId, original, error));
    TEST_ASSERT_EQUAL_STRING("SUCCEEDED", original["state"]);
}

void test_partial_apply_recovery_allows_confirmed_rollback_of_persisted_steps() {
    Fixture fixture;
    JsonDocument body = applyBody(fixture,
        "[{\"section\":\"features\",\"schemaVersion\":1,\"patch\":{\"applyUnknownPersisted\":true,\"deferUnknownReadback\":true}},"
        "{\"section\":\"peripherals\",\"schemaVersion\":1,\"patch\":{\"enabled\":true}}]",
        "partial-recovery-rollback");
    JsonDocument result;
    String error;
    fixture.service.apply(body, result, error);
    const String operationId = result["operationId"].as<const char*>();
    TEST_ASSERT_TRUE(fixture.service.recoverOperation(operationId, result, error));
    TEST_ASSERT_EQUAL_STRING("FAILED", result["state"]);
    TEST_ASSERT_FALSE(result["readbackRequired"]);
    TEST_ASSERT_TRUE(result["manualRecoveryRequired"]);

    JsonDocument unrelated = applyBody(fixture,
        "[{\"section\":\"peripherals\",\"schemaVersion\":1,\"patch\":{\"enabled\":true}}]",
        "partial-recovery-unrelated-apply");
    TEST_ASSERT_EQUAL_STRING("MANUAL_RECOVERY_REQUIRED", fixture.service.apply(unrelated, result, error).c_str());
    TEST_ASSERT_EQUAL_STRING(operationId.c_str(), result["operationId"]);
    TEST_ASSERT_EQUAL(0, fixture.peripherals.applyCalls);
    TEST_ASSERT_FALSE(fixture.service.storeSecret("protocol.mqtt.password", "blocked", "partial-recovery-secret", error));
    TEST_ASSERT_EQUAL_STRING("MANUAL_RECOVERY_REQUIRED", error.c_str());
    TEST_ASSERT_EQUAL(0, fixture.protocol.secretCalls);

    JsonDocument rollback;
    rollback["operationId"] = operationId;
    rollback["idempotencyKey"] = "partial-recovery-rollback-confirm";
    rollback["approvalHash"] = FastBee::ManagedConfigRevision::rollbackApprovalHash(
        operationId, revision(fixture));
    TEST_ASSERT_TRUE(fixture.service.rollback(rollback, result, error).isEmpty());
    TEST_ASSERT_EQUAL_STRING("ROLLED_BACK", result["state"]);
    TEST_ASSERT_EQUAL(2, fixture.features.applyCalls);
    TEST_ASSERT_EQUAL(0, fixture.peripherals.applyCalls);
    JsonDocument original;
    TEST_ASSERT_TRUE(fixture.service.operation(operationId, original, error));
    TEST_ASSERT_EQUAL_STRING("ROLLED_BACK", original["state"]);

    unrelated = applyBody(fixture,
        "[{\"section\":\"peripherals\",\"schemaVersion\":1,\"patch\":{\"enabled\":true}}]",
        "partial-recovery-unrelated-apply");
    TEST_ASSERT_TRUE(fixture.service.apply(unrelated, result, error).isEmpty());
    TEST_ASSERT_EQUAL(1, fixture.peripherals.applyCalls);
    TEST_ASSERT_TRUE(fixture.service.storeSecret("protocol.mqtt.password", "allowed", "partial-recovery-secret", error));
    TEST_ASSERT_EQUAL(1, fixture.protocol.secretCalls);
}

void test_partial_rollback_recovery_allows_rerollback_of_persisted_steps() {
    Fixture fixture;
    fixture.peripherals.unknownAfterSuccessfulCalls = 1;
    JsonDocument body = applyBody(fixture,
        "[{\"section\":\"features\",\"schemaVersion\":1,\"patch\":{\"enabled\":true}},"
        "{\"section\":\"peripherals\",\"schemaVersion\":1,\"patch\":{\"enabled\":true}}]",
        "partial-rerollback-recovery");
    JsonDocument result;
    String error;
    TEST_ASSERT_TRUE(fixture.service.apply(body, result, error).isEmpty());
    const String originalId = result["operationId"].as<const char*>();
    JsonDocument rollback;
    rollback["operationId"] = originalId;
    rollback["idempotencyKey"] = "partial-rerollback-first";
    rollback["approvalHash"] = FastBee::ManagedConfigRevision::rollbackApprovalHash(
        originalId, revision(fixture));
    TEST_ASSERT_EQUAL_STRING("OUTCOME_UNKNOWN", fixture.service.rollback(rollback, result, error).c_str());
    const String rollbackId = result["operationId"].as<const char*>();
    TEST_ASSERT_FALSE(fixture.service.recoverOperation(rollbackId, result, error));
    TEST_ASSERT_EQUAL_STRING("UNKNOWN", result["state"]);
    TEST_ASSERT_TRUE(fixture.service.recoverOperation(rollbackId, result, error));
    TEST_ASSERT_EQUAL_STRING("FAILED", result["state"]);
    TEST_ASSERT_FALSE(result["readbackRequired"]);
    TEST_ASSERT_TRUE(result["manualRecoveryRequired"]);

    JsonDocument unrelated = applyBody(fixture,
        "[{\"section\":\"ruleScripts\",\"schemaVersion\":1,\"patch\":{\"enabled\":true}}]",
        "partial-rerollback-unrelated-apply");
    TEST_ASSERT_EQUAL_STRING("MANUAL_RECOVERY_REQUIRED", fixture.service.apply(unrelated, result, error).c_str());
    TEST_ASSERT_EQUAL_STRING(rollbackId.c_str(), result["operationId"]);
    TEST_ASSERT_EQUAL(0, fixture.rules.applyCalls);

    JsonDocument second;
    second["operationId"] = rollbackId;
    second["idempotencyKey"] = "partial-rerollback-second";
    second["approvalHash"] = FastBee::ManagedConfigRevision::rollbackApprovalHash(
        rollbackId, revision(fixture));
    TEST_ASSERT_TRUE(fixture.service.rollback(second, result, error).isEmpty());
    TEST_ASSERT_EQUAL_STRING("ROLLED_BACK", result["state"]);
    TEST_ASSERT_EQUAL(1, fixture.features.applyCalls);
    TEST_ASSERT_EQUAL(3, fixture.peripherals.applyCalls);
    JsonDocument original;
    TEST_ASSERT_TRUE(fixture.service.operation(originalId, original, error));
    TEST_ASSERT_EQUAL_STRING("SUCCEEDED", original["state"]);

    JsonDocument recoveredSnapshot;
    TEST_ASSERT_TRUE_MESSAGE(fixture.service.snapshot({}, recoveredSnapshot, error), error.c_str());
    unrelated = applyBody(fixture,
        "[{\"section\":\"ruleScripts\",\"schemaVersion\":1,\"patch\":{\"enabled\":true}}]",
        "partial-rerollback-unrelated-apply");
    TEST_ASSERT_TRUE_MESSAGE(fixture.service.apply(unrelated, result, error).isEmpty(), error.c_str());
    TEST_ASSERT_EQUAL(1, fixture.rules.applyCalls);
}

void test_default_factory_protocol_is_valid() {
    std::ifstream input("src/network/handlers/SystemRouteHandler.cpp");
    TEST_ASSERT_TRUE(input.good());
    const std::string source((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    const size_t declaration = source.find("static const char DEFAULT_PROTOCOL");
    const size_t begin = source.find('"', declaration);
    const size_t end = source.rfind('"', source.find("writeDefault", declaration));
    TEST_ASSERT_TRUE(begin != std::string::npos && end != std::string::npos && end > begin);
    std::string json;
    for (size_t i = begin + 1; i < end; ++i) {
        if (source[i] == '"') continue;
        if (source[i] == '\\' && i + 1 < end) json += source[++i];
        else json += source[i];
    }
    JsonDocument document;
    const auto error = deserializeJson(document, json.c_str());
    TEST_ASSERT_FALSE(error);
    String validationError;
    TEST_ASSERT_TRUE(FastBee::validateProtocolConfigDocument(document, validationError));
}

void test_filtered_snapshot_uses_cached_revision_and_only_selected_values() {
    Fixture fixture;
    JsonDocument capabilities;
    String error;
    TEST_ASSERT_TRUE(fixture.service.capabilities(capabilities, error));
    String large;
    large.reserve(40001);
    for (size_t i = 0; i < 40000; ++i) large += 'x';
    fixture.peripherals.state_["large"] = large;
    fixture.peripherals.readCalls = 0;
    fixture.network.readCalls = 0;
    fixture.network.failRead = true;

    JsonDocument filtered;
    TEST_ASSERT_TRUE(fixture.service.snapshot({"peripherals"}, filtered, error));
    TEST_ASSERT_EQUAL_STRING(capabilities["revision"].as<const char*>(), filtered["revision"].as<const char*>());
    TEST_ASSERT_EQUAL(40000, std::strlen(filtered["sections"]["peripherals"]["value"]["large"].as<const char*>()));
    TEST_ASSERT_EQUAL(1, fixture.peripherals.readCalls);
    TEST_ASSERT_EQUAL(0, fixture.network.readCalls);
}

void test_filtered_snapshot_keeps_complete_global_revision() {
    Fixture fixture;
    JsonDocument all;
    JsonDocument filtered;
    String error;
    TEST_ASSERT_TRUE(fixture.service.snapshot({}, all, error));
    TEST_ASSERT_TRUE(fixture.service.snapshot({"features"}, filtered, error));
    TEST_ASSERT_EQUAL_STRING(all["revision"].as<const char*>(), filtered["revision"].as<const char*>());
    TEST_ASSERT_TRUE(filtered["sections"]["features"].is<JsonObject>());
    TEST_ASSERT_TRUE(filtered["sections"]["peripherals"].isNull());
    TEST_ASSERT_EQUAL(64, std::strlen(filtered["revision"].as<const char*>()));
}

void test_protocol_integer_fields_distinguish_absent_invalid_and_boundary_values() {
    JsonDocument bounds;
    TEST_ASSERT_TRUE(FastBee::protocolUint16(bounds["missing"], 1, 247));
    for (const char* invalid : {R"({"v":null})", R"({"v":true})", R"({"v":"1"})",
                                R"({"v":1.5})", R"({"v":-1})", R"({"v":0})",
                                R"({"v":248})", R"({"v":65537})"}) {
        const JsonDocument parsed = parse(invalid);
        TEST_ASSERT_FALSE(FastBee::protocolUint16(parsed["v"], 1, 247));
    }
    for (int address : {1, 247}) {
        bounds["slaveAddress"] = address;
        TEST_ASSERT_TRUE(FastBee::protocolUint16(bounds["slaveAddress"], 1, 247));
    }
    String error;
    const JsonDocument upper = parse(R"({"mqtt":{"port":65535,"publishTopics":[{"qos":2,"topicType":7}]}})");
    TEST_ASSERT_TRUE(FastBee::validateProtocolConfigDocument(upper, error));
    for (const char* invalid : {R"({"mqtt":{"port":null}})", R"({"mqtt":{"port":65536}})",
                                R"({"mqtt":{"authType":256}})", R"({"mqtt":{"keepAlive":0}})",
                                R"({"mqtt":{"publishTopics":[{"topicType":8}]}})",
                                R"({"modbusRtu":{"transferType":2}})"}) {
        const JsonDocument candidate = parse(invalid);
        TEST_ASSERT_FALSE(FastBee::validateProtocolConfigDocument(candidate, error));
    }
}

void test_singular_publish_and_legacy_fields_are_validated() {
    String error;
    for (const char* candidate : {
             "{\"mqtt\":{\"publishTopic\":\"\"}}",
             "{\"mqtt\":{\"publishTopic\":\"bad/+\"}}",
             "{\"mqtt\":{\"publishTopic\":null}}",
             "{\"mqtt\":{\"publishTopic\":17}}",
             "{\"mqtt\":{\"publishQos\":3}}",
             "{\"mqtt\":{\"publishRetain\":\"false\"}}",
             "{\"mqtt\":{\"downgraded_original_scheme\":\"http\"}}",
             "{\"mqtt\":{\"downgraded_original_port\":0}}"}) {
        JsonDocument document = parse(candidate);
        TEST_ASSERT_FALSE(FastBee::validateProtocolConfigDocument(document, error));
    }
    JsonDocument valid = parse("{\"mqtt\":{\"publishTopic\":\"/property/post\",\"publishQos\":1,\"publishRetain\":false}}");
    TEST_ASSERT_TRUE(FastBee::validateProtocolConfigDocument(valid, error));
    JsonDocument absentLegacy = parse("{\"mqtt\":{}}");
    TEST_ASSERT_TRUE(FastBee::validateProtocolConfigDocument(absentLegacy, error));
    TEST_ASSERT_FALSE(FastBee::mqttQosUpdateAllowed(valid["mqtt"], absentLegacy["mqtt"]));
    TEST_ASSERT_TRUE(FastBee::mqttQosUpdateAllowed(valid["mqtt"], valid["mqtt"]));
}

void test_mqtt_qos_preflight_rejects_new_unsupported_values_and_preserves_old_topics() {
    Fixture fixture;
    String error;
    JsonDocument result;
    auto request = parse(R"({"operations":[{"section":"protocol","schemaVersion":1,"patch":{"mqtt":{
        "publishTopics":[{"topic":"up","qos":0}],"subscribeTopics":[{"topic":"down","qos":1}],"willQos":2
    }}}]})");
    JsonObject mqtt = request["operations"][0]["patch"]["mqtt"];
    TEST_ASSERT_TRUE(fixture.service.preflight(request, result, error));
    TEST_ASSERT_TRUE(FastBee::validateMqttCandidate(mqtt, error));
    mqtt["willQos"] = 3;
    TEST_ASSERT_FALSE(FastBee::validateMqttCandidate(mqtt, error));
    mqtt["willQos"] = 2;
    mqtt["publishTopics"][0]["qos"] = 1;
    TEST_ASSERT_FALSE(fixture.service.preflight(request, result, error));
    TEST_ASSERT_EQUAL_STRING("INVALID_ARGUMENT", result["code"]);
    TEST_ASSERT_EQUAL_STRING("MQTT_QOS_UNSUPPORTED", result["error"]);
    mqtt["publishTopics"][0]["qos"] = 0;
    mqtt["subscribeTopics"][0]["qos"] = 2;
    TEST_ASSERT_FALSE(fixture.service.preflight(request, result, error));
    mqtt["publishTopics"][0]["qos"] = 2;
    fixture.protocol.state_["mqtt"].set(mqtt);
    mqtt["server"] = "new.host";
    TEST_ASSERT_TRUE(fixture.service.preflight(request, result, error));
    mqtt["publishTopics"][0]["topic"] = "renamed";
    TEST_ASSERT_FALSE(fixture.service.preflight(request, result, error));
    mqtt["publishTopics"][0]["topic"] = "up";
    mqtt["publishTopics"][1].set(mqtt["publishTopics"][0]);
    TEST_ASSERT_FALSE(fixture.service.preflight(request, result, error));
    mqtt["publishTopics"][0]["qos"] = 0;
    TEST_ASSERT_TRUE(fixture.service.preflight(request, result, error));
    mqtt["subscribeTopics"][0]["qos"] = "1";
    TEST_ASSERT_FALSE(fixture.service.preflight(request, result, error));
    TEST_ASSERT_EQUAL(0, fixture.protocol.applyCalls);
}

void test_same_origin_rejects_cross_origin_mutation() {
    TEST_ASSERT_TRUE(FastBee::isSameOriginRequest("POST", "http://device.local", "device.local"));
    TEST_ASSERT_FALSE(FastBee::isSameOriginRequest("POST", "http://evil.example/device.local", "device.local"));
    TEST_ASSERT_FALSE(FastBee::isSameOriginRequest("POST", "http://device.local.evil.example", "device.local"));
}

void test_nested_secret_values_require_secret_channel() {
    Fixture fixture;
    JsonDocument body = applyBody(fixture,
        "[{\"section\":\"protocol\",\"schemaVersion\":1,\"patch\":{\"mqtt\":{\"password\":\"raw-secret\"}}}]",
        "nested-secret");
    JsonDocument result;
    String error;
    TEST_ASSERT_EQUAL_STRING("SECRET_REQUIRED", fixture.service.apply(body, result, error).c_str());
    TEST_ASSERT_EQUAL(0, fixture.protocol.applyCalls);
}

void test_operation_and_body_bounds_are_explicit() {
    Fixture fixture;
    JsonDocument request;
    JsonArray operations = request["operations"].to<JsonArray>();
    for (size_t i = 0; i <= FastBee::ManagedConfigApplyService::kMaxOperations; ++i) {
        JsonObject row = operations.add<JsonObject>();
        row["section"] = "features";
        row["schemaVersion"] = 1;
        row["patch"]["index"] = i;
    }
    JsonDocument result;
    String error;
    TEST_ASSERT_FALSE(fixture.service.preflight(request, result, error));
    TEST_ASSERT_EQUAL_STRING("QUOTA_EXCEEDED", result["code"]);
}

JsonDocument applyBlob(Fixture& fixture, const char* key, const char* draft, size_t blobBytes) {
    JsonDocument body = applyBody(fixture, "[]", key, draft);
    JsonObject operation = body["operations"].add<JsonObject>();
    operation["section"] = "features";
    operation["schemaVersion"] = 1;
    operation["patch"]["blob"] = std::string(blobBytes, 'x');
    body["approvalHash"] = FastBee::ManagedConfigRevision::approvalHash(
        body["baseRevision"].as<const char*>(), draft, body["operations"]);
    return body;
}

JsonDocument rollbackBody(Fixture& fixture, const String& operationId, const char* key) {
    JsonDocument body;
    body["operationId"] = operationId;
    body["idempotencyKey"] = key;
    body["approvalHash"] = FastBee::ManagedConfigRevision::rollbackApprovalHash(
        operationId, revision(fixture));
    return body;
}

void test_terminal_history_retires_older_snapshots_without_losing_recovery() {
    Fixture fixture;
    fixture.features.state_["blob"] = std::string(24000, 'x');
    String error;
    JsonDocument firstBody = applyBlob(fixture, "history-1", "draft-history-1", 24000);
    JsonDocument first;
    TEST_ASSERT_TRUE(fixture.service.apply(firstBody, first, error).isEmpty());
    const String firstId = first["operationId"].as<const char*>();
    JsonDocument secondBody = applyBlob(fixture, "history-2", "draft-history-2", 24000);
    JsonDocument second;
    TEST_ASSERT_TRUE(fixture.service.apply(secondBody, second, error).isEmpty());

    JsonDocument thirdBody = applyBlob(fixture, "history-3", "draft-history-3", 24000);
    JsonDocument third;
    TEST_ASSERT_TRUE_MESSAGE(fixture.service.apply(thirdBody, third, error).isEmpty(),
        "The third apply must fit after older terminal snapshots are retired");
    const String thirdId = third["operationId"].as<const char*>();

    const int applyCalls = fixture.features.applyCalls;
    JsonDocument replayBody = applyBlob(fixture, "history-1", "draft-history-1", 24000);
    JsonDocument replay;
    const String replayError = fixture.service.apply(replayBody, replay, error);
    TEST_ASSERT_TRUE_MESSAGE(replayError.isEmpty(),
        (replayError + " code=" + String(replay["code"].as<const char*>())).c_str());
    TEST_ASSERT_EQUAL_STRING(firstId.c_str(), replay["operationId"]);
    TEST_ASSERT_EQUAL(applyCalls, fixture.features.applyCalls);

    JsonDocument retired;
    TEST_ASSERT_EQUAL_STRING("CAPABILITY_UNSUPPORTED",
        fixture.service.rollback(rollbackBody(fixture, firstId, "retired-rollback"), retired, error).c_str());
    TEST_ASSERT_EQUAL_STRING("ROLLBACK_SNAPSHOT_RETIRED", retired["error"]);
    TEST_ASSERT_EQUAL(applyCalls, fixture.features.applyCalls);

    JsonDocument latest;
    TEST_ASSERT_TRUE(fixture.service.rollback(rollbackBody(fixture, thirdId, "latest-rollback"), latest, error).isEmpty());
    TEST_ASSERT_EQUAL_STRING("ROLLED_BACK", latest["state"]);
}

void test_partial_failure_snapshot_survives_later_success() {
    Fixture fixture;
    JsonDocument partial = applyBody(fixture,
        "[{\"section\":\"features\",\"schemaVersion\":1,\"patch\":{\"enabled\":true}},"
        "{\"section\":\"peripherals\",\"schemaVersion\":1,\"patch\":{\"saveFail\":true}}]",
        "partial-recovery", "draft-partial-recovery");
    JsonDocument partialResult;
    String error;
    TEST_ASSERT_EQUAL_STRING("SAVE_FAILED", fixture.service.apply(partial, partialResult, error).c_str());
    const String partialId = partialResult["operationId"].as<const char*>();
    TEST_ASSERT_TRUE(partialResult["manualRecoveryRequired"]);
    TEST_ASSERT_TRUE(partialResult["steps"][0]["persisted"]);

    JsonDocument success = applyBody(fixture,
        "[{\"section\":\"features\",\"schemaVersion\":1,\"patch\":{\"enabled\":false}}]",
        "after-partial", "draft-after-partial");
    JsonDocument successResult;
    TEST_ASSERT_EQUAL_STRING("MANUAL_RECOVERY_REQUIRED", fixture.service.apply(success, successResult, error).c_str());

    JsonDocument recovered;
    TEST_ASSERT_TRUE(fixture.service.rollback(rollbackBody(fixture, partialId, "partial-rollback"), recovered, error).isEmpty());
    TEST_ASSERT_EQUAL_STRING("ROLLED_BACK", recovered["state"]);
}

// ---- Task 9 修复回归：device 分节候选校验（生产 DeviceConfigValidation 契约） ----

void test_device_section_candidate_preserves_identity_and_enforces_bounds() {
    JsonDocument current = parse("{\"deviceId\":\"FBE001122334455\",\"productNumber\":1,\"userId\":\"1\","
                                 "\"deviceName\":\"old\",\"location\":\"\",\"enableNTP\":true,"
                                 "\"syncInterval\":3600,\"logLevel\":\"INFO\",\"developerModeEnabled\":false}");
    // 合法：允许字段变更
    JsonDocument candidate = parse("{\"deviceId\":\"FBE001122334455\",\"productNumber\":1,\"userId\":\"1\","
                                   "\"deviceName\":\"new-name\",\"location\":\"lab\",\"enableNTP\":true,"
                                   "\"syncInterval\":600,\"logLevel\":\"DEBUG\",\"developerModeEnabled\":false}");
    TEST_ASSERT_NULL(FastBee::validateDeviceSectionCandidate(candidate.as<JsonObjectConst>(),
                                                             current.as<JsonObjectConst>()));
    // 身份字段改变
    JsonDocument identity;
    identity.set(candidate);
    identity["deviceId"] = "FBE999";
    TEST_ASSERT_EQUAL_STRING("MIGRATION_IDENTITY_MUST_BE_PRESERVED",
                             FastBee::validateDeviceSectionCandidate(identity.as<JsonObjectConst>(),
                                                                     current.as<JsonObjectConst>()));
    // 开发者模式不允许经此通道变更
    JsonDocument devMode;
    devMode.set(candidate);
    devMode["developerModeEnabled"] = true;
    TEST_ASSERT_EQUAL_STRING("MIGRATION_IDENTITY_MUST_BE_PRESERVED",
                             FastBee::validateDeviceSectionCandidate(devMode.as<JsonObjectConst>(),
                                                                     current.as<JsonObjectConst>()));
    // 未知新键拒绝
    JsonDocument unknown;
    unknown.set(candidate);
    unknown["hostname"] = "x";
    TEST_ASSERT_EQUAL_STRING("MIGRATION_IDENTITY_MUST_BE_PRESERVED",
                             FastBee::validateDeviceSectionCandidate(unknown.as<JsonObjectConst>(),
                                                                     current.as<JsonObjectConst>()));
    // 允许字段越界走生产边界
    JsonDocument badInterval;
    badInterval.set(candidate);
    badInterval["syncInterval"] = 30;
    TEST_ASSERT_EQUAL_STRING("Configuration integer out of range",
                             FastBee::validateDeviceSectionCandidate(badInterval.as<JsonObjectConst>(),
                                                                     current.as<JsonObjectConst>()));
    JsonDocument badLevel;
    badLevel.set(candidate);
    badLevel["logLevel"] = "VERBOSE";
    TEST_ASSERT_EQUAL_STRING("Invalid log level",
                             FastBee::validateDeviceSectionCandidate(badLevel.as<JsonObjectConst>(),
                                                                     current.as<JsonObjectConst>()));
    // location 迁移契约上限 128
    JsonDocument badLocation;
    badLocation.set(candidate);
    badLocation["location"] = "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx";
    TEST_ASSERT_EQUAL_STRING("MIGRATION_DEVICE_SCHEMA",
                             FastBee::validateDeviceSectionCandidate(badLocation.as<JsonObjectConst>(),
                                                                     current.as<JsonObjectConst>()));
    // 与当前完全一致（无差异）：接受
    TEST_ASSERT_NULL(FastBee::validateDeviceSectionCandidate(current.as<JsonObjectConst>(),
                                                             current.as<JsonObjectConst>()));
}

void test_device_section_apply_roundtrip_through_pipeline() {
    Fixture fixture;
    JsonDocument body = applyBody(fixture,
        "[{\"section\":\"device\",\"schemaVersion\":1,\"patch\":{\"deviceName\":\"new-name\",\"logLevel\":\"DEBUG\"}}]",
        "device-apply");
    JsonDocument result;
    String error;
    TEST_ASSERT_TRUE_MESSAGE(fixture.service.apply(body, result, error).isEmpty(), error.c_str());
    TEST_ASSERT_EQUAL(1, fixture.device.applyCalls);
    TEST_ASSERT_EQUAL_STRING("new-name", fixture.device.state_["deviceName"]);
    // 身份字段保持（buildCandidate 顶层覆盖语义下未被触碰）
    TEST_ASSERT_EQUAL_STRING("FBE001122334455", fixture.device.state_["deviceId"]);
}

// ---- Task 9 修复回归：有界 MQTT 连接测试（候选校验 + 秘密恢复 + 钩子） ----

namespace {
int g_starterCalls = 0;
String g_starterPassword;
bool g_starterFail = false;
String g_starterError;

bool fakeMqttStarter(JsonVariantConst candidate, String& testId, String& error) {
    ++g_starterCalls;
    g_starterPassword = candidate["password"].as<const char*>() ?: "";
    if (g_starterFail) {
        error = g_starterError;
        return false;
    }
    testId = "test-1";
    return true;
}

bool fakeMqttStatus(const String& testId, JsonObject data, String& error) {
    (void)error;
    if (testId != "test-1") return false;
    data["finished"] = true;
    data["connected"] = true;
    return true;
}

JsonDocument mqttTestBody(Fixture& fixture, const char* mqttPatch) {
    JsonDocument body;
    body["draftId"] = "draft-mqtt-test";
    body["baseRevision"] = revision(fixture);
    String ops = String("[{\"section\":\"protocol\",\"schemaVersion\":1,\"patch\":{\"mqtt\":") + mqttPatch + "}}]";
    body["operations"].set(parse(ops.c_str()));
    return body;
}

void configureMqttState(Fixture& fixture) {
    fixture.protocol.state_.clear();
    JsonObject mqtt = fixture.protocol.state_["mqtt"].to<JsonObject>();
    mqtt["enabled"] = true;
    mqtt["server"] = "mqtt.local";
    mqtt["port"] = 1883;
    mqtt["password"] = "real-secret";
    fixture.protocol.secretFields_ = {"password"};
}
} // namespace

void test_managed_camera_preserves_local_choice() {
    const char* enable = R"([{"section":"features","schemaVersion":1,"patch":{"features":{"camera":{"enabled":true},"mdns":{"enabled":true}}}}])";
    const char* disable = R"([{"section":"features","schemaVersion":1,"patch":{"features":{"camera":{"enabled":false},"mdns":{"enabled":true}}}}])";
    const char* omit = R"([{"section":"features","schemaVersion":1,"patch":{"features":{"mdns":{"enabled":false}}}}])";
    for (bool current : {false, true}) {
        Fixture fixture;
        fixture.features.state_["features"]["camera"]["enabled"] = current;
        String error;
        JsonDocument result, preview;
        preview["operations"].set(parse(current ? disable : enable));
        TEST_ASSERT_FALSE(fixture.service.preflight(preview, result, error));
        TEST_ASSERT_EQUAL_STRING("CAMERA_LOCAL_CONFIG_REQUIRED", result["error"]);
        auto blocked = applyBody(fixture, current ? disable : enable, "camera-toggle");
        TEST_ASSERT_FALSE(fixture.service.apply(blocked, result, error).isEmpty());
        TEST_ASSERT_EQUAL(0, fixture.features.applyCalls);
        auto same = applyBody(fixture, current ? enable : disable, "camera-same");
        TEST_ASSERT_TRUE(fixture.service.apply(same, result, error).isEmpty());
        auto partial = applyBody(fixture, omit, "camera-omit");
        TEST_ASSERT_TRUE(fixture.service.apply(partial, result, error).isEmpty());
        TEST_ASSERT_EQUAL(2, fixture.features.applyCalls);
        TEST_ASSERT_TRUE(fixture.features.state_["features"]["camera"]["enabled"].is<bool>());
        TEST_ASSERT_EQUAL(current, fixture.features.state_["features"]["camera"]["enabled"].as<bool>());
    }
    Fixture fresh;
    String error;
    JsonDocument result;
    auto blocked = applyBody(fresh, enable);
    TEST_ASSERT_FALSE(fresh.service.apply(blocked, result, error).isEmpty());
    TEST_ASSERT_EQUAL(0, fresh.features.applyCalls);
}

void test_managed_mqtt_protection_blocks_replacement_and_test() {
    g_starterCalls = 0;
    g_starterFail = false;
    for (const char* marker : {"disabled_by_memory", "disable_mqtt_by_memory", "downgraded_by_memory"}) {
        Fixture fixture;
        configureMqttState(fixture);
        fixture.service.setMqttTestHooks(&fakeMqttStarter, &fakeMqttStatus);
        JsonObject mqtt = fixture.protocol.state_["mqtt"];
        mqtt.remove("password");
        mqtt[marker] = true;
        String error;
        JsonDocument result, preview;
        const char* replacement = R"([{"section":"protocol","schemaVersion":1,"patch":{"mqtt":{"enabled":true,"server":"mqtt.local","port":1883}}}])";
        preview["operations"].set(parse(replacement));
        TEST_ASSERT_FALSE(fixture.service.preflight(preview, result, error));
        TEST_ASSERT_EQUAL_STRING("MQTT_LOCAL_CONFIG_REQUIRED", result["error"]);
        auto write = applyBody(fixture, replacement);
        TEST_ASSERT_FALSE(fixture.service.apply(write, result, error).isEmpty());
        TEST_ASSERT_EQUAL(0, fixture.protocol.applyCalls);
        auto probe = mqttTestBody(fixture, R"({"enabled":true,"server":"mqtt.local","port":1883})");
        TEST_ASSERT_FALSE(fixture.service.mqttTest(probe, result, error));
        probe["operations"][0]["patch"]["mqtt"][marker] = false;
        TEST_ASSERT_FALSE(fixture.service.mqttTest(probe, result, error));
        probe["operations"][0]["patch"]["mqtt"][marker] = true;
        TEST_ASSERT_FALSE(fixture.service.mqttTest(probe, result, error));
        TEST_ASSERT_EQUAL(0, g_starterCalls);
        preview["operations"].set(probe["operations"]);
        TEST_ASSERT_TRUE(fixture.service.preflight(preview, result, error));
        auto untouched = applyBody(fixture, R"([{"section":"protocol","schemaVersion":1,"patch":{"modbusRtu":{"enabled":false}}}])",
                                   "protected-modbus");
        TEST_ASSERT_TRUE(fixture.service.apply(untouched, result, error).isEmpty());
        TEST_ASSERT_TRUE(fixture.protocol.state_["mqtt"][marker] == true);
    }
}

void test_managed_mqtt_test_rechecks_local_protection() {
    Fixture fixture;
    configureMqttState(fixture);
    fixture.service.setMqttTestHooks(&fakeMqttStarter, &fakeMqttStatus);
    g_starterCalls = 0;
    g_starterFail = false;
    String error;
    JsonDocument result;
    for (const char* invalid : {R"({"enabled":"false"})", R"({"enabled":1})",
                                R"({"enabled":true,"disabled_by_memory":"false"})",
                                R"({"enabled":true,"disable_mqtt_by_memory":null})",
                                R"({"enabled":true,"downgraded_by_memory":true})"}) {
        auto probe = mqttTestBody(fixture, invalid);
        TEST_ASSERT_FALSE(fixture.service.mqttTest(probe, result, error));
    }
    auto probe = mqttTestBody(fixture, R"({"enabled":true,"server":"mqtt.local","port":1883})");
    fixture.protocol.protectOnPlainRead = true;
    TEST_ASSERT_FALSE(fixture.service.mqttTest(probe, result, error));
    TEST_ASSERT_EQUAL_STRING("MQTT_LOCAL_CONFIG_REQUIRED", result["error"]);
    TEST_ASSERT_EQUAL(0, g_starterCalls);
}

void test_mqtt_test_happy_path_restores_device_secret() {
    Fixture fixture;
    configureMqttState(fixture);
    g_starterCalls = 0;
    g_starterPassword = "";
    g_starterFail = false;
    fixture.service.setMqttTestHooks(&fakeMqttStarter, &fakeMqttStatus);
    JsonDocument body = mqttTestBody(fixture,
        "{\"enabled\":true,\"server\":\"mqtt.local\",\"port\":1883,\"password\":\"********\"}");
    JsonDocument result;
    String error;
    TEST_ASSERT_TRUE_MESSAGE(fixture.service.mqttTest(body, result, error), error.c_str());
    TEST_ASSERT_TRUE(result["success"]);
    TEST_ASSERT_TRUE(result["data"]["started"]);
    TEST_ASSERT_EQUAL_STRING("test-1", result["data"]["testId"]);
    TEST_ASSERT_EQUAL(20000, result["data"]["timeoutMs"].as<int>());
    TEST_ASSERT_EQUAL(1, g_starterCalls);
    // 候选中的掩码秘密被设备本地真实值恢复，云端秘密绝不直接用于测试
    TEST_ASSERT_EQUAL_STRING("real-secret", g_starterPassword.c_str());

    JsonDocument status;
    TEST_ASSERT_TRUE(fixture.service.mqttTestStatus("test-1", status, error));
    TEST_ASSERT_TRUE(status["data"]["finished"]);
    TEST_ASSERT_TRUE(status["data"]["connected"]);
}

void test_mqtt_test_rejects_raw_secret_revision_drift_and_disabled_candidate() {
    Fixture fixture;
    configureMqttState(fixture);
    g_starterCalls = 0;
    g_starterFail = false;
    fixture.service.setMqttTestHooks(&fakeMqttStarter, &fakeMqttStatus);
    JsonDocument result;
    String error;

    // 云端夹带明文秘密：SECRET_REQUIRED（秘密只能走设备本地秘密接口）
    JsonDocument rawSecret = mqttTestBody(fixture,
        "{\"enabled\":true,\"server\":\"mqtt.local\",\"port\":1883,\"password\":\"raw-secret\"}");
    TEST_ASSERT_FALSE(fixture.service.mqttTest(rawSecret, result, error));
    TEST_ASSERT_EQUAL_STRING("SECRET_REQUIRED", result["code"]);
    TEST_ASSERT_EQUAL(0, g_starterCalls);

    // revision 漂移：不启动测试
    JsonDocument drifted = mqttTestBody(fixture, "{\"enabled\":true,\"server\":\"mqtt.local\",\"port\":1883}");
    drifted["baseRevision"] = "stale-revision";
    TEST_ASSERT_FALSE(fixture.service.mqttTest(drifted, result, error));
    TEST_ASSERT_EQUAL_STRING("CONFIG_REVISION_CONFLICT", result["code"]);
    TEST_ASSERT_EQUAL(0, g_starterCalls);

    // 候选未启用 MQTT
    JsonDocument disabled = mqttTestBody(fixture,
        "{\"enabled\":false,\"server\":\"mqtt.local\",\"port\":1883}");
    TEST_ASSERT_FALSE(fixture.service.mqttTest(disabled, result, error));
    TEST_ASSERT_EQUAL_STRING("INVALID_ARGUMENT", result["code"]);
    TEST_ASSERT_EQUAL(0, g_starterCalls);

    // 未知请求字段拒绝
    JsonDocument unknownField = mqttTestBody(fixture,
        "{\"enabled\":true,\"server\":\"mqtt.local\",\"port\":1883}");
    unknownField["url"] = "http://evil.example";
    TEST_ASSERT_FALSE(fixture.service.mqttTest(unknownField, result, error));
    TEST_ASSERT_EQUAL_STRING("INVALID_ARGUMENT", result["code"]);
    TEST_ASSERT_EQUAL(0, g_starterCalls);
}

void test_mqtt_test_requires_hooks_and_maps_starter_failure() {
    Fixture fixture;
    configureMqttState(fixture);
    g_starterCalls = 0;
    JsonDocument result;
    String error;
    // 未注入钩子：CAPABILITY_UNSUPPORTED（生产装配缺失时失败关闭）
    JsonDocument body = mqttTestBody(fixture, "{\"enabled\":true,\"server\":\"mqtt.local\",\"port\":1883}");
    TEST_ASSERT_FALSE(fixture.service.mqttTest(body, result, error));
    TEST_ASSERT_EQUAL_STRING("CAPABILITY_UNSUPPORTED", result["code"]);
    TEST_ASSERT_FALSE(fixture.service.mqttTestStatus("test-1", result, error));
    TEST_ASSERT_EQUAL_STRING("CAPABILITY_UNSUPPORTED", result["code"]);

    // 启动器忙碌：映射 OPERATION_IN_PROGRESS，由云端有界等待/重试确认，不自动重连
    fixture.service.setMqttTestHooks(&fakeMqttStarter, &fakeMqttStatus);
    g_starterFail = true;
    g_starterError = "OPERATION_IN_PROGRESS";
    TEST_ASSERT_FALSE(fixture.service.mqttTest(body, result, error));
    TEST_ASSERT_EQUAL_STRING("OPERATION_IN_PROGRESS", result["code"]);
    // 启动器一般失败：DEVICE_CHANNEL_UNAVAILABLE
    g_starterError = "";
    TEST_ASSERT_FALSE(fixture.service.mqttTest(body, result, error));
    TEST_ASSERT_EQUAL_STRING("DEVICE_CHANNEL_UNAVAILABLE", result["code"]);
    g_starterFail = false;
}

void test_mqtt_test_rejects_non_protocol_operations() {
    Fixture fixture;
    configureMqttState(fixture);
    g_starterCalls = 0;
    fixture.service.setMqttTestHooks(&fakeMqttStarter, &fakeMqttStatus);
    JsonDocument body;
    body["draftId"] = "draft-mqtt-test";
    body["baseRevision"] = revision(fixture);
    body["operations"].set(parse("[{\"section\":\"features\",\"schemaVersion\":1,\"patch\":{}}]"));
    JsonDocument result;
    String error;
    TEST_ASSERT_FALSE(fixture.service.mqttTest(body, result, error));
    TEST_ASSERT_EQUAL_STRING("INVALID_ARGUMENT", result["code"]);
    TEST_ASSERT_EQUAL(0, g_starterCalls);
}

void test_feature_readback_ignores_only_refreshed_timestamp() {
    JsonDocument expected = parse("{\"version\":1,\"updatedAt\":\"2026-11-11T08:00:00Z\","
        "\"features\":{\"mdns\":{\"enabled\":true}}}");
    FastBee::stripFeatureGenerationMetadata(expected.as<JsonVariant>());
    TEST_ASSERT_TRUE(expected["updatedAt"].isNull());
    TEST_ASSERT_EQUAL(1, expected["version"].as<int>());
    TEST_ASSERT_TRUE(expected["features"]["mdns"]["enabled"]);
    TEST_ASSERT_EQUAL(1, expected["features"]["mdns"].size());
}
} // namespace

void test_mcp_config_apply_group() {
    RUN_TEST(test_feature_readback_ignores_only_refreshed_timestamp);
    RUN_TEST(test_preflight_removes_only_exact_configured_markers_recursively);
    RUN_TEST(test_revision_canonical_and_content_derived);
    RUN_TEST(test_canonical_json_uses_arduinojson_double_formatting);
    RUN_TEST(test_revision_shared_writer_matches_direct_json_bytes);
    RUN_TEST(test_revision_adapter_can_hash_without_dom_read);
    RUN_TEST(test_snapshot_is_redacted_and_read_only_sections_cannot_apply);
    RUN_TEST(test_unknown_section_field_and_schema_are_rejected_before_side_effects);
    RUN_TEST(test_preflight_is_side_effect_free_and_reports_resource_failure);
    RUN_TEST(test_preflight_graph_ignores_unrelated_section_read_failures);
    RUN_TEST(test_global_and_section_revision_conflicts_block_all_writes);
    RUN_TEST(test_approval_hash_is_bound_to_draft_and_operations);
    RUN_TEST(test_duplicate_and_concurrent_idempotency_return_original_operation);
    RUN_TEST(test_multi_section_operations_use_declared_dependency_order);
    RUN_TEST(test_feature_peripheral_rule_failures_do_not_replay_writes);
    RUN_TEST(test_save_failure_preserves_partial_facts_and_requires_explicit_rollback);
    RUN_TEST(test_unknown_apply_uses_single_readback_and_never_replays);
    RUN_TEST(test_readback_mismatch_is_unknown_and_pending_restart_is_not_observed);
    RUN_TEST(test_new_boot_has_no_replayable_operation_or_automatic_rollback);
    RUN_TEST(test_protocol_candidate_semantics_are_validated);
    RUN_TEST(test_protocol_weather_sections_are_validated);
    RUN_TEST(test_unknown_gates_writes_until_readonly_recovery_proves_outcome);
    RUN_TEST(test_unresolved_unknown_remains_blocked_when_readback_does_not_match);
    RUN_TEST(test_cross_section_preflight_uses_candidate_dependency_graph);
    RUN_TEST(test_snapshot_hashes_and_values_share_one_consistent_read_set);
    RUN_TEST(test_aggregate_candidate_budget_rejects_before_any_write);
    RUN_TEST(test_rollback_propagates_pending_restart);
    RUN_TEST(test_rollback_unknown_recovers_to_rolled_back_without_replay);
    RUN_TEST(test_recovery_requires_every_apply_step_succeeded);
    RUN_TEST(test_rollback_recovery_requires_every_step_succeeded);
    RUN_TEST(test_partial_apply_recovery_allows_confirmed_rollback_of_persisted_steps);
    RUN_TEST(test_partial_rollback_recovery_allows_rerollback_of_persisted_steps);
    RUN_TEST(test_default_factory_protocol_is_valid);
    RUN_TEST(test_filtered_snapshot_uses_cached_revision_and_only_selected_values);
    RUN_TEST(test_filtered_snapshot_keeps_complete_global_revision);
    RUN_TEST(test_protocol_integer_fields_distinguish_absent_invalid_and_boundary_values);
    RUN_TEST(test_singular_publish_and_legacy_fields_are_validated);
    RUN_TEST(test_mqtt_qos_preflight_rejects_new_unsupported_values_and_preserves_old_topics);
    RUN_TEST(test_same_origin_rejects_cross_origin_mutation);
    RUN_TEST(test_nested_secret_values_require_secret_channel);
    RUN_TEST(test_operation_and_body_bounds_are_explicit);
    RUN_TEST(test_terminal_history_retires_older_snapshots_without_losing_recovery);
    RUN_TEST(test_partial_failure_snapshot_survives_later_success);
    RUN_TEST(test_device_section_candidate_preserves_identity_and_enforces_bounds);
    RUN_TEST(test_device_section_apply_roundtrip_through_pipeline);
    RUN_TEST(test_managed_camera_preserves_local_choice);
    RUN_TEST(test_managed_mqtt_protection_blocks_replacement_and_test);
    RUN_TEST(test_managed_mqtt_test_rechecks_local_protection);
    RUN_TEST(test_mqtt_test_happy_path_restores_device_secret);
    RUN_TEST(test_mqtt_test_rejects_raw_secret_revision_drift_and_disabled_candidate);
    RUN_TEST(test_mqtt_test_requires_hooks_and_maps_starter_failure);
    RUN_TEST(test_mqtt_test_rejects_non_protocol_operations);
}
