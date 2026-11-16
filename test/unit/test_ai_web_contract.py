from __future__ import annotations

import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
ROUTE = ROOT / "src/network/handlers/AiRouteHandler.cpp"
HEADER = ROOT / "include/network/handlers/AiRouteHandler.h"


class AiWebContractTests(unittest.TestCase):
    def test_routes_and_security_exist(self):
        self.assertTrue(ROUTE.exists(), "AI route implementation is missing")
        self.assertTrue(HEADER.exists(), "AI route header is missing")
        source = (ROUTE.read_text(encoding="utf-8") + HEADER.read_text(encoding="utf-8")
              + (ROOT / "src/core/AiConfig.cpp").read_text(encoding="utf-8"))
        for path in (
            "/api/ai/config", "/api/ai/mcp-config", "/api/ai/jobs",
            "/api/ai/jobs/", "/api/ai/proposals/", "/api/ai/session",
        ):
            self.assertIn(path, source)
        self.assertIn("requireAuth", source)
        self.assertIn("requireDeveloperMode", source)
        self.assertIn("requireSameOrigin", source)
        self.assertIn("confirmationText", source)
        self.assertIn("apiKeyConfigured", source)
        self.assertNotIn("setInsecure", source)

    def test_route_is_bounded_and_never_enables_feature(self):
        source = (ROUTE.read_text(encoding="utf-8") + HEADER.read_text(encoding="utf-8")
              + (ROOT / "src/core/AiConfig.cpp").read_text(encoding="utf-8"))
        self.assertRegex(source, r"kMaxBodyBytes\s*=\s*(?:16384|32768)")
        self.assertIn("12288", source)
        self.assertIn("2000", source)
        self.assertNotIn("setUserEnabled", source)
        self.assertNotIn("TaskManager::pause", source)
        public_writer = source.split("void AiConfigStore::writePublicJson", 1)[1].split("bool AiConfigStore::readStoredJson", 1)[0]
        self.assertNotRegex(public_writer, r"output\[.apiKey.\]\s*=")

    def test_only_f16r8_compiles_ai(self):
        ini = (ROOT / "platformio.ini").read_text(encoding="utf-8")
        f16 = ini.split("[env:esp32s3-F16R8]", 1)[1].split("[env:", 1)[0]
        self.assertIn("-DFASTBEE_ENABLE_AI=1", f16)
        for name in ("esp32-F4R0", "esp32-F8R0", "esp32-F8R8", "esp32c3-F4R0",
                     "esp32c6-F4R0", "esp32c6-F8R0", "esp32s3-F8R0", "esp32s3-F8R8"):
            section = ini.split(f"[env:{name}]", 1)[1].split("[env:", 1)[0]
            self.assertNotIn("-DFASTBEE_ENABLE_AI=1", section, name)

    def test_mcp_config_is_available_without_local_ai(self):
        route = ROUTE.read_text(encoding="utf-8")
        config = (ROOT / "src/core/AiConfig.cpp").read_text(encoding="utf-8")
        manager = (ROOT / "src/network/WebConfigManager.cpp").read_text(encoding="utf-8")
        combined_gate = "#if FASTBEE_ENABLE_AI || FASTBEE_ENABLE_MCP_CONFIG || defined(UNIT_TEST)"
        self.assertIn(combined_gate, route)
        self.assertIn(combined_gate, config)
        self.assertIn("#if FASTBEE_ENABLE_AI || FASTBEE_ENABLE_MCP_CONFIG", manager)
        self.assertIn('output["localCompiled"] = FASTBEE_ENABLE_AI != 0;', route)
        self.assertIn('output["mcpConfigBridge"] = FASTBEE_ENABLE_MCP_CONFIG != 0;', route)
        routes = route.split("void AiRouteHandler::setupRoutes", 1)[1]
        local_routes = routes.split("#if FASTBEE_ENABLE_AI", 1)[1]
        self.assertIn('"/api/ai/jobs"', local_routes)
        self.assertNotIn('"/api/ai/jobs"', routes.split("#if FASTBEE_ENABLE_AI", 1)[0])
        self.assertIn('"/api/ai/mcp-config"', routes.split("#if FASTBEE_ENABLE_AI", 1)[0])

    def test_mcp_only_environments_can_enable_ai_assistant(self):
        manager = (ROOT / "src/core/RuntimeFeatureManager.cpp").read_text(encoding="utf-8")
        registration = manager.split('registerFeature({"aiAssistant"', 1)[1].split("});", 1)[0]
        self.assertIn("FASTBEE_ENABLE_AI != 0 || FASTBEE_ENABLE_MCP_CONFIG != 0", registration)
        self.assertIn("FASTBEE_ENABLE_AI != 0 ? 16384 : 0", registration)

    def test_mcp_only_page_disables_unavailable_local_chat(self):
        runtime = (ROOT / "web-src/modules/runtime/ai.js").read_text(encoding="utf-8")
        state = runtime.split("function applyActiveState()", 1)[1].split("function confirmMcpRequest", 1)[0]
        self.assertIn("latestConfig.localCompiled", state)
        self.assertIn("本地 AI 未编译", state)
        self.assertIn("ai-save-provider", state)
        self.assertNotIn("var active = latestConfig.active === true;\n        ['ai-message', 'ai-send']", state)

    def test_local_ai_admission_uses_internal_dram(self):
        source = (ROOT / "src/core/AiConversationManager.cpp").read_text(encoding="utf-8")
        probe = source.split("resourceProbe_ = []()", 2)[2].split("};", 1)[0]
        self.assertIn("MemoryBudget::dram8Free()", probe)
        self.assertIn("MemoryBudget::dram8Largest()", probe)
        self.assertNotIn("ESP.getFreeHeap()", probe)
        self.assertNotIn("ESP.getMaxAllocHeap()", probe)

    def test_default_feature_intent_is_on(self):
        for relative in ("data/config/features.json", "test/fixtures/factory-config/features.json"):
            text = (ROOT / relative).read_text(encoding="utf-8")
            self.assertRegex(text, r'"aiAssistant"\s*:\s*\{\s*"enabled"\s*:\s*true\s*\}')

    def test_worker_and_session_resources_are_bounded(self):
        source = (ROOT / "src/core/AiConversationManager.cpp").read_text(encoding="utf-8")
        proposals = (ROOT / "include/core/AiProposalService.h").read_text(encoding="utf-8")
        self.assertIn("xTaskCreate", source)
        self.assertIn("8192", source)
        self.assertIn("histories_.size() >= 8", source)
        self.assertIn("mutex", proposals)

    def test_ai_sources_are_compile_gated(self):
        for relative in (
            "src/core/AiConversationManager.cpp", "src/core/AiProposalService.cpp",
            "src/core/AiMcpToolBridge.cpp", "src/core/PeripheralChangeExecutor.cpp",
            "src/protocols/AiProviderClient.cpp",
        ):
            source = (ROOT / relative).read_text(encoding="utf-8")
            self.assertIn("#if FASTBEE_ENABLE_AI || defined(UNIT_TEST)", source, relative)
            self.assertTrue(source.rstrip().endswith("#endif"), relative)
        for relative in ("src/core/AiConfig.cpp", "src/network/handlers/AiRouteHandler.cpp"):
            source = (ROOT / relative).read_text(encoding="utf-8")
            self.assertIn("#if FASTBEE_ENABLE_AI || FASTBEE_ENABLE_MCP_CONFIG || defined(UNIT_TEST)", source, relative)
            self.assertTrue(source.rstrip().endswith("#endif"), relative)

    def test_job_route_accepts_the_browser_channel_and_catalog_payload(self):
        source = ROUTE.read_text(encoding="utf-8")
        submit = source.split("void AiRouteHandler::handleJobSubmit", 1)[1].split(
            "void AiRouteHandler::handleJobGet", 1)[0]
        self.assertIn('key != "channel"', submit)
        self.assertIn('input["channel"].is<JsonString>()', submit)
        self.assertIn('expectedChannel', submit)
        self.assertIn('input["mcpToolCatalog"].is<JsonArray>()', submit)
        self.assertIn('serializeJson(input["mcpToolCatalog"], mcpToolCatalog)', submit)

    def test_cancel_releases_the_accumulated_request_body(self):
        source = ROUTE.read_text(encoding="utf-8")
        cancel = source.split("void AiRouteHandler::handleJobCancel", 1)[1].split(
            "void AiRouteHandler::handleToolResult", 1)[0]
        self.assertRegex(cancel, r"\}\s*releaseBody\(request\);\s*if \(!admit\(request\)\)")

    def test_job_route_keeps_legacy_string_catalog_compatibility(self):
        source = ROUTE.read_text(encoding="utf-8")
        submit = source.split("void AiRouteHandler::handleJobSubmit", 1)[1].split(
            "void AiRouteHandler::handleJobGet", 1)[0]
        self.assertIn('input["mcpToolCatalog"].is<JsonString>()', submit)
        self.assertIn('mcpToolCatalog = input["mcpToolCatalog"].as<const char*>()', submit)

    def test_bearer_and_cookie_sessions_have_distinct_owner_binding(self):
        source = (ROOT / "src/network/handlers/AiRouteHandler.cpp").read_text(encoding="utf-8")
        self.assertIn('hasHeader("Authorization")', source)
        self.assertIn('request->header("Authorization")', source)

    def test_repeated_denied_requests_release_accumulated_body(self):
        source = (ROOT / "src/network/handlers/AiRouteHandler.cpp").read_text(encoding="utf-8")
        admit = source.split("bool AiRouteHandler::admit", 1)[1].split("void AiRouteHandler::accumulateBody", 1)[0]
        for _ in range(100):
            self.assertIn("releaseBody(request);", admit)
        self.assertIn("return allowed;", admit)

    def test_native_socket_link_flag_is_windows_only(self):
        ini = (ROOT / "platformio.ini").read_text(encoding="utf-8")
        native = ini.split("[env:native]", 1)[1]
        self.assertNotIn("-lws2_32", native)
        self.assertIn("native-host-link-flags.py", native)
        script = (ROOT / "scripts/native-host-link-flags.py").read_text(encoding="utf-8")
        self.assertIn('platform.system() == "Windows"', script)
        self.assertIn('LIBS', script)


if __name__ == "__main__":
    unittest.main()
