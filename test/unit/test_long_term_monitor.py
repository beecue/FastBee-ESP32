import json
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
MONITOR = ROOT / "scripts" / "long-term-device-monitor.ps1"
BROWSER_MONITOR = ROOT / "test" / "browser" / "fleet-stability-monitor.mjs"
DEVICE_HEALTH = ROOT / "scripts" / "test-device-health.js"
SCRIPTS_README = ROOT / "scripts" / "README.md"
FLEET_EXAMPLE = ROOT / "scripts" / "device-fleet.example.json"
CORE_MENUS = [
    "dashboard",
    "device",
    "network",
    "peripheral",
    "periph-exec",
    "protocol",
    "features",
]
OPTIONAL_MENUS = ["device-control", "rule-script", "logs", "users"]
ALL_MENUS = CORE_MENUS[:-1] + OPTIONAL_MENUS + ["features"]


class LongTermMonitorScopeTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.source = MONITOR.read_text(encoding="utf-8-sig")
        cls.browser_source = BROWSER_MONITOR.read_text(encoding="utf-8-sig")
        cls.health_source = DEVICE_HEALTH.read_text(encoding="utf-8-sig")
        cls.readme_source = SCRIPTS_README.read_text(encoding="utf-8-sig")

    def _run_menu_report(
        self,
        temp,
        feature_states,
        visible_menus,
        *,
        expected_menus=None,
        no_memory_before=None,
        no_memory_after=None,
        include_mem_after=True,
        append_missing_final_cycle=False,
        blocked_mutations=None,
        style_failures=None,
        after_fields=None,
        legacy_round_fields=False,
    ):
        config_path = temp / "fleet-live.json"
        device_config = {
            "label": "menu-device",
            "ip": "192.0.2.15",
            "profile": "unified",
            "domain": "",
            "serial": "COM15",
        }
        if expected_menus is not None:
            device_config["expectedMenus"] = expected_menus
        config_path.write_text(
            json.dumps([device_config]),
            encoding="utf-8",
        )
        output_dir = temp / "report"
        device_dir = output_dir / "menu-device"
        device_dir.mkdir(parents=True)
        memory = {
            "freeHeap": 50_000,
            "maxAlloc": 30_000,
            "uptime": 100,
            "status503": False,
        }
        if feature_states is not None:
            memory["featureStates"] = feature_states
        if no_memory_before is not None:
            memory["noMemoryFeatures"] = no_memory_before
        memory_after = dict(memory)
        if no_memory_after is not None:
            memory_after["noMemoryFeatures"] = no_memory_after
        memory_cooldown = dict(memory_after)
        memory_after.update(after_fields or {})
        cycle = {
            "t": "2026-09-16T00:00:00.000Z",
            "cycle": 1,
            "device": "menu-device",
            "probe": {"ok": True, "rtt": 10, "attempts": 1},
            "round": {
                "login": {"ok": True, "ms": 20, "error": None},
                "visibleMenus": visible_menus,
                "menus": [
                    {"page": page, "ok": True, "ms": 10, "error": None}
                    for page in visible_menus
                ],
                "consoleErrors": [],
                "pageErrors": [],
                "httpErrors": [],
                "webguard503": 0,
                "domErrorToasts": 0,
                "navigationRetries": 0,
                "interactionRetries": 0,
                "ignoredSession401": 0,
                "ignoredNavigationAborts": 0,
                "blockedMutations": blocked_mutations or [],
                "readOnlyPosts": {"batchGet": 0, "motorStatus": 0},
                "mainShellStyle": {"ok": not bool(style_failures)},
                "mainShellStyleFailures": style_failures or [],
            },
            "mem": memory,
            "reboot": False,
            "browserRetries": 0,
            "error": None,
        }
        if include_mem_after:
            cycle["memAfter"] = memory_after
            cycle["memCooldown"] = memory_cooldown
        if legacy_round_fields:
            for field in (
                "blockedMutations",
                "readOnlyPosts",
                "mainShellStyle",
                "mainShellStyleFailures",
            ):
                cycle["round"].pop(field, None)
        cycles = [cycle]
        if append_missing_final_cycle:
            final_cycle = json.loads(json.dumps(cycle))
            final_cycle["t"] = "2026-09-16T00:01:00.000Z"
            final_cycle["cycle"] = 2
            final_cycle["mem"].pop("noMemoryFeatures", None)
            if "memAfter" in final_cycle:
                final_cycle["memAfter"].pop("noMemoryFeatures", None)
            if "memCooldown" in final_cycle:
                final_cycle["memCooldown"].pop("noMemoryFeatures", None)
            cycles.append(final_cycle)
        (device_dir / "cycles.jsonl").write_text(
            "".join(json.dumps(item) + "\n" for item in cycles), encoding="utf-8"
        )
        result = subprocess.run(
            [
                "node",
                str(BROWSER_MONITOR),
                "--report-only",
                "--device-config",
                str(config_path),
                "--output-dir",
                str(output_dir),
            ],
            cwd=ROOT,
            text=True,
            encoding="utf-8",
            capture_output=True,
            check=False,
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        return json.loads(
            (output_dir / "fleet-stability-verdict.json").read_text(encoding="utf-8")
        )

    def test_device_catalog_uses_unique_ports_and_default_scope_is_four_requested_devices(self):
        for port in ("COM4", "COM11", "COM15", "COM7", "COM16"):
            self.assertIn(f'Port = "{port}"', self.source)
        self.assertIn('[string[]]$Ports = @("COM4", "COM11", "COM15", "COM16")', self.source)
        self.assertIn('$devices = @($deviceCatalog | Where-Object', self.source)

    def test_monitor_discovers_post_deployment_sta_address_from_serial(self):
        self.assertIn('$device.Url = "http://$([string]$result.telemetry.ip)"', self.source)
        self.assertIn('$normalizedPorts', self.source)
        self.assertIn('Unknown device port(s)', self.source)

    def test_browser_long_run_covers_same_five_devices(self):
        expected = {
            "esp32c3-f4r0": "192.168.5.55",
            "esp32c6-f4r0": "192.168.5.19",
            "esp32-f4r0": "192.168.5.21",
            "esp32s3-f16r8": "192.168.5.22",
            "esp32s3-f8r0": "192.168.5.67",
        }
        for label, ip in expected.items():
            self.assertIn(f"label: '{label}', host: '{ip}'", self.browser_source)

    def test_browser_long_run_still_exercises_constrained_devices(self):
        self.assertIn("const HARD_SKIP_HEAP = RISK_GUARD_TRIGGER", self.browser_source)
        self.assertIn("const HARD_SKIP_MAX_ALLOC = 4096", self.browser_source)
        self.assertIn("const GENTLE_CYCLE_HEAP = 45000", self.browser_source)
        self.assertIn("const attemptRound = await browserRound(", self.browser_source)
        self.assertIn("gentle ? MENU_DELAY_GENTLE : MENU_DELAY_NORMAL", self.browser_source)
        self.assertNotIn("heapNow < LIGHT_CYCLE_HEAP", self.browser_source)

    def test_browser_long_run_accepts_isolated_output_directory(self):
        self.assertIn("else if (a === '--output-dir')", self.browser_source)
        self.assertIn("const OUT_DIR = OPTS.outputDir", self.browser_source)
        self.assertIn("assertFreshOutput()", self.browser_source)
        self.assertIn("--allow-existing-output", self.browser_source)

    def test_browser_monitor_help_documents_live_device_config(self):
        result = subprocess.run(
            ["node", str(BROWSER_MONITOR), "--help"],
            cwd=ROOT,
            text=True,
            encoding="utf-8",
            capture_output=True,
            check=False,
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("--device-config <json>", result.stdout)
        self.assertIn("label/ip/profile/domain/serial", result.stdout)
        self.assertIn("optional expectedMenus", result.stdout)
        self.assertIn("--viewport <width>x<height>", result.stdout)
        self.assertIn("default 1366x800", result.stdout)

    def test_browser_monitor_accepts_and_validates_viewport(self):
        self.assertIn("viewport: OPTS.viewport", self.browser_source)
        self.assertIn("viewport: { width: 1366, height: 800 }", self.browser_source)
        with tempfile.TemporaryDirectory() as temp_dir:
            temp = Path(temp_dir)
            for index, viewport in enumerate(("1440x900", "390x844")):
                result = subprocess.run(
                    [
                        "node",
                        str(BROWSER_MONITOR),
                        "--report-only",
                        "--viewport",
                        viewport,
                        "--output-dir",
                        str(temp / f"valid-{index}"),
                    ],
                    cwd=ROOT,
                    text=True,
                    encoding="utf-8",
                    capture_output=True,
                    check=False,
                )
                self.assertEqual(result.returncode, 0, result.stderr)

            for index, viewport in enumerate(("390", "319x844", "390x2161")):
                result = subprocess.run(
                    ["node", str(BROWSER_MONITOR), "--report-only", "--viewport", viewport],
                    cwd=ROOT,
                    text=True,
                    encoding="utf-8",
                    capture_output=True,
                    check=False,
                )
                self.assertNotEqual(result.returncode, 0, viewport)
                self.assertIn("--viewport", result.stderr)

    def test_browser_monitor_loads_and_filters_live_device_config(self):
        fleet = [
            {
                "label": "esp32s3-F16R8",
                "ip": "192.0.2.15",
                "profile": "unified",
                "domain": "fastbee-s3.local",
                "serial": "COM15",
            },
            {
                "label": "esp32c3-F4R0",
                "ip": "192.0.2.4",
                "profile": "unified",
                "domain": "",
                "serial": "COM4",
            },
        ]
        with tempfile.TemporaryDirectory() as temp_dir:
            temp = Path(temp_dir)
            config_path = temp / "fleet-live.json"
            # Windows PowerShell 5.1 writes UTF-8 with a BOM; the CLI must
            # accept that common deployment-report format.
            config_path.write_text("\ufeff" + json.dumps(fleet), encoding="utf-8")
            output_dir = temp / "report"
            result = subprocess.run(
                [
                    "node",
                    str(BROWSER_MONITOR),
                    "--report-only",
                    "--device-config",
                    str(config_path),
                    "--devices",
                    "esp32s3-F16R8",
                    "--output-dir",
                    str(output_dir),
                ],
                cwd=ROOT,
                text=True,
                encoding="utf-8",
                capture_output=True,
                check=False,
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            verdict = json.loads(
                (output_dir / "fleet-stability-verdict.json").read_text(encoding="utf-8")
            )
            self.assertEqual(verdict["devices"], ["esp32s3-F16R8"])
            report = (output_dir / "fleet-stability-report.md").read_text(encoding="utf-8")
            self.assertIn("esp32s3-F16R8", report)
            self.assertNotIn("esp32c3-F4R0", report)

    def test_browser_monitor_rejects_unknown_or_duplicate_device_filters(self):
        fleet = [
            {
                "label": "esp32s3-F16R8",
                "ip": "192.0.2.15",
                "profile": "unified",
                "domain": "",
                "serial": "COM15",
            },
            {
                "label": "esp32c3-F4R0",
                "ip": "192.0.2.4",
                "profile": "unified",
                "domain": "",
                "serial": "COM4",
            },
        ]
        with tempfile.TemporaryDirectory() as temp_dir:
            temp = Path(temp_dir)
            config_path = temp / "fleet-live.json"
            config_path.write_text(json.dumps(fleet), encoding="utf-8")
            cases = [
                ("esp32s3-F16R8,missing-device", "unknown label(s): missing-device"),
                ("esp32s3-F16R8,esp32s3-F16R8", "duplicate label(s): esp32s3-F16R8"),
            ]
            for index, (labels, expected_error) in enumerate(cases):
                with self.subTest(labels=labels):
                    result = subprocess.run(
                        [
                            "node",
                            str(BROWSER_MONITOR),
                            "--report-only",
                            "--device-config",
                            str(config_path),
                            "--devices",
                            labels,
                            "--output-dir",
                            str(temp / f"invalid-filter-{index}"),
                        ],
                        cwd=ROOT,
                        text=True,
                        encoding="utf-8",
                        capture_output=True,
                        check=False,
                    )
                    self.assertNotEqual(result.returncode, 0)
                    self.assertIn(expected_error, result.stderr)

    def test_fleet_example_does_not_hardcode_menu_intent_by_hardware_model(self):
        fleet = json.loads(FLEET_EXAMPLE.read_text(encoding="utf-8"))
        self.assertTrue(fleet)
        for device in fleet:
            self.assertNotIn("expectedMenus", device)

    def test_browser_monitor_menu_gate_rejects_missing_and_unexpected_pages(self):
        inactive = {
            "deviceControl": "disabled",
            "ruleScript": "disabled",
            "logViewer": "disabled",
            "userAdmin": "disabled",
        }
        with tempfile.TemporaryDirectory() as temp_dir:
            verdict = self._run_menu_report(
                Path(temp_dir), inactive, CORE_MENUS[:-1]
            )
            self.assertFalse(verdict["ok"])
            self.assertTrue(
                any("菜单集合不匹配" in reason and "features" in reason for reason in verdict["reasons"])
            )
            self.assertTrue(any("期望菜单未成功" in reason for reason in verdict["reasons"]))

        with tempfile.TemporaryDirectory() as temp_dir:
            verdict = self._run_menu_report(
                Path(temp_dir), inactive, CORE_MENUS + ["logs"]
            )
            self.assertFalse(verdict["ok"])
            self.assertTrue(
                any("菜单集合不匹配" in reason and "logs" in reason for reason in verdict["reasons"])
            )

    def test_browser_status_degradation_retries_and_missing_after_fail(self):
        for fields, expected in [
            ({"degraded": True}, "状态报告降级"),
            ({"attempts": 2}, "状态采样发生重试"),
            ({"freeHeap": None}, "活动期内部 DRAM 样本"),
        ]:
            with self.subTest(fields=fields), tempfile.TemporaryDirectory() as tmp:
                verdict = self._run_menu_report(Path(tmp), {}, CORE_MENUS, after_fields=fields)
                self.assertFalse(verdict["ok"])
                self.assertIn(expected, str(verdict["reasons"]))

    def test_browser_internal_memory_and_complete_body_timing(self):
        script = r"""
import assert from 'node:assert/strict';
import http from 'node:http';
import { continuousSampleWindow, statusMemory, timedFetch } from './test/browser/fleet-stability-monitor.mjs';
const first = {cycle:1, clockOrigin:100, sampleMs:15.9, mem:{}};
const last = {...first, cycle:2, sampleMs:28800015.8};
assert.equal(continuousSampleWindow([first,last]), 28799999);
for (const change of [{clockOrigin:101}, {sampleMs:1}, {cycle:3}, {mem:{error:'failed'}}, {sampleMs:null}]) {
    assert.equal(continuousSampleWindow([first,{...last,...change}]), null);
}
const old = statusMemory({freeHeap: 90123, memory: {heapMaxAlloc: 56789}});
assert.equal(old.heapFree, 90123);
assert.equal(old.heapMaxAlloc, 56789);
for (const key of ['freeHeap','maxAlloc','uptime','noMemoryFeatures','degraded']) assert.equal(old[key], null);
const current = statusMemory({degraded:false, memoryDegradation:{active:true},
    memory:{dram8Free:0,dram8Largest:'2048'}, features:{screen:'no-memory'}});
assert.equal(current.freeHeap, 0);
assert.equal(current.maxAlloc, null);
assert.equal(current.degraded, true);
assert.equal(current.noMemoryFeatures, 1);
const server = http.createServer((req,res) => {
    res.writeHead(200, {'Content-Length': req.url === '/partial' ? 8 : 2, Connection:'close'});
    res.write('{');
    setTimeout(() => res.end('}'), 150);
});
await new Promise(done => server.listen(0, '127.0.0.1', done));
try {
    const url = 'http://127.0.0.1:' + server.address().port;
    const full = await timedFetch(url, 3000, {requireJson:true});
    assert.equal(full.ok, true);
    assert.ok(full.rtt >= 130 && full.headersMs < full.rtt);
    const partial = await timedFetch(url+'/partial', 3000, {requireJson:true});
    assert.equal(partial.ok, false);
    assert.equal(partial.status, 200);
} finally {server.close();}
"""
        with tempfile.TemporaryDirectory() as temp:
            result = subprocess.run(
                ["node", "--input-type=module", "-e", script, "--", "--output-dir", temp],
                cwd=ROOT, capture_output=True, text=True, timeout=20,
            )
            self.assertEqual(result.returncode, 0, result.stderr)

    def test_browser_monitor_menu_gate_accepts_different_feature_sets(self):
        feature_sets = [
            (
                {
                    "deviceControl": "disabled",
                    "ruleScript": "disabled",
                    "logViewer": "disabled",
                    "userAdmin": "disabled",
                },
                CORE_MENUS,
            ),
            (
                {
                    "deviceControl": "active",
                    "ruleScript": "active",
                    "logViewer": "active",
                    "userAdmin": "active",
                },
                CORE_MENUS[:-1] + OPTIONAL_MENUS + ["features"],
            ),
        ]
        for feature_states, visible_menus in feature_sets:
            with self.subTest(feature_states=feature_states), tempfile.TemporaryDirectory() as temp_dir:
                verdict = self._run_menu_report(
                    Path(temp_dir), feature_states, visible_menus
                )
                self.assertTrue(verdict["ok"], verdict["reasons"])

    def test_browser_monitor_explicit_menu_contract_rejects_runtime_degradation(self):
        inactive = {
            "deviceControl": "no-memory",
            "ruleScript": "no-memory",
            "logViewer": "no-memory",
            "userAdmin": "no-memory",
        }
        with tempfile.TemporaryDirectory() as temp_dir:
            temp = Path(temp_dir)
            verdict = self._run_menu_report(
                temp,
                inactive,
                CORE_MENUS,
                expected_menus=ALL_MENUS,
            )
            self.assertFalse(verdict["ok"])
            mismatch = next(
                reason for reason in verdict["reasons"] if "菜单集合不匹配" in reason
            )
            for menu in OPTIONAL_MENUS:
                self.assertIn(menu, mismatch)
            report = (temp / "report" / "fleet-stability-report.md").read_text(
                encoding="utf-8"
            )
            self.assertIn("总体期望菜单通过率：**63.6%**（7/11）", report)
        self.assertIn(
            "const expectedMenus = Array.isArray(dev.expectedMenus)",
            self.browser_source,
        )
        self.assertIn(
            ": expectedMenusFromFeatureStates(rec.mem?.featureStates)",
            self.browser_source,
        )
        self.assertIn(
            "expectedMenus: Array.isArray(d.expectedMenus) ? d.expectedMenus : null",
            self.browser_source,
        )

    def test_screen_panel_menu_is_required_only_when_enabled(self):
        for state, visible, passed in [
            ("active", CORE_MENUS + ["screen-panel"], True),
            ("active", CORE_MENUS, False),
            ("disabled", CORE_MENUS, True),
            ("disabled", CORE_MENUS + ["screen-panel"], False),
        ]:
            with self.subTest(state=state, visible=visible), tempfile.TemporaryDirectory() as folder:
                verdict = self._run_menu_report(Path(folder), {"screenPanel": state}, visible)
                self.assertEqual(verdict["ok"], passed, verdict["reasons"])

    def test_explicit_screen_menu_contract_survives_runtime_degradation(self):
        expected = CORE_MENUS + ["screen-panel"]
        for visible, passed in [(expected, True), (CORE_MENUS, False)]:
            with self.subTest(visible=visible), tempfile.TemporaryDirectory() as folder:
                verdict = self._run_menu_report(
                    Path(folder), {"screenPanel": "disabled"}, visible,
                    expected_menus=expected,
                )
                self.assertEqual(verdict["ok"], passed, verdict["reasons"])

    def test_browser_monitor_rejects_invalid_expected_menu_contracts(self):
        invalid_contracts = [
            ([], "expectedMenus must be a non-empty array"),
            ("dashboard", "expectedMenus must be a non-empty array"),
            (["dashboard", 42], "expectedMenus must contain only non-empty strings"),
            (["dashboard", "not-a-menu"], "expectedMenus contains unknown menu 'not-a-menu'"),
            (["dashboard", "dashboard"], "expectedMenus contains duplicate menu 'dashboard'"),
        ]
        with tempfile.TemporaryDirectory() as temp_dir:
            temp = Path(temp_dir)
            for index, (expected_menus, expected_error) in enumerate(invalid_contracts):
                with self.subTest(expected_menus=expected_menus):
                    config_path = temp / f"invalid-menus-{index}.json"
                    config_path.write_text(
                        json.dumps(
                            [
                                {
                                    "label": f"menu-device-{index}",
                                    "ip": f"192.0.2.{index + 1}",
                                    "profile": "unified",
                                    "domain": "",
                                    "serial": f"COM{index + 1}",
                                    "expectedMenus": expected_menus,
                                }
                            ]
                        ),
                        encoding="utf-8",
                    )
                    result = subprocess.run(
                        [
                            "node",
                            str(BROWSER_MONITOR),
                            "--report-only",
                            "--device-config",
                            str(config_path),
                            "--output-dir",
                            str(temp / f"invalid-menu-report-{index}"),
                        ],
                        cwd=ROOT,
                        text=True,
                        encoding="utf-8",
                        capture_output=True,
                        check=False,
                    )
                    self.assertNotEqual(result.returncode, 0)
                    self.assertIn(expected_error, result.stderr)

    def test_browser_report_shows_no_memory_recovery_before_and_after_round(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            temp = Path(temp_dir)
            verdict = self._run_menu_report(
                temp,
                None,
                ["dashboard", "device"],
                no_memory_before=4,
                no_memory_after=0,
            )
            self.assertFalse(verdict["ok"])
            self.assertTrue(
                any("no-memory 峰值 4" in reason for reason in verdict["reasons"])
            )
            report = (temp / "report" / "fleet-stability-report.md").read_text(
                encoding="utf-8"
            )
            self.assertIn("周期前最新 **4**（峰值 4）", report)
            self.assertIn("周期后最终 **0**（峰值 0）", report)
            self.assertIn("4 → 0（已恢复）", report)

    def test_browser_report_keeps_legacy_cycles_without_after_sample_readable(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            temp = Path(temp_dir)
            verdict = self._run_menu_report(
                temp,
                None,
                ["dashboard", "device"],
                no_memory_before=3,
                include_mem_after=False,
            )
            self.assertFalse(verdict["ok"])
            self.assertTrue(
                any("no-memory 峰值 3" in reason for reason in verdict["reasons"])
            )
            report = (temp / "report" / "fleet-stability-report.md").read_text(
                encoding="utf-8"
            )
            self.assertIn("周期前最新 **3**（峰值 3）", report)
            self.assertIn("周期后最终 无采样", report)
            self.assertNotIn("最新成对采样", report)

    def test_browser_report_does_not_use_stale_no_memory_samples_as_latest(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            temp = Path(temp_dir)
            verdict = self._run_menu_report(
                temp,
                None,
                ["dashboard", "device"],
                no_memory_before=3,
                no_memory_after=1,
                append_missing_final_cycle=True,
            )
            self.assertFalse(verdict["ok"])
            report = (temp / "report" / "fleet-stability-report.md").read_text(
                encoding="utf-8"
            )
            self.assertIn("周期前最新 无采样（历史峰值 3）", report)
            self.assertIn("周期后最终 无采样（历史峰值 1）", report)
            self.assertNotIn("最新成对采样", report)

    def test_browser_monitor_keeps_legacy_menu_reports_readable(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            verdict = self._run_menu_report(
                Path(temp_dir),
                None,
                ["dashboard", "device"],
                legacy_round_fields=True,
            )
            self.assertTrue(verdict["ok"], verdict["reasons"])

    def test_browser_monitor_rejects_invalid_hostname_and_empty_output_slug(self):
        invalid_entries = [
            {
                "label": "valid-label",
                "ip": "192.0.2.15",
                "profile": "unified",
                "domain": "bad host.local",
                "serial": "COM15",
            },
            {
                "label": "---",
                "ip": "192.0.2.16",
                "profile": "unified",
                "domain": "fastbee.local",
                "serial": "COM16",
            },
        ]
        expected_errors = ["domain must be a valid hostname", "label must contain an ASCII letter or digit"]
        with tempfile.TemporaryDirectory() as temp_dir:
            temp = Path(temp_dir)
            for index, (entry, expected_error) in enumerate(zip(invalid_entries, expected_errors)):
                config_path = temp / f"invalid-{index}.json"
                config_path.write_text(json.dumps([entry]), encoding="utf-8")
                result = subprocess.run(
                    [
                        "node",
                        str(BROWSER_MONITOR),
                        "--report-only",
                        "--device-config",
                        str(config_path),
                        "--output-dir",
                        str(temp / f"report-{index}"),
                    ],
                    cwd=ROOT,
                    text=True,
                    encoding="utf-8",
                    capture_output=True,
                    check=False,
                )
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(expected_error, result.stderr)

    def test_browser_monitor_does_not_mislabel_ip_as_mdns(self):
        self.assertIn("const hostVia =", self.browser_source)
        self.assertIn("? 'ip' : 'mdns'", self.browser_source)
        self.assertIn("new Map([", self.browser_source)

    def test_browser_monitor_credentials_can_be_overridden(self):
        self.assertIn("process.env.FASTBEE_WEB_USERNAME", self.browser_source)
        self.assertIn("process.env.FASTBEE_WEB_PASSWORD", self.browser_source)

    def test_browser_monitor_waits_for_cookie_session_restoration(self):
        probe = self.browser_source.index("const sessionProbePromise = page.waitForResponse")
        navigation = self.browser_source.index("await page.goto(`${base}/`", probe)
        decision = self.browser_source.index("const needLogin = sessionValid ? false", navigation)
        self.assertLess(probe, navigation)
        self.assertLess(navigation, decision)
        self.assertIn("payload?.data?.sessionValid", self.browser_source)
        self.assertIn("await sessionProbePromise", self.browser_source)

    def test_browser_monitor_revokes_its_session_when_context_closes(self):
        self.assertIn("const ensureContext = async (base)", self.browser_source)
        self.assertIn("contextBase = base", self.browser_source)
        self.assertIn("`${logoutBase}/api/auth/logout`", self.browser_source)
        self.assertIn("await closingContext.close()", self.browser_source)

    def test_browser_report_describes_the_selected_scope(self):
        self.assertIn("FastBee 舰队 Web 稳定性测试报告", self.browser_source)
        self.assertIn("所选设备的在线、登录、全部可见菜单", self.browser_source)
        self.assertNotIn("五台设备在线、登录、全部可见菜单", self.browser_source)

    def test_browser_monitor_records_4xx_and_clears_watchdog(self):
        self.assertIn("resp.status() >= 400", self.browser_source)
        self.assertIn("if (closing) return", self.browser_source)
        self.assertIn("if (watchdog) clearTimeout(watchdog)", self.browser_source)
        self.assertIn("await runOnce.catch(() => {})", self.browser_source)

    def test_browser_monitor_blocks_unknown_writes_and_requires_main_styles(self):
        for contract in (
            "isReadOnlyBatch",
            "isReadOnlyMotorStatus",
            "await page.route('**/*'",
            "route.abort('blockedbyclient')",
            "serviceWorkers: 'block'",
            "waitForMainShellStyles(page)",
            "blockedMutations",
            "mainShellStyleFailures",
        ):
            with self.subTest(contract=contract):
                self.assertIn(contract, self.browser_source)

        style_check = self.browser_source.index("const style = await waitForMainShellStyles(page)")
        login_success = self.browser_source.index("round.login.ok = true", style_check)
        self.assertLess(style_check, login_success)

    def test_browser_report_rejects_blocked_write_and_missing_main_style(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            verdict = self._run_menu_report(
                Path(temp_dir),
                {"deviceControl": "disabled", "ruleScript": "disabled", "logViewer": "disabled", "userAdmin": "disabled"},
                CORE_MENUS,
                blocked_mutations=[{"method": "POST", "route": "/api/modbus/motor/control", "scope": "device"}],
                style_failures=[{"issues": ["main CSS rule count too small: 0"], "ruleCount": 0}],
            )
            self.assertFalse(verdict["ok"])
            self.assertTrue(any("阻断未知 API 写请求 1 次" in reason for reason in verdict["reasons"]))
            self.assertTrue(any("主框架样式未生效 1 次" in reason for reason in verdict["reasons"]))

    def test_browser_monitor_ignores_only_expected_browser_noise(self):
        self.assertIn("expectedSessionProbe", self.browser_source)
        self.assertIn("/api/auth/session", self.browser_source)
        cancellation = (ROOT / "scripts/lib/menu-cancellation-evidence.mjs").read_text(encoding="utf-8")
        self.assertIn("reason !== 'net::ERR_ABORTED'", cancellation)
        self.assertIn("now <= navigation.until", cancellation)
        self.assertIn("NAVIGATION_ABORT_WINDOW_MS", self.browser_source)
        self.assertIn("const NAVIGATION_ABORT_WINDOW_MS = 10_000", self.browser_source)
        self.assertIn("const requestGenerations = new WeakMap()", self.browser_source)
        self.assertIn("requestGeneration < generation", cancellation)
        self.assertIn("requestGenerations.set(req, pageGeneration);", self.browser_source)
        self.assertIn("['fetch', 'xhr', 'eventsource'].includes(req.resourceType())", self.browser_source)
        self.assertIn("url.startsWith(`${base}/api/`)", self.browser_source)
        self.assertIn("ignoredNavigationAborts", self.browser_source)
        self.assertIn("round.httpErrors.push", self.browser_source)

    def test_browser_monitor_rejects_empty_or_invalid_json_success(self):
        self.assertIn("error: 'empty response body'", self.browser_source)
        self.assertIn("error: 'invalid JSON response'", self.browser_source)
        self.assertIn("{ requireJson: true }", self.browser_source)

    def test_browser_monitor_preserves_transient_failures_and_end_uptime(self):
        self.assertIn("transientFailures.push", self.browser_source)
        self.assertIn("const probeRetries =", self.browser_source)
        self.assertIn("rec.browserRetries++", self.browser_source)
        self.assertIn("observeUptime(memAfter, rec, cycle)", self.browser_source)
        self.assertIn("observeUptime(memCooldown, rec, cycle)", self.browser_source)

    def test_browser_monitor_separates_active_and_cooldown_memory_gates(self):
        self.assertIn("const ACTIVE_MIN_HEAP = RISK_GUARD_TRIGGER", self.browser_source)
        self.assertIn("const ACTIVE_MIN_MAX_ALLOC = HARD_SKIP_MAX_ALLOC", self.browser_source)
        self.assertIn("const MEMORY_COOLDOWN_MS = 30_000", self.browser_source)
        self.assertIn("await dropContext();\n        await sleep(MEMORY_COOLDOWN_MS);", self.browser_source)
        self.assertIn("rec.memCooldown = memCooldown", self.browser_source)
        self.assertIn("Math.min(...s.activeHeaps) < ACTIVE_MIN_HEAP", self.browser_source)
        self.assertIn("Math.min(...s.heaps) < ACCEPT_MIN_HEAP", self.browser_source)

    def test_browser_monitor_rejects_empty_or_invalid_json_payloads(self):
        self.assertIn("error: 'empty response body'", self.browser_source)
        self.assertIn("error: 'invalid JSON response'", self.browser_source)
        self.assertIn("{ requireJson: true }", self.browser_source)
        self.assertIn(
            "error: r.error || (r.status ? `HTTP ${r.status}` : 'request failed')",
            self.browser_source,
        )

    def test_browser_monitor_enforces_duration_and_strict_exit(self):
        self.assertIn("else if (a === '--min-duration-hours')", self.browser_source)
        self.assertIn("s.windowMs < requiredWindowMs", self.browser_source)
        self.assertIn("const workerResults = await Promise.allSettled", self.browser_source)
        self.assertIn("const workerErrors = collectWorkerErrors(workerResults, DEVICES_ACTIVE)", self.browser_source)
        self.assertIn("export function collectWorkerErrors", self.browser_source)
        self.assertIn("export function finalizeMonitorRun", self.browser_source)
        self.assertIn(
            "generateReport(workerErrors, { finalReport: true, snapshot: false })",
            self.browser_source,
        )
        self.assertIn("const runState = finalizeMonitorRun", self.browser_source)
        self.assertIn("process.exitCode = 2", self.browser_source)
        self.assertIn("fleet-stability-verdict.json", self.browser_source)

    def test_browser_monitor_bounds_private_http_evidence_and_identifies_process(self):
        source = r'''
import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import {captureHttpError, monitorProcessMetadata} from './test/browser/fleet-stability-monitor.mjs';
const privateDirectory = fs.mkdtempSync(path.join(os.tmpdir(), 'fastbee-http-evidence-'));
const response = {
  status: () => 503,
  url: () => 'http://device.local/api/logs?token=secret-query',
  request: () => ({method: () => 'GET'}),
  headers: () => ({}),
  text: async () => '{"error":"Log file is busy","password":"secret-value"}' + 'x'.repeat(100),
};
const publicError = await captureHttpError(response, {maxBytes: 48, privateDirectory});
assert.equal(publicError, '503 GET /api/logs HTTP_503');
assert.ok(!publicError.includes('secret'));
assert.ok(!publicError.includes('Log file is busy'));
const privateFiles = fs.readdirSync(privateDirectory);
assert.equal(privateFiles.length, 1);
const privateRaw = fs.readFileSync(path.join(privateDirectory, privateFiles[0]), 'utf8');
assert.ok(privateRaw.includes('Log file is busy'));
assert.ok(!privateRaw.includes('x'.repeat(100)));
const running = monitorProcessMetadata(false);
const reportOnly = monitorProcessMetadata(true);
assert.equal(running.pid, process.pid);
assert.equal(running.reportOnly, false);
assert.equal(reportOnly.reportOnly, true);
assert.ok(!Number.isNaN(Date.parse(running.startedAt)));
assert.ok(!Number.isNaN(Date.parse(reportOnly.startedAt)));
console.log('bounded private HTTP evidence and process metadata passed');
'''
        result = subprocess.run(
            ["node", "--input-type=module", "--eval", source],
            cwd=ROOT,
            text=True,
            encoding="utf-8",
            capture_output=True,
            check=False,
            timeout=20,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_browser_monitor_rejected_worker_injection_forces_failure_exit(self):
        source = r'''
import assert from 'node:assert/strict';
import {collectWorkerErrors, finalizeMonitorRun} from './test/browser/fleet-stability-monitor.mjs';
const errors = collectWorkerErrors([
  {status: 'rejected', reason: new Error('synthetic worker crash')},
  {status: 'fulfilled', value: undefined},
], [{label: 'synthetic-device'}, {label: 'healthy-device'}]);
assert.equal(errors.length, 1);
assert.ok(errors[0].startsWith('synthetic-device: worker '));
assert.deepEqual(JSON.parse(errors[0].slice('synthetic-device: worker '.length)),
  {errorType: 'Error', phase: 'worker', safeCode: 'OBSERVER_ERROR'});
assert.ok(!errors[0].includes('synthetic worker crash'));
assert.deepEqual(finalizeMonitorRun({stopRequested: false, workerErrors: errors}), {finished: false, exitCode: 2});
assert.deepEqual(finalizeMonitorRun({stopRequested: false, workerErrors: []}), {finished: true, exitCode: 0});
console.log('worker failure contract passed');
'''
        result = subprocess.run(
            ["node", "--input-type=module", "--eval", source],
            cwd=ROOT,
            text=True,
            encoding="utf-8",
            capture_output=True,
            check=False,
            timeout=20,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_browser_monitor_requires_core_menus_and_memory_health(self):
        self.assertIn("['dashboard', 'device']", self.browser_source)
        self.assertIn("ACCEPT_MIN_HEAP", self.browser_source)
        self.assertIn("ACCEPT_MIN_MAX_ALLOC", self.browser_source)
        self.assertIn("heapTrendDrop", self.browser_source)

    def test_browser_report_grade_reflects_failed_heap_gate(self):
        grade_start = self.browser_source.index("let grade = 'A（稳定）'")
        grade_end = self.browser_source.index("L.push(`**综合评级", grade_start)
        grade_block = self.browser_source[grade_start:grade_end]
        self.assertIn("Math.min(...s.heaps) < ACCEPT_MIN_HEAP", grade_block)
        heap_gate = grade_block.index("Math.min(...s.heaps) < ACCEPT_MIN_HEAP")
        risk_grade = grade_block.index("grade = 'C（有明显风险）'", heap_gate)
        basic_grade = grade_block.index("grade = 'B（基本稳定，存在间歇性问题）'", risk_grade)
        self.assertLess(heap_gate, risk_grade)
        self.assertLess(risk_grade, basic_grade)

    def test_serial_snapshot_precedes_http_probes(self):
        loop = self.source.index("while (-not $script:durationComplete")
        serial = self.source.index("Invoke-SerialSnapshot -Cycle", loop)
        http = self.source.index("if (-not $NoHttp)", loop)
        self.assertLess(serial, http)

    def test_serial_d6_coverage_preserves_gaps_and_never_splices_windows(self):
        import shutil
        shell = shutil.which("pwsh") or shutil.which("powershell")
        if not shell:
            self.skipTest("PowerShell required for serial coverage replay")
        definitions = self.source[self.source.index("function Get-SerialCoverage"):
                                  self.source.index("function Get-HttpDeviceSummaries")]
        clean = dict(summaries=145, validGroups=145, incompleteGroups=0, badFrames=0,
                     skips={}, minHwmBytes=512, unknownOwnerRows=1, eventsOmitted=0,
                     timingAvailable=True, minGapMs=600000, maxGapMs=600000,
                     wallMinGapMs=600000, wallMaxGapMs=600000, wallSpanMs=86400000,
                     wallGapsOver600s=0, wallGapsUnder300s=0, bootMarkers=0,
                     gapsOver600s=0, gapsUnder300s=0, validSpanMs=86400000, continuous24h=True)
        half = dict(clean, validSpanMs=43200000, wallSpanMs=43200000, summaries=73, validGroups=73, continuous24h=False)
        gap = dict(clean, badFrames=1, badFrameMissingPrefix=1, gateSamples=12, gateChanges=2,
                   maxGapMs=720625, minGapMs=360000, gapsOver600s=1,
                   wallMaxGapMs=720626, wallGapsOver600s=1)
        broken = dict(clean, validGroups=144, incompleteGroups=1, observedMinimumBytes=400, skips={"CAPTURE_BUSY": 1})
        legacy = dict(summaries=2, skips={}, minHwmBytes=0)
        fixtures = [("COM99", half), ("COM99", half), ("COM98", gap), ("COM98", broken),
                    ("COM97", clean), ("COM96", legacy), ("COM96", {}),
                    ("COM94", dict(clean, minHwmBytes=511)), ("COM93", dict(clean, wallSpanMs=None)),
                    ("COM93", dict(clean, wallMaxGapMs=600001)), ("COM93", dict(clean, bootMarkers=1)),
                    ("COM93", dict(clean, gateEventsOmitted=1)),
                    ("COM93", dict(clean, gateOutputFailures=1, gateFlagMask=4))]
        with tempfile.TemporaryDirectory() as tmp:
            script = Path(tmp) / "serial-coverage.ps1"
            script.write_text(definitions + """
$ErrorActionPreference = 'Stop'
$devices = foreach ($n in 99,98,97,96,95,94,93) { [pscustomobject]@{Port="COM$n"} }
$serialPath = Join-Path $PSScriptRoot 'serial.jsonl'
@(Get-SerialCoverage) | ConvertTo-Json -Depth 5 -Compress
""", encoding="utf-8-sig")
            (Path(tmp) / "serial.jsonl").write_text("".join(
                json.dumps(dict(port=port, status="failed" if port == "COM94" else "success",
                                telemetry=dict(taskStack=stack, staMatched=True, staCoverage=True, staReports=2881))) + "\n"
                for port, stack in fixtures), encoding="utf-8")
            replay = subprocess.run([shell, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(script)],
                                    check=True, capture_output=True, text=True, timeout=20)
        rows = {entry["port"]: entry for entry in json.loads(replay.stdout)}
        self.assertEqual(43200000, rows["COM99"]["d6LongestObservedSpanMs"])
        self.assertEqual(43200000, rows["COM99"]["d6LongestObservedWallSpanMs"])
        self.assertEqual(0, rows["COM99"]["d6Continuous24hWindows"])
        self.assertEqual(2, rows["COM99"]["d6UnknownOwnerRows"])
        self.assertEqual(720625, rows["COM98"]["d6MaxGapMs"])
        self.assertEqual(720626, rows["COM98"]["d6WallMaxGapMs"])
        self.assertEqual(1, rows["COM98"]["d6BadFrameMissingPrefix"])
        self.assertEqual(12, rows["COM98"]["d6GateSamples"])
        self.assertEqual(2, rows["COM98"]["d6GateChanges"])
        for key in ("d6BadFrames", "d6IncompleteGroups", "d6Skips", "d6GapsOver600s", "d6WallGapsOver600s"):
            self.assertEqual(1, rows["COM98"][key])
        self.assertEqual(0, rows["COM98"]["d6Continuous24hWindows"])
        self.assertEqual(1, rows["COM98"]["d6Below512Windows"])
        self.assertEqual(400, rows["COM98"]["d6ObservedMinimumBytes"])
        self.assertEqual(1, rows["COM97"]["d6Continuous24hWindows"])
        self.assertEqual(0, rows["COM96"]["d6MinHwmBytes"])
        self.assertEqual(2, rows["COM96"]["windowsWithoutD6Timing"])
        self.assertEqual(2, rows["COM96"]["windowsWithoutD6GroupChecks"])
        self.assertEqual(1, rows["COM96"]["windowsWithoutD6"])
        self.assertIsNone(rows["COM96"]["d6MaxGapMs"])
        self.assertIsNone(rows["COM95"]["d6MinHwmBytes"])
        self.assertEqual(1, rows["COM94"]["d6Below512Windows"])
        self.assertEqual(1, rows["COM94"]["d6Continuous24hWindows"])
        self.assertEqual(1, rows["COM93"]["windowsWithoutD6WallTiming"])
        self.assertEqual(1, rows["COM93"]["d6BootMarkers"])
        self.assertEqual(1, rows["COM93"]["d6GateEventsOmitted"])
        self.assertEqual(4, rows["COM93"]["d6GateFlagMask"])
        self.assertEqual(0, rows["COM93"]["d6Continuous24hWindows"])

    def test_d6_failure_receipt_checks_inputs_and_preserves_reader_failure(self):
        import shutil
        shell = shutil.which("pwsh") or shutil.which("powershell")
        if not shell:
            self.skipTest("PowerShell required")
        definitions = self.source[self.source.index("function Get-D6InputHashes"):
                                  self.source.index("function Update-DeviceHttpScopes")]
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp") as tmp:
            script = Path(tmp) / "fixture.ps1"
            script.write_text(definitions + r"""
$ErrorActionPreference = 'Stop'
$projectRoot = $runDir = $PSScriptRoot
$fleetPath = Join-Path $runDir 'fleet'
New-Item -Type Directory -Path (Join-Path $runDir 'scripts') | Out-Null
Set-Content -LiteralPath (Join-Path $runDir 'scripts/test-device-health.js') -Value 'fixture'
$NoMqtt = $NoHttp = $PinIdentity = $pinnedSerialOnly = $true
function Write-Event { param($Event) }
function Assert-MonitorUsbIdentity { param($Device) }
function Invoke-BoundCapture {
    param($Device, $Arguments)
    Set-Content -LiteralPath $jsonPath -Value '{}'
    if ($Cycle -eq 2) { Set-Content -LiteralPath $fleetPath -Value 'changed'; return 0 }
    if ($Cycle -eq 3) { throw 'usb' }
    return 1
}
foreach ($n in 1..3) {
    Set-Content -LiteralPath $fleetPath -Value 'private-fixture'
    try { Invoke-SerialSnapshot $n @([pscustomobject]@{Port='COM99'}) | Out-Null }
    catch { if ($_.Exception.Message -notin @('usb', 'Missing or unexpected port in serial capture.')) { throw } }
}
""", encoding="utf-8-sig")
            subprocess.run([shell, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(script)],
                           check=True, capture_output=True, timeout=15)
            receipts = [json.loads(p.read_text(encoding="utf-8-sig"))
                        for p in sorted(Path(tmp).glob("*.receipt.json"))]
            self.assertEqual([1, 0, None], [r["childExit"] for r in receipts])
            self.assertEqual([True, False, True], [r["inputUnchanged"] for r in receipts])
            self.assertNotIn("private-fixture", json.dumps(receipts))
            for receipt in receipts:
                self.assertFalse(receipt["completed"])
                self.assertEqual(64, len(receipt["resultSha256"]))

    def test_bound_capture_passes_private_address_only_to_the_expected_child(self):
        import shutil
        shell = shutil.which("pwsh") or shutil.which("powershell")
        if not shell:
            self.skipTest("PowerShell required")
        definitions = self.source[self.source.index("function Invoke-BoundCapture"):
                                  self.source.index("function Invoke-SerialSnapshot")]
        with tempfile.TemporaryDirectory() as tmp:
            script = Path(tmp) / "parent.ps1"
            (Path(tmp) / "child fixture.js").write_text("""
const ok = process.env.FASTBEE_EXPECTED_STA === "192.0.2.33" &&
    process.argv.slice(2).join(" ") === "--port COM99 --watch-parent";
console.log(process.env.FASTBEE_EXPECTED_STA);
process.exit(ok ? 0 : 1);
""", encoding="utf-8")
            script.write_text(definitions + """
$ErrorActionPreference = 'Stop'
$projectRoot = $PSScriptRoot
$serialSeconds = 2
$script:checks = 0
function Assert-MonitorUsbIdentity { param($Device)
    if ($Device.Port -ne 'COM99') { throw 'unexpected port' }
    $script:checks++
}
$env:FASTBEE_EXPECTED_STA = 'parent'
$device = [pscustomobject]@{Port='COM99';Url='http://192.0.2.33'}
$rc = Invoke-BoundCapture $device @('child fixture.js','--port','COM99')
@($rc,$script:checks,$env:FASTBEE_EXPECTED_STA) | ConvertTo-Json
""", encoding="utf-8-sig")
            result = subprocess.run([shell, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(script)],
                                    check=True, capture_output=True, timeout=15)
        self.assertEqual([0, 2, "parent"], json.loads(result.stdout))

    def test_monitor_requires_fresh_dual_clock_coverage_per_selected_channel(self):
        import shutil
        shell = shutil.which("pwsh") or shutil.which("powershell")
        if not shell:
            self.skipTest("PowerShell required")
        definitions = self.source[self.source.index("function Add-MonitorSample"):
                                  self.source.index("function Test-HttpRowOperational")]
        with tempfile.TemporaryDirectory() as tmp:
            script = Path(tmp) / "coverage.ps1"
            script.write_text(definitions + """
$ErrorActionPreference = 'Stop'
$devices = @([pscustomobject]@{Port='COM99'})
$httpChecks = @([pscustomobject]@{Name='health'})
$script:requiredDurationSeconds = 600
$script:cycleCount = 2
$script:resumeCount = 0
$r = foreach ($case in 'ok','sleep','missing','gap','wall','resume','reversed') {
    $script:sampleSpans = @{}
    Add-MonitorSample COM99/serial 1 1
    Add-MonitorSample COM99/health 2 2
    if ($case -ne 'sleep') { Add-MonitorSample COM99/serial 601 601 }
    if ($case -notin 'missing','sleep') {
        Add-MonitorSample COM99/health $(if ($case -eq 'gap') {603} else {602}) $(if ($case -eq 'wall') {601} elseif ($case -eq 'reversed') {1} else {602})
    }
    $script:resumeCount = [int]($case -eq 'resume')
    Test-MonitorCoverage @()
}
$r | ConvertTo-Json
""", encoding="utf-8-sig")
            result = subprocess.run([shell, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(script)],
                                    check=True, capture_output=True, timeout=15)
        self.assertEqual([True] + [False] * 6, json.loads(result.stdout))

    def test_read_only_monitor_body_failures_and_recovery(self):
        import gzip
        import shutil
        import threading
        from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

        shell = shutil.which("pwsh") or shutil.which("powershell")
        curl = shutil.which("curl.exe") or shutil.which("curl")
        if not shell or not curl:
            self.skipTest("PowerShell and curl needed for HTTP probe replay")
        status = b'{"success":true,"data":{"uptime":42,"ipAddress":"127.0.0.1","degraded":false}}'
        pinned = status[:-2] + (b',"macAddress":"02:00:00:00:12:34","memory":'
                                b'{"guardLevel":"NORMAL","dram8Free":34000,"dram8Largest":18000}}}')
        health = b'{"success":true,"data":{"timestamp":23,"status":"healthy","memory":{"critical":false}}}'
        index = b'<!DOCTYPE html><html><body><h1 id="login-title">Test</h1></body></html>'
        # No production fleet, serial reader, login or device access.
        cases = [
            ("api-health", 200, health, "", ""),
            ("api-status", 200, status, "", ""),
            ("web-root", 200, gzip.compress(index), "gzip", ""),
            ("api-status", 200, b"", "", "invalid-api-body"),
            ("api-health", 200, b'{"success":true', "", "invalid-api-body"),
            ("api-health", 200, b'{"success":false}', "", "invalid-api-body"),
            ("api-status", 200, b'{"success":true,"data":{}}', "", "invalid-api-body"),
            ("api-status", 200, status.replace(b"42", b'"42"'), "", "invalid-api-body"),
            ("api-status", 200, status.replace(b".1\"", b".2\""), "", "invalid-api-body"),
            ("api-health", 200, health[:-1] + b',"bad":"\xff"}', "", "invalid-utf8"),
            ("api-health", 200, health.replace(b'false', b'true'), "", "device-degraded"),
            ("api-status", 200, status.replace(b'false', b'true'), "", "device-degraded"),
            ("web-root", 200, index[:-12], "", "invalid-web-body"),
            ("web-root", 200, b"<html>setup</html>", "", "invalid-web-body"),
            ("api-status", 206, status, "", "http-206"),
            ("api-health", 503, b'{"code":503,"retryAfter":5,"message":"low memory"}', "", "http-503-controlled"),
            ("api-status", 200, status, "short", "partial-response"),
            ("api-health", 302, b"", "redirect", "http-302"),
            ("api-status", 200, status, "", ""),
            ("api-status", 200, status[:-2] + b',"features":{"example":"no-memory"}}}', "", "device-degraded"),
            ("api-status", 200, status, "stall", "host-deadline"),
            ("api-status", 200, pinned.replace(b":34", b":33"), "", "identity-mismatch"),
            ("api-status", 200, status, "", "identity-mismatch"),
            ("api-status", 200, pinned.replace(b'dram8Free', b'freeHeap'), "", "missing-internal-memory"),
            ("api-status", 200, pinned, "", ""),
        ]
        release_stall = threading.Event()

        class Probe(BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def do_GET(self):
                i = int(self.path.strip("/"))
                _, code, body, encoding, _ = cases[i]
                self.send_response(code)
                if encoding == "redirect":
                    self.send_header("Location", "/0")
                if encoding == "gzip":
                    self.send_header("Content-Encoding", "gzip")
                self.send_header("Content-Length", str(len(body) + int(encoding == "short")))
                self.end_headers()
                if encoding == "stall":
                    self.wfile.write(body[:1])
                    release_stall.wait(8)
                    return
                self.wfile.write(body)

        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="http replay ") as tmp, \
                ThreadingHTTPServer(("127.0.0.1", 0), Probe) as server:
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                definitions = self.source[self.source.index("function Get-CurlTransportError"):
                                          self.source.index("function Write-HttpRows")]
                # Make curl's own timeout longer only for the stalled response.
                # The actual parent must end the process and release its output
                # file while the local server is still holding the body open.
                stalled = definitions[definitions.index("function Invoke-HttpProbe"):]
                self.assertIn("--max-time $HttpTimeoutSec", stalled)
                stalled = stalled.replace("function Invoke-HttpProbe", "function Invoke-StalledProbe", 1)
                stalled = stalled.replace("--max-time $HttpTimeoutSec", "--max-time 30", 1)
                script = Path(tmp) / "replay.ps1"
                script.write_text(definitions + stalled + """
$ErrorActionPreference = 'Stop'
function Write-Event { $script:failures++ }
$script:failures = 0
$runDir = $PSScriptRoot
$curlPath = $args[0]
$HttpTimeoutSec = 3
$device = [pscustomobject]@{ Name='local'; Port='fixture'; Url=$args[1]; HttpScope='sta'; ExpectedMac='02:00:00:00:12:34' }
$rows = for ($i=2; $i -lt $args.Count; $i++) {
    $PinIdentity = $i -ge ($args.Count - 4)
    $check = [pscustomobject]@{Name=$args[$i]; Path=('/'+($i-2))}
    if ($i -eq ($args.Count - 5)) {
        $HttpTimeoutSec = 1
        Invoke-StalledProbe -Device $device -Check $check -Cycle $i
        $HttpTimeoutSec = 3
    } else {
        Invoke-HttpProbe -Device $device -Check $check -Cycle $i
    }
}
@{rows=$rows; failures=$script:failures; degraded=$script:httpDegraded} | ConvertTo-Json -Depth 4
""", encoding="utf-8-sig")
                result = subprocess.run([shell, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
                                         str(script), curl, "http://127.0.0.1:" + str(server.server_port),
                                         *(case[0] for case in cases)], check=True, capture_output=True, timeout=75)
            finally:
                release_stall.set()
                server.shutdown()
                thread.join()
            report = json.loads(result.stdout)
            self.assertEqual(len(report["rows"]), len(cases))
            for i, (row, case) in enumerate(zip(report["rows"], cases)):
                with self.subTest(index=i):
                    self.assertEqual(row["FailureKind"], case[4])
                    self.assertEqual(row["Success"] and not row["Degraded"], not case[4])
            self.assertEqual(report["failures"], sum(bool(c[4]) and c[1] != 503 for c in cases))
            self.assertEqual(report["degraded"], 1)
            stalled = report["rows"][-5]
            self.assertTrue(stalled["HostDeadlineExceeded"])
            self.assertEqual(-1, stalled["CurlExit"])
            self.assertIsNone(stalled["CurlElapsedMs"])
            self.assertIsNone(stalled["FirstByteMs"])
            self.assertGreaterEqual(stalled["ElapsedMs"], 950)
            self.assertLess(stalled["ElapsedMs"], 5000)
            self.assertEqual(len(cases[2][2]), report["rows"][2]["DeclaredBodyBytes"])
            self.assertEqual(len(cases[2][2]), report["rows"][2]["WireBodyBytes"])
            latest = report["rows"][-1]
            self.assertEqual(34000, latest["Dram8Free"])
            self.assertEqual(18000, latest["Dram8Largest"])
            self.assertTrue(latest["IdentityVerified"])
            self.assertIsNone(report["rows"][-3]["Dram8Free"])
            self.assertEqual(len(pinned), latest["WireBodyBytes"])
            self.assertEqual(len(pinned), latest["DeclaredBodyBytes"])
            self.assertFalse(latest["HostDeadlineExceeded"])
            self.assertGreaterEqual(latest["ElapsedMs"], latest["CurlElapsedMs"])
            self.assertGreaterEqual(latest["FirstByteMs"], latest["ConnectMs"])
            self.assertGreaterEqual(latest["BodyMs"], 0)
            self.assertAlmostEqual(latest["FirstByteMs"], latest["ConnectMs"] + latest["WaitFirstByteMs"], places=3)
            self.assertAlmostEqual(latest["CurlElapsedMs"], latest["FirstByteMs"] + latest["BodyMs"], places=3)
            self.assertFalse(list(Path(tmp).glob("http-body-*.tmp")))

    def test_pinned_fleet_fails_before_probing_stale_or_changed_sta(self):
        import shutil
        shell = shutil.which("pwsh") or shutil.which("powershell")
        if not shell:
            self.skipTest("PowerShell required for fleet binding replay")
        definitions = self.source[self.source.index("function Update-DeviceHttpScopes"):
                                  self.source.index("function Update-ElapsedMonitorTime")]
        with tempfile.TemporaryDirectory() as tmp:
            script = Path(tmp) / "pin.ps1"
            script.write_text(definitions + """
$ErrorActionPreference = 'Stop'
function Write-Event {}
function Assert-MonitorUsbIdentity { param($Device) }
$script:lastNetworkMode = @{}
$PinIdentity = $true
$FleetFile = 'fixture.json'
$devices = @([pscustomobject]@{Name='fixture'; Port='COM99'; Url='http://192.0.2.33'; HttpScope='sta'})
$rows = foreach ($ip in @('192.0.2.33', '192.0.2.44', '', 'missing')) {
    $result = [pscustomobject]@{port='COM99'; status='success'; telemetry=[pscustomobject]@{networkMode='STA'; ip=$ip; staReports=2}}
    if ($ip -eq 'missing') { $result = $null }
    try { Update-DeviceHttpScopes -SerialResults @($result) -Cycle 1; 'accepted' }
    catch { 'stopped' }
}
$changes = foreach ($flag in 'staReports','staAddressChanged','staInterrupted','uptimeResets','uptimeAmbiguous','serialOverflows','serialDecodeErrors') {
    $t = @{networkMode='STA'; ip='192.0.2.33'; staReports=2}
    $t[$flag] = 1
    $result = [pscustomobject]@{port='COM99'; status='success'; telemetry=$t}
    try { Update-DeviceHttpScopes -SerialResults @($result) -Cycle 1; 'accepted' }
    catch { 'stopped' }
}
@{ rows=$rows; changes=$changes; url=$devices[0].Url } | ConvertTo-Json
""", encoding="utf-8-sig")
            proc = subprocess.run([shell, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(script)],
                                  check=True, capture_output=True, timeout=15)
            data = json.loads(proc.stdout)
            self.assertEqual(["accepted", "stopped", "stopped", "stopped"], data["rows"])
            self.assertEqual(["stopped"] * 7, data["changes"])
            self.assertEqual("http://192.0.2.33", data["url"])
        self.assertIn('if ($NoMqtt) { $args += "--no-mqtt" }', self.source)
        self.assertIn('if ($NoMqtt -and !$NoHttp -and !$PinIdentity)', self.source)
        self.assertIn('if ($PinIdentity -and $serialResult.ExitCode -ne 0)', self.source)
        self.assertIn('Add-Member -NotePropertyName uptimeResets', self.source)
        self.assertIn('$savedOptions.noMqtt -ne [bool]$NoMqtt', self.source)
        self.assertIn('$savedOptions.pinIdentity -ne [bool]$PinIdentity', self.source)
        self.assertIn('$savedDevice.expectedMac -ne [string]$device.ExpectedMac', self.source)
        self.assertIn('$savedDevice.usbInstanceSha256 -ne [string]$device.UsbInstanceSha256', self.source)

    def test_usb_and_neighbor_checks_fail_closed_before_http_without_live_probes(self):
        import shutil
        shell = shutil.which("pwsh") or shutil.which("powershell")
        if not shell:
            self.skipTest("PowerShell required for USB and neighbor binding replay")
        begin = self.source.index("function Get-MonitorUsbDigest")
        end = self.source.index("\nif ($PinIdentity)", begin)
        # Replace every host-dependent call with a fixture. No PnP, serial, ARP or HTTP access.
        helpers = self.source[begin:end]
        helpers = helpers[:helpers.index("function Get-MonitorActiveMac")] + helpers[helpers.index("function Assert-MonitorNeighborIdentity"):]
        with tempfile.TemporaryDirectory() as tmp:
            script = Path(tmp) / "usb-pin.ps1"
            script.write_text(helpers + r"""
$ErrorActionPreference = 'Stop'
function Get-CimInstance {
    param($ClassName,$Filter,$OperationTimeoutSec,$ErrorAction)
    if ($Filter -notmatch 'COM99') { throw 'unexpected target' }
    if ($scenario -eq 'absent') { return }
    $id = if ($scenario -eq 'swap') { 'USB\Fixture\Ab' } else { 'USB\Fixture\ab' }
    [pscustomobject]@{ PNPDeviceID=$id; Present=$true; ConfigManagerErrorCode=[int]($scenario -eq 'broken') }
}
function Get-MonitorActiveMac {
    param($Address)
    $script:probes++
    if ($Address -ne '192.0.2.33') { throw 'unexpected address' }
    if ($scenario -eq 'timeout') { throw 'timeout' }
    if ($scenario -eq 'conflict') { return '02:00:00:00:12:35' }
    return '02:00:00:00:12:34'
}
function Get-NetNeighbor {
    param($AddressFamily,$IPAddress,$ErrorAction)
    $state = if ($scenario -eq 'stale') { 'Stale' } else { 'Reachable' }
    $entry = [pscustomobject]@{State=$state; LinkLayerAddress='02-00-00-00-12-34'}
    $entry
    if ($scenario -eq 'multiple') { $entry }
}
$scenario='ok'
$device = [pscustomobject]@{Port='COM99'; Url='http://192.0.2.33'; ExpectedMac='02:00:00:00:12:34'; UsbInstanceSha256=(Get-MonitorUsbDigest -Port COM99)}
$script:probes=0
$rows = foreach ($scenario in 'ok','absent','broken','swap','conflict','timeout','stale','multiple') {
    try { Assert-MonitorNeighborIdentity -Device $device; 'accepted' }
    catch { 'stopped' }
}
@{ rows=$rows; probes=$script:probes } | ConvertTo-Json
""", encoding="utf-8-sig")
            result = subprocess.run([shell, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(script)],
                                    check=True, capture_output=True, timeout=15)
        data = json.loads(result.stdout)
        self.assertEqual(["accepted"] + ["stopped"] * 7, data["rows"])
        self.assertEqual(5, data["probes"])
        cycle = self.source[self.source.index("while (-not $script:durationComplete"):]
        self.assertLess(cycle.index("Assert-MonitorNeighborIdentity"), cycle.index("Invoke-HttpProbe"))

    def test_aux_monitor_is_strictly_read_only(self):
        self.assertIn('$acceptanceMode = "strict-read-only"', self.source)
        self.assertIn('--request "GET"', self.source)
        for forbidden in (
            '--request "POST"',
            '--request "PUT"',
            '--request "DELETE"',
            "/api/auth/login",
            "/api/auth/logout",
            "/api/system/reboot",
            "/api/system/restart",
            "/api/config/transfer/import-chunk",
        ):
            with self.subTest(forbidden=forbidden):
                self.assertNotIn(forbidden, self.source)
        self.assertIn("readOnly = $true", self.source)

    def test_serial_monitor_disables_reset_control_lines(self):
        self.assertIn("'--dtr', '0', '--rts', '0'", self.health_source)

    def test_browser_monitor_is_documented_as_authenticated_not_strict_read_only(self):
        self.assertIn("await page.click('#login-button')", self.browser_source)
        self.assertIn("closingContext.request.post", self.browser_source)
        self.assertIn("不属于零 POST 的严格只读监控", self.readme_source)

    def test_aux_monitor_records_transport_latency_and_device_availability(self):
        for contract in (
            "CurlExit = $curlExit",
            '$script:httpCurl18++',
            '$script:httpCurl28++',
            '$script:http503++',
            "p95Ms = Get-MonitorPercentile",
            "p99Ms = Get-MonitorPercentile",
            "statusCounts = $statusCounts",
            "curlExitCounts = $curlExitCounts",
            'type = "http-outage-start"',
            'type = "http-recovered"',
            "currentConsecutiveFailures",
            "maxConsecutiveFailures",
            "cycleSuccessRatePct",
            "httpByDevice = $httpByDevice",
        ):
            with self.subTest(contract=contract):
                self.assertIn(contract, self.source)

    def test_aux_monitor_can_resume_without_counting_the_gap(self):
        for contract in (
            '[string]$ResumeRunDir = ""',
            'stateVersion = 2',
            'ResumeRunDir does not contain state.json',
            'Resume fleet does not match the selected device labels and ports',
            '$script:elapsedAtSessionStart = $script:elapsedMonitorSeconds',
            '$script:elapsedMonitorSeconds = $script:elapsedAtSessionStart + $sessionSeconds',
            '$script:durationComplete = $script:elapsedMonitorSeconds -ge $script:requiredDurationSeconds',
            'resumeCount = $script:resumeCount',
            'function Restore-ResumeArtifacts',
            '$script:cycleCount = [Math]::Max',
        ):
            with self.subTest(contract=contract):
                self.assertIn(contract, self.source)
        self.assertNotIn("durationHoursActive = ((Get-Date) - $script:startedAt)", self.source)

    def test_ap_scope_is_skipped_without_counting_http_failure(self):
        self.assertIn('if ($mode -eq "AP")', self.source)
        self.assertIn('$device.HttpScope = "ap-not-routed"', self.source)
        self.assertIn('$script:httpSkippedAp++', self.source)
        self.assertIn('Status = -1; Success = $null; Skipped = $true', self.source)
        self.assertIn(
            '-not $_.Skipped -and -not (Test-HttpRowOperational -Row $_)',
            self.source,
        )

    def test_sta_observation_restores_real_http_checks(self):
        self.assertIn('elseif ($mode -eq "STA")', self.source)
        self.assertIn('$device.HttpScope = "sta"', self.source)
        self.assertIn('$device.Url = "http://$([string]$result.telemetry.ip)"', self.source)

    def test_disconnected_scope_skips_stale_ip(self):
        self.assertIn('$device.HttpScope = "unavailable"', self.source)
        self.assertIn('$script:httpSkippedUnavailable++', self.source)
        self.assertIn('Device is not connected to STA; HTTP check skipped', self.source)

    def test_operator_can_skip_known_sta_unavailable_port(self):
        self.assertIn('[string[]]$SkipHttpPorts = @()', self.source)
        self.assertIn('$device.HttpSkip = $true', self.source)
        self.assertIn('if ($device.HttpSkip)', self.source)
        self.assertIn('HTTP check explicitly skipped for this port', self.source)

    def test_ap_skip_metric_is_persisted(self):
        self.assertGreaterEqual(self.source.count("httpSkippedAp = $script:httpSkippedAp"), 2)

    def test_uptime_reset_is_a_stability_issue(self):
        self.assertIn('$script:uptimeResets++', self.source)
        self.assertGreaterEqual(self.source.count("uptimeResets = $script:uptimeResets"), 2)
        self.assertIn('"completed_with_issues"', self.source)

    def test_aux_monitor_rejects_short_or_incomplete_acceptance(self):
        self.assertIn(
            '$script:durationComplete = $script:elapsedMonitorSeconds -ge $script:requiredDurationSeconds',
            self.source,
        )
        self.assertIn('$script:cycleCount -eq 0', self.source)
        self.assertIn('$NoHttp -and $NoSerial', self.source)
        self.assertIn('"incomplete"', self.source)
        self.assertIn('$script:monitorExitCode = 2', self.source)
        self.assertIn('if ($script:monitorExitCode -ne 0) { exit $script:monitorExitCode }', self.source)

    def test_aux_monitor_treats_skips_and_degradation_as_issues(self):
        self.assertIn('$script:httpDegraded -gt 0', self.source)
        self.assertIn('$script:httpSkippedAp -gt 0', self.source)
        self.assertIn('$script:httpSkippedUnavailable -gt 0', self.source)
        self.assertIn('$script:serialUnknown -gt 0', self.source)

    def test_aux_monitor_rejects_serial_capture_or_port_gaps(self):
        self.assertIn('$script:serialCaptureFailures++', self.source)
        self.assertIn('$script:serialMissingPorts++', self.source)
        self.assertIn('type = "serial-port-missing"', self.source)
        self.assertIn('$script:serialCaptureFailures -gt 0', self.source)
        self.assertIn('$script:serialMissingPorts -gt 0', self.source)

    def test_serial_command_errors_classify_missing_and_busy_ports(self):
        # FileNotFound / 系统找不到指定的文件 -> serial-port-missing,
        # PermissionError / Access is denied -> serial-port-busy.
        self.assertIn('系统找不到指定的文件|FileNotFoundError', self.source)
        self.assertIn('Access is denied|PermissionError', self.source)
        self.assertIn('type = "serial-port-busy"', self.source)
        # The command-error branch of serial-port-missing carries exitCode,
        # distinct from the result-gap branch that carries device.
        self.assertIn('type = "serial-port-missing"; cycle = $Cycle; exitCode', self.source)
        self.assertIn('type = "serial-port-missing"; cycle = $Cycle; device', self.source)
        # The generic command-error bucket must remain as a fallback.
        self.assertIn('type = "serial-command-error"', self.source)
        # Counter accounting is unchanged: every command error still counts.
        self.assertGreaterEqual(self.source.count('$script:serialCaptureFailures++'), 2)

    def test_serial_zero_byte_unknown_capture_is_classified_silent(self):
        # A status-unknown result with no captured boot log is silent rather
        # than a generic capture gap, while non-empty unknown stays a gap.
        self.assertIn('type = "serial-capture-gap"', self.source)
        self.assertIn('type = "serial-capture-silent"', self.source)
        # Unknown counter is shared and unchanged.
        self.assertIn('$script:serialUnknown++', self.source)

    def test_aux_monitor_resume_artifact_accounting_counts_classified_events(self):
        # Resume must keep command errors (including classified busy/missing)
        # in serialCaptureFailures and missing-port result gaps in
        # serialMissingPorts, using payload fields to distinguish the same
        # event type name.
        self.assertIn('function Restore-ResumeArtifacts', self.source)
        self.assertIn('[string]$_.type -eq "serial-port-missing" -and $_.PSObject.Properties.Name -contains "exitCode"', self.source)
        self.assertIn('[string]$_.type -eq "serial-port-missing" -and $_.PSObject.Properties.Name -notcontains "exitCode"', self.source)
        self.assertIn('"serial-port-busy"', self.source)
        self.assertIn('"serial-command-error"', self.source)
        self.assertIn('"serial-capture-error"', self.source)

    def test_curl_discovery_selects_one_executable_when_multiple_are_installed(self):
        self.assertIn(
            'Get-Command curl.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1',
            self.source,
        )
        self.assertIn(
            'Get-Command curl -CommandType Application -ErrorAction Stop | Select-Object -First 1',
            self.source,
        )

    def test_curl_transport_failures_reach_the_monitor_failure_accounting(self):
        self.assertIn('$start.RedirectStandardError = $true', self.source)
        self.assertIn('$stderr = $process.StandardError.ReadToEndAsync()', self.source)
        self.assertIn('$curlExit = $process.ExitCode', self.source)
        self.assertIn('$process.WaitForExit($remaining)', self.source)
        self.assertIn('Get-CurlTransportError -ExitCode $curlExit', self.source)

    def test_browser_monitor_distinguishes_snapshot_and_final_report(self):
        # report-only must produce a snapshot verdict and markdown label
        with tempfile.TemporaryDirectory() as temp_dir:
            temp = Path(temp_dir)
            verdict = self._run_menu_report(
                temp,
                {
                    "deviceControl": "disabled",
                    "ruleScript": "disabled",
                    "logViewer": "disabled",
                    "userAdmin": "disabled",
                },
                CORE_MENUS,
            )
            self.assertIn("finalReport", verdict)
            self.assertIn("snapshot", verdict)
            self.assertFalse(verdict["finalReport"])
            self.assertTrue(verdict["snapshot"])
            report = (temp / "report" / "fleet-stability-report.md").read_text(
                encoding="utf-8"
            )
            self.assertIn("期中快照", report)
            self.assertNotIn("最终验收", report)

        # Source-level contract: generateReport accepts report-type flags and
        # every invocation passes them consistently.
        self.assertIn(
            "function generateReport(extraReasons = [], { finalReport = false, snapshot = false } = {})",
            self.browser_source,
        )
        snapshot_call = "generateReport([], { finalReport: false, snapshot: true })"
        final_call = "generateReport(workerErrors, { finalReport: true, snapshot: false })"
        fatal_call = "generateReport([], { finalReport: true, snapshot: false })"
        self.assertIn(snapshot_call, self.browser_source)
        self.assertIn(final_call, self.browser_source)
        self.assertIn(fatal_call, self.browser_source)

        report_only_start = self.browser_source.index("if (OPTS.reportOnly)")
        report_only_end = self.browser_source.index("assertFreshOutput();")
        self.assertIn(
            snapshot_call, self.browser_source[report_only_start:report_only_end]
        )

        timer_start = self.browser_source.index("setInterval")
        timer_end = self.browser_source.index(
            "const workerResults = await Promise.allSettled"
        )
        self.assertIn(snapshot_call, self.browser_source[timer_start:timer_end])

        end_start = self.browser_source.index(
            "const workerResults = await Promise.allSettled"
        )
        end_end = self.browser_source.index("if (runState.exitCode !== 0")
        self.assertIn(final_call, self.browser_source[end_start:end_end])

        fatal_start = self.browser_source.index("main().catch")
        self.assertIn(fatal_call, self.browser_source[fatal_start:])


if __name__ == "__main__":
    unittest.main()
