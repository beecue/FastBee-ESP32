"""Static route and production-adapter contracts for the MCP configuration bridge."""

import json
import re
import shutil
import subprocess
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
HANDLER_H = ROOT / "include/network/handlers/McpConfigRouteHandler.h"
HANDLER_CPP = ROOT / "src/network/handlers/McpConfigRouteHandler.cpp"
SERVICE_H = ROOT / "include/core/ManagedConfigApplyService.h"
SERVICE_CPP = ROOT / "src/core/ManagedConfigApplyService.cpp"
WEB = (ROOT / "src/network/WebConfigManager.cpp").read_text(encoding="utf-8")


def read(path):
    return path.read_text(encoding="utf-8")


def function_body(source, signature):
    match = re.search(signature, source)
    if not match:
        raise AssertionError(f"function not found: {signature}")
    opening = source.find("{", match.end())
    depth = 0
    for index in range(opening, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[opening:index + 1]
    raise AssertionError(f"unterminated function: {signature}")


class McpConfigRouteContractTests(unittest.TestCase):
    def test_every_section_adapter_exposes_the_required_contract(self):
        header = read(SERVICE_H)
        for method in (
            "section", "schemaVersion", "readRedacted", "validate", "preflight",
            "apply", "readback", "dependencies", "secretFields",
        ):
            self.assertRegex(header, rf"\b{method}\s*\(")
        source = read(SERVICE_CPP)
        for section in (
            "features", "peripherals", "protocol", "ruleScripts", "periphExec",
            "network", "aiKey",
        ):
            self.assertIn(f'"{section}"', source)

    def test_revision_uses_canonical_content_not_time(self):
        revision = read(ROOT / "src/core/ManagedConfigRevision.cpp")
        self.assertIn("canonical", revision)
        self.assertIn("sha256", revision.lower())
        self.assertNotIn("millis()", revision)
        self.assertNotIn("time(nullptr)", revision)
        self.assertNotIn("std::sort", revision)

    def test_capabilities_and_protocol_revision_avoid_unbounded_dom_reads(self):
        source = read(SERVICE_CPP)
        capabilities = function_body(source, r"ManagedConfigApplyService::capabilities\s*\(")
        self.assertNotIn("readConsistentValues", capabilities)
        protocol = source[source.index("class ProtocolAdapter"):]
        protocol = protocol[:protocol.index("class ", 10)]
        self.assertIn('{"version", "mqtt", "modbusRtu"}', protocol)
        revision = function_body(protocol, r"String revision\(String& error\) override")
        self.assertIn("readRawProjection", revision)
        self.assertIn("redactSecrets(value.as<JsonVariant>(), secrets_)", revision)
        self.assertNotIn("storageFileRevision", revision)
        storage = source[source.index("class StorageSectionAdapter"):]
        storage = storage[:storage.index("class FeatureAdapter")]
        value_revision = function_body(storage, r"String revision\(JsonVariantConst value, String& error\) override")
        self.assertIn("ManagedConfigSectionAdapter::revision(value, error)", value_revision)
        self.assertNotIn("return revision(error);", value_revision)

    def test_routes_cover_the_section_5_2_api(self):
        source = read(HANDLER_CPP)
        for route in (
            '"/api/mcp/capabilities"',
            '"/api/mcp/config/snapshot"',
            '"/api/mcp/config/preflight"',
            '"/api/mcp/config/apply"',
            '"/api/mcp/config/rollback"',
            '"/api/mcp/config/operations/"',
            '"/api/mcp/secrets/"',
        ):
            self.assertIn(route, source)
        setup = function_body(source, r"McpConfigRouteHandler::setupRoutes\s*\(")
        self.assertLess(setup.index('"/api/mcp/config/rollback"'), setup.index('"/api/mcp/config/operations/"'))

    def test_all_routes_require_auth_and_developer_mode_and_writes_are_bounded(self):
        source = read(HANDLER_CPP)
        self.assertIn("requireAuth", source)
        self.assertIn("requireDeveloperMode", source)
        self.assertIn("kMaxBodyBytes", read(HANDLER_H))
        self.assertIn("total > kMaxBodyBytes", source)
        self.assertIn("checkLowMemory", source)
        self.assertIn("SystemRebooter::scheduleReboot", source)
        self.assertNotIn("ESP.restart", source)

    def test_mutation_admission_body_cleanup_and_protocol_lifecycle(self):
        source = read(HANDLER_CPP)
        self.assertIn("requireSameOrigin", function_body(source, r"McpConfigRouteHandler::admit\s*\("))
        self.assertIn("using BodyOwner = std::unique_ptr<BodyBuffer>", source)
        self.assertIn("onDisconnect", source)
        self.assertIn("requestModbusStopAsync", read(SERVICE_CPP))
        self.assertNotIn("manager_->stopModbus()", read(SERVICE_CPP))
        for handler in ("setupRoutes", "handleRollback", "handleSecret"):
            body = function_body(source, rf"McpConfigRouteHandler::{handler}\s*\(")
            self.assertIn("setProtocolManager", body)
        self.assertIn('"/api/mcp/config/readback"', source)
        self.assertIn("recoverOperation", source)
        self.assertIn("idempotencyKey", function_body(source, r"McpConfigRouteHandler::handleSecret\s*\("))

    def test_migration_transaction_and_staging_use_existing_facility(self):
        source = read(SERVICE_CPP)
        self.assertIn("ConfigMigration::Storage::slotPath", source)
        self.assertNotIn("periph_exec.mcp.staged.json", source)
        self.assertNotIn("deleteJSONConfigGenerations", source)
        migration = read(ROOT / "include/systems/ConfigMigrationStorage.h")
        self.assertIn("ConfigTransaction::mutex", migration)
        self.assertIn("validateProtocolConfigDocument", read(ROOT / "src/systems/ConfigStorage.cpp"))

    def test_peripheral_exec_import_reads_the_candidate_slot_it_wrote(self):
        source = read(SERVICE_CPP)
        adapter = source[source.index("class PeriphExecAdapter"):source.index("class UnavailableExtendedAdapter")]
        self.assertIn("storage.appendText(session.c_str(), 3", adapter)
        self.assertIn("ConfigMigration::Storage::slotPath(3, ConfigMigration::Slot::Candidate)", adapter)
        self.assertNotIn("ConfigMigration::Storage::slotPath(0, ConfigMigration::Slot::Candidate)", adapter)

    def test_null_service_setup_is_guarded_and_requests_fail_503(self):
        source = read(HANDLER_CPP)
        setup = function_body(source, r"McpConfigRouteHandler::setupRoutes\s*\(")
        self.assertIn("service_ && ctx_->protocolManager", setup)
        admit = function_body(source, r"McpConfigRouteHandler::admit\s*\(")
        self.assertIn("if (!service_)", admit)
        self.assertIn("503", admit)

    def test_successful_apply_and_rollback_use_http_200(self):
        source = read(HANDLER_CPP)
        for handler in ("handleApply", "handleRollback"):
            body = function_body(source, rf"McpConfigRouteHandler::{handler}\s*\(")
            self.assertIn("error.isEmpty() ? 200 : errorStatus(error)", body)

    def test_handler_is_registered_before_static_fallback(self):
        self.assertIn('#include "./network/handlers/McpConfigRouteHandler.h"', WEB)
        setup = function_body(WEB, r"WebConfigManager::setupAllRoutes\s*\(")
        self.assertIn("McpConfigRouteHandler", setup)
        self.assertLess(setup.index("McpConfigRouteHandler"), setup.index("staticHandler->setupRoutes"))

    def test_production_adapters_reuse_managers_and_atomic_storage(self):
        source = read(SERVICE_CPP)
        for token in (
            "prepareConfigurationImport", "commitConfigurationImport",
            "importConfiguration", "importConfigurationFile", "updateAndSave",
            "prepareFeatureWrite", "saveProtocolConfig", "ConfigMigration::validateGraph",
            "restoreMaskedSecrets",
        ):
            self.assertIn(token, source)
        self.assertNotIn("FILE_WRITE", source)
        self.assertNotIn("SystemRebooter", source)
        self.assertNotIn("ESP.restart", source)

    def test_feature_preflight_and_commit_recheck_the_same_transaction_budget(self):
        source = read(SERVICE_CPP)
        adapter = source[source.index("class FeatureAdapter final"):source.index("class PeripheralAdapter final")]
        for method in (r"bool preflightSection\(", r"ManagedAdapterApplyResult applySection\("):
            body = function_body(adapter, method)
            self.assertIn("prepareFeatureWrite(candidate,", body)
        self.assertNotIn("estimateFromJson", adapter)
        self.assertNotIn("estimateRamB", adapter)
        self.assertIn("manager.updateAndSave(", adapter)
        self.assertIn("ManagedAdapterApplyStatus::PendingRestart", adapter)

    def test_migration_review_does_not_overlap_candidate_graph(self):
        source = read(SERVICE_CPP)
        body = function_body(source, r"bool ManagedConfigApplyService::combinedPreflight\(")
        review = "reviewMigrationCandidates(request, candidates, protocolDocument, output, error, rebuildCandidates)"
        self.assertIn(review, body)
        self.assertLess(body.index(review), body.index("buildCandidateGraph"))
        migration = function_body(source, r"bool ManagedConfigApplyService::reviewMigrationCandidates\(")
        clear = migration.index('request.clear()')
        validate = migration.index("ConfigMigration::validateGraph", clear)
        self.assertIn("candidate.value.clear()", migration[:clear])
        self.assertLess(migration.index("candidates.swap(retainedCandidates)"), clear)
        self.assertIn("storage.discard", migration)

    def test_migration_review_rebuilds_by_file_id_and_retains_other_sections(self):
        source = read(SERVICE_CPP)
        migration = function_body(source, r"bool ManagedConfigApplyService::reviewMigrationCandidates\(")
        self.assertIn("slotPath(selected[i].fileId, ConfigMigration::Slot::Candidate)", migration)
        self.assertNotIn("slotPath(i, ConfigMigration::Slot::Candidate)", migration)
        self.assertIn("std::vector<Candidate> retainedCandidates", migration)
        self.assertIn("retainedCandidates.push_back(std::move(candidate))", migration)
        self.assertIn("candidates.swap(retainedCandidates)", migration)
        rebuild = migration.index("if (valid && rebuildCandidates)")
        self.assertIn("orderCandidates(candidates", migration[rebuild:])

    def test_device_adapter_redacts_nested_ai_key_and_preserves_it_on_apply(self):
        source = read(SERVICE_CPP)
        adapter = source.split("class DeviceAdapter", 1)[1].split("\n};", 1)[0]
        self.assertIn("readRedacted", adapter)
        self.assertIn("redactDeviceConfigSecrets", adapter)
        self.assertIn("applySection", adapter)
        self.assertIn('document["ai"].set(current["ai"])', adapter)

    def test_candidate_order_uses_bounded_insertion_sort(self):
        source = read(SERVICE_CPP)
        order = function_body(source, r"void ManagedConfigApplyService::orderCandidates\(")
        self.assertNotIn("std::stable_sort", order)
        self.assertIn("for(size_t i=1;i<candidates.size();++i)", order)

    def test_migration_review_temporarily_releases_worker_stack(self):
        source = read(SERVICE_CPP)
        self.assertIn("class MigrationWorkerBudget", source)
        self.assertIn("suspendWorkersForMemory()", source)
        self.assertIn("suspendOptionalForMemory()", source)
        self.assertIn("restoreOptionalAfterMemory()", source)
        self.assertIn("~MigrationWorkerBudget", source)
        self.assertIn("resumeWorkersAfterMemory()", source)
        self.assertIn("suspendMQTTForMigration()", source)
        self.assertIn("resumeMQTTAfterMigration()", source)
        budget_start = source.index("~MigrationWorkerBudget()")
        budget = source[budget_start:source.index("MigrationWorkerBudget(const", budget_start)]
        self.assertIn("resumeMQTTAfterMigration()", budget)
        self.assertNotIn("restartMQTTDeferred()", budget)
        migration = function_body(source, r"bool ManagedConfigApplyService::reviewMigrationCandidates\(")
        budget = migration.index("MigrationWorkerBudget workerBudget;")
        validate = migration.index("ConfigMigration::validateGraph")
        self.assertLess(budget, validate)

    def test_unselected_feature_baseline_uses_runtime_user_intent(self):
        source = read(ROOT / "src/systems/ConfigMigrationValidation.cpp")
        self.assertIn("selected(manifest,1)&&", source)
        self.assertIn("!readJson(effectivePath(manifest,1),graph.features", source)
        self.assertIn("manager.isUserEnabled(key)", source)

    def test_managed_feature_projection_precedes_staging_and_is_scoped_to_mcp(self):
        source = read(SERVICE_CPP)
        build = function_body(source, r"ManagedConfigApplyService::buildCandidate\(")
        self.assertLess(build.index("candidate.adapter->validate("), build.index("FeatureAdapter::normalizeCandidate("))
        review = function_body(source, r"ManagedConfigApplyService::reviewMigrationCandidates\(")
        self.assertLess(review.index("review.preserveManagedFeatureIntent = true"),
                        review.index("ConfigMigration::validateGraph"))
        self.assertIn("bool preserveManagedFeatureIntent = false", read(ROOT / "include/systems/ConfigMigrationValidation.h"))
        self.assertNotIn("preserveManagedFeatureIntent", read(ROOT / "src/network/handlers/ConfigMigrationRoutes.cpp"))
        preflight = function_body(source, r"ManagedConfigApplyService::combinedPreflight\(")
        self.assertLess(preflight.index("panel.adapter->preflight("), preflight.index("reviewMigrationCandidates("))
        self.assertIn('output["pendingRestart"] = true', preflight)

    def test_feature_review_releases_feature_document_before_peripheral_workspace(self):
        source = read(ROOT / "src/systems/ConfigMigrationValidation.cpp")
        self.assertIn("featureStates", source)
        self.assertIn("graph.features.clear()", source)
        self.assertIn("bool featureStates[RuntimeFeatureManager::kMaxFeatures]", source)
        self.assertNotIn("std::map<String, bool>", source)
        self.assertIn("return item->compiled&&featureStates[i]", source)

    def test_peripheral_review_streams_entries_without_full_candidate_document(self):
        header = read(ROOT / "include/systems/ConfigMigrationValidation.h")
        service = read(SERVICE_CPP)
        source = read(ROOT / "src/systems/ConfigMigrationValidation.cpp")
        manager = read(ROOT / "include/core/PeripheralManager.h")
        self.assertNotIn("peripheralCandidate", header)
        self.assertNotIn("review.peripheralCandidate", service)
        self.assertIn("prepareConfigurationImportFile", manager)
        self.assertIn("prepareConfigurationImportFile(effectivePath(manifest,2).c_str()", source)
        self.assertLess(source.index("graph.remote.clear()"), source.index("prepareConfigurationImportFile(effectivePath(manifest,2).c_str()"))
        self.assertNotIn("if(selected(manifest,2)&&!readJson", source)
        managerSource = read(ROOT / "src/core/PeripheralManagerPersistence.cpp")
        fileBody = function_body(managerSource, r"PeripheralManager::prepareConfigurationImportFile\(")
        self.assertNotIn("candidates.reserve(FastBee::ResourceProfile::MAX_PERIPHERALS)", managerSource)
        self.assertNotIn("candidates.reserve(4 + externalCount)", fileBody)
        self.assertIn("char rawLocal[512]", managerSource)
        self.assertIn("deserializeJson(entry,raw,entryBytes)", managerSource)
        self.assertIn("std::unique_ptr<FastBee::PreflightResult>& result", manager)
        self.assertLess(fileBody.index("while (true)"), fileBody.index("result.reset(new (std::nothrow) PreflightResult())"))

    def test_unselected_peripheral_baseline_reuses_runtime_graph(self):
        source = read(ROOT / "src/systems/ConfigMigrationValidation.cpp")
        self.assertNotIn("if(selected(manifest,2)&&!readJson", source)
        self.assertIn("if(selected(manifest,2)){\n            std::unique_ptr<PreflightResult> result", source)
        self.assertIn("graph.peripherals=PeripheralManager::getInstance().getAllPeripherals();", source)
        self.assertIn("if(review.requireAcknowledgements&&result&&", source)

    def test_sensor_action_review_uses_bounded_streaming_projection(self):
        source = read(ROOT / "src/systems/ConfigMigrationValidation.cpp")
        self.assertIn("MigrationSensorActionFields value", source)
        self.assertIn("parseMigrationSensorAction(action.actionValue.c_str(),action.actionValue.length(),value)", source)
        self.assertIn("MIGRATION_SENSOR_ACTION_INVALID", source)
        self.assertNotIn("MigrationJsonDocument filter", source)
        self.assertNotIn("DeserializationOption::Filter(filter)", source)
        parser = read(ROOT / "include/systems/ConfigMigrationSensorAction.h")
        self.assertNotIn("ArduinoJson", parser)
        self.assertNotIn("malloc", parser)
        self.assertIn("length > MigrationSensorActionMaxBytes", parser)

    def test_peripheral_preflight_result_is_released_before_remaining_reviews(self):
        source = read(ROOT / "src/systems/ConfigMigrationValidation.cpp")
        result = source.index("std::unique_ptr<PreflightResult> result")
        release = source.index("result.reset();", result)
        acknowledgement = source.index("review.requireAcknowledgements", result)
        panel = source.index("effectivePath(manifest,5)", result)
        self.assertLess(acknowledgement, release)
        self.assertLess(release, panel)

    def test_protocol_document_is_released_before_peripheral_workspace(self):
        source = read(ROOT / "src/systems/ConfigMigrationValidation.cpp")
        protocol = source.index("readModbusReviewGraph")
        release = source.index("document.clear();", protocol)
        workspace = source.index("std::unique_ptr<PreflightResult> result")
        uart = source.index("const auto* uart=graph.target", workspace)
        self.assertLess(protocol, release)
        self.assertLess(release, workspace)
        self.assertLess(workspace, uart)

    def test_protocol_baseline_uses_bounded_review_document_without_candidate_reuse(self):
        header = read(ROOT / "include/systems/ConfigMigrationValidation.h")
        service = read(SERVICE_CPP)
        self.assertIn("ConfigMigration::MigrationJsonDocument protocolDocument", service)
        self.assertNotIn("protocolCandidate", header)
        self.assertNotIn("review.protocolCandidate", service)
        validation = read(ROOT / "src/systems/ConfigMigrationValidation.cpp")
        self.assertIn("readModbusReviewGraph", validation)
        self.assertIn("document.clear();", validation)

    def test_protocol_projection_is_loaded_only_when_required(self):
        source = read(SERVICE_CPP)
        self.assertNotIn("review.protocolCandidate", source)
        validation = read(ROOT / "src/systems/ConfigMigrationValidation.cpp")
        self.assertIn("selected(manifest,9)||RuntimeFeatureManager::instance().isUserEnabled(\"modbus\")", validation)

    def test_disabled_modbus_baseline_does_not_require_protocol_document(self):
        source = read(ROOT / "src/systems/ConfigMigrationValidation.cpp")
        self.assertIn("selected(manifest,9)||RuntimeFeatureManager::instance().isUserEnabled(\"modbus\")", source)
        self.assertIn("modbusEnabled=rtu[\"enabled\"]|false", source)

    def test_issue_owner_is_copied_once_into_report(self):
        source = read(ROOT / "src/systems/ConfigMigrationValidation.cpp")
        self.assertIn("row[\"ownerId\"].set(owner);", source)
        self.assertNotIn("String copied;if(!copyCheckedText(copied,owner", source)

    def test_existing_rule_scripts_reuse_runtime_validated_map(self):
        source = read(ROOT / "src/systems/ConfigMigrationValidation.cpp")
        self.assertIn("RuleScriptManager::getInstance().getRulesRef()", source)
        self.assertIn("if(selected(manifest,4))", source)
        self.assertIn("#include \"core/RuleScriptManager.h\"", source)

    def test_trimmed_rule_scripts_keep_snapshot_but_reject_writes_and_imports(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertTrue(compiler, "C++ preprocessor required")
        # Isolate the real guards from platform headers. Check both branches
        # so moving a reference outside the feature guard is detected.
        source = "\n".join(read(ROOT / path) for path in (
            "include/core/RuleScript.h", "src/core/ManagedConfigApplyService.cpp",
            "src/systems/ConfigMigrationValidation.cpp"))
        source = re.sub(r"^\s*#include[^\n]*", "", source, flags=re.MULTILINE)
        for enabled in (0, 1):
            with self.subTest(enabled=enabled):
                result = subprocess.run(
                    [compiler, "-E", "-P", "-x", "c++", "-DFASTBEE_ENABLE_MCP_CONFIG=1",
                     "-DFASTBEE_ENABLE_CONFIG_TRANSFER=1", f"-DFASTBEE_ENABLE_RULE_SCRIPT={enabled}", "-"],
                    input=source, text=True, encoding="utf-8", capture_output=True, timeout=20, check=True)
                body = result.stdout
                adapter = body.split("class RuleScriptAdapter final", 1)[1].split("class PeriphExecAdapter", 1)[0]
                self.assertIn('"/config/rule_scripts.json"', adapter)
                self.assertIn("StorageSectionAdapter::readRaw", adapter)
                self.assertIn(f"!{enabled}", adapter)
                if enabled:
                    self.assertIn("RuleScriptManager::getInstance().importConfiguration", adapter)
                    self.assertIn("RuleScriptManager::getInstance().getRulesRef()", body)
                else:
                    self.assertNotIn("RuleScriptManager", body)
                    self.assertNotIn("RuleScriptMap", body)
                    self.assertIn("ManagedAdapterApplyStatus::Rejected", adapter)
                    self.assertIn("MIGRATION_RULE_SCRIPT_UNAVAILABLE", body)

    def test_device_matrix_contains_safe_capabilities_and_snapshot_checks(self):
        matrix = json.loads(read(ROOT / "scripts/device-api-test-matrix.json"))
        checks = {entry["name"]: entry for entry in matrix["checks"]}
        for name, method, path in (
            ("mcp-capabilities", "GET", "/api/mcp/capabilities"),
            ("mcp-config-snapshot", "GET", "/api/mcp/config/snapshot?sections=peripherals"),
            ("mcp-maintenance-execute", "POST", "/api/mcp/maintenance/execute"),
            ("mcp-maintenance-operation", "GET", "/api/mcp/maintenance/operations/mcp-missing-operation"),
            ("mcp-maintenance-ota", "POST", "/api/mcp/maintenance/ota?operationId=mcp-missing-operation&index=0&final=true"),
        ):
            self.assertEqual(method, checks[name]["method"])
            self.assertEqual(path, checks[name]["path"])
        for name in ("mcp-maintenance-execute", "mcp-maintenance-operation", "mcp-maintenance-ota"):
            self.assertTrue(checks[name]["skipSoak"])

    def test_device_section_adapter_is_writable_and_reuses_production_validation(self):
        source = read(SERVICE_CPP)
        # 可写 device 适配器复用生产 DeviceConfigValidation 候选校验
        body = function_body(source, r"class DeviceAdapter")
        self.assertIn('"device"', body)
        self.assertIn("FileSystem::DEVICE_CONFIG_FILE", body)
        self.assertIn("false", body)  # readOnly=false（网络/AI Key 保持只读）
        self.assertIn("validateDeviceSectionCandidate", body)
        # 生产校验头实现身份保留与允许列表
        validation = read(ROOT / "include/network/DeviceConfigValidation.h")
        self.assertIn("validateDeviceSectionCandidate", validation)
        self.assertIn("MIGRATION_IDENTITY_MUST_BE_PRESERVED", validation)
        self.assertIn("validateDeviceConfigPatch", validation)
        for field in ("deviceName", "location", "description", "enableNTP", "ntpServer1",
                      "ntpServer2", "timezone", "syncInterval", "logLevel", "cacheDuration"):
            self.assertIn(f'"{field}"', validation)
        # 注册并计入默认适配器数
        self.assertIn("registerAdapter(&defaults_->device)", source)
        self.assertIn("adapters_.size() == 13", source)
        # 网络与 AI 非秘密配置可写，秘密仍只走设备本地通道
        self.assertIn('StorageSectionAdapter("network", FileSystem::NETWORK_CONFIG_FILE, false', source)
        self.assertIn('StorageSectionAdapter(section, "", false', source)

    def test_mcp_compile_capability_is_independent_from_ai(self):
        flags = read(ROOT / "include/core/FeatureFlags.h")
        self.assertIn("FASTBEE_ENABLE_MCP_CONFIG", flags)
        web = read(ROOT / "src/network/WebConfigManager.cpp")
        self.assertIn("#if FASTBEE_ENABLE_MCP_CONFIG", web)
        profile = read(ROOT / "scripts/web-profile.js")
        self.assertIn("mcpConfigBridge: 'FASTBEE_ENABLE_MCP_CONFIG'", profile)
        matrix = json.loads(read(ROOT / "scripts/device-api-test-matrix.json"))
        checks = {entry["name"]: entry for entry in matrix["checks"]}
        self.assertEqual("/api/mcp/config/snapshot?sections=peripherals", checks["mcp-config-snapshot"]["path"])
        for name, method, path in (
            ("mcp-config-preflight", "POST", "/api/mcp/config/preflight"),
            ("mcp-config-readback", "POST", "/api/mcp/config/readback"),
        ):
            self.assertEqual(method, checks[name]["method"])
            self.assertEqual(path, checks[name]["path"])
            self.assertTrue(checks[name]["skipSoak"])

    def test_capabilities_publish_real_request_and_result_limits(self):
        source = read(SERVICE_CPP)
        capabilities = function_body(source, r"ManagedConfigApplyService::capabilities\s*\(")
        self.assertIn("maxApplyBodyBytes", capabilities)
        self.assertIn("maxSnapshotResultBytes", capabilities)
        self.assertIn("maxOperations", capabilities)
        self.assertIn("kMaxRequestBodyBytes", read(SERVICE_H))

    def test_capabilities_use_bounded_streaming_and_admission(self):
        source = read(HANDLER_CPP)
        self.assertIn('#include "network/JsonDocumentResponse.h"', source)
        capabilities = function_body(source, r"McpConfigRouteHandler::handleCapabilities\s*\(")
        self.assertIn('getParamBool(request, "metadata", false)', capabilities)
        self.assertIn("admit(request, !metadataOnly, false)", capabilities)
        self.assertIn("MemoryGuardLevel::CRITICAL", capabilities)
        self.assertIn("checkLowMemory(request, 4096)", capabilities)
        self.assertIn("service_->capabilities(output, error, metadataOnly)", capabilities)
        send = function_body(source, r"McpConfigRouteHandler::sendDocument\s*\(")
        self.assertIn("FastBee::JsonDocumentResponse(std::move(document))", send)
        self.assertIn("response->setCode(status)", send)
        self.assertNotIn("beginResponseStream", send)

    def test_only_capabilities_skips_developer_mode_writes_and_snapshot_stay_gated(self):
        header = read(HANDLER_H)
        source = read(HANDLER_CPP)
        # admit 第三个参数只允许用于 capabilities：非秘密元数据/revision
        self.assertIn("bool developerRequired = true", header)
        admit = function_body(source, r"McpConfigRouteHandler::admit\s*\(")
        self.assertLess(admit.index("requireSameOrigin"), admit.index("requireAuth"))
        self.assertLess(admit.index("requireAuth"), admit.index("developerRequired"))
        self.assertIn("developerRequired && !ctx_->requireDeveloperMode(request)", admit)
        # 同源、认证和 service 守卫不变；完整视图沿用 heavy 守卫，metadata 使用轻量准入。
        self.assertIn("if (!service_)", admit)
        self.assertIn("rejectHeavyRequestOnPressure", admit)
        capabilities = function_body(source, r"McpConfigRouteHandler::handleCapabilities\s*\(")
        self.assertIn("admit(request, !metadataOnly, false)", capabilities)
        # 快照、全部写入与维护路由保持开发者模式：不得出现第三个参数为 false 的其他调用
        gated = (
            "handleSnapshot", "handlePreflight", "handleApply", "handleRollback",
            "handleRecovery", "handleOperation", "handleSecret", "handleMqttTest",
            "handleMqttTestStatus", "handleMaintenanceExecute", "handleMaintenanceOperation",
            "handleMaintenanceOta",
        )
        for handler in gated:
            body = function_body(source, rf"McpConfigRouteHandler::{handler}\s*\(")
            self.assertIn("admit(request", body)
            self.assertNotRegex(body, r"admit\(request(?:, true|, !metadataOnly)?, false\)",
                                handler + " must keep developer-mode admission")
        calls = re.findall(r"admit\(request(?:, true|, !metadataOnly)?, false\)", source)
        self.assertEqual(len(calls), 1, "only handleCapabilities may skip developer mode")

    def test_internal_uncompiled_feature_intent_does_not_block_unrelated_config(self):
        service = read(SERVICE_CPP)
        features = service[service.index("class FeatureAdapter final"):service.index("class PeripheralAdapter final")]
        validate = function_body(features, r"bool validateSection\(")
        # A full snapshot can echo a dormant selection. Changing that selection
        # must fail, even for an internal feature that has no display name.
        changed = 'constboolchanged=row.value()["enabled"].as<bool>()!=manager.isUserEnabled(metadata->key);'
        unavailable = (
            'if(changed&&(!metadata->compiled||(!metadata->displayName&&metadata->dependsOn&&'
            '!candidate["features"][metadata->dependsOn]["enabled"].is<bool>()))){'
            'error="MIGRATION_FEATURE_UNAVAILABLE";returnfalse;}'
        )
        # Local-only radio trials can reject changes before the common guard.
        # Check each supported build independently, including both trials off.
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertTrue(compiler, "C++ preprocessor required")
        trials = {"WIFI_CSI": "wifiCsi", "ESP_NOW": "espNow"}
        for active in (None, *trials):
            with self.subTest(active=active):
                flags = [f"-DFASTBEE_ENABLE_{name}={int(name == active)}" for name in trials]
                result = subprocess.run(
                    [compiler, "-E", "-P", "-x", "c++", *flags, "-"],
                    input=validate, text=True, encoding="utf-8", capture_output=True, timeout=20, check=True)
                compact = re.sub(r"\s+", "", result.stdout)
                start = compact.index(changed) + len(changed)
                end = compact.index(unavailable, start)
                intervening = compact[start:end]
                self.assertNotRegex(intervening, r"continue;|break;|returntrue;")
                for name, key in trials.items():
                    error = f'{name}_LOCAL_CONFIG_REQUIRED'
                    if name == active:
                        self.assertIn(
                            f'if(changed&&!std::strcmp(metadata->key,"{key}")){{error="{error}";returnfalse;}}',
                            intervening,
                        )
                    else:
                        self.assertNotIn(error, compact)
        migration = read(ROOT / "src/systems/ConfigMigrationValidation.cpp")
        self.assertIn(
            'if(preserveManagedFeatureIntent&&!feature->compiled){'
            'if(enabled!=manager.isUserEnabled(feature->key))returnfail(error,"MIGRATION_FEATURE_UNAVAILABLE");'
            'continue;}',
            re.sub(r"\s+", "", migration),
        )
        self.assertIn("feature->displayName && !feature->compiled", migration)

    def test_legacy_screen_panel_without_touch_migration_remains_readable(self):
        migration = read(ROOT / "src/systems/ConfigMigrationValidation.cpp")
        self.assertRegex(migration, r'!document\["touchUiMigration"\]\.isNull\(\)\s*&&\s*document\["touchUiMigration"\]\s*!=\s*2')

    def test_digital_input_is_a_valid_event_source_without_sampling_action(self):
        migration = read(ROOT / "src/systems/ConfigMigrationValidation.cpp")
        trigger_source = function_body(migration, r"bool triggerSource\(const String& ref\)const")
        self.assertIn("isGpioDigitalInputType", trigger_source)
        self.assertIn("enabled", trigger_source)

    def test_legacy_null_rule_script_list_is_an_empty_collection(self):
        migration = read(ROOT / "src/systems/ConfigMigrationValidation.cpp")
        self.assertIn('document.size()==1&&document["rules"].isNull()', migration)

    def test_local_camera_and_mqtt_guards_cover_production_apply_and_rollback(self):
        # Native fixtures exercise candidate construction and temporary tests.
        # Firmware adapters must repeat the check when called directly by rollback.
        service = read(SERVICE_CPP)
        features = service[service.index("class FeatureAdapter final"):service.index("class PeripheralAdapter final")]
        validate = function_body(features, r"bool validateSection\(")
        apply = function_body(features, r"ManagedAdapterApplyResult applySection\(")
        self.assertIn('managedCameraAllowed(candidate["features"]["camera"],', validate)
        self.assertIn('manager.isUserEnabled("camera") || manager.matchesDormantCameraChoice(true)', validate)
        self.assertLess(apply.index("!validateSection(candidate, error)"), apply.index("manager.updateAndSave("))
        protocol = service[service.index("class ProtocolAdapter final"):]
        apply = function_body(protocol, r"ManagedAdapterApplyResult applySection\(")
        check = apply.index('managedMqttUpdateAllowed(current["mqtt"], document["mqtt"])')
        self.assertLess(apply.index("restoreMaskedSecrets("), check)
        self.assertLess(check, apply.index("saveProtocolConfig("))
        secret = function_body(protocol, r"bool writeSecret\(")
        for writer in (apply, secret):
            self.assertIn('!managedMqttProtected(document["mqtt"])) manager_->requestMqttRestartAsync()', writer)
        probe = function_body(service, r"ManagedConfigApplyService::mqttTest\(")
        self.assertLess(probe.index('managedMqttProtected(currentConfig["mqtt"])'), probe.index("staged.set(mqtt)"))

    def test_mqtt_test_route_is_bounded_and_uses_production_lifecycle(self):
        handler = read(HANDLER_CPP)
        self.assertIn('"/api/mcp/mqtt/test"', handler)
        self.assertIn("handleMqttTest", handler)
        self.assertIn("handleMqttTestStatus", handler)
        self.assertIn("setMqttTestHooks", handler)
        body = function_body(handler, r"McpConfigRouteHandler::handleMqttTest\s*\(")
        self.assertIn("admit(request, true)", body)
        service = read(SERVICE_CPP)
        mqtt_test = function_body(service, r"ManagedConfigApplyService::mqttTest\s*\(")
        # 屏障门控 + revision 绑定 + 秘密只来自设备本地配置 + 单协议分节限制
        self.assertIn("checkUnknownGate", mqtt_test)
        self.assertIn("checkManualRecoveryGate", mqtt_test)
        self.assertIn("CONFIG_REVISION_CONFLICT", mqtt_test)
        self.assertIn("maskedSecret", mqtt_test)
        self.assertIn("readPlain", mqtt_test)
        self.assertIn("MQTT test accepts only protocol operations", mqtt_test)
        # 生产测试生命周期：暂存/恢复机制 + 受控重建，无自动重连循环
        routes = read(ROOT / "src/network/handlers/MqttRouteHandler.cpp")
        starter = function_body(routes, r"MqttRouteHandler::startMcpConnectionTest\s*\(")
        self.assertIn("validateMqttCandidate", starter)
        self.assertIn("backupMqttConfig", routes)
        self.assertIn("restartMQTTDeferred", starter)
        self.assertIn("compareExchangeMqttConfig", routes)
        self.assertNotIn("while", starter)
        status = function_body(routes, r"MqttRouteHandler::mcpConnectionTestStatus\s*\(")
        self.assertIn("MQTT_TEST_NOT_FOUND", status)
        # 恢复结局按 testId 记录
        self.assertIn("s_mcpTestOutcome = {s_mqttTestId", routes)

    def test_extended_sections_use_production_managers_and_adapter_capabilities(self):
        source = read(SERVICE_CPP)
        for section, manager in (
            ("screenPanel", "ScreenPanelManager"),
            ("weather", "RemoteResourceManager"),
            ("irKeys", "IRRemoteDriver"),
            ("rfKeys", "RFLearnDriver"),
            ("sdRecorder", "projectSdRecorderConfig"),
        ):
            self.assertIn(f'"{section}"', source)
            self.assertIn(manager, source)
        for method in ("copyConfig", "saveConfig", "getConfig", "replaceKeys",
                       "applySdRecorderConfig"):
            self.assertIn(method, source)
        for section in ("screenPanel", "weather", "irKeys", "rfKeys", "sdRecorder"):
            self.assertIn(f'registerAdapter(&defaults_->{section})', source)
        self.assertIn("adapters_.size() == 13", source)
        self.assertIn('row["preflightAdapter"]', source)
        self.assertIn('row["readbackAdapter"]', source)

    def test_maintenance_output_uses_authenticated_control_arbitration(self):
        handler = read(HANDLER_CPP)
        output = handler[handler.index("hooks.output ="):]
        output = output[:output.index("#if FASTBEE_ENABLE_OTA")]
        for token in (
            "ctx_->authenticateRequest", "beginOrdinaryControl", "DefaultManualHoldMs",
            "executeActionItem", "&control, &result", "finishOrdinaryControl",
        ):
            self.assertIn(token, output)
        self.assertIn("error = result.reason", output)
        self.assertIn("CONTROL_TARGET_UNKNOWN", output)
        self.assertIn("result.evaluated", output)

    def test_maintenance_http_status_uses_operation_state(self):
        handler = read(HANDLER_CPP)
        self.assertIn('output["state"].as<String>() == "SUCCEEDED"', handler)
        self.assertIn('output["state"].as<String>() == "UPLOAD_REQUIRED"', handler)
        self.assertIn("errorStatus(error)", handler)

    def test_network_and_ai_are_writable_with_device_local_secret_channels(self):
        source = read(SERVICE_CPP)
        self.assertIn('StorageSectionAdapter("network", FileSystem::NETWORK_CONFIG_FILE, false', source)
        self.assertIn('StorageSectionAdapter(section, "", false', source)
        for ref in ("network.staPassword", "network.apPassword", "network.networks.",
                    "ai.apiKey", "weather.sources."):
            self.assertIn(ref, source)
        for method in ("updateConfig", "saveProvider", "restoreMaskedSecrets", "writeSecret"):
            self.assertIn(method, source)
        self.assertIn("parseManagedNetworkConfig", source)

    def test_snapshot_releases_each_section_after_copy(self):
        source = read(SERVICE_CPP)
        snapshot = function_body(source, r"ManagedConfigApplyService::snapshot\s*\(")
        self.assertIn("for (auto& entry : values)", snapshot)
        self.assertRegex(
            snapshot,
            r'row\["value"\]\.set\(entry\.value\);[\s\S]{0,500}?entry\.value\.clear\(\);',
        )
        self.assertIn("entry.hash.clear();", snapshot)
        self.assertIn("values.clear();", snapshot)


if __name__ == "__main__":
    unittest.main()
