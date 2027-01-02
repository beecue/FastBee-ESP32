from __future__ import annotations

import pathlib
import re
import subprocess
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[2]
DEVICE_PAGE = ROOT / "web-src/pages/device.html"
MCP_FRAGMENT = ROOT / "web-src/pages/fragments/device-mcp.html"
MCP_RUNTIME = ROOT / "web-src/modules/runtime/device-mcp.js"


def read(path: pathlib.Path) -> str:
    return path.read_text(encoding="utf-8")


class DeviceMcpConfigWebTests(unittest.TestCase):
    def test_mcp_tab_follows_ntp_and_uses_lazy_fragment(self):
        page = read(DEVICE_PAGE)
        self.assertLess(page.index('data-tab="dev-ntp"'), page.index('data-tab="dev-mcp"'))
        self.assertLess(page.index('data-tab="dev-mcp"'), page.index('data-tab="dev-ota"'))
        self.assertIn('id="dev-mcp"', page)
        self.assertIn('id="device-mcp-container"', page)
        config = read(ROOT / "web-src/modules/runtime/device-config.js")
        self.assertIn("PageLoader.loadFragment('device-mcp-container', 'device-mcp'", config)
        self.assertIn("loadDeviceMcpConfig", config)

    def test_ai_menu_route_and_automatic_entry_are_removed(self):
        index = read(ROOT / "web-src/index.html")
        state = read(ROOT / "web-src/js/state.js")
        session = read(ROOT / "web-src/js/state-session.js")
        self.assertNotIn('data-page="ai"', index)
        self.assertNotIn("'ai-page': 'ai'", state)
        self.assertNotIn("aiAssistant: 'ai'", state)
        self.assertNotIn("changePage('ai')", session)
        self.assertNotIn("'page-title-ai'", state)
        self.assertNotIn("ai: 'ai'", state)
        self.assertNotIn("loadAiPage", state)

    def test_fragment_contains_complete_mcp_connection_controls(self):
        self.assertTrue(MCP_FRAGMENT.exists(), "MCP fragment is missing")
        fragment = read(MCP_FRAGMENT)
        for marker in (
            'id="ai-online-title"', 'id="ai-open-online"', 'id="ai-background-state"',
            'id="ai-pairing-device"', 'id="ai-pairing-code"', 'id="ai-pairing-expiry"',
            'id="ai-pairing-refresh"', 'id="ai-pairing-copy"', 'id="ai-pairing-device-copy"',
            'id="ai-custom-service"', 'id="ai-mcp-form"', 'id="ai-mcp-url"',
            'id="ai-save-mcp"', 'id="ai-mcp-resume"', 'id="ai-mcp-disconnect"',
        ):
            self.assertIn(marker, fragment)
        for removed in (
            'id="ai-provider-form"', 'id="ai-message"', 'css/ai.css',
            'id="ai-advanced-pairing"', 'id="ai-pair-code"', 'id="ai-license-code"',
            'id="ai-oauth-token"', 'id="ai-oauth-authorize"', 'id="ai-oauth-token-endpoint"',
            'id="ai-oauth-client-id"', 'id="ai-oauth-begin"',
            'id="ai-secret-ref"', 'id="ai-secret-value"', 'id="ai-secret-submit"',
            'id="ai-mqtt-draft-id"', 'id="ai-mqtt-test"',
            'id="ai-maintenance-action"', 'id="ai-maintenance-execute"',
        ):
            self.assertNotIn(removed, fragment)
        self.assertIn('class="fb-form"', fragment)
        self.assertIn('fb-panel-header', fragment)

    def test_runtime_preserves_existing_security_and_connection_contracts(self):
        self.assertTrue(MCP_RUNTIME.exists(), "MCP runtime is missing")
        runtime = read(MCP_RUNTIME)
        for marker in (
            "'/api/ai/config'", "'/api/ai/mcp-config'", "'/api/ai/pairing-code'",
            "pairDeviceGenerated", "registerDevicePairingCode", "fastbee.device-ai.pairing.v1",
            "setBackgroundAllowed(true)", "noopener,noreferrer", "ai-custom-service",
            "loadDeviceMcpConfig", "unloadDeviceMcpConfig",
        ):
            self.assertIn(marker, runtime)
        self.assertIn("latestConfig.mcpConfigBridge === true", runtime)
        availability = runtime.split("function syncOnlineEntry()", 1)[1].split("function readHandoffQuery()", 1)[0]
        self.assertNotIn("latestConfig.active === true", availability)
        self.assertNotIn("mcpReady", runtime)
        for removed in (
            "'/api/ai/jobs'", "'/api/ai/proposals/", "onCloudModeToggle", "openProductBundle",
            "FastBeeAiMcpTools", "beginOAuthFlow", "completeOAuthIfNeeded", "function connectMcp(",
            "submitMqttSecret", "testMqtt", "runMaintenance", "requestMaintenanceConfirmation",
        ):
            self.assertNotIn(removed, runtime)
        self.assertNotRegex(runtime, r"localStorage\.(?:setItem|getItem)")

    def test_publish_set_contains_mcp_not_ai_workspace(self):
        profile = read(ROOT / "scripts/web-profile.js")
        self.assertIn("'js/modules/device-mcp.js': ['mcpConfigBridge']", profile)
        self.assertIn("'pages/fragments/device-mcp.html': ['mcpConfigBridge']", profile)
        self.assertNotIn("'pages/ai.html':", profile)
        self.assertNotIn("ai: { anyOf:", profile)
        probe = subprocess.run(
            ["node", "-e", "const p=require('./scripts/web-profile');"
             "const c={compiledCapabilities:{aiAssistant:false,mcpConfigBridge:true}};"
             "console.log(JSON.stringify({mcp:p.shouldIncludeAsset('pages/fragments/device-mcp.html',c),"
             "ai:p.shouldIncludeAsset('pages/ai.html',c),menu:p.shouldIncludeMenu('ai',c)}));"],
            cwd=ROOT, check=True, capture_output=True, text=True,
        )
        self.assertEqual(probe.stdout.strip(), '{"mcp":true,"ai":false,"menu":false}')
        build = read(ROOT / "scripts/build-web-modules.js")
        self.assertRegex(build, r"outName:\s*'device-mcp\.js'")
        bundle = build.split("outName: 'device-mcp.js'", 1)[1].split("},", 1)[0]
        self.assertIn("siblings: ['../ai/ai-mcp-connector.js']", bundle)
        self.assertNotIn("ai-mcp-tools.js", bundle)
        self.assertNotIn("ai-mcp-documents.js", bundle)
        self.assertNotRegex(build, r"outName:\s*'ai\.js'")


if __name__ == "__main__":
    unittest.main()
