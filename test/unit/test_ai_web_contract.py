from __future__ import annotations

import json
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

    def test_verified_template_tools_and_visible_entry_are_bounded(self):
        tools = (ROOT / "web-src/modules/ai/ai-mcp-tools.js").read_text(encoding="utf-8")
        runtime = (ROOT / "web-src/modules/runtime/ai.js").read_text(encoding="utf-8")
        page = (ROOT / "web-src/pages/ai.html").read_text(encoding="utf-8")
        for name in ("list_configuration_templates", "get_configuration_template", "copy_configuration_template"):
            self.assertIn(name, tools)
        self.assertIn("name === 'copy_configuration_template'", tools)
        self.assertIn("tool.name === 'copy_configuration_template'", tools)
        combined = runtime + page
        self.assertIn("ai-template-library", combined)
        self.assertIn("ai-template-help", combined)
        self.assertIn("ai-template-status", combined)
        self.assertIn("openTemplateLibrary", runtime)
        self.assertIn("生成配置草案", combined)
        self.assertNotIn("直接应用", page)

    def test_default_ai_config_is_non_secret_and_declares_online_entry(self):
        ai_path = ROOT / "data/config/ai.json"
        self.assertTrue(ai_path.exists(), "default data/config/ai.json is missing")
        ai = json.loads(ai_path.read_text(encoding="utf-8"))
        self.assertNotIn("apiKey", ai)
        self.assertEqual(ai["baseUrl"], "https://api.deepseek.com")
        self.assertEqual(ai["model"], "deepseek-chat")
        self.assertEqual(ai["mcpBaseUrl"], "https://ca.fastbee.cn")
        self.assertEqual(ai["useCloudAssistant"], False)
        self.assertEqual(ai["onlineAssistantUrl"], "https://www.fastbee.cn/doc/ai-assistant.html")

    def test_ai_config_struct_declares_online_entry_defaults(self):
        header = (ROOT / "include/core/AiConfig.h").read_text(encoding="utf-8")
        self.assertIn('useCloudAssistant = false', header)
        self.assertIn('onlineAssistantUrl = "https://www.fastbee.cn/doc/ai-assistant.html"', header)
        self.assertIn("saveAssistantMode", header)
        config_source = (ROOT / "src/core/AiConfig.cpp").read_text(encoding="utf-8")
        self.assertIn("validateOnlineAssistantUrl", config_source)

    def test_assistant_mode_route_is_bounded_and_preserves_secrets(self):
        source = ROUTE.read_text(encoding="utf-8")
        self.assertIn('"/api/ai/assistant-mode"', source)
        mode = source.split("void AiRouteHandler::handleAssistantModePut", 1)[1].split(
            "void AiRouteHandler::handleJobSubmit", 1)[0]
        self.assertIn("admit(request, true)", mode)
        self.assertIn("input.size() != 1", mode)
        self.assertIn('input["useCloudAssistant"].is<bool>()', mode)
        self.assertIn("saveAssistantMode", mode)
        store = (ROOT / "src/core/AiConfig.cpp").read_text(encoding="utf-8")
        save = store.split("bool AiConfigStore::saveAssistantMode", 1)[1]
        self.assertIn("updateStoredAiConfig(nullptr, useCloudAssistant, true, error)", save)
        update = store.split("bool updateStoredAiConfig", 1)[1]
        self.assertIn("readStoredJson", update)
        self.assertIn("writeStoredJson", update)
        # 模式保存只改偏好：整份配置（含 apiKey、mcpBaseUrl、onlineAssistantUrl）回写
        self.assertLess(update.index("current.useCloudAssistant ="),
                        update.index("writeStoredJson"))

    def test_pairing_code_generator_contract(self):
        header_path = ROOT / "include/core/AiPairingCode.h"
        source_path = ROOT / "src/core/AiPairingCode.cpp"
        self.assertTrue(header_path.exists(), "AiPairingCode header is missing")
        self.assertTrue(source_path.exists(), "AiPairingCode implementation is missing")
        header = header_path.read_text(encoding="utf-8")
        source = source_path.read_text(encoding="utf-8")
        self.assertIn("AiPairingCodeSnapshot", header)
        self.assertIn("String code", header)
        self.assertIn("uint32_t expiresAt", header)
        self.assertIn("generateAiPairingCode(uint32_t now)", header)
        self.assertIn('"ABCDEFGHJKMNPQRSTUVWXYZ23456789"', source)
        self.assertIn("5 * 60 * 1000", source)
        self.assertIn("esp_fill_random", source)
        self.assertIn("#if FASTBEE_ENABLE_AI || FASTBEE_ENABLE_MCP_CONFIG || defined(UNIT_TEST)", source)
        self.assertTrue(source.rstrip().endswith("#endif"))
        # 生成器不写 Flash、不启动任务、不引入新依赖
        for forbidden in ("ConfigStorage", "LittleFS", "saveJSONConfig", "xTaskCreate", "esp_timer"):
            self.assertNotIn(forbidden, source)

    def test_pairing_code_route_is_post_only_and_admitted(self):
        source = ROUTE.read_text(encoding="utf-8")
        header = HEADER.read_text(encoding="utf-8")
        self.assertIn('"/api/ai/pairing-code"', source)
        self.assertIn("handlePairingCodePost", header)
        handler = source.split("void AiRouteHandler::handlePairingCodePost", 1)[1].split(
            "#if FASTBEE_ENABLE_AI", 1)[0]
        self.assertIn("admit(request)", handler)
        self.assertNotIn("admit(request, true)", handler)
        self.assertIn("generateAiPairingCode(millis())", handler)
        self.assertIn('output["code"]', handler)
        self.assertIn('output["expiresAt"]', handler)
        routes = source.split("void AiRouteHandler::setupRoutes", 1)[1]
        # 与 mcp-config 一样在全部 MCP 配置环境可用，不局限本地 AI 编译
        shared_routes = routes.split("#if FASTBEE_ENABLE_AI", 1)[0]
        self.assertIn('"/api/ai/pairing-code"', shared_routes)
        self.assertIn("HTTP_POST", shared_routes)
        # 不提供免认证读取或 GET 配对码接口
        self.assertNotIn('"/api/ai/pairing-code"), HTTP_GET', routes)

    def test_pairing_code_page_ux_contract(self):
        runtime = (ROOT / "web-src/modules/runtime/ai.js").read_text(encoding="utf-8")
        page = (ROOT / "web-src/pages/ai.html").read_text(encoding="utf-8")
        for marker in ("ai-pairing-device", "ai-pairing-code", "ai-pairing-expiry",
                       "ai-pairing-refresh", "ai-pairing-copy", "ai-pairing-status"):
            self.assertIn(marker, page)
        # 进入页面自动生成一次（无生成按钮前置）、单航班、旧响应不得覆盖
        self.assertIn("autoPairingCode", runtime)
        self.assertIn("pairingBusy", runtime)
        self.assertIn("pairingGeneration", runtime)
        self.assertIn("refreshPairingCode", runtime)
        self.assertIn("generation !== pairingGeneration", runtime)
        # 页面可见且到期才自动更新；隐藏页不周期刷新
        self.assertIn("document.hidden", runtime)
        self.assertIn("visibilitychange", runtime)
        # 配对码只作为请求正文和页面内存变量，不写 URL/localStorage/sessionStorage
        self.assertNotIn("localStorage", runtime)
        self.assertNotIn("sessionStorage", runtime)
        self.assertNotIn("pairingCode=", runtime)
        self.assertNotIn("pairing-code=", runtime)
        # 设备页默认不出现必填 OAuth token/公司授权码：旧管理员输入移入高级兼容区且不删除
        self.assertIn("ai-advanced-pairing", page)
        advanced = page.split('id="ai-advanced-pairing"', 1)[1]
        for legacy in ("ai-pair-code", "ai-license-code", "ai-oauth-token", "ai-mcp-connect"):
            self.assertIn(legacy, advanced)
        default_view = page.split('id="ai-advanced-pairing"', 1)[0]
        for legacy in ("ai-pair-code", "ai-license-code", "ai-oauth-token"):
            self.assertNotIn('id="' + legacy + '"', default_view)

    def test_online_entry_allows_self_service_without_mcp_ready(self):
        runtime = (ROOT / "web-src/modules/runtime/ai.js").read_text(encoding="utf-8")
        sync = runtime.split("function syncOnlineEntry()", 1)[1].split(
            "function openOnlineAssistant", 1)[0]
        self.assertIn("selfService", sync)
        # 自助会话：active && 已配对 && 无部署不匹配即可打开；旧管理员会话仍需 mcpReady
        self.assertIn("selfService || mcpReady", sync)
        self.assertIn("(!mcpReady && !selfService)", sync)
        open_fn = runtime.split("function openOnlineAssistant(button)", 1)[1].split(
            "function setPairingStatus", 1)[0]
        self.assertIn("selfService === true || mcpReady", open_fn)

    def test_pairing_handoff_contract(self):
        runtime = (ROOT / "web-src/modules/runtime/ai.js").read_text(encoding="utf-8")
        # Task 1 固定契约：query 参数名与消息形状逐字一致
        self.assertIn("var ONBOARDING_QUERY_PARAM = 'onboarding';", runtime)
        self.assertIn("var PAIRING_MESSAGE_TYPE = 'fastbee.device-ai.pairing.v1';", runtime)
        self.assertIn("readHandoffQuery", runtime)
        self.assertIn("preparePairingHandoff", runtime)
        self.assertIn("sendPairingHandoff", runtime)
        self.assertIn("pairingHandoff", runtime)
        # 读取 query 后立即从设备 URL 清理交接 ID，且只接受 32 位小写十六进制
        query_fn = runtime.split("function readHandoffQuery()", 1)[1].split("\n    function ", 1)[0]
        self.assertIn("ONBOARDING_QUERY_PARAM", query_fn)
        self.assertIn("replaceState", query_fn)
        self.assertIn("^[0-9a-f]{32}$", query_fn)
        # targetOrigin 只从固件已验证的 https onlineAssistantUrl 解析
        target_fn = runtime.split("function handoffTargetOrigin()", 1)[1].split("\n    function ", 1)[0]
        self.assertIn("latestConfig.onlineAssistantUrl", target_fn)
        self.assertIn("'https:'", target_fn)
        self.assertIn(".origin", target_fn)
        # 交接分支：合法上下文且存在 opener 时先授权后台再投递，不新开页面；
        # 无交接上下文保持原 noopener,noreferrer 独立打开
        open_fn = runtime.split("function openOnlineAssistant(button)", 1)[1].split(
            "function setPairingStatus", 1)[0]
        self.assertIn("pairingHandoff", open_fn)
        self.assertIn("window.opener", open_fn)
        self.assertIn("setBackgroundAllowed(true)", open_fn)
        self.assertIn("sendPairingHandoff", open_fn)
        self.assertIn("noopener,noreferrer", open_fn)
        # 发送函数：只在配对码登记成功后投递固定四字段消息到已验证 origin；
        # 一次性清除、离页守卫，绝不退化为 window.open 或其他 origin
        send_fn = runtime.split("function sendPairingHandoff(deviceId)", 1)[1].split("\n    function ", 1)[0]
        self.assertIn("postMessage", send_fn)
        self.assertIn("handoff.targetOrigin", send_fn)
        self.assertIn("PAIRING_MESSAGE_TYPE", send_fn)
        self.assertIn("handoff.handoffId", send_fn)
        self.assertIn("code: pairingCode", send_fn)
        self.assertIn("leaving", send_fn)
        self.assertIn("pairingHandoff = null", send_fn)
        # 一次性投递成功后切断设备页保留的 opener；postMessage 在先、切断在后
        self.assertIn("window.opener = null", send_fn)
        self.assertLess(send_fn.index("postMessage"), send_fn.index("window.opener = null"))
        self.assertNotIn("window.open(", send_fn)
        self.assertNotIn("localStorage", send_fn)
        self.assertNotIn("sessionStorage", send_fn)
        # 独立打开分支不切断 opener：standalone 行为保持不变
        self.assertNotIn("window.opener = null", open_fn)
        # 离页/视图重置清除交接状态，旧代际不得再发送
        reset = runtime.split("function resetView()", 1)[1].split("function syncComposer", 1)[0]
        self.assertIn("pairingHandoff = null", reset)
        self.assertIn("handoffQueryId = ''", reset)

    def test_cloud_mode_rejects_direct_local_job_with_stable_code(self):
        source = ROUTE.read_text(encoding="utf-8")
        submit = source.split("void AiRouteHandler::handleJobSubmit", 1)[1].split(
            "void AiRouteHandler::handleJobGet", 1)[0]
        self.assertIn("AI_CLOUD_ASSISTANT_SELECTED", submit)
        self.assertIn("useCloudAssistant", submit)
        self.assertIn("409", submit)
        public_writer = (ROOT / "src/core/AiConfig.cpp").read_text(encoding="utf-8")
        public_writer = public_writer.split("void AiConfigStore::writePublicJson", 1)[1].split(
            "bool AiConfigStore::readStoredJson", 1)[0]
        self.assertIn('output["onlineAssistantUrl"]', public_writer)
        self.assertIn('output["useCloudAssistant"]', public_writer)

    def test_product_bundle_panel_is_read_only_and_bounded(self):
        panel_path = ROOT / "web-src/modules/ai/product-bundle-panel.js"
        self.assertTrue(panel_path.exists(), "product-bundle panel module is missing")
        panel = panel_path.read_text(encoding="utf-8")
        # 只读采集：五个业务 API + revision 前后读 + 网络类型只读状态，绝不写设备
        for path in ("/api/device/info", "/api/system/info", "/api/network/status",
                     "/api/peripherals", "/api/periph-exec", "/api/protocol/config",
                     "/api/mcp/capabilities"):
            self.assertIn(path, panel)
        for forbidden in ("apiPost", "apiPut", "apiDelete", "XMLHttpRequest",
                          "localStorage", "sessionStorage", "requireDeveloperMode"):
            self.assertNotIn(forbidden, panel)
        # 复用 Task 1 生成器的三个纯边界，不引入第二套映射
        self.assertIn("FastBeeProductBundle.build", panel)
        self.assertIn("FastBeeProductBundle.validate", panel)
        self.assertIn("FastBeeProductBundle.download", panel)
        # revision 前后比对：生成期间配置变化必须重新读取
        self.assertIn("REVISION_CHANGED", panel)
        # 下载前 revision 复核：拒绝旧结果
        self.assertIn("REVISION_STALE", panel)
        # 离页取消：代际守卫，旧响应不得完成预览或下载
        self.assertIn("generation", panel)
        self.assertIn("close", panel)
        # 空外设提示与“导入不等于上线”文案
        self.assertIn("没有外设", panel)
        self.assertIn("导入不等于上线", panel)

    def test_product_bundle_entry_and_lazy_module_contract(self):
        page = (ROOT / "web-src/pages/ai.html").read_text(encoding="utf-8")
        session_ops = page.split("会话操作", 1)[1]
        self.assertIn('id="ai-product-bundle"', session_ops)
        # 入口不是第二套配置编辑器：页面不内嵌 JSON 编辑或维护表单
        self.assertNotIn("ai-bundle-json", page)
        runtime = (ROOT / "web-src/modules/runtime/ai.js").read_text(encoding="utf-8")
        open_fn = runtime.split("function openProductBundle()", 1)[1].split("function ", 1)[0]
        self.assertIn("product-bundle", open_fn)
        self.assertIn("FastBeeProductBundlePanel", open_fn)
        for forbidden in ("apiPost", "apiPut", "apiDelete", "apiGet"):
            self.assertNotIn(forbidden, open_fn)
        # 离页/卸载必须关闭预览并废弃在途采集
        reset = runtime.split("function resetView()", 1)[1].split("function syncComposer", 1)[0]
        self.assertIn("FastBeeProductBundlePanel", reset)
        self.assertIn(".close()", reset)
        # 面板必须向 ModuleLoader 注册完成回调，否则真实加载管线永不触发 open
        panel = (ROOT / "web-src/modules/ai/product-bundle-panel.js").read_text(encoding="utf-8")
        self.assertIn("registerModule('product-bundle'", panel)
        self.assertIn("typeof AppState", panel)
        # 构建与能力裁剪：独立懒加载 bundle，九环境随 AI 助手能力发布
        build = (ROOT / "scripts/build-web-modules.js").read_text(encoding="utf-8")
        self.assertIn("'product-bundle.js'", build)
        self.assertIn("product-bundle-export.js", build)
        self.assertIn("product-bundle-panel.js", build)
        profile = (ROOT / "scripts/web-profile.js").read_text(encoding="utf-8")
        self.assertIn("'js/modules/product-bundle.js'", profile)
        self.assertIn("anyOf: ['aiAssistant', 'mcpConfigBridge']", profile)


if __name__ == "__main__":
    unittest.main()
