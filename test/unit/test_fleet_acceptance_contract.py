"""Regression contracts for live-device fleet and stability acceptance gates."""

import base64
import json
import pathlib
import re
import shutil
import subprocess
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[2]
FLEET = (ROOT / "scripts/run-device-fleet-tests.ps1").read_text(encoding="utf-8")
BROWSER = (ROOT / "scripts/run-browser-tests.ps1").read_text(encoding="utf-8")
STABILITY = (ROOT / "scripts/run-stability-tests.ps1").read_text(encoding="utf-8")
STABILITY_CONFIG = (
    ROOT / "test/browser/playwright.stability.config.ts"
).read_text(encoding="utf-8")
STABILITY_SETUP = (
    ROOT / "test/browser/stability-global-setup.ts"
).read_text(encoding="utf-8")
MONITOR = (ROOT / "test/browser/fleet-stability-monitor.mjs").read_text(encoding="utf-8")
POWERSHELL = shutil.which("pwsh") or shutil.which("powershell")


class FleetAcceptanceContractTests(unittest.TestCase):
    def test_messaging_pause_stops_full_browser_suites_before_discovery(self):
        self.assertLess(STABILITY.index("if ($NoMqtt)"), STABILITY.index("Set-Location $ProjectDir"))
        self.assertIn('throw "NoMqtt:', STABILITY)
        result = subprocess.run(
            ["node", "test/browser/fleet-stability-monitor.mjs", "--no-mqtt",
             "--device-config", "nonexistent-pause-guard.json"],
            cwd=ROOT, capture_output=True, text=True, timeout=10,
        )
        self.assertNotEqual(0, result.returncode)
        self.assertIn("--no-mqtt: full-menu", result.stderr)

    def test_formal_window_rejects_host_pause_and_wall_clock_reversal(self):
        program = """
import { continuousSampleWindow } from './test/browser/fleet-stability-monitor.mjs';
import assert from 'node:assert/strict';
const first = {cycle:1, clockOrigin:10, sampleMs:100, sampleWallMs:500, mem:{}};
const last = {...first, cycle:2, sampleMs:1100, sampleWallMs:1490};
const check = change => continuousSampleWindow([first, {...last,...change}], 1000);
assert.equal(check({}),990);
for (const change of [{sampleMs:1101},{sampleWallMs:1501},{sampleWallMs:null},
                      {sampleWallMs:490},{clockOrigin:11},{cycle:4}]) assert.equal(check(change),null);
"""
        subprocess.run(["node", "--input-type=module", "-e", program], cwd=ROOT, check=True, timeout=10)

    def test_device_config_unwraps_windows_powershell_json_array(self):
        self.assertIn("$configItems[0] -is [array]", FLEET)
        self.assertIn("$configItems = @($configItems[0])", FLEET)

    def test_fleet_read_only_mode_is_explicit_and_forwarded(self):
        self.assertIn("[switch]$ReadOnly", FLEET)
        self.assertIn(
            '$acceptanceMode = if ($ReadOnly) { "ReadOnly" } else { "Full" }',
            FLEET,
        )
        self.assertIn("AcceptanceMode = $acceptanceMode", FLEET)
        self.assertIn("ReadOnly = [bool]$ReadOnly", FLEET)
        self.assertIn('if ($ReadOnly) {\n        $smokeArgs += "-ReadOnly"', FLEET)
        self.assertIn("验收模式: $acceptanceMode", FLEET)

    def test_fleet_gate_covers_browser_mdns_heap_and_reboots(self):
        defaults = (
            "$MinHeapFreeBytes = 25600",
            "$MinHeapMaxAllocBytes = 8000",
            "$MaxHeapDropBytes = 20000",
            "$MaxHeapMaxAllocDropBytes = 12000",
            "$ActiveMinHeapFreeBytes = 20480",
            "$ActiveMinHeapMaxAllocBytes = 4096",
            "$MemoryCooldownSeconds = 30",
        )
        for default in defaults:
            with self.subTest(default=default):
                self.assertIn(default, FLEET)

        gate_start = FLEET.index("$failedDevices = @($fleetResults | Where-Object")
        gate_end = FLEET.index("$ts = Get-Date", gate_start)
        gate = FLEET[gate_start:gate_end]
        for condition in (
            "$mdnsGate",
            "$browserGate",
            "$_.StaOk",
            "$_.SmokePassed",
            "$_.HeapOk",
            "$_.Rebooted",
        ):
            with self.subTest(condition=condition):
                self.assertIn(condition, gate)
        self.assertIn("(-not $_.MdnsRequired)", gate)
        self.assertIn("(-not $BrowserTests)", gate)

    def test_fleet_records_both_heap_capacity_and_fragmentation(self):
        required_fields = (
            "HeapMaxAllocBefore",
            "HeapMaxAllocAfter",
            "HeapCooldown",
            "HeapMaxAllocCooldown",
            "HeapDropBytes",
            "HeapMaxAllocDropBytes",
            "HeapOk",
        )
        for field in required_fields:
            with self.subTest(field=field):
                self.assertIn(field, FLEET)
        self.assertIn("required DRAM metrics unavailable", FLEET)
        self.assertIn("heap gate failed", FLEET)
        self.assertIn("active heap free", FLEET)
        self.assertIn("cooldown heap free", FLEET)
        self.assertIn("Start-Sleep -Seconds $MemoryCooldownSeconds", FLEET)

    def test_fleet_passes_auth_to_browser_runner(self):
        self.assertRegex(
            FLEET,
            r"Invoke-BrowserSmoke\s+-DeviceIP\s+\$dev\.IP\s+"
            r"-AuthUsername\s+\$Username\s+-AuthPassword\s+\$Password",
        )
        self.assertIn("-Username $AuthUsername -Password $AuthPassword", FLEET)

    def test_monitor_menu_contract_excludes_retired_ai_assistant(self):
        optional = MONITOR.split("const OPTIONAL_MENU_FEATURES", 1)[1].split("});", 1)[0]
        order = MONITOR.split("const MENU_PAGE_ORDER", 1)[1].split("]);", 1)[0]
        self.assertNotIn("aiAssistant", optional)
        self.assertNotIn("'ai'", order)

    def test_monitor_falls_back_to_ip_when_mdns_is_not_configured(self):
        self.assertIn(
            '$monitorHost = if ([string]::IsNullOrWhiteSpace([string]$dev.Domain))',
            FLEET,
        )
        self.assertIn('"http://$monitorHost/api/system/status"', FLEET)


