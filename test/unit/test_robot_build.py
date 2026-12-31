"""Isolate the optional micro-ROS package from all other IDF builds."""

import hashlib
import importlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch


ROOT = Path(__file__).resolve().parents[2]
TARGET = "esp32s3-F16R8"
ROS = "FASTBEE_ENABLE_MICRO_ROS"
ROS_FLAG = "-D" + ROS + "=1"


class RobotBuildTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with patch.dict(sys.modules), patch.object(sys, "path", [str(ROOT / "scripts/idf"), *sys.path]):
            for name in ("build", "entry", "baseline", "artifacts", "compare", "compare_images",
                         "compare_elf", "compare_sdk"):
                sys.modules.pop(name, None)
            cls.build = importlib.import_module("build")
            cls.baseline = importlib.import_module("baseline")
            cls.artifacts = importlib.import_module("artifacts")

    def setUp(self):
        tmp = ROOT / "tmp"
        tmp.mkdir(exist_ok=True)
        work = tempfile.TemporaryDirectory(dir=tmp, prefix="fastbee-robot-build-")
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.ctx = {"root": self.root, "pio": self.root / "isolated", "run": self.root / "logs",
                    "tools": {"core": self.root, "pio_python": Path(sys.executable)}}
        env = patch.dict(os.environ, {})
        env.start()
        self.addCleanup(env.stop)
        for key in ("FASTBEE_MICRO_ROS_DIR", "FASTBEE_MICRO_ROS_SHA256", "PLATFORMIO_RUN_JOBS"):
            os.environ.pop(key, None)

    def test_disabled_and_local_modules_do_not_read_the_sdk(self):
        os.environ.update(FASTBEE_MICRO_ROS_DIR="missing", FASTBEE_MICRO_ROS_SHA256="invalid")
        with patch.object(self.build.runpy, "run_path", side_effect=AssertionError("unexpected SDK load")):
            for flags in ([], ["-D" + ROS + "=0"], ["-DFASTBEE_ENABLE_DC_MOTOR=1"]):
                result = self.baseline._environment(self.ctx, flags)
                self.assertNotIn("FASTBEE_MICRO_ROS_DIR", result)
                self.assertNotIn("FASTBEE_MICRO_ROS_SHA256", result)
            self.assertIsNone(self.build._micro_ros(TARGET, {ROS: "0"}, self.root))
            self.assertIsNone(self.build._micro_ros("esp32c3-F4R0", {}, self.root))
            tools = {k: self.root for k in ("python", "compiler_bin", "cmake", "ninja", "idf", "rom")}
            idf_env = self.build._environment(tools, self.root, "esp32s3")
            self.assertFalse(any(key.startswith("FASTBEE_MICRO_ROS_") for key in idf_env))

    def test_pio_whitelist_anchors_the_sdk_before_changing_directory(self):
        with self.assertRaisesRegex(ValueError, "FASTBEE_MICRO_ROS_DIR"):
            self.baseline._environment(self.ctx, [ROS_FLAG])
        package = self.root / "sdk"
        package.mkdir()
        manifest = package / "manifest.json"
        manifest.write_bytes(b"{}")
        pin = hashlib.sha256(manifest.read_bytes()).hexdigest()
        os.environ.update(FASTBEE_MICRO_ROS_DIR="sdk", FASTBEE_MICRO_ROS_SHA256=pin.upper(),
                          FASTBEE_MICRO_ROS_EXTRA="untrusted", PLATFORMIO_BUILD_FLAGS="-DBAD")
        env = self.baseline._environment(self.ctx, [ROS_FLAG])
        self.assertEqual(env["FASTBEE_MICRO_ROS_DIR"], str(package.resolve()))
        self.assertEqual(env["FASTBEE_MICRO_ROS_SHA256"], pin)
        self.assertNotIn("FASTBEE_MICRO_ROS_EXTRA", env)
        self.assertNotIn("PLATFORMIO_BUILD_FLAGS", env)
        manifest.write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "untrusted micro-ROS"):
            self.baseline._environment(self.ctx, [ROS_FLAG])

    def test_idf_rejects_different_or_unidentified_pio_package(self):
        pin = "a" * 64
        plan = {"sha256": pin, "folders": [], "cmake": ""}
        manifest = self.root / "manifest.json"
        module = {"configure_idf": Mock(return_value=plan)}
        with patch.object(self.build.runpy, "run_path", return_value=module):
            for bad in ({}, {"microRosSha256": pin}, {"customFeatures": True},
                        {"customFeatures": True, "microRosSha256": "b" * 64}):
                manifest.write_text(json.dumps(bad), encoding="utf-8")
                with self.subTest(bad=bad), self.assertRaisesRegex(ValueError, "packages differ"):
                    self.build._micro_ros(TARGET, {ROS: "1"}, self.root)
            manifest.write_text(json.dumps({"customFeatures": True, "microRosSha256": pin}), encoding="utf-8")
            self.assertIs(self.build._micro_ros(TARGET, {ROS: "1"}, self.root), plan)

    def test_duplicate_flags_are_not_hidden_before_robot_validation(self):
        ini = (ROOT / "platformio.ini").read_text(encoding="utf-8-sig")
        prefix, section = ini.split("[env:" + TARGET + "]")
        flag = "-DFASTBEE_ENABLE_DC_MOTOR=1"
        section = section.replace("build_flags =", f"build_flags =\n\t{flag}\n\t{flag}", 1)
        (self.root / "platformio.ini").write_text(prefix + "[env:" + TARGET + "]" + section, encoding="utf-8")
        with patch.object(self.build.subprocess, "run", side_effect=ValueError("rejected")) as validate:
            with self.assertRaisesRegex(ValueError, "rejected"):
                self.build._settings(self.root, TARGET)
            self.assertGreaterEqual(json.loads(validate.call_args.kwargs["input"]).count(flag), 2)

    def test_archive_only_rechecks_the_package_across_both_builds(self):
        check = self.artifacts.check_robot_package
        pin = "a" * 64
        built = {"defines": {ROS: "1"}, "microRosSha256": pin}
        baseline = {"microRosSha256": pin}
        lock = self.root / "idf/c0.lock.json"
        lock.parent.mkdir()
        lock.write_text(json.dumps({"microRos": pin}), encoding="utf-8")
        with patch.object(self.artifacts, "_micro_ros", return_value={"sha256": pin}) as sdk:
            self.assertIsNone(check(self.root, TARGET, {"defines": {}}, {}))
            with self.assertRaisesRegex(ValueError, "Unexpected"):
                check(self.root, TARGET, {"defines": {ROS: "0"}}, baseline)
            sdk.assert_not_called()
            self.assertEqual(check(self.root, TARGET, built, baseline), pin)
            sdk.assert_called_once_with(TARGET, built["defines"], self.root / "pio")
            for left, right in ((built, {}), (dict(built, microRosSha256="b" * 64), baseline)):
                with self.assertRaisesRegex(ValueError, "receipts differ"):
                    check(self.root, TARGET, left, right)
            lock.write_text("{}", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "receipts differ"):
                check(self.root, TARGET, built, baseline)

    def test_archive_manifest_accepts_only_the_checked_pin(self):
        script = """
const assert = require('node:assert/strict');
const {microRosArchivePin: pin} = require('./scripts/run-firmware-tests');
const receipt = {env: 'esp32s3-F16R8', microRosSha256: 'a'.repeat(64)};
const pio = {customFeatures: true, microRosSha256: receipt.microRosSha256};
assert.equal(pin({}, {}), undefined);
assert.equal(pin(receipt, pio), receipt.microRosSha256);
for (const [left, right] of [
    [{}, pio], [receipt, {}], [receipt, {...pio, customFeatures: false}],
    [{...receipt, env: 'esp32s3-F8R8'}, pio], [receipt, {...pio, microRosSha256: 'b'.repeat(64)}],
    [{...receipt, microRosSha256: 'x'}, {...pio, microRosSha256: 'x'}]
]) assert.throws(() => pin(left, right), /micro-ROS/);
"""
        subprocess.run(["node", "-e", script], cwd=ROOT, check=True, timeout=20)


if __name__ == "__main__":
    unittest.main()
