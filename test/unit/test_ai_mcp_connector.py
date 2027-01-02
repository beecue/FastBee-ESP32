"""Contract checks for the browser MCP connector (Task 3).

The connector runs in the device web page and forwards whitelisted cloud jobs
to same-origin device APIs. These tests pin the security-relevant invariants of
``web-src/modules/ai/ai-mcp-connector.js`` so later edits cannot silently weaken
token storage, job whitelisting, or poll bounds.
"""

from __future__ import annotations

import pathlib
import re
import subprocess
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[2]
SOURCE_PATH = ROOT / "web-src" / "modules" / "ai" / "ai-mcp-connector.js"
SOURCE = SOURCE_PATH.read_text(encoding="utf-8")

# 与 Task 1 设备契约清单一致的只读分节路由
SECTION_PATHS = {
    "device": "/api/device/config",
    "features": "/api/features/status",
    "peripherals": "/api/peripherals/config",
    "periphExec": "/api/periph-exec",
    "ruleScripts": "/api/rule-script",
    "protocol": "/api/protocol/config",
    "network": "/api/network/config",
    "screenPanel": "/api/screen-panel/config",
}


class AiMcpConnectorContractTests(unittest.TestCase):
    def test_binding_and_capability_budget(self):
        subprocess.run(["node", "test/unit/test_mcp_bindings.cjs"], cwd=ROOT, check=True)

    def test_token_only_lives_in_session_storage(self):
        self.assertIn("sessionStorage", SOURCE)
        self.assertIn("fastbee.mcp.connector.session", SOURCE)
        self.assertNotIn("localStorage", SOURCE)
        self.assertNotIn("document.cookie", SOURCE)

    def test_token_never_enters_url_or_logs(self):
        self.assertNotIn("access_token=", SOURCE)
        self.assertNotIn("?token=", SOURCE)
        self.assertNotIn("&token=", SOURCE)
        self.assertNotIn("console.log", SOURCE)
        self.assertNotIn("console.warn", SOURCE)
        self.assertNotIn("console.error", SOURCE)
        # token 只允许出现在 Authorization 头
        self.assertIn("'Bearer '", SOURCE)

    def test_poll_is_bounded_to_twenty_seconds(self):
        self.assertRegex(SOURCE, r"MAX_POLL_WAIT_MS\s*=\s*20000")
        self.assertIn("Math.min", SOURCE)

    def test_job_whitelist_matches_device_contract(self):
        for job_type in (
            "device.info.read",
            "device.capabilities.read",
            "device.config.section.read",
            "device.peripheral.read",
        ):
            self.assertIn(job_type, SOURCE)
        self.assertIn("peripheralId", SOURCE)
        self.assertIn("'/api/peripherals/read?id=' + encodeURIComponent(job.peripheralId)", SOURCE)
        for section, path in SECTION_PATHS.items():
            self.assertIn(f"'{path}'", SOURCE, f"missing section path for {section}")
        # 云端任务不得携带 URL/任意方法：连接器必须显式拒绝这些键
        for key in ("'url'", "'method'", "'headers'", "'body'", "'path'"):
            self.assertIn(key, SOURCE)
        self.assertIn("INVALID_ARGUMENT", SOURCE)

    def test_i2c_scan_is_read_only_bounded_and_does_not_guess_models(self):
        handler = re.search(r"'device\.peripheral\.read':\s*function\s*\(job\)\s*\{(.*?)\n        \}", SOURCE,
                            re.DOTALL)
        self.assertIsNotNone(handler, "missing peripheral read handler")
        body = handler.group(1)
        self.assertIn("job.action === 'scan'", body)
        self.assertIn("&action=scan&startAddress=", body)
        self.assertIn("startAddress", SOURCE)
        self.assertIn("job.startAddress < 1 || job.startAddress > 126", SOURCE)
        self.assertIn("job.action !== 'scan'", SOURCE)
        self.assertNotIn("writeRegister", body)
        self.assertNotIn("setCoil", body)
        self.assertNotIn("model", body.lower())

    def test_device_calls_are_same_origin_and_writes_are_fixed_config_jobs(self):
        self.assertIn("_deviceGet", SOURCE)
        self.assertIn("_devicePost", SOURCE)
        for job_type, path in (
            ("device.config.preflight", "/api/mcp/config/preflight"),
            ("device.config.apply", "/api/mcp/config/apply"),
            ("device.config.readback", "/api/mcp/config/readback"),
            ("device.config.rollback", "/api/mcp/config/rollback"),
        ):
            self.assertIn(job_type, SOURCE)
            self.assertIn(f"'{path}'", SOURCE)
        self.assertIn("OUTCOME_UNKNOWN", SOURCE)
        for forbidden in ("/api/ota", "/api/system/restart", "/api/system/factory-reset", "/api/users"):
            self.assertNotIn(forbidden, SOURCE)

    def test_mqtt_test_job_is_bounded_and_secret_free(self):
        # 有界 MQTT 连接测试任务：固定路由、只携带草案引用与脱敏候选操作
        self.assertIn("'device.mqtt.test'", SOURCE)
        self.assertIn("'/api/mcp/mqtt/test'", SOURCE)
        handler = re.search(r"'device\.mqtt\.test':\s*function\s*\(job\)\s*\{(.*?)\n        \}", SOURCE,
                            re.DOTALL)
        self.assertIsNotNone(handler, "missing device.mqtt.test handler")
        body = handler.group(1)
        self.assertIn("job.draftId", body)
        self.assertIn("job.baseRevision", body)
        self.assertIn("job.operations", body)
        # 秘密绝不随任务载荷传输
        for secret in ("password", "mqttSecret", "authCode"):
            self.assertNotIn(secret, body)
        # 有界轮询：间隔 + 上限 + 尊重任务截止时间，无自动重试循环
        poll = re.search(r"function _pollMqttTest\(.*?\n    \}", SOURCE, re.DOTALL)
        self.assertIsNotNone(poll, "missing _pollMqttTest")
        pollBody = poll.group(0)
        self.assertIn("MQTT_TEST_POLL_INTERVAL_MS", pollBody)
        self.assertIn("MQTT_TEST_MAX_WAIT_MS", pollBody)
        self.assertIn("MQTT_TEST_TIMEOUT", pollBody)
        self.assertIn("generation === sessionGeneration", pollBody)
        self.assertIn("_expiresAt(job)", pollBody)
        self.assertIn("Math.min(job.deadlineAt ?? Infinity, job.leaseExpiresAt ?? Infinity)", SOURCE)
        # 结果按真实结局表达：连接失败不等于成功
        self.assertIn("MQTT_CONNECT_FAILED", pollBody)
        # 启动响应必须有显式 started + 合法 testId
        self.assertIn("data.started === true", SOURCE)
        # 任务形状校验：draftId/baseRevision/operations 必填
        self.assertRegex(SOURCE, r"job\.type === 'device\.mqtt\.test'")

    def test_leave_page_stops_polling_and_reports_state(self):
        self.assertIn("pagehide", SOURCE)
        self.assertIn("visibilitychange", SOURCE)
        self.assertIn("'offline'", SOURCE)
        self.assertIn("AbortController", SOURCE)
        self.assertIn("keepalive", SOURCE)

    def test_bfcache_pageshow_resumes_polling(self):
        self.assertIn("pageshow", SOURCE)
        self.assertIn("persisted", SOURCE)
        self.assertIn("_resume", SOURCE)

    def test_consecutive_failures_are_bounded(self):
        match = re.search(r"MAX_CONSECUTIVE_FAILURES\s*=\s*(\d+)", SOURCE)
        self.assertIsNotNone(match, "missing MAX_CONSECUTIVE_FAILURES")
        limit = int(match.group(1))
        self.assertGreaterEqual(limit, 3)
        self.assertLessEqual(limit, 100)
        self.assertIn("_haltUnreachable", SOURCE)
        self.assertIn("'unreachable'", SOURCE)

    def test_result_payload_is_bounded(self):
        self.assertRegex(SOURCE, r"MAX_RESULT_BYTES\s*=\s*\d+")
        self.assertIn("RESULT_TOO_LARGE", SOURCE)

    def test_session_clear_on_stop_and_revoke(self):
        self.assertIn("sessionStorage.removeItem", SOURCE)
        self.assertIn("/connector/v1/revoke", SOURCE)
        self.assertIn("/connector/v1/token/refresh", SOURCE)
        self.assertIn("/connector/v1/heartbeat", SOURCE)
        self.assertIn("/connector/v1/jobs/poll", SOURCE)
        self.assertIn("/connector/v1/pair", SOURCE)

    def test_refresh_margin_and_result_idempotency_key(self):
        match = re.search(r"TOKEN_REFRESH_MARGIN_MS\s*=\s*(\d+)", SOURCE)
        self.assertIsNotNone(match, "missing TOKEN_REFRESH_MARGIN_MS")
        self.assertGreaterEqual(int(match.group(1)), 30_000)
        self.assertIn("idempotencyKey", SOURCE)
        self.assertIn("leaseExpiresAt", SOURCE)

    def test_peripheral_section_uses_persisted_config_view(self):
        self.assertIn("'/api/peripherals/config'", SOURCE)
        self.assertIn('_deviceGetPeripheralConfig', SOURCE)
        self.assertIn('body.peripherals', SOURCE)

    def test_pairing_and_capability_refresh_carry_peripheral_catalog(self):
        # 配对与能力刷新都必须读取真实外设类型目录（云端外设工具的 schema 来源）
        self.assertEqual(SOURCE.count("'/api/peripherals/types'"), 2)
        self.assertIn("_buildCapabilities", SOURCE)
        self.assertIn("peripheralCatalog", SOURCE)
        # 有界上限：超限放弃目录而不是截断伪造；目录缺失显式标记
        match = re.search(r"MAX_CAPABILITIES_BYTES\s*=\s*(\d+)", SOURCE)
        self.assertIsNotNone(match, "missing MAX_CAPABILITIES_BYTES")
        self.assertGreaterEqual(int(match.group(1)), 8192)
        self.assertLessEqual(int(match.group(1)), 16 * 1024)
        self.assertIn("peripheralCatalogAvailable", SOURCE)
        self.assertIn("peripheralCatalogOversize", SOURCE)
        # 大小口径必须与云端存储一致：UTF-8 字节数，而非 UTF-16 长度
        self.assertIn("TextEncoder", SOURCE)

    def test_pairing_and_capability_refresh_carry_execution_catalog(self):
        # 配对与能力刷新都必须携带真实执行目录（云端规则工具的 trigger/event/action schema 来源）：
        # 生产只读路由 trigger-types / events/static / action-types
        self.assertIn("'/api/periph-exec/trigger-types'", SOURCE)
        self.assertIn("'/api/periph-exec/events/static'", SOURCE)
        self.assertIn("'/api/periph-exec/action-types'", SOURCE)
        self.assertIn("EXEC_CONTROLS_PATH = '/api/periph-exec/controls?catalog=1'", SOURCE)
        self.assertIn("EXEC_REVISION_PATH = '/api/mcp/capabilities?metadata=1'", SOURCE)
        self.assertIn("_fetchExecutionCatalog", SOURCE)
        self.assertIn("executionCatalog", SOURCE)
        # 目录缺失/越界显式标记，云端失败关闭；超限时先放弃执行目录
        self.assertIn("executionCatalogAvailable", SOURCE)
        self.assertIn("executionCatalogOversize", SOURCE)
        # 目录携带 schema/firmware/revision 元数据（云端兼容性门禁与新鲜度绑定来源）；
        # 拉取失败/畸形显式标记 failed（能力刷新据此保留旧注册）
        self.assertIn("schemaVersion", SOURCE)
        self.assertIn("firmwareVersion", SOURCE)
        self.assertIn("configRevision", SOURCE)
        self.assertIn("executionCatalogFailed", SOURCE)

    def test_execution_catalog_reads_are_bounded_and_sequential(self):
        block = re.search(r"function _fetchExecutionCatalog\(\) \{(.*?)// 控制目录裁剪", SOURCE, re.DOTALL)
        self.assertIsNotNone(block)
        self.assertNotIn("Promise.all", block.group(1))
        self.assertIn("await _sequentialRequests", block.group(1))

    def test_pairing_and_capability_refresh_use_sequential_requests(self):
        self.assertIn("async function _sequentialRequests", SOURCE)
        blocks = (
            ("async function _collectDeviceInfo", "// 现有 pair 视图", "await _sequentialRequests"),
            ("'device.capabilities.read': function", "'device.execution-catalog.read'", "return _sequentialRequests"),
        )
        for start, end, invocation in blocks:
            section = SOURCE[SOURCE.index(start):SOURCE.index(end, SOURCE.index(start))]
            self.assertNotIn("Promise.all", section)
            self.assertIn(invocation, section)

    def test_snapshot_is_section_scoped_and_revision_has_a_bounded_channel(self):
        self.assertIn("'device.config.revision.read'", SOURCE)
        self.assertIn("readGlobalRevision", SOURCE)
        self.assertIn("'/api/mcp/capabilities?metadata=1'", SOURCE)
        snapshot = re.search(r"'device\.config\.snapshot\.read':\s*function\s*\(job\)\s*\{(.*?)\n        \}", SOURCE,
                             re.DOTALL)
        self.assertIsNotNone(snapshot)
        self.assertIn("job.section", snapshot.group(1))
        self.assertIn("sections=", snapshot.group(1))

    def test_extended_snapshot_sections_and_limit_are_explicit(self):
        for section in ("weather", "irKeys", "rfKeys", "sdRecorder"):
            self.assertRegex(SOURCE, rf"\b{section}: true\b")
        self.assertIn("Object.keys(SECTION_PATHS)", SOURCE)
        self.assertIn("var MAX_SNAPSHOT_RESULT_BYTES = 96 * 1024", SOURCE)

    def test_ai_key_is_whitelisted_in_snapshot_sections(self):
        # get_device_config_section('ai') 在云端映射为 aiKey，浏览器连接器快照白名单必须接受
        match = re.search(r"var SNAPSHOT_SECTIONS = Object\.assign\(\{([^}]+)\}", SOURCE, re.DOTALL)
        self.assertIsNotNone(match, "SNAPSHOT_SECTIONS declaration not found")
        self.assertIn("aiKey: true", match.group(1))
        self.assertIn("SNAPSHOT_SECTIONS[job.section]", SOURCE)

    def test_execution_catalog_rows_are_strictly_validated(self):
        # 畸形/重复目录行不得被接受：必填字段类型化非空、ID/类型值唯一，整体放弃而不是挑选部分行
        for validator in ("_validTriggerTypes", "_validEvents", "_validActionTypes", "_validControls"):
            self.assertIn(validator, SOURCE)
        self.assertIn("seen[", SOURCE)  # 唯一性检查
        self.assertIn("requiresPeripheralTarget", SOURCE)
        self.assertIn("valueSchema", SOURCE)  # 生产动作值 schema 行校验
        # 能力刷新附带固件版本供云端写回注册
        self.assertIn("'/api/system/info?brief=1'", SOURCE)

    def test_pending_restart_rejections_match_backend_contract(self):
        for code in ("CONFIG_IMPORT_BUSY_OR_PENDING_RESTART", "CONFIG_PENDING_RESTART"):
            self.assertIn(f"'{code}'", SOURCE)

    def test_background_allowance_api_is_session_scoped_and_default_off(self):
        # 显式后台运行授权（Task 8）：API 与 status 字段存在
        self.assertIn("setBackgroundAllowed", SOURCE)
        self.assertIn("setBackgroundAllowed: setBackgroundAllowed", SOURCE)
        self.assertIn("backgroundAllowed:", SOURCE)
        setter = re.search(r"function setBackgroundAllowed\(allowed\)\s*\{(.*?)\n    \}", SOURCE,
                           re.DOTALL)
        self.assertIsNotNone(setter, "missing setBackgroundAllowed")
        body = setter.group(1)
        # 只对当前配对会话生效：无会话拒绝设置，写入同一 sessionStorage 会话
        self.assertIn("_load()", body)
        self.assertIn("if (!session) return false", body)
        self.assertIn("session.backgroundAllowed = allowed === true", body)
        self.assertIn("_save()", body)
        # 不是全局持久偏好：配对新建会话不得预置标记
        pair_session = re.search(r"session = \{(.*?)\};", SOURCE, re.DOTALL)
        self.assertIsNotNone(pair_session, "missing pair session literal")
        self.assertNotIn("backgroundAllowed", pair_session.group(1))
        self.assertNotIn("localStorage", SOURCE)

    def test_hidden_bypass_only_bypasses_the_hidden_pause_branch(self):
        # visibilitychange 只绕过 hidden 暂停分支；pagehide 不受授权影响
        vis = re.search(r"addEventListener\('visibilitychange'.*?\n        \}\);", SOURCE, re.DOTALL)
        self.assertIsNotNone(vis, "missing visibilitychange handler")
        handler = vis.group(0)
        self.assertIn("document.hidden", handler)
        self.assertIn("if (_sessionBackgroundAllowed()) return;", handler)
        policy = re.search(r"function _sessionBackgroundAllowed\(\)\s*\{(.*?)\n    \}", SOURCE, re.DOTALL)
        self.assertIsNotNone(policy)
        self.assertIn("return !!session && (session.selfService === true || session.backgroundAllowed === true);",
                      policy.group(1))
        self.assertIn("_pause('hidden', false)", handler)
        self.assertIn("_resume()", handler)
        pagehide = re.search(r"addEventListener\('pagehide'.*?\n        \}\);", SOURCE, re.DOTALL)
        self.assertIsNotNone(pagehide, "missing pagehide handler")
        self.assertIn("_pause('offline', true)", pagehide.group(0))
        self.assertNotIn("backgroundAllowed", pagehide.group(0))
        self.assertNotIn("_sessionBackgroundAllowed", pagehide.group(0))

    def test_generated_pairing_endpoints_and_session_reuse(self):
        # Task 13：设备自助配对码——首次登记与已有会话登记端点
        self.assertIn("function pairDeviceGenerated(cloudBase, code)", SOURCE)
        self.assertIn("function registerDevicePairingCode(code)", SOURCE)
        self.assertIn("pairDeviceGenerated: pairDeviceGenerated", SOURCE)
        self.assertIn("registerDevicePairingCode: registerDevicePairingCode", SOURCE)
        self.assertIn("'/connector/v1/device-pair'", SOURCE)
        self.assertIn("'/connector/v1/device-pairing-code'", SOURCE)

    def test_generated_pairing_shares_device_info_without_license_code(self):
        # pairDeviceGenerated 与 pair 采集完全相同的设备信息（共享 _collectDeviceInfo），
        # 但自助配对码流程不携带公司授权码
        pair_fn = re.search(r"function pair\(cloudBase, code, authorizationCode\)\s*\{(.*?)\n    \}",
                            SOURCE, re.DOTALL)
        generated_fn = re.search(r"function pairDeviceGenerated\(cloudBase, code\)\s*\{(.*?)\n    \}",
                                 SOURCE, re.DOTALL)
        self.assertIsNotNone(pair_fn)
        self.assertIsNotNone(generated_fn)
        self.assertIn("_pairRequest(cloudBase, code, false, authorizationCode)", pair_fn.group(1))
        self.assertIn("_pairRequest(cloudBase, code, true)", generated_fn.group(1))
        self.assertNotIn("authorizationCode", generated_fn.group(1))
        request_fn = re.search(r"function _pairRequest\(cloudBase, code, selfService, authorizationCode\)\s*\{(.*?)\n    \}",
                               SOURCE, re.DOTALL)
        self.assertIsNotNone(request_fn)
        request = request_fn.group(1)
        self.assertIn("_collectDeviceInfo()", request)
        self.assertIn("selfService ? '/connector/v1/device-pair' : '/connector/v1/pair'", request)
        self.assertIn("if (!selfService) device.authorizationCode = authorizationCode;", request)
        self.assertIn("if (pairController) pairController.abort()", request)
        self.assertLess(request.index("controller.signal.aborted"), request.index("_cloudPost("))
        self.assertGreater(request.rindex("controller.signal.aborted"), request.index("_cloudPost("))
        self.assertIn("origin: window.location.origin", request_fn.group(1))
        self.assertIn("_openPairSession(base, resp.body", request_fn.group(1))

    def test_register_device_pairing_code_uses_existing_bearer_session(self):
        register_fn = re.search(r"function registerDevicePairingCode\(code\)\s*\{(.*?)\n    \}",
                                SOURCE, re.DOTALL)
        self.assertIsNotNone(register_fn)
        body = register_fn.group(1)
        self.assertIn("MCP_UNPAIRED", body)
        self.assertIn("session.token", body)
        self.assertIn("session.cloudBase", body)
        self.assertIn("expiresAt", body)
        # 配对码只进请求正文，不进 URL/持久存储
        self.assertNotIn("sessionStorage.setItem", body)
        self.assertNotIn("encodeURIComponent(code)", body)

    def test_generated_pairing_never_persists_the_code(self):
        # 配对码不得写入 sessionStorage 会话或其他持久位置
        session_literal = re.search(r"session = \{(.*?)\};", SOURCE, re.DOTALL)
        self.assertIsNotNone(session_literal)
        self.assertNotIn("code", session_literal.group(1))
        self.assertNotIn("pairingCode", session_literal.group(1))
        # 仅允许服务端非秘密状态和绝对失效时间，不允许原码字段。
        self.assertNotRegex(SOURCE, r"\bpairingCode\b")
        self.assertIn("pairingCodeStatus", SOURCE)
        self.assertIn("pairingCodeExpiresAt", SOURCE)

    def test_self_service_sessions_are_marked_persisted_and_exposed(self):
        # 自助配对会话标记：pairDeviceGenerated 置 true，旧管理员 pair 默认不标记
        generated_fn = re.search(r"function pairDeviceGenerated\(cloudBase, code\)\s*\{(.*?)\n    \}",
                                 SOURCE, re.DOTALL)
        pair_fn = re.search(r"function pair\(cloudBase, code, authorizationCode\)\s*\{(.*?)\n    \}",
                            SOURCE, re.DOTALL)
        self.assertIn("_pairRequest(cloudBase, code, true)",
                      generated_fn.group(1))
        self.assertIn("_pairRequest(cloudBase, code, false, authorizationCode)", pair_fn.group(1))
        self.assertNotIn("true)", pair_fn.group(1).replace("=== true", ""))
        open_session = re.search(r"function _openPairSession\(base, body, fallbackDeviceId, selfService\)\s*\{(.*?)\n    \}",
                                 SOURCE, re.DOTALL)
        self.assertIsNotNone(open_session, "missing selfService-aware _openPairSession")
        body = open_session.group(1)
        # 只在自助会话持久化标记，旧会话 JSON 形状不变
        self.assertIn("selfService === true", body)
        self.assertIn("session.selfService = true", body)
        status_fn = re.search(r"function status\(\)\s*\{(.*?)\n    \}", SOURCE, re.DOTALL)
        self.assertIn("selfService: session ? session.selfService === true : false", status_fn.group(1))

    def test_poll_and_heartbeat_recheck_absolute_expiry_before_reusing_token(self):
        # 后台定时器延迟后的绝对时间复核：轮询恢复时不得携带已到期 token
        poll = re.search(r"function _pollLoop\(pollWaitMs\)\s*\{(.*?)\n    \}\n", SOURCE, re.DOTALL)
        self.assertIsNotNone(poll, "missing _pollLoop")
        poll_body = poll.group(1)
        self.assertIn("Date.now()", poll_body)
        self.assertIn("session.sessionExpiresAt", poll_body)
        self.assertIn("session.tokenExpiresAt", poll_body)
        heartbeat = re.search(r"function _sendHeartbeat\(\)\s*\{(.*?)\n    \}\n", SOURCE, re.DOTALL)
        self.assertIsNotNone(heartbeat, "missing _sendHeartbeat")
        self.assertIn("session.sessionExpiresAt", heartbeat.group(1))
        self.assertIn("session.tokenExpiresAt", heartbeat.group(1))
        # 单飞续期与失败上限保持不变
        self.assertIn("_requestImmediateRefresh", SOURCE)
        self.assertIn("refreshInFlight", SOURCE)
        self.assertIn("_haltUnreachable", SOURCE)


if __name__ == "__main__":
    unittest.main()
