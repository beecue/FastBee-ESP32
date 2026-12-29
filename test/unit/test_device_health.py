import json
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]


class DeviceHealthTelemetryTests(unittest.TestCase):
    def run_extract(self, serial_output):
        script = r"""
const { DeviceHealthChecker } = require('./scripts/test-device-health.js');
const checker = new DeviceHealthChecker();
process.stdout.write(JSON.stringify(checker.extractTelemetry(process.argv[1])));
"""
        result = subprocess.run(
            ["node", "-e", script, serial_output],
            cwd=ROOT,
            check=True,
            capture_output=True,
            text=True,
        )
        return json.loads(result.stdout)

    def test_uses_latest_sta_address_after_ap_recovery(self):
        telemetry = self.run_extract(
            "[STATUS] WiFi=AP_MODE ap_ip=192.168.4.1 clients=0\n"
            "[WiFi] Connected! IP=192.168.5.20 GW=192.168.5.1\n"
            "[STATUS] WiFi=CONNECTED ssid=fastbee ip=192.168.5.20 rssi=-70 ch=11\n"
        )
        self.assertEqual("STA", telemetry["networkMode"])
        self.assertEqual("192.168.5.20", telemetry["ip"])

    def test_reports_ap_mode_without_mislabeling_it_connected(self):
        telemetry = self.run_extract(
            "[STATUS] uptime=10m free8=47000 blk8=30000\n"
            "[STATUS] WiFi=AP_MODE ap_ip=192.168.4.1 clients=0\n"
        )
        self.assertEqual("AP", telemetry["networkMode"])
        self.assertEqual("192.168.4.1", telemetry["ip"])

    def test_only_complete_periodic_sta_lines_count_towards_pinning(self):
        line = "[STATUS] WiFi=CONNECTED ssid=fixture ip=192.0.2.9 ip=192.0.2.5 rssi=-65 ch=6\r\n"
        status = self.run_extract("[WiFi] Connected! IP=192.0.2.5\n" + line * 2 +
                                  "[STATUS] WiFi=CONNECTED ip=192.0.2.5 rssi=-60 ch=6")
        self.assertEqual("192.0.2.5", status["ip"])
        self.assertEqual(2, status["staReports"])
        self.assertFalse(status["staAddressChanged"])
        self.assertFalse(status["staInterrupted"])
        self.assertNotIn("fixture", json.dumps(status))
        changed = self.run_extract(line + "[STATUS] WiFi=AP_MODE ap_ip=192.0.2.1\n" +
                                   line.replace("192.0.2.5", "192.0.2.6"))
        self.assertTrue(changed["staAddressChanged"])
        self.assertTrue(changed["staInterrupted"])

    def test_psram_total_heap_is_not_reported_as_dram(self):
        telemetry = self.run_extract(
            "[PROTO-ALIVE] handle called heap=8404948 mqtt=disabled\n"
            "[STATUS] uptime=2m free8=38368 blk8=25588 psram=8366580\n"
            "[STATUS] WiFi=CONNECTED ssid=fastbee ip=192.168.5.10 rssi=-45 ch=11\n"
        )
        self.assertEqual(38368, telemetry["dramFree"]["last"])
        self.assertEqual(8366580, telemetry["psramFree"]["last"])

    def test_total_8bit_heap_does_not_identify_a_pool_by_magnitude(self):
        for size in (0, 65100, 1048575, 1048576, 8404948):
            telemetry = self.run_extract(f"[PROTO-ALIVE] handle called heap={size} mqtt=disabled\n")
            self.assertEqual(0, telemetry["dramFree"]["samples"])
            self.assertEqual(0, telemetry["psramFree"]["samples"])
            self.assertEqual(size, telemetry["heap8"]["last"])

    def test_platform_ready_heap_is_separate_from_internal_8bit_dram(self):
        telemetry = self.run_extract(
            "[BOOT] Platform ready! Heap: 55260 bytes\n"
            "FastBee IoT Platform Ready!\n"
        )
        self.assertEqual(0, telemetry["dramFree"]["samples"])
        self.assertEqual(55260, telemetry["bootHeap"]["last"])

    def test_periodic_stack_telemetry_distinguishes_details_and_summaries(self):
        telemetry = self.run_extract(
            "[2026-12-14 12:30:19] [ERROR] Health: task stack low: num=6 prio=0 state=1 hwm=76B\r\n"
            "[2026-12-14 12:30:19] [WARN ] Health: full stack sample: 4/12 tasks <1KB, minHwm=76B took=2457us\r\n"
            "[2026-12-14 12:36:19] [DEBUG] Health: full stack sample ok: tasks=12 minHwm=1024B took=400us\n"
        )
        stack = telemetry["taskStack"]
        self.assertEqual(2, stack["summaries"])
        self.assertEqual(76, stack["minHwmBytes"])
        self.assertEqual({"tasks": 12, "low": 0, "minHwmBytes": 1024, "durationUs": 400}, stack["last"])
        self.assertEqual([{"task": 6, "priority": 0, "state": 1, "hwmBytes": 76}], stack["lowTasks"])

    def test_incomplete_stack_capture_does_not_claim_a_snapshot(self):
        stack = self.run_extract(
            "Health: task stack low: num=1 prio=24 state=2 hwm=0B\n"
            "Health: full stack sample: 2/1 tasks <1KB, minHwm=8B took=1us\n"
            "Health: full stack sample ok: tasks=49 minHwm=1024B took=1us\n"
            "Health: full stack sample ok: tasks=0 minHwm=1024B took=1us\n"
            "Health: full stack sample ok: tasks=1 minHwm=1B took=1us\n"
            "Health: task stack low: num=4294967296 prio=1 state=1 hwm=96B\n"
            "Health: full stack sample: 1/2 tasks <1KB, minHwm=76B took=100us"
        )["taskStack"]
        self.assertEqual(0, stack["summaries"])
        self.assertIsNone(stack["minHwmBytes"])
        self.assertIsNone(stack["last"])
        self.assertEqual(1, len(stack["lowTasks"]))
        self.assertEqual(0, stack["lowTasks"][0]["hwmBytes"])

    def test_stack_groups_reject_missing_duplicate_mismatched_and_trailing_rows(self):
        one = "Health: task stack low: num=1 prio=0 state=1 hwm=84B\n"
        two = "Health: task stack low: num=2 prio=1 state=1 hwm=90B owner=unknown\n"
        title = "Health: full stack sample: 2/12 tasks <1KB, minHwm=84B took=2us\n"
        good = "Health: full stack sample ok: tasks=12 minHwm=1400B took=1us\n"
        sample = self.run_extract(one + two + title + one + title + one + one + title
                                  + one + two + title.replace("84B", "90B") + one + good + one)
        stack = sample["taskStack"]
        self.assertEqual(5, stack["summaries"])
        self.assertEqual(1, stack["validGroups"])
        self.assertEqual(5, stack["incompleteGroups"])
        self.assertEqual(9, stack["unknownOwnerRows"])
        self.assertEqual(0, stack["badFrames"])
        self.assertFalse(stack["timingAvailable"])
        self.assertIsNone(stack["validSpanMs"])
        self.assertIsNone(stack["maxGapMs"])
        self.assertFalse(stack["continuous24h"])

    def test_damaged_d6_marker_counts_without_exposing_content(self):
        stack = self.run_extract(
            "damaged Health: full stack sample: private-fixture\n"
            "Health: full stack sample skipped: private-fixture\n"
            "Health: task stack low: num=2 prio=1 state=1 hwm=99B owner=private-fixture\n"
            "[MQTT] RX private-fixture Health: full stack sample: malformed\n"
            "Health: full stack sample ok: tasks=12 minHwm=1024B took=20us"
        )["taskStack"]
        self.assertEqual(4, stack["badFrames"])
        self.assertEqual(0, stack["validGroups"])
        self.assertEqual({}, stack["skips"])
        self.assertNotIn("private-fixture", json.dumps(stack))

    def test_low_memory_skips_and_recovery_are_both_preserved(self):
        stack = self.run_extract(
            "Health: full stack sample skipped: INTERNAL_MEMORY_BUDGET\n"
            "Health: full stack sample skipped: SNAPSHOT_ALLOCATION_FAILED\n"
            "Health: full stack sample skipped: private-fixture\n"
            "Health: full stack sample ok: tasks=12 minHwm=2048B took=250us\n"
        )["taskStack"]
        self.assertEqual({"INTERNAL_MEMORY_BUDGET": 1, "SNAPSHOT_ALLOCATION_FAILED": 1}, stack["skips"])
        self.assertEqual(1, stack["summaries"])
        self.assertNotIn("private-fixture", json.dumps(stack))

    def test_d6_gate_changes_are_not_received_snapshots_or_inferred_task_ids(self):
        source = (ROOT / "src/systems/HealthMonitor.cpp").read_text(encoding="utf-8")
        metrics = source.split("void HealthMonitor::logMetricsSummary()", 1)[1].split("logPoolStats();", 1)[0]
        self.assertIn("up=%lus d6Ms=%lu", metrics)
        self.assertIn("lastFullStackLogTime,", metrics)
        self.assertIn("esp_timer_get_time() / 1000000", metrics)
        self.assertIn("uptimeSec = static_cast<unsigned long>(esp_timer_get_time() / 1000000)",
                      (ROOT / "src/core/FastBeeFramework.cpp").read_text(encoding="utf-8"))
        gate = "[METRICS] heap=41000 min=39999 dram8=41000 blk8=23456 up=600s d6Ms={}\r\n"
        summary = "Health: full stack sample: 2/12 tasks <1KB, minHwm=628B took=20us"
        detail = "Health: task stack low: num={} prio=0 state=1 hwm=628B owner=idle-core0\n"
        stack = self.run_extract(
            gate.format(0) + gate.format(360001) * 3 + gate.format(4294967296) +
            detail.format(1) + detail.format(2) + summary + "\n" +
            summary + summary + "\n" + summary[8:] + "\n" +
            "[BOOT] Chip: ESP32\n" + gate.format(360001)
        )["taskStack"]
        self.assertEqual(5, stack["gateSamples"])
        self.assertEqual(1, stack["gateChanges"])
        self.assertEqual(1, stack["incompleteGroups"])
        self.assertEqual(0, stack["validGroups"])
        self.assertEqual(2, stack["badFrames"])
        self.assertEqual(1, stack["badFrameMultiplePrefixes"])
        self.assertEqual(1, stack["badFrameMissingPrefix"])
        self.assertEqual(0, stack["badFrameMissingEnd"])
        self.assertTrue(stack["lastBadFrame"]["hasEnd"])
        self.assertFalse(stack["lastBadFrame"]["hasPrefix"])

    def test_d6_output_outcomes_deduplicate_only_within_the_same_boot_and_gate(self):
        line = "[METRICS] heap=41000 up=600s d6Ms=360000 d6Flags={}\n"
        stack = self.run_extract(line.format(4) * 3 + line.format(0) + line.format(32) +
                                 "[BOOT] Chip: ESP32\n" + line.format(17) * 2)["taskStack"]
        self.assertEqual(2, stack["gateOutputFailures"])
        self.assertEqual(21, stack["gateFlagMask"])
        self.assertEqual(2, stack["gateFlagErrors"])
        self.assertEqual(0, stack["validGroups"])
        self.assertIsNone(stack["minHwmBytes"])

    def test_stack_detail_is_bounded_even_on_long_captures(self):
        row = "Health: task stack low: num=6 prio=0 state=1 hwm=80B\n"
        stack = self.run_extract(row * 51)["taskStack"]
        self.assertEqual(48, len(stack["lowTasks"]))
        self.assertEqual(3, stack["omitted"])

    def test_stack_owner_whitelist_and_production_info(self):
        owners = ["idle-core0", "idle-core1", "ipc-core0", "ipc-core1", "timer-daemon", "unknown"]
        stack = self.run_extract(
            "".join(f"Health: task stack low: num=5 prio=0 state=1 hwm=84B owner={owner}\n"
                    for owner in owners + ["private-fixture", "0x3ffee123", "idle-core2"]) +
            "[2026-12-15 12:00:00] [INFO ] Health: full stack sample skipped: CAPTURE_BUSY\n"
            "[2026-12-15 12:06:00] [INFO ] Health: full stack sample ok: tasks=12 minHwm=1424B took=470us\n"
        )["taskStack"]
        self.assertEqual(owners, [entry["owner"] for entry in stack["lowTasks"]])
        self.assertEqual({"CAPTURE_BUSY": 1}, stack["skips"])
        self.assertEqual(1424, stack["minHwmBytes"])

    def test_ipc_watermarks_use_only_explicit_roles_and_complete_groups_in_one_boot(self):
        def group(core0, core1, identified=True):
            tasks = [(1, 24, core0, "ipc-core0" if identified else "unknown"),
                     (2, 24, core1, "ipc-core1" if identified else "unknown"),
                     (5, 0, 628, "idle-core0"), (6, 0, 736, "idle-core1")]
            return "".join(
                f"Health: task stack low: num={num} prio={prio} state=1 hwm={hwm}B owner={owner}\n"
                for num, prio, hwm, owner in tasks
            ) + f"Health: full stack sample: 4/12 tasks <1KB, minHwm={min(core0, core1, 628)}B took=20us\n"

        missing = {"ipc-core0": None, "ipc-core1": None}
        before = self.run_extract(group(140, 260, identified=False))["taskStack"]
        self.assertEqual(2, before["unknownOwnerRows"])
        self.assertEqual(missing, before["ipcMinHwmBytes"])
        first = self.run_extract(group(172, 260) * 10)["taskStack"]
        self.assertEqual(10, first["validGroups"])
        self.assertEqual({"ipc-core0": 172, "ipc-core1": 260}, first["ipcMinHwmBytes"])
        after = self.run_extract(group(732, 772) + group(652, 772) +
                                 group(64, 72).replace("minHwm=64B", "minHwm=60B"))["taskStack"]
        self.assertEqual(2, after["validGroups"])
        self.assertEqual(1, after["incompleteGroups"])
        self.assertEqual({"ipc-core0": 652, "ipc-core1": 772}, after["ipcMinHwmBytes"])
        mixed = self.run_extract(group(172, 260) + "rst:0x1 (POWERON_RESET)\n" + group(652, 772))["taskStack"]
        self.assertEqual(1, mixed["bootMarkers"])
        self.assertEqual(missing, mixed["ipcMinHwmBytes"])

    def test_no_mqtt_serial_stream_is_bounded_and_sequential(self):
        script = r"""
const { EventEmitter } = require('events');
const { PassThrough } = require('stream');
let active = 0, peak = 0;
const seen = [];
require('child_process').spawn = (_, args) => {
  if (!args.includes('--no-reconnect')) throw Error('automatic rebinding permitted');
  seen.push(args[args.indexOf('--port') + 1]);
  peak = Math.max(++active, peak);
  const child = new EventEmitter();
  child.stdout = new PassThrough();
  child.kill = () => { active--; child.emit('close', null); };
  child.stdout.write('[MQTT] Connect FAILED rc=4 (cnt=12)\n[PROTO-ALIVE] handle called heap=16384 mqtt=off\n');
  child.stdout.write('[MQTT] RX private-fixture Guru Meditation Error Health: task stack low: num=6 prio=0 state=1 hwm=80B\n');
  child.stdout.write('[METRICS] heap=50000 min=19528 dram8=35000 blk8=18500 frag=47% mqtt_q=3 up=500s\n');
  child.stdout.write('x'.repeat(600));
  child.stdout.write('[STATUS] uptime=0h0m0s free8=1\n[STATUS] uptime=0h8m21s free8=34000\n');
  child.stdout.write('Health: task stack low: num=5 prio=0 state=1 hwm=84B owner=idle-');
  child.stdout.write('core0\r\nHealth: full stack sample: 1/12 tasks <1KB, minHwm=84B took=125us\n');
  child.stdout.write('Health: full stack sample skipped: CAPTURE_BUSY\n');
  child.stdout.write('Health: full stack sample ok: tasks=12 minHwm=2048B took=100us');
  return child;
};
const { DeviceHealthChecker } = require('./scripts/test-device-health.js');
const checker = new DeviceHealthChecker();
checker.noMqtt = true;
checker.serialTimeoutMs = 15;
checker.verifyPeripherals = () => { throw Error('must never inspect MQTT'); };
checker.runFullCheck(['COM99', 'COM98']).then(report => console.log(JSON.stringify({peak, seen, report})));
"""
        proc = subprocess.run(["node", "-e", script], cwd=ROOT, check=True,
                              capture_output=True, text=True, encoding="utf-8", timeout=10)
        self.assertNotIn("private-fixture", proc.stdout + proc.stderr)
        self.assertNotIn("mqtt", proc.stdout.lower())
        result = json.loads(proc.stdout.splitlines()[-1])
        self.assertEqual(1, result["peak"])
        self.assertEqual(["COM99", "COM98"], result["seen"])
        self.assertFalse(result["report"]["success"])
        self.assertEqual(2, len(result["report"]["results"]))
        for row in result["report"]["results"]:
            self.assertEqual("failed", row["status"])
            self.assertNotIn("serialOutput", row)
            self.assertIsNotNone(row["capture"]["dramSpanMs"])
            t = row["telemetry"]
            self.assertEqual(34000, t["dramFree"]["min"])
            self.assertEqual(19528, t["dramBootMinimum"]["min"])
            self.assertEqual(47, t["fragmentationPercent"]["last"])
            self.assertEqual(0, t["heap8"]["samples"])
            stack = t["taskStack"]
            self.assertEqual(1, stack["summaries"])
            self.assertEqual(84, stack["minHwmBytes"])
            self.assertEqual("idle-core0", stack["events"][0]["owner"])
            self.assertEqual("CAPTURE_BUSY", stack["events"][2]["skip"])
            self.assertEqual(3, len(stack["events"]))
            self.assertEqual(1, stack["validGroups"])
            self.assertEqual(1, stack["badFrames"])  # unterminated D6 tail
            self.assertEqual(1, t["serialOverflows"])
            self.assertEqual(1, stack["badFrameUnterminated"])
            self.assertIsNone(stack["maxGapMs"])
            self.assertFalse(stack["continuous24h"])

    def test_continuous_stack_recorder_with_virtual_clock_and_interrupted_samples(self):
        script = r"""
const { EventEmitter } = require('events');
let clock = 0, wall = 0, mode;
process.env.FASTBEE_EXPECTED_STA = '192.0.2.5';
Object.defineProperty(globalThis, 'performance', {value:{now:()=>clock}});
Date.now = () => Date.parse('2026-12-16T23:58:28.683+08:00') + wall;
global.setTimeout = fn => { process.nextTick(fn); return 0; };
require('child_process').spawn = () => {
  const child = new EventEmitter();
  child.stdout = new EventEmitter();
  child.stdout.setEncoding = () => {};
  child.kill = () => child.emit('close');
  process.nextTick(() => {
    const push = text => child.stdout.emit('data', text);
    const good = 'Health: full stack sample ok: tasks=12 minHwm=1536B took=20us\n';
    push('[STATUS] uptime=0h0m1s free8=40000 blk8=20000\n');
    const step = mode==='boundary' ? 600000 : 360000;
    for (let i=0; i*step<=86400000; ++i) {
      clock = wall = i*step;
      push('[STATUS] WiFi=CONNECTED ip=192.0.2.5 rssi=-54 ch=1\r\n');
      if (mode==='uart1' && i===0) push('[METRICS] heap=40000 up=500s d6Ms=4294900000\n');
      if (mode==='uart1' && i===1) {
        push('[METRICS] heap=40000 up=860s d6Ms=292704\n');
        clock = 420379;
        wall = 420379;
        push('full stack sample: 4/12 tasks <1KB, minHwm=628B took=20us\r\n');
        continue;
      }
      if (mode==='uart1' && i===2) { clock+=672; wall+=670; }
      if (mode==='overflow' && i===10) { push('x'.repeat(520)); push(good); }
      if (mode==='decode' && i===10) push('damaged \ufffd\n');
      if (mode==='hole' && i===1) {
        clock = 420375;
        wall = 420369;
        push('damaged Health: full stack sample: private-fixture\n');
        continue;
      }
      if (mode==='hole' && i===2) { clock+=625; wall+=626; }
      if (mode==='wallJump' && i>=10) wall+=240001;
      if (mode==='wallReset' && i===10) wall-=360001;
      if (mode==='wallShort' && i===240) wall--;
      if (mode==='monoShort' && i===240) clock-=0.1;
      if (mode==='restart' && i===10) push('[BOOT] Chip: ESP32\n');
      if (mode==='early' && i===10) clock-=60001;
      if (mode==='skip' && i===10) {
        push('Health: full stack sample skipped: CAPTURE_BUSY\n');
        continue;
      }
      if (i===10 && ['unknown','late','low'].includes(mode)) {
        const hwm = mode==='low' ? 511 : 512;
        push('Health: task stack low: num=1 prio=0 state=1 hwm='+hwm+'B owner=unknown\n');
        if (mode==='late') clock+=5001;
        push('Health: full stack sample: 1/12 tasks <1KB, minHwm='+hwm+'B took=20us\n');
        continue;
      }
      push(good);
    }
  });
  return child;
};
const { DeviceHealthChecker } = require('./scripts/test-device-health.js');
(async () => {
  const reports = {};
  for (mode of ['boundary','hole','early','skip','unknown','late','low',
                'wallJump','wallReset','wallShort','monoShort','restart','uart1','overflow','decode','unbound']) {
    clock = wall = 0;
    const checker = new DeviceHealthChecker();
    checker.noMqtt = true;
    checker.requireSta = mode !== 'unbound';
    checker.serialTimeoutMs = 86400001;
    const out = await checker.captureRestricted('COM99',[]);
    const {events, ...summary} = out.telemetry.taskStack;
    reports[mode] = {...summary, status:out.status};
  }
  process.stdout.write(JSON.stringify(reports));
})();
"""
        proc = subprocess.run(["node", "-e", script], cwd=ROOT, check=True, capture_output=True,
                              text=True, encoding="utf-8", timeout=10)
        self.assertNotIn("private-fixture", proc.stdout + proc.stderr)
        results = json.loads(proc.stdout)
        self.assertEqual(145, results["boundary"]["validGroups"])
        self.assertEqual(86400000, results["boundary"]["validSpanMs"])
        self.assertEqual(86400000, results["boundary"]["wallSpanMs"])
        self.assertTrue(results["boundary"]["continuous24h"])
        self.assertEqual(1, results["hole"]["badFrames"])
        self.assertEqual(420375, results["hole"]["firstBadFrameMs"])
        self.assertEqual(420369, results["hole"]["lastBadFrameWallMs"])
        self.assertEqual(720625, results["hole"]["maxGapMs"])
        self.assertEqual(720626, results["hole"]["wallMaxGapMs"])
        self.assertEqual(1, results["hole"]["wallGapsOver600s"])
        self.assertEqual(1, results["hole"]["gapsOver600s"])
        self.assertEqual(720672, results["uart1"]["maxGapMs"])
        self.assertEqual(720670, results["uart1"]["wallMaxGapMs"])
        self.assertEqual(1, results["uart1"]["badFrameMissingPrefix"])
        self.assertEqual(0, results["uart1"]["badFrameMissingEnd"])
        self.assertEqual(360000, results["uart1"]["gateEvents"][1]["intervalMs"])
        self.assertEqual(240, results["uart1"]["validGroups"])
        self.assertEqual(600001, results["wallJump"]["wallMaxGapMs"])
        self.assertEqual(360000, results["wallJump"]["maxGapMs"])
        self.assertEqual(-1, results["wallReset"]["wallMinGapMs"])
        self.assertEqual(0, results["wallReset"]["bootMarkers"])
        self.assertEqual(86399999, results["wallShort"]["wallSpanMs"])
        self.assertEqual(1, results["restart"]["bootMarkers"])
        self.assertEqual(1, results["early"]["gapsUnder300s"])
        self.assertEqual({"CAPTURE_BUSY": 1}, results["skip"]["skips"])
        self.assertEqual(1, results["late"]["incompleteGroups"])
        for mode in ("hole", "early", "skip", "late", "restart", "wallJump", "wallReset", "wallShort", "monoShort",
                     "uart1", "overflow", "decode", "unbound"):
            self.assertFalse(results[mode]["continuous24h"])
            self.assertEqual("failed", results[mode]["status"])
        self.assertEqual(1, results["unknown"]["unknownOwnerRows"])
        self.assertTrue(results["unknown"]["continuous24h"])
        self.assertEqual("success", results["unknown"]["status"])
        self.assertTrue(results["low"]["continuous24h"])
        self.assertEqual("failed", results["low"]["status"])

    def test_restricted_capture_stops_on_first_identity_change(self):
        script = r"""
const { EventEmitter } = require('events');
process.env.FASTBEE_EXPECTED_STA = '192.0.2.5';
let change;
require('child_process').spawn = () => {
  const child = new EventEmitter();
  child.stdout = new EventEmitter();
  child.stdout.setEncoding = () => {};
  child.kill = () => child.emit('close');
  process.nextTick(() => child.stdout.emit('data',
    '[STATUS] uptime=0h5m0s free8=41000\n[STATUS] WiFi=CONNECTED ip=192.0.2.5 rssi=-55 ch=1\n' +
    change + '\n[STATUS] uptime=0h5m1s free8=1\n'));
  return child;
};
const { DeviceHealthChecker } = require('./scripts/test-device-health.js');
(async () => {
  const checker = new DeviceHealthChecker();
  checker.noMqtt = checker.requireSta = true;
  for (change of ['[STATUS] WiFi=CONNECTED ip=192.0.2.6', '[STATUS] WiFi=DISCONNECTED',
                  '[STATUS] uptime=0h0m0s', '[METRICS] up=4294960s\n[METRICS] up=4s',
                  '[WiFi] Disconnected! reason=8 status=0 reconnects=1', '[BOOT] Chip: ESP32',
                  'rst:0x1 (POWERON_RESET)', '[WiFi] Connected! IP=192.0.2.6']) {
    await checker.captureRestricted('COM99', []);
  }
  process.stdout.write(JSON.stringify(checker.results));
})();
"""
        proc = subprocess.run(["node", "-e", script], cwd=ROOT, check=True, capture_output=True,
                              text=True, encoding="utf-8", timeout=10)
        results = json.loads(proc.stdout)
        for result in results:
            self.assertEqual("failed", result["status"])
            self.assertEqual(41000, result["telemetry"]["dramFree"]["min"])
        self.assertTrue(results[0]["telemetry"]["staAddressChanged"])
        self.assertTrue(results[1]["telemetry"]["staInterrupted"])
        self.assertEqual(1, results[2]["telemetry"]["uptimeResets"])
        self.assertEqual(0, results[3]["telemetry"]["uptimeResets"])
        self.assertEqual(1, results[3]["telemetry"]["uptimeAmbiguous"])
        self.assertTrue(results[4]["telemetry"]["staInterrupted"])
        self.assertEqual(1, results[5]["telemetry"]["taskStack"]["bootMarkers"])
        self.assertEqual(1, results[6]["telemetry"]["taskStack"]["bootMarkers"])
        self.assertTrue(results[7]["telemetry"]["staAddressChanged"])

    def test_bound_sta_checks_first_record_both_clocks_and_window_edges(self):
        script = r"""
const { EventEmitter } = require('events');
const assert = require('assert/strict');
let mono = 0, wall = 0, mode, spawned = 0;
const expected = '192.0.2.5';
Object.defineProperty(globalThis, 'performance', {value:{now:()=>mono}});
Date.now = () => wall;
global.setTimeout = fn => { process.nextTick(fn); return 0; };
require('child_process').spawn = (_, args, options) => {
  spawned++;
  assert(!args.includes(expected) && !Object.hasOwn(options.env, 'FASTBEE_EXPECTED_STA'));
  const child = new EventEmitter();
  child.stdout = new EventEmitter();
  child.stdout.setEncoding = () => {};
  child.kill = () => child.emit('close');
  process.nextTick(() => {
    const push = text => child.stdout.emit('data', text);
    const sta = '[STATUS] WiFi=CONNECTED ssid=free8=1 ip='+expected+' rssi=-50 ch=1\r\n';
    push('[STATUS] uptime=0h5m0s free8=41000\n');
    if (mode === 'wrongFirst') push(sta.replace(expected, '192.0.2.33'));
    if (mode === 'wrongEvent') push('[WiFi] Connected! IP=192.0.2.33\n');
    mono = wall = 600000;
    if (mode === 'head') wall++;
    push(sta);
    mono = wall = 1200000;
    if (mode === 'mono') mono += 0.1;
    if (mode === 'wall') wall++;
    if (mode === 'backwards') wall = 599999;
    push(mode === 'one' ? '[WiFi] Connected! IP='+expected+'\n' : sta);
    mono = wall = 1800000;
    if (mode === 'tail') mono++;
    if (mode === 'truncated') push(sta.trim());
    if (mode === 'bad') push('full stack sample: 1/12 tasks <1KB, minHwm=700B took=55us\n');
    if (mode === 'low') {
      push('Health: task stack low: num=4 prio=0 state=1 hwm=511B owner=unknown\n');
      push('Health: full stack sample: 1/12 tasks <1KB, minHwm=511B took=55us\n');
    }
    if (mode === 'skip') push('Health: full stack sample skipped: CAPTURE_BUSY\n');
    if (mode === 'orphan') push('Health: task stack low: num=4 prio=0 state=1 hwm=511B\n');
    if (mode === 'unknown') push('[STATUS] WiFi=UNKNOWN mode=0\n');
    if (mode === 'wrongFirst' || mode === 'wrongEvent') push('[STATUS] free8=1\n');
  });
  return child;
};
const { DeviceHealthChecker } = require('./scripts/test-device-health.js');
(async () => {
  const checker = new DeviceHealthChecker();
  checker.requireSta = checker.noMqtt = true;
  checker.serialTimeoutMs = 1800000;
  for (const invalid of ['', '0.0.0.0', '127.0.0.1', '224.0.0.1', '192.0.2.999', '192.0.2.5,192.0.2.6']) {
    process.env.FASTBEE_EXPECTED_STA = invalid;
    await assert.rejects(checker.captureRestricted('COM99', []), /FASTBEE_EXPECTED_STA/);
  }
  process.env.FASTBEE_EXPECTED_STA = expected;
  await assert.rejects(checker.runFullCheck(['COM99','COM98']), /exactly one serial port/);
  assert.equal(spawned, 0);
  for (mode of ['ok','wrongFirst','wrongEvent','one','head','mono','wall','backwards','tail','truncated',
                'bad','low','skip','orphan','unknown']) {
    mono = wall = 0;
    const report = await checker.captureRestricted('COM99', []);
    const t = report.telemetry;
    assert.equal(report.status, mode === 'ok' ? 'success' : 'failed', mode);
    assert.equal(t.ip, null);
    assert(!JSON.stringify(report).includes('192.0.2.'));
    assert.equal(t.dramFree.min, 41000);
    if (mode === 'ok') {
      assert.equal(t.staReports, 2);
      assert(t.staCoverage && t.staMatched);
      assert.equal(t.staMaxGapMs, 600000);
      assert.equal(t.staWallMaxGapMs, 600000);
    }
    if (mode === 'wrongFirst' || mode === 'wrongEvent') assert(t.staAddressChanged && !t.staMatched);
  }
})();
"""
        out = subprocess.run(["node", "-e", script], cwd=ROOT, check=True, capture_output=True, timeout=10)
        self.assertNotIn(b'192.0.2.', out.stdout + out.stderr)

    def test_parent_pipe_loss_stops_serial_and_removes_listeners(self):
        script = r"""
const { EventEmitter } = require('events');
const { PassThrough } = require('stream');
const assert = require('assert/strict');
const input = new PassThrough();
Object.defineProperty(process, 'stdin', {value:input});
process.env.FASTBEE_EXPECTED_STA = '192.0.2.5';
let event, kills = 0;
require('child_process').spawn = () => {
  const child = new EventEmitter();
  child.stdout = new PassThrough();
  child.kill = () => { kills++; child.emit('close'); };
  process.nextTick(() => {
    child.stdout.write('[STATUS] free8=30000\n');
    input.emit(event, event === 'error' ? new Error('fixture-private') : 'fixture-private');
    child.stdout.write('[STATUS] free8=1\n');
  });
  return child;
};
const { DeviceHealthChecker } = require('./scripts/test-device-health.js');
(async () => {
  const checker = new DeviceHealthChecker();
  checker.noMqtt = checker.requireSta = checker.watchParent = true;
  const events = ['data','error','end','close'];
  const counts = () => events.map(name => input.listenerCount(name));
  const initial = counts();
  for (event of events) {
    const result = await checker.captureRestricted('COM99', []);
    assert.equal(result.status, 'failed');
    assert(result.telemetry.parentInterrupted && !result.telemetry.staCoverage);
    assert.equal(result.telemetry.dramFree.min, 30000);
    assert(!JSON.stringify(result).includes('fixture-private'));
    assert.deepEqual(counts(), initial);
    assert(input.isPaused());
  }
  assert.equal(kills, 4);
})();
"""
        out = subprocess.run(["node", "-e", script], cwd=ROOT, check=True, capture_output=True, timeout=10)
        self.assertNotIn(b'fixture-private', out.stdout + out.stderr)

    def test_serial_exception_preserves_partial_group_both_clocks_and_gate_failure(self):
        script = r"""
const { EventEmitter } = require('events');
const { PassThrough } = require('stream');
require('child_process').spawn = () => {
  const child = new EventEmitter();
  child.stdout = new PassThrough();
  child.stderr = new PassThrough();
  child.kill = () => child.emit('close', null);
  process.nextTick(() => {
    child.stdout.write('[METRICS] heap=45000 up=1s d6Ms=4294900000 d6Flags=4\n');
    child.stdout.write('Health: full stack sample ok: tasks=12 minHwm=1024B took=20us\n');
    child.stdout.write('Health: full stack sample ok: tasks=12 minHwm=1024B took=20us[MQTT] private-fixture\n');
    child.stdout.write('Health: task stack low: num=3 prio=1 state=2 hwm=4');
    child.stdout.write('00B owner=unknown\nHealth: full stack sample: 1/12');
    child.stderr.write('private-fixture ClearCo');
    child.stderr.write('mmError failed');
  });
  return child;
};
const {DeviceHealthChecker} = require('./scripts/test-device-health.js');
new DeviceHealthChecker().captureRestricted('COM99', []).then(x => console.log(JSON.stringify(x)));
"""
        proc = subprocess.run(["node", "-e", script], cwd=ROOT, check=True, timeout=10,
                              capture_output=True, text=True, encoding="utf-8")
        self.assertNotIn("private-fixture", proc.stdout + proc.stderr)
        out = json.loads(proc.stdout)
        self.assertEqual("error", out["status"])
        self.assertEqual("ClearCommError", out["capture"]["failure"])
        self.assertFalse(out["capture"]["completed"])
        for key in ("wallMs", "processMs"):
            self.assertGreaterEqual(out["capture"][key], 0)
        stack = out["telemetry"]["taskStack"]
        self.assertEqual(1, stack["validGroups"])
        self.assertEqual(1, stack["incompleteGroups"])
        self.assertEqual(2, stack["badFrames"])
        self.assertEqual(400, stack["observedMinimumBytes"])
        self.assertEqual(4, stack["initialGateFlags"])
        self.assertFalse(stack["continuous24h"])

    def test_no_reconnect_rejects_early_close_even_with_healthy_data(self):
        script = r"""
const { EventEmitter } = require('events');
const { PassThrough } = require('stream');
const sample = '[STATUS] uptime=0h0m1s free8=39992 blk8=30100\n';
const cp = require('child_process');
cp.execFile = (_, args, options, callback) => {
  if (!args.includes('--no-reconnect')) throw Error('automatic rebinding permitted');
  callback(null, sample, 'Disconnected (private-fixture)');
};
cp.spawn = (_, args) => {
  if (!args.includes('--no-reconnect')) throw Error('automatic rebinding permitted');
  const child = new EventEmitter();
  child.stdout = new PassThrough();
  process.nextTick(() => { child.stdout.write(sample); child.emit('close', 0); });
  return child;
};
const { DeviceHealthChecker } = require('./scripts/test-device-health.js');
(async () => {
  const reports = [];
  for (const mode of [true, false]) {
    const checker = new DeviceHealthChecker();
    checker.noMqtt = mode;
    reports.push(await checker.runFullCheck(['COM99']));
  }
  console.log(JSON.stringify(reports));
})();
"""
        proc = subprocess.run(["node", "-e", script], cwd=ROOT, check=True,
                              capture_output=True, text=True, encoding="utf-8", timeout=10)
        self.assertNotIn("private-fixture", proc.stdout + proc.stderr)
        for report in json.loads(proc.stdout.splitlines()[-1]):
            self.assertFalse(report["success"])
            self.assertEqual("error", report["results"][0]["status"])
            self.assertEqual(39992, report["results"][0]["telemetry"]["dramFree"]["min"])

    def test_protocol_evidence_ignores_payload_and_preserves_failure_sign(self):
        telemetry = self.run_extract(
            "[PROTO-ALIVE] handle called heap=30000 mqtt=0x3ffee123 conn=0\n"
            "[MQTT] Connect FAILED rc=4 (cnt=122)\n"
            "[MQTT] Connect FAILED rc=-4 (cnt=123)\n"
            "[MQTT] RX private-fixture [MQTT] Connect FAILED rc=4 (cnt=999)\n"
            "[MQTT] RX private-fixture Health: full stack sample skipped: CAPTURE_BUSY\n"
            "[MQTT] Reconnect deferred: web foreground request active\n"
            "[PROTO-ALIVE] handle called heap=40000 mqtt=0x3ffee123 conn=1\n"
        )
        self.assertEqual({"4": 1, "-4": 1}, telemetry["mqtt"]["failures"])
        self.assertEqual(1, telemetry["mqtt"]["webDeferred"])
        self.assertEqual({"connected": 1, "disconnected": 1}, telemetry["mqtt"]["states"])
        self.assertEqual({}, telemetry["taskStack"]["skips"])
        for value in ("private-fixture", "3ffee123"):
            self.assertNotIn(value, json.dumps(telemetry))

    def test_interleaved_pool_minima_and_last_samples_preserve_order(self):
        t = self.run_extract(
            "[STATUS] uptime=1h0m0s free8=30000 blk8=12000 psram=1099\n"
            "[LOOP-ALIVE] heap=3900\n"
            "[METRICS] heap=69100 dram8=48000 blk8=30000 up=3602s\n"
            "[PROTO-ALIVE] handle called heap=92000 mqtt=off\n"
            "[MQTT] RX x [STATUS] free8=20 blk8=14 psram=2\n"
        )
        self.assertEqual({"samples": 3, "min": 3900, "max": 48000, "last": 48000}, t["dramFree"])
        self.assertEqual(30000, t["largestBlock"]["last"])
        self.assertEqual(1099, t["psramFree"]["min"])

    def test_long_capture_does_not_spread_an_unbounded_argument_list(self):
        script = """
const {DeviceHealthChecker}=require('./scripts/test-device-health.js');
const row='[LOOP-ALIVE] heap=3999\\n';
process.stdout.write(JSON.stringify(new DeviceHealthChecker().extractTelemetry(row.repeat(150000)).dramFree));
"""
        result = subprocess.run(["node", "-e", script], cwd=ROOT, check=True, capture_output=True, text=True)
        self.assertEqual(150000, json.loads(result.stdout)["samples"])

    def test_unattributed_heap_capture_is_a_warning_not_a_hard_failure(self):
        script = r"""
const { DeviceHealthChecker } = require('./scripts/test-device-health.js');
const checker = new DeviceHealthChecker();
checker.checkSerialOutput = function() {
  return Promise.resolve({
    port: 'COM15',
    status: 'success',
    serialOutput: '[PROTO-ALIVE] handle called heap=8404948 mqtt=disabled\n',
    telemetry: this.extractTelemetry('[PROTO-ALIVE] handle called heap=8404948 mqtt=disabled\n')
  });
};
checker.verifyPeripherals = () => Promise.resolve({ peripherals: [], warnings: [] });
checker.runFullCheck(['COM15']).then(result => {
  process.stdout.write(JSON.stringify({
    success: result.success,
    errors: checker.errors,
    warnings: result.warnings
  }));
});
"""
        result = subprocess.run(
            ["node", "-e", script],
            cwd=ROOT,
            check=True,
            capture_output=True,
            text=True,
        )
        payload = json.loads(result.stdout.splitlines()[-1])
        self.assertTrue(payload["success"])
        self.assertEqual([], payload["errors"])
        self.assertEqual(1, len(payload["warnings"]))

    def test_reports_disconnected_state_without_an_ip(self):
        telemetry = self.run_extract(
            "[STATUS] WiFi=CONNECTED ssid=fastbee ip=192.168.5.17 rssi=-65 ch=11\n"
            "[STATUS] WiFi=DISCONNECTED mode=1\n"
        )
        self.assertEqual("DISCONNECTED", telemetry["networkMode"])
        self.assertIsNone(telemetry["ip"])

    def test_extracts_uptime_from_status_and_metrics_logs(self):
        telemetry = self.run_extract(
            "[STATUS] uptime=1h2m3s free8=47000 blk8=30000\n"
            "[METRICS] heap=47000 dram8=47000 blk8=30000 up=3725s\n"
        )
        self.assertEqual(3725, telemetry["uptime"]["last"])
        self.assertEqual(2, telemetry["uptime"]["samples"])

    def test_last_uptime_follows_serial_order_even_after_reset(self):
        telemetry = self.run_extract(
            "[METRICS] dram8=34000 up=40210s\n"
            "[STATUS] uptime=0h0m4s free8=57000\n"
        )
        self.assertEqual({"samples": 2, "min": 4, "max": 40210, "last": 4}, telemetry["uptime"])

    def test_cooled_radio_and_failed_association_invalidate_previous_sta(self):
        for mode in ("CONN_FAIL", "UNKNOWN"):
            text = "[STATUS] WiFi=CONNECTED ip=192.0.2.5\n[STATUS] WiFi=" + mode + " mode=0\n"
            offline = self.run_extract(text)
            self.assertEqual(mode, offline["networkMode"])
            self.assertIsNone(offline["ip"])
            recovered = self.run_extract(text + "[STATUS] WiFi=CONNECTED ip=192.0.2.6\n")
            self.assertEqual("STA", recovered["networkMode"])
            self.assertEqual("192.0.2.6", recovered["ip"])

    def test_monitor_never_persists_raw_lines_or_accepts_failed_capture(self):
        script = r"""
let sample;
require('child_process').execFile = (exe, args, opts, callback) => callback(...sample);
const { DeviceHealthChecker } = require('./scripts/test-device-health.js');
const normal = '[STATUS] uptime=0h0m5s free8=50000\n[MQTT] RX private-fixture\n';
const timeout = {killed: true, code: null};
(async () => {
  const rows = [];
  for (sample of [
    [timeout, normal, ''],
    [null, normal + 'Guru Meditation Error private-fixture', ''],
    [{code: 'ERR_CHILD_PROCESS_STDIO_MAXBUFFER', killed: true}, normal, ''],
    [{code: 1, message: 'private-fixture'}, '', 'private-fixture'],
    [timeout, '', ''],
    [null, normal.repeat(90), '']
  ]) {
    rows.push(await new DeviceHealthChecker().runFullCheck(['COM99']));
  }
  console.log(JSON.stringify(rows));
})();
"""
        proc = subprocess.run(["node", "-e", script], cwd=ROOT, check=True,
                              capture_output=True, text=True, encoding="utf-8")
        self.assertNotIn("private-fixture", proc.stdout + proc.stderr)
        reports = json.loads(proc.stdout.splitlines()[-1])
        self.assertEqual([True, False, False, False, False, True],
                         [r["success"] for r in reports])
        rows = [r["results"][0] for r in reports]
        self.assertTrue(all("serialOutput" not in r for r in rows))
        self.assertIn("bootFailure=true", rows[1]["bootLog"])
        self.assertEqual(["error", "error"], [r["status"] for r in rows[2:4]])
        self.assertEqual("", rows[4]["bootLog"])
        self.assertEqual(90, rows[5]["telemetry"]["dramFree"]["samples"])

    def test_default_fleet_includes_all_five_serial_ports(self):
        source = (ROOT / "scripts" / "test-device-health.js").read_text(encoding="utf-8")
        expected = "['COM4', 'COM11', 'COM15', 'COM7', 'COM16']"
        self.assertGreaterEqual(source.count(expected), 2)

    def test_json_report_creates_missing_parent_directory(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            report = Path(temp_dir) / "nested" / "health.json"
            script = r"""
const { writeJsonReport } = require('./scripts/test-device-health.js');
writeJsonReport(process.argv[1], { success: true, results: [] });
"""
            subprocess.run(
                ["node", "-e", script, str(report)],
                cwd=ROOT,
                check=True,
                capture_output=True,
                text=True,
            )
            self.assertEqual(
                {"success": True, "results": []},
                json.loads(report.read_text(encoding="utf-8")),
            )

    def test_eight_hour_capture_buffer_scales_without_becoming_unbounded(self):
        script = r"""
const { DeviceHealthChecker } = require('./scripts/test-device-health.js');
const checker = new DeviceHealthChecker();
checker.serialTimeoutMs = 8 * 60 * 60 * 1000;
process.stdout.write(String(checker.getSerialCaptureMaxBuffer()));
"""
        result = subprocess.run(
            ["node", "-e", script],
            cwd=ROOT,
            check=True,
            capture_output=True,
            text=True,
        )
        max_buffer = int(result.stdout)
        self.assertGreaterEqual(max_buffer, 8 * 1024 * 1024)
        self.assertLessEqual(max_buffer, 16 * 1024 * 1024)

    def test_mqtt_reconnect_abort_is_not_a_boot_failure(self):
        script = r"""
const { findBootFailurePatterns } = require('./scripts/test-device-health.js');
const matches = findBootFailurePatterns('[MQTT] Reconnect aborted: insufficient memory');
process.stdout.write(JSON.stringify(matches.map(String)));
"""
        result = subprocess.run(
            ["node", "-e", script],
            cwd=ROOT,
            check=True,
            capture_output=True,
            text=True,
        )
        self.assertEqual([], json.loads(result.stdout))

    def test_explicit_abort_call_is_a_boot_failure(self):
        script = r"""
const { findBootFailurePatterns } = require('./scripts/test-device-health.js');
const matches = findBootFailurePatterns('abort() was called at PC 0x40381234 on core 0');
process.stdout.write(JSON.stringify(matches.map(String)));
"""
        result = subprocess.run(
            ["node", "-e", script],
            cwd=ROOT,
            check=True,
            capture_output=True,
            text=True,
        )
        self.assertEqual(1, len(json.loads(result.stdout)))

    def test_system_status_exposes_internal_dram_and_largest_block(self):
        source = (ROOT / "src/network/handlers/SystemRouteHandler.cpp").read_text(
            encoding="utf-8"
        )
        start = source.index("void SystemRouteHandler::handleSystemStatus")
        end = source.index("void SystemRouteHandler::handleSystemRestart", start)
        handler = source[start:end]
        self.assertIn(
            'FastBee::setFixedJsonField(doc, "memory", "dram8Free", FastBee::MemoryBudget::dram8Free())',
            handler,
        )
        self.assertIn(
            'FastBee::setFixedJsonField(doc, "memory", "dram8Largest", FastBee::MemoryBudget::dram8Largest())',
            handler,
        )

    def test_fleet_snapshot_uses_current_metrics_schema(self):
        source = (ROOT / "scripts" / "run-device-fleet-tests.ps1").read_text(
            encoding="utf-8"
        )
        self.assertIn('Path "/api/system/metrics"', source)
        self.assertIn("$metricsData.heap.dram_free", source)
        self.assertIn("$metricsData.heap.dram_largest", source)
        self.assertIn("$metricsData.heap.psram_free", source)

    def test_fleet_login_retries_transient_busy_responses(self):
        source = (ROOT / "scripts" / "run-device-fleet-tests.ps1").read_text(
            encoding="utf-8"
        )
        start = source.index("function Invoke-FleetLogin")
        end = source.index("function Invoke-FleetApi", start)
        block = source[start:end]
        self.assertIn("$attempt -lt 4", block)
        self.assertIn("Start-Sleep -Seconds 2", block)


if __name__ == "__main__":
    unittest.main()
