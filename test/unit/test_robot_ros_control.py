"""Full F4 control profiles, image boundaries and real robot configuration/agent clients."""
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(os.environ.get("FASTBEE_TEST_ROOT", Path(__file__).resolve().parents[2]))
SUPPORT = Path(os.environ.get("FASTBEE_TEST_SUPPORT_ROOT", ROOT))
CPP = ROOT / "test/unit/cpp"
SOURCE = ROOT / "src/robot"
ROS = runpy.run_path(str(ROOT / "scripts/robot-ros/integration.py"))
IMAGE = runpy.run_path(str(ROOT / "scripts/robot-ros/control_image.py"))
COMPARE = runpy.run_path(str(ROOT / "scripts/robot-ros/compare_control.py"))
R2 = "esp32s3-F4R2-ros"


class ControlTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        script = r"""
const assert = require('node:assert/strict');
const {render} = require('./scripts/robot-ros/control');
const web = require('./scripts/web-profile');
const {targets, supports} = require('./scripts/product-profiles');
const source = require('node:fs').readFileSync(web.PLATFORMIO_INI, 'utf8');
const results = {};
for (const ram of [0, 2]) {
    const target = 'esp32s3-F4R' + ram + '-ros';
    assert(!targets.includes(target) && !supports(target, 'microRos'));
    assert(!web.parseIni(source).has('env:' + target));
    const text = render(source, target);
    const sections = web.parseIni(text);
    assert.deepEqual([...sections.keys()].filter(k => k.startsWith('env:')), ['env:' + target]);
    const env = sections.get('env:' + target);
    const rawFlags = env.get('build_flags');
    assert(rawFlags.includes('-Wl,--wrap=dns_clear_cache'));
    assert(!rawFlags.includes('-Wl') && !rawFlags.includes('--wrap=dns_clear_cache'));
    assert.deepEqual(env.get('board_build.partitions'), ['partitions/4MB.csv']);
    assert.deepEqual(env.get('board_build.memory_type'), ['qio_qspi']);
    assert.equal(env.get('board_build.psram')?.join(), ram ? 'enabled' : undefined);
    assert(!env.get('build_src_filter').join('').includes('-<robot/>'));
    const flags = web.resolveBuildFlagsFromIni(text, target).buildFlags;
    const caps = web.capabilitiesFromBuildFlags(flags, target);
    for (const key of ['robotConsole', 'robotPreview', 'microRos', 'microRosUdp', 'microRosScalar',
        'microRosOdometry', 'chassis', 'pcnt', 'motorClosedLoop', 'webApi', 'auth', 'session'])
        assert.equal(caps[key], true, key);
    for (const key of ['microRosSerial', 'microRosMotion', 'ota', 'otaFs', 'camera', 'mcpConfigBridge'])
        assert(!caps[key], key);
    for (const f of ['AUTH', 'WEB_SERVER', 'WEB_API', 'SESSION', 'ROBOT_PREVIEW', 'ROBOT_CONSOLE',
                     'MICRO_ROS_UDP', 'MICRO_ROS_ODOMETRY', 'CHASSIS', 'PID_CONTROL', 'ROBOT_BATTERY'])
        assert.throws(() => web.capabilitiesFromBuildFlags(
            flags.filter(x => x !== '-DFASTBEE_ENABLE_' + f + '=1'), target));
    for (const extra of ['-DFASTBEE_ENABLE_MICRO_ROS_MOTION=1', '-DFASTBEE_ENABLE_OTA=1',
                          '-DFASTBEE_ENABLE_MICRO_ROS_SERIAL=1', '-DBOARD_HAS_PSRAM'])
        assert.throws(() => web.capabilitiesFromBuildFlags([...flags, extra], target));
    assert.throws(() => web.capabilitiesFromBuildFlags(flags, 'esp32s3-F4R0'));
    assert.throws(() => web.capabilitiesFromBuildFlags(flags, 'esp32s3-F16R8'));
    assert.throws(() => web.capabilitiesFromBuildFlags([], target));
    results[target] = {flags, defines: web.parseDefines(flags), caps};
}
const r2 = 'esp32s3-F4R2-ros';
for (const mode of ['vehicle', 'vehicle-no-scan']) {
    const flags = web.resolveBuildFlagsFromIni(render(source, r2, mode), r2).buildFlags;
    const caps = web.capabilitiesFromBuildFlags(flags, r2);
    for (const key of ['microRosMotion', 'microRosSensors', 'microRosUdp', 'microRosOdometry',
                       'microRosScalar', 'robotConsole', 'auth', 'session', 'motorClosedLoop'])
        assert.equal(caps[key], true, key);
    for (const key of ['microRosScan', 'lidarFullScan']) assert.equal(!!caps[key], mode === 'vehicle');
    for (const key of ['microRosSerial', 'ota', 'otaFs', 'camera']) assert(!caps[key]);
    assert.throws(() => render(source, 'esp32s3-F4R0-ros', mode));
    for (const key of ['AUTH', 'MICRO_ROS_SENSORS', 'MICRO_ROS_MOTION', 'ROBOT_CONSOLE'])
        assert.throws(() => web.capabilitiesFromBuildFlags(
            flags.filter(x => x !== '-DFASTBEE_ENABLE_' + key + '=1'), r2));
    results[mode] = {flags, defines: web.parseDefines(flags), caps};
}
assert.throws(() => render(source, r2, 'unknown'));
for (const bad of ['esp32s3-F4R4-ros', 'esp32s3-F4R0', 'esp32s3-F16R8'])
    assert.throws(() => render(source, bad));
process.stdout.write(JSON.stringify(results));
"""
        cls.profiles = json.loads(subprocess.check_output(["node", "-e", script], cwd=ROOT, timeout=30))
        cls.vehicles = {key: cls.profiles.pop(key) for key in ("vehicle", "vehicle-no-scan")}
        (ROOT / "tmp").mkdir(exist_ok=True)

    def test_vehicle_requires_matching_sdk_and_web(self):
        for mode, data in self.vehicles.items():
            scan = mode == "vehicle"
            groups = ["scalar", "odometry", "motion", "sensors"] + (["scan"] if scan else [])
            plan = ROS["selected"](R2, data["defines"])
            self.assertEqual(plan, ROS["profile"]("udp", groups, control=R2))
            self.assertEqual(plan["rmw"]["RMW_UXRCE_MAX_PUBLISHERS"], 4 if scan else 3)
            self.assertEqual(plan["rmw"]["RMW_UXRCE_MAX_SUBSCRIPTIONS"], 4)
            self.assertEqual(plan["rmw"]["RMW_UXRCE_STREAM_HISTORY_OUTPUT"], 8 if scan else 4)
            with self.assertRaises(ValueError):
                ROS["profile"]("udp", groups, control="esp32s3-F4R0-ros")
            for key in ("MICRO_ROS_SENSORS", "MICRO_ROS_MOTION", "AUTH", "SESSION", "LIDAR_FULL_SCAN"):
                bad = dict(data["defines"])
                bad["FASTBEE_ENABLE_" + key] = "1" if key == "LIDAR_FULL_SCAN" and not scan else "0"
                with self.assertRaises(ValueError):
                    ROS["selected"](R2, bad)
            with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-ros-web-") as tmp:
                web = Path(tmp) / "web-resource-manifest.json"
                web.write_text(json.dumps(dict(environment=R2, compiledCapabilities=data["caps"], resources=[])))
                for wrong in ("compact", "vehicle-no-scan" if scan else "vehicle"):
                    with self.assertRaisesRegex(ValueError, "capabilities"):
                        IMAGE["inspect_web"](Path(tmp), R2, wrong)
                with self.assertRaisesRegex(ValueError, "missing compressed"):
                    IMAGE["inspect_web"](Path(tmp), R2, mode)

    def test_comparison_keeps_signed_deltas_and_rejects_mixed_toolchains(self):
        compare = COMPARE["compare"]
        def sample(mode, value, compiler="same"):
            return dict(controlMode=mode, **dict.fromkeys(COMPARE["FIELDS"], value)), {"compiler": compiler}
        with patch.dict(compare.__globals__, inspect=sample):
            builds = [("compact", 10), ("vehicle-no-scan", 9), ("vehicle", 20)]
            diff = compare(builds)
            self.assertEqual([r["staticDramBytes"] for r in diff["deltas"]], [-1, 11])
            self.assertEqual(diff["runtimeHeap"], "NOT_RUN")
            for bad in (builds[:1], builds[:1] * 2, [builds[0], ("vehicle", 2, "other")]):
                with self.assertRaises(ValueError):
                    compare(bad)

    def test_sealed_sdk_and_telemetry_are_not_interchangeable(self):
        for target, data in self.profiles.items():
            plan = ROS["selected"](target, data["defines"])
            self.assertEqual(plan, ROS["profile"]("udp", ["scalar", "odometry"], control=target))
            for name in ("PUBLISHERS", "SUBSCRIPTIONS", "HISTORY"):
                self.assertEqual(plan["rmw"]["RMW_UXRCE_MAX_" + name], 1)
            self.assertGreaterEqual(plan["rmw"]["RMW_UXRCE_STREAM_HISTORY_OUTPUT"] * 512, 800)
            self.assertNotEqual(plan, ROS["profile"]("serial", ["scalar"], target))
            self.assertEqual(plan["lock"]["sdk"]["psramMiB"], IMAGE["RAM"][target])
            self.assertEqual(plan["lock"]["sdk"]["arduino"], "3.3.8")
            self.assertEqual(plan["lock"]["sdk"]["status"], "UNVERIFIED")
            with self.assertRaises(ValueError):
                ROS["configure_idf"](target, data["defines"])
            with self.assertRaises(ValueError):
                ROS["profile"]("serial", ["scalar"], control=target)
            for wrong in ("esp32s3-F16R8", "esp32s3-F4R0", *(t for t in self.profiles if t != target)):
                with self.assertRaises(ValueError):
                    ROS["selected"](wrong, data["defines"])

    def test_robot_and_ros_are_opt_in(self):
        registry = (ROOT / "src/core/RuntimeFeatureManager.cpp").read_text(encoding="utf-8")
        for key in ("robot", "microRos"):
            self.assertRegex(registry, r'registerFeature\(\{"' + key + r'",[^\n]*true, false,')
        features = json.loads((ROOT / "data/config/features.json").read_text(encoding="utf-8-sig"))
        for key in ("robot", "microRos"):
            self.assertFalse(features.get("features", features).get(key, {}).get("enabled", False))

    def test_real_configuration_and_agent_with_compiled_control_flags(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertTrue(compiler)
        deps = SUPPORT / ".pio/libdeps"
        explicit = os.environ.get("FASTBEE_TEST_ARDUINOJSON_INCLUDE")
        paths = [Path(explicit)] if explicit else sorted(deps.glob("*/ArduinoJson/src"))
        headers = next(p for p in paths if (p / "ArduinoJson.h").is_file())
        for target, data in [*self.profiles.items(), ("vehicle", self.vehicles["vehicle"])]:
            flags = [x for x in data["flags"] if x.startswith(("-DFASTBEE_", "-DBOARD_HAS_PSRAM"))]
            for name, sources in (("config", ["RobotConfig.cpp"]),
                                  ("agent", ["RobotAgent.cpp", "MicroRosClient.cpp", "MicroRosValidation.cpp"])):
                if target == "vehicle" and name == "config":
                    continue  # The multi-mapping harness links and exercises RobotConfig as well.
                with self.subTest(target=target, harness=name), tempfile.TemporaryDirectory(
                        dir=ROOT / "tmp", prefix="fastbee-ros-control-") as tmp:
                    exe = Path(tmp) / ("robot.exe" if os.name == "nt" else "robot")
                    mocks = [f"-I{CPP / ('robot_' + name + '_mock')}"]
                    harness = CPP / f"robot_{name}_harness.cpp"
                    if target == "vehicle":
                        harness = CPP / "robot_ros_runtime_harness.cpp"
                        mocks.append(f"-I{CPP / 'robot_config_mock'}")
                        sources.extend(["RobotConfig.cpp", "RobotRosRuntime.cpp",
                                        "RobotRosControl.cpp", "RobotRosMappings.cpp"])
                    command = [compiler, "-std=c++17", "-pthread", "-DCONFIG_IDF_TARGET_ESP32S3=1", *flags,
                               f"-I{headers}", *mocks,
                               f"-I{ROOT / 'include'}", f"-I{SOURCE}",
                               str(harness), *(str(SOURCE / s) for s in sources),
                               "-o", str(exe)]
                    if name == "agent":
                        command.insert(1, "-DUNIT_TEST")
                    subprocess.run(command, cwd=tmp, timeout=120, check=True)
                    subprocess.run([str(exe)], cwd=tmp, timeout=20, check=True)

    def test_packaging_rejects_wrong_capability_or_incomplete_flash(self):
        for target, data in self.profiles.items():
            with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-ros-image-") as tmp:
                root = Path(tmp)
                resources = ["pages/robot.html", "pages/features.html", "js/modules/robot.js", "js/modules/robot-axes.js", "js/modules/robot-video.js"]
                for name in resources:
                    f = root / (name + ".gz")
                    f.parent.mkdir(exist_ok=True, parents=True)
                    f.write_bytes(b"content")
                web = root / "web-resource-manifest.json"
                record = dict(environment=target, resources=resources, compiledCapabilities=data["caps"])
                web.write_text(json.dumps(record), encoding="utf-8")
                self.assertEqual(IMAGE["inspect_web"](root, target), len(resources) * 7)
                video = root / "js/modules/robot-video.js.gz"
                video.unlink()
                with self.assertRaisesRegex(ValueError, "robot-video"):
                    IMAGE["inspect_web"](root, target)
                video.write_bytes(b"content")
                record["compiledCapabilities"] = {**data["caps"], "auth": False}
                web.write_text(json.dumps(record), encoding="utf-8")
                with self.assertRaises(ValueError):
                    IMAGE["inspect_web"](root, target)
                flash = bytearray(b"\xff" * (4 << 20))
                entries = []
                for offset, name, length in [(0, "bootloader.bin", 1024), (0x8000, "partitions.bin", 3072),
                        (0xe000, "boot_app0.bin", 8192), (0x10000, "firmware.bin", IMAGE["LIMIT"]),
                        (0x350000, "littlefs.bin", 0xb0000)]:
                    part = b"\xe9\x03\x02\x2f" + bytes(length - 4)
                    (root / name).write_bytes(part)
                    flash[offset:offset + length] = part
                    entries.append(dict(file=name, offset=hex(offset)))
                manifest = dict(environment=target, application="fastbee-control", developmentOnly=True,
                                releaseApproved=False, status="UNVERIFIED", customFeatures=True, flashMiB=4,
                                psramMiB=IMAGE["RAM"][target], psramBus="qspi", transport="udp",
                                microRosSha256="a" * 64, flashImages=entries)
                (root / "manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
                image = root / "factory-with-fs.bin"
                image.write_bytes(flash)
                self.assertEqual(IMAGE["inspect_image"](root, target)["budgetFreeBytes"], 0)
                flash[-1] ^= 1
                image.write_bytes(flash)
                with self.assertRaisesRegex(ValueError, "segment"):
                    IMAGE["inspect_image"](root, target)
                flash[-1] ^= 1
                app = root / "firmware.bin"
                app.write_bytes(app.read_bytes() + b"\xff")
                image.write_bytes(flash)
                with self.assertRaisesRegex(ValueError, "budget"):
                    IMAGE["inspect_image"](root, target)


if __name__ == "__main__":
    unittest.main()