class BrowserAuthenticationContractTests(unittest.TestCase):
    def test_browser_runner_scopes_auth_environment_to_the_process(self):
        self.assertIn("[string]$Username = $env:AUTH_USERNAME", BROWSER)
        self.assertIn("[string]$Password = $env:AUTH_PASSWORD", BROWSER)
        self.assertIn("$env:AUTH_USERNAME = $Username", BROWSER)
        self.assertIn("$env:AUTH_PASSWORD = $Password", BROWSER)
        self.assertIn(
            '[Environment]::SetEnvironmentVariable("AUTH_USERNAME", $originalAuthUsername',
            BROWSER,
        )
        self.assertIn(
            '[Environment]::SetEnvironmentVariable("AUTH_PASSWORD", $originalAuthPassword',
            BROWSER,
        )
        self.assertIsNone(re.search(r"Write-Host[^\r\n]*\$Password", BROWSER))


class StabilityAcceptanceContractTests(unittest.TestCase):
    def test_playwright_report_and_artifacts_use_distinct_paths(self):
        self.assertIn("$env:PLAYWRIGHT_JSON_OUTPUT_NAME = $jsonOut", STABILITY)
        self.assertIn('"--output", $artifactDir', STABILITY)
        self.assertNotIn('$pwArgs += @("--output", $jsonOut)', STABILITY)
        self.assertIn("Remove-Item -LiteralPath $jsonOut", STABILITY)
        self.assertIn("& node $playwrightCli @pwArgs", STABILITY)
        self.assertNotIn("& npx @pwArgs", STABILITY)

    def test_nonzero_cli_and_empty_or_missing_reports_fail(self):
        self.assertIn("$playwrightExit = $LASTEXITCODE", STABILITY)
        self.assertIn("if ($playwrightExit -ne 0)", STABILITY)
        self.assertIn("Playwright JSON report missing", STABILITY)
        self.assertIn("Playwright report contains zero tests", STABILITY)
        self.assertIn("Playwright report contains zero executed tests", STABILITY)
        self.assertIn("$result.Passed = ($issues.Count -eq 0)", STABILITY)
        self.assertIn("$failedAll.Count -gt 0", STABILITY)

    def test_json_statistics_use_test_status_not_result_status(self):
        self.assertIn('$_.status -in @("expected", "flaky")', STABILITY)
        self.assertIn('$_.status -eq "unexpected"', STABILITY)
        self.assertIn('$_.status -eq "skipped"', STABILITY)
        self.assertNotIn(
            '$_.results | Where-Object { $_.status -eq "expected"', STABILITY
        )
        self.assertIn("function Get-SuiteTests", STABILITY)

    def test_stability_defaults_to_zero_tolerated_failures(self):
        self.assertIn("[double]$MaxFailureRatePercent = 0", STABILITY)

    def test_stability_runner_propagates_auth_without_logging_password(self):
        self.assertIn("[string]$Username = $env:AUTH_USERNAME", STABILITY)
        self.assertIn("[string]$Password = $env:AUTH_PASSWORD", STABILITY)
        self.assertIn("$env:AUTH_USERNAME = $Username", STABILITY)
        self.assertIn("$env:AUTH_PASSWORD = $Password", STABILITY)
        self.assertIsNone(re.search(r"Write-Host[^\r\n]*\$Password", STABILITY))

    def test_stability_health_sampling_uses_public_current_status_schema(self):
        self.assertIn('"$BaseUrl/api/system/status"', STABILITY)
        self.assertNotIn('"$BaseUrl/api/system/info?probe=1"', STABILITY)
        self.assertIn("$memory.dram8Free", STABILITY)
        self.assertIn("$memory.dram8Largest", STABILITY)
        self.assertNotIn("$data.freeHeap", STABILITY)
        self.assertNotRegex(STABILITY, r"\[int\]\s*\(if\b")
        self.assertIn("Update-StabilityHealthLog -Log $log -Info $info", STABILITY)
        self.assertIn("payload.memory", STABILITY_SETUP)
        self.assertIn("memory.dram8Largest", STABILITY_SETUP)
        self.assertIn("`${BASE_URL}/api/system/status`", STABILITY_SETUP)
        self.assertNotIn("`${BASE_URL}/api/system/info?probe=1`", STABILITY_SETUP)

    @unittest.skipUnless(POWERSHELL, "PowerShell required for stability counter checks")
    def test_round_health_excludes_missing_values_and_retains_real_zero(self):
        start = STABILITY.index("function ConvertTo-StabilityCounter")
        end = STABILITY.index("function Reset-DeviceSerial", start)
        # Extract only the production helpers. No runner setup, browser, network or serial.
        script = STABILITY[start:end] + r"""
$ErrorActionPreference = "Stop"
function Invoke-RestMethod {
    if ($script:payload -eq "error") { throw "unavailable" }
    return $script:payload | ConvertFrom-Json
}
$log = @{Attempts=0; FreeSamples=0; LargestSamples=0; UptimeSamples=0; UptimeDrops=0}
$rows = foreach ($payload in @(
    '{"data":{"freeHeap":900000,"uptime":{"ms":null}}}',
    '{"success":true,"data":{"memory":{"dram8Free":40240,"dram8Largest":20000},"uptime":4000000000}}',
    '{"memory":{"dram8Free":"","dram8Largest":false},"uptime":-1}',
    '{"success":false,"data":{"memory":{"dram8Free":123}}}',
    'error',
    '{"memory":{"dram8Free":38000,"dram8Largest":0},"uptime":{"ms":4000000001}}',
    '{"memory":{"dram8Free":0,"dram8Largest":4294967296},"uptime":0}'
)) {
    $info = Get-DeviceInfo "http://invalid.invalid"
    Update-StabilityHealthLog -Log $log -Info $info
    [pscustomobject]@{
        free = Format-StabilityCounter $info.dram8Free
        largest = Format-StabilityCounter $info.dram8Largest
        uptime = Format-StabilityCounter $log.LastUptime
        drops = $log.UptimeDrops
    }
}
@{log=$log; rows=$rows} | ConvertTo-Json -Depth 4 -Compress
"""
        encoded = base64.b64encode(script.encode("utf-16-le")).decode("ascii")
        result = subprocess.run(
            [POWERSHELL, "-NoProfile", "-NonInteractive", "-EncodedCommand", encoded],
            capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=15,
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)
        rows = report["rows"]
        self.assertEqual([row["free"] for row in rows],
                         ["N/A", "40240", "N/A", "N/A", "N/A", "38000", "0"])
        self.assertEqual([row["largest"] for row in rows],
                         ["N/A", "20000", "N/A", "N/A", "N/A", "0", "N/A"])
        self.assertEqual(rows[0]["uptime"], "N/A")
        self.assertEqual(rows[4]["uptime"], "4000000000")
        self.assertEqual(rows[5]["uptime"], "4000000001")
        self.assertEqual([row["drops"] for row in rows], [0, 0, 0, 0, 0, 0, 1])
        self.assertEqual(report["log"], {
            "Attempts": 7, "FreeSamples": 3, "LargestSamples": 2,
            "UptimeSamples": 3, "UptimeDrops": 1, "LastUptime": 0,
            "InitialFree": 40240, "MinFree": 0, "MinLargest": 0,
        })

    def test_stability_rounds_drive_playwright_repeat_each(self):
        self.assertIn("const parsedStabilityRounds = Number.parseInt", STABILITY_CONFIG)
        self.assertIn("repeatEach: stabilityRounds", STABILITY_CONFIG)
        self.assertIn("parsedStabilityRounds > 0", STABILITY_CONFIG)

    def test_browser_preflight_clears_stale_baselines_and_preserves_missing_metrics(self):
        # Node 20 has no TS loader. Remove only the helpers' explicit type annotations.
        start = STABILITY_SETUP.index("function readCounter(")
        end = STABILITY_SETUP.index("export default stabilityGlobalSetup", start)
        helpers = STABILITY_SETUP[start:end]
        for annotation in (" as Record<string, unknown>", ": number | null", ": unknown", ": string"):
            helpers = helpers.replace(annotation, "")
        script = r"""
const assert = require('node:assert/strict');
const BASE_URL = 'http://invalid.invalid', AUTO_RESET = false, SERIAL_PORT = '';
let healthy = true, response;
const waitForDevice = async () => healthy;
const fetchJson = async () => response;
const lines = [];
console.log = line => lines.push(line);
console.error = console.log;
""" + helpers + r"""
(async () => {
  const baseline = () => ['HEAP', 'UPTIME', 'PSRAM'].map(k => process.env['STABILITY_BASELINE_' + k]);
  response = {data:{memory:{dram8Free:0,dram8Total:1024,dram8Largest:0,psramFree:0},uptime:{ms:0}}};
  await stabilityGlobalSetup();
  assert.deepEqual(baseline(), ['0','0','0']);
  assert.ok(lines.some(line => line.includes('0B / 1.0KB (0.0%)')));
  lines.length = 0;
  response = {freeHeap:99999, memory:{heapFree:88888,heapMaxAlloc:77777,dram8Free:'',psramFree:false},uptime:-1};
  await stabilityGlobalSetup();
  assert.deepEqual(baseline(), [undefined,undefined,undefined]);
  assert.equal(lines.filter(line => line.includes('N/A')).length, 4);
  response = {memory:{dram8Free:42000,dram8Largest:23000,psramFree:8000000},uptime:4000000000};
  await stabilityGlobalSetup();
  assert.deepEqual(baseline(), ['42000','4000000000','8000000']);
  healthy = false;
  await stabilityGlobalSetup();
  assert.deepEqual(baseline(), [undefined,undefined,undefined]);
})().catch(error => { process.stderr.write(String(error)); process.exitCode = 1; });
"""
        result = subprocess.run(
            ["node", "-"], input=script, capture_output=True, text=True,
            encoding="utf-8", errors="replace", timeout=15,
        )
        self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == "__main__":
    unittest.main()
