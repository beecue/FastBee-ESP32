"""S06 offline tests. No device enumeration, download, GPIO or live Wi-Fi."""
import importlib
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/idf"))
try:
    probe = importlib.import_module("probe_waveshare_7b")
finally:
    sys.path.pop(0)


class WaveshareProbeTests(unittest.TestCase):
    def test_explicit_kit_and_revision(self):
        for kit, revision in (("7b", ""), ("generic", "3.0"), ("7b-c", "2.0"), ("", "1.3")):
            with self.assertRaises(ValueError):
                probe.settings(kit, revision)
        for kit in ("7b", "7b-c"):
            for revision in ("1.3", "3.0"):
                values, deps = probe.settings(kit, revision)
                self.assertEqual("esp_video" in deps, kit == "7b-c")
                self.assertEqual("CAMERA_OV5647" in values, kit == "7b-c")
                self.assertEqual(values["ESP32P4_SELECTS_REV_LESS_V3"], "y" if revision == "1.3" else "n")
                self.assertEqual(values["ESP_HOSTED_SDIO_GPIO_RESET_SLAVE"], "54")
                self.assertEqual(values["ESP_WIFI_SOFTAP_SUPPORT"], "y")
                self.assertEqual(values["ESPTOOLPY_FLASHSIZE_32MB"], "y")
                self.assertEqual(values["ESP_HOSTED_TRANSPORT_RESTART_ON_FAILURE"], "n")

    def test_hosted_and_dependency_mismatches(self):
        values, deps = probe.settings("7b", "3.0")
        required = {**values, **probe.RESOLVED}
        for key, value in (("ESP_HOSTED_GPIO_SLAVE_RESET_SLAVE", "50"),
                           ("ESP_HOSTED_IDF_SLAVE_TARGET", '"esp32c5"'),
                           ("ESP_WIFI_SOFTAP_SUPPORT", "n"), ("ESP_HOSTED_SDIO_PIN_D3", "14")):
            lines = [f"CONFIG_{k}={v}" for k, v in {**required, key: value}.items()]
            with self.assertRaisesRegex(ValueError, key):
                probe.camera_bsp.require_config(lines, required)
        lock = "dependencies:\n" + "".join(f"  espressif/{k}:\n    version: {v}\n" for k, v in deps.items())
        lock += "  idf:\n    version: 5.5.4\ntarget: esp32p4\n"
        probe.check_dependencies(lock, deps)
        for invalid in (lock.replace("esp32p4", "esp32s3"), lock.replace("2.12.3", "1.4.0"),
                        lock + "  espressif/esp_video:\n    version: 2.6.0\n", lock + lock):
            with self.assertRaises(ValueError):
                probe.check_dependencies(invalid, deps)

    def test_reserved_profiles_and_bad_selections(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        if not compiler:
            self.skipTest("C++17 compiler required")
        with tempfile.TemporaryDirectory(prefix="fastbee-7b-") as temp:
            exe = str(Path(temp) / "board.exe")
            args = [compiler, "-std=c++17", "-Iinclude", "src/core/BoardProfile.cpp"]
            p4 = "-DCONFIG_IDF_TARGET_ESP32P4=1"
            kit = "-DFASTBEE_PROBE_WAVESHARE_KIT="
            for sku in ("32510", "32511"):
                subprocess.run([*args, p4, kit + sku, "test/unit/cpp/waveshare_p4_board.cpp", "-o", exe],
                               check=True, cwd=ROOT, timeout=120)
                subprocess.run([exe], check=True, cwd=ROOT, timeout=15)
            for flags in ([p4, kit+"1"], [p4, kit+"32511", "-DFASTBEE_ENABLE_CAMERA=1"],
                          [p4, kit+"32510", "-DFASTBEE_BOARD_HIWONDER_P4C5_CAM=1"],
                          ["-DCONFIG_IDF_TARGET_ESP32S3=1", kit+"32510"]):
                result = subprocess.run([*args, *flags, "-fsyntax-only"], cwd=ROOT,
                                        capture_output=True, timeout=120)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(b"Waveshare", result.stderr)
