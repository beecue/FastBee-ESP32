"""Offline contracts for the generic S3 N4 development build. No toolchain or board."""
import configparser
import csv
import importlib
import importlib.util
import json
from pathlib import Path
import subprocess
import sys
import tempfile
from types import ModuleType, SimpleNamespace
import unittest
from unittest.mock import MagicMock, patch


ROOT = Path(__file__).resolve().parents[2]
IDF = ROOT / "scripts/idf"
ENV = "esp32s3-F4R0"


class S3F4R0BuildTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        modules = patch.dict(sys.modules)
        modules.start()
        cls.addClassCleanup(modules.stop)
        for script in IDF.glob("*.py"):
            sys.modules.pop(script.stem, None)
        sys.path.insert(0, str(IDF))
        cls.addClassCleanup(sys.path.remove, str(IDF))
        cls.entry = importlib.import_module("entry")
        cls.build = importlib.import_module("build")
        cls.baseline = importlib.import_module("baseline")
        cls.deploy = importlib.import_module("deploy")
        cls.ini = configparser.RawConfigParser(inline_comment_prefixes=(";",))
        cls.ini.read(ROOT / "platformio.ini", encoding="utf-8-sig")
        cls.flags, cls.partition = cls.build._settings(ROOT, ENV)
        (ROOT / "tmp").mkdir(exist_ok=True)

    def test_registered_for_explicit_local_builds_only(self):
        self.assertEqual(self.entry.DEVELOPMENT_TARGETS, (ENV,))
        self.assertEqual(len(self.entry.TARGETS), 10)
        self.assertNotIn(ENV, self.entry.TARGETS)
        self.assertIn(ENV, self.entry.BUILD_TARGETS)
        ini = (ROOT / "platformio.ini").read_text(encoding="utf-8-sig")
        self.entry.check_targets(ini)
        for bad in (ini + f"\n[env:{ENV}]\n", ini.replace(f"[env:{ENV}]", "[env:native-dev]")):
            with self.assertRaisesRegex(ValueError, "matrix"):
                self.entry.check_targets(bad)
        with patch.object(self.deploy, "require_lock") as lock, self.assertRaisesRegex(ValueError, "official"):
            self.deploy.deploy(SimpleNamespace(env=ENV), {})
        lock.assert_not_called()
        for target in (ENV + "-ros", "esp32s3-F4R2", "esp32s3-F4R2-ros"):
            with self.assertRaisesRegex(ValueError, "unsupported IDF"):
                self.build.board_profile(target)

    def test_cli_excludes_development_from_all_and_mixed_batches(self):
        code = """
const assert = require('node:assert/strict');
const {parseOptions} = require('./scripts/run-firmware-tests');
const {SUPPORTED_ENVIRONMENTS} = require('./scripts/test-build-artifacts');
const env = process.argv[1];
assert(!SUPPORTED_ENVIRONMENTS.includes(env));
for (const args of [[], ['--all'], ['--archive-only'], ['--all', '--framework=pio']])
    assert(!parseOptions(args).environments.includes(env));
for (const flag of ['--framework=pio', '--framework=idf', '--archive-only'])
    assert.deepEqual(parseOptions([env, flag]).environments, [env]);
for (const args of [[env, '--all'], [env, 'esp32-F4R0'], [env + ',esp32-F4R0'], [env + '-ros']])
    assert.throws(() => parseOptions(args));
"""
        result = subprocess.run(["node", "-e", code, ENV], cwd=ROOT, timeout=20, capture_output=True,
                                text=True, encoding="utf-8", errors="replace")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_s3_n4_wifi_only_has_one_slot_and_xtensa_settings(self):
        profile = self.build.board_profile(ENV)
        self.assertEqual((profile["chip"], profile["flashMiB"], profile["psramMiB"], profile["memoryType"]),
                         ("esp32s3", 4, 0, "qio_qspi"))
        self.assertEqual(self.partition, ROOT / "partitions/4MB.csv")
        with self.partition.open(encoding="utf-8-sig") as stream:
            parts = {r[0]: (int(r[3], 0), int(r[4], 0))
                     for r in csv.reader(line for line in stream if not line.startswith("#")) if r}
        self.assertEqual(set(parts), {"nvs", "otadata", "app0", "spiffs"})
        self.assertEqual(parts["app0"], (0x10000, 0x340000))
        self.assertEqual(parts["spiffs"], (0x350000, 704 * 1024))
        self.assertEqual(sum(parts["spiffs"]), 4 << 20)
        self.assertIn("-flto=2", self.flags)
        self.assertNotIn("-msave-restore", self.flags)
        self.assertIn("-DARDUINO_USB_CDC_ON_BOOT=1", self.flags)
        self.assertNotIn("-DBOARD_HAS_PSRAM", self.flags)
        self.assertIn("-DFASTBEE_USE_PSRAM=0", self.flags)
        for feature in ("I2C_SENSORS", "DS18B20", "MODBUS", "PERIPH_EXEC", "AUTH", "SESSION", "WEB_API"):
            self.assertIn(f"-DFASTBEE_ENABLE_{feature}=1", self.flags)
        for feature in ("OTA", "OTA_FS", "ETHERNET", "CELLULAR", "SCREEN_PANEL", "SCREEN_UI",
                        "POINT_HISTORY", "REMOTE_RESOURCES", "IR_REMOTE", "RF_LEARN", "LCD_GB2312",
                        "MCP_MAINTENANCE", "AI"):
            self.assertIn(f"-DFASTBEE_ENABLE_{feature}=0", self.flags)
            self.assertNotIn(f"-DFASTBEE_ENABLE_{feature}=1", self.flags)
        self.assertIn("-<robot/>", self.ini["env:" + ENV]["build_src_filter"])
        pins = self.baseline._library_pins(ENV)
        self.assertIn("adafruit/Adafruit SSD1306@2.5.17", pins)
        self.assertIn("bblanchon/ArduinoJson@7.4.2", pins)
        self.assertNotRegex(" ".join(pins), "SSLClient|TinyGSM|IRremoteESP8266|micro_ros")

    def test_idf_rejects_board_or_feature_drift(self):
        section = "env:" + ENV
        expected = {"board_build.flash_size": "8MB", "board_upload.flash_size": "8MB",
                    "board_upload.maximum_size": "8388608", "board_build.psram": "enabled",
                    "board_build.partitions": "partitions/8MB.csv"}
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-s3-n4-") as tmp:
            for key, value in expected.items():
                ini = configparser.RawConfigParser(inline_comment_prefixes=(";",))
                ini.read(ROOT / "platformio.ini", encoding="utf-8-sig")
                ini[section][key] = value
                with (Path(tmp) / "platformio.ini").open("w", encoding="utf-8") as stream:
                    ini.write(stream)
                with self.subTest(key=key), self.assertRaises(ValueError):
                    self.build._settings(Path(tmp), ENV)
        for flag in ("-DBOARD_HAS_PSRAM=1", "-DFASTBEE_USE_PSRAM=1", "-DFASTBEE_ENABLE_OTA=1",
                     "-DFASTBEE_ENABLE_OTA_FS=1", "-DFASTBEE_ENABLE_ROBOT_PREVIEW=1",
                     "-DFASTBEE_ENABLE_MICRO_ROS=1"):
            with self.subTest(flag=flag), self.assertRaises(ValueError):
                self.build.validate_s3_n4_flags([*self.flags, flag])

    def test_pio_board_overrides_and_manifest_are_checked_without_sdk(self):
        scons = ModuleType("SCons")
        scons.Script = ModuleType("SCons.Script")
        scons.Script.COMMAND_LINE_TARGETS = []
        spec = importlib.util.spec_from_file_location("n4_artifacts", ROOT / "scripts/fastbee-artifacts.py")
        hook = importlib.util.module_from_spec(spec)
        with patch.dict(sys.modules, {"SCons": scons, "SCons.Script": scons.Script}), \
                patch("builtins.Import", create=True):
            spec.loader.exec_module(hook)
        board = {"build.mcu": "esp32s3", "build.variant": "esp32s3", "build.flash_mode": "qio",
                 "build.flash_size": "4MB", "upload.flash_size": "4MB",
                 "build.filesystem": "littlefs", "build.partitions": "partitions/4MB.csv"}
        values = {"$BOARD": "esp32-s3-devkitc-1", "$PROJECT_DIR": str(ROOT), "$PIOENV": ENV,
                  "$PARTITIONS_TABLE_CSV": str(self.partition), "$ESP32_APP_OFFSET": "0x10000"}
        hook.env = MagicMock()
        hook.env.subst.side_effect = lambda key: values.get(key, key)
        hook.env.get.side_effect = lambda key: self.flags if key == "BUILD_FLAGS" else values.get("$" + key)
        hook.env.BoardConfig.return_value = board
        hook.validate_s3_board(self.flags, "S3 N4")
        for key, value in (("build.flash_size", "8MB"), ("upload.flash_size", "8MB"),
                           ("build.psram_type", "opi"), ("build.mcu", "esp32"), ("build.psram", "enabled")):
            with self.subTest(key=key), patch.dict(board, {key: value}), self.assertRaises(ValueError):
                hook.validate_s3_board(self.flags, "S3 N4")
        for action in ("upload", "uploadfs", "erase"):
            with patch.object(hook, "COMMAND_LINE_TARGETS", [action]), self.assertRaisesRegex(ValueError, "build-only"):
                hook.validate_s3_board(self.flags, "S3 N4")
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-s3-manifest-") as folder, \
                patch.object(hook, "collect_flash_images", return_value=[]):
            hook.write_manifest(folder, "firmware.bin")
            manifest = json.loads((Path(folder) / "manifest.json").read_text(encoding="utf-8"))
            self.assertIs(manifest["developmentOnly"], True)
            self.assertNotIn("microRosSha256", manifest)
            self.assertNotIn("psramBus", manifest)
            self.assertEqual(manifest["environment"], ENV)


if __name__ == "__main__":
    unittest.main()
