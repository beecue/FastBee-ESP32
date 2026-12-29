"""JC V3 control bus and migration rehearsal. No hardware or serial traffic."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/idf"))
try:
    import jc1060_fit as layout
    import jc1060_slot as slot
    import jc1060_firmware as firmware
finally:
    sys.path.pop(0)


class JcV3Tests(unittest.TestCase):
    def test_v3_physical_table_unchanged(self):
        oem, logical = slot.maps()
        self.assertNotEqual(logical, oem)
        self.assertEqual(layout.decode(logical[:0xc00]), layout.PLAN)
        first = bytearray(b"\x77" * layout.CAPACITY)
        first[layout.TABLE:layout.TABLE + layout.SECTOR] = oem
        current = bytes(first)
        image = b"\x11" * (layout.END - layout.APP)
        self.assertEqual(slot.rehearse(first, current, image),
                         dict(cases=6, physicalTableChanged=False, outsideSlotChanged=False))
        for bad in (image[:-1], image + b"1"):
            with self.assertRaises(ValueError):
                slot.rehearse(first, current, bad)
        first[layout.TABLE + layout.SECTOR - 1] = 0
        with self.assertRaises(ValueError):
            slot.rehearse(first, bytes(first), image)
        with self.assertRaises(ValueError):
            slot.pack(b"\xe9" * 1024, b"\xff" * layout.PLAN["spiffs"][3], "00" * 32)

    def test_private_profile(self):
        import json
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-jc-profile-") as td:
            config = Path(td)
            for name in ("features.json", "peripherals.json"):
                shutil.copyfile(ROOT / "data/config" / name, config / name)
            firmware.profile(config)
            features = json.loads((config / "features.json").read_bytes())["features"]
            self.assertTrue(all(features[key]["enabled"] for key in ("screenPanel", "audio")))
            screen, = json.loads((config / "peripherals.json").read_bytes())["peripherals"]
            self.assertEqual(screen["type"], 56)
            self.assertEqual(screen["params"]["pins"], dict(backlight=23, rst=-1, touchInt=-1,
                                                           touchRst=-1, touchSda=7, touchScl=8))
            with self.assertRaises(ValueError):
                firmware.profile(config)

    def test_still_lifecycle(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-jc-frame-") as td:
            directory = Path(td)
            names = ("core/FeatureFlags", "core/AudioService", "core/I2CBusManager", "camera/boards/JcOv02c10",
                     "driver/isp", "esp_cache", "esp_cam_ctlr", "esp_cam_ctlr_csi", "esp_heap_caps",
                     "esp_ldo_regulator", "esp_attr")
            for name in names:
                file = directory / (name + ".h")
                file.parent.mkdir(exist_ok=True, parents=True)
                file.write_text("#pragma once\n", "ascii")
            binary = directory / ("still.exe" if os.name == "nt" else "still")
            subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                            *["-I" + str(p) for p in (directory, ROOT / "include", ROOT / "src",
                                                      ROOT / "vendor/jc1060-ov02c10")],
                            str(ROOT / "test/unit/cpp/jc_still.cpp"), "-o", str(binary)],
                           timeout=90, check=True)
            subprocess.run([str(binary)], timeout=15, check=True)

    def test_sccb(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-jc-sccb-") as td:
            target = Path(td)
            (target / "core").mkdir()
            (target / "core/I2CBusManager.h").write_text("#pragma once\n", "ascii")
            binary = target / ("sccb.exe" if os.name == "nt" else "sccb")
            subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                            "-DCONFIG_IDF_TARGET_ESP32P4=1", "-DFASTBEE_BOARD_JC1060P470C=1",
                            "-I" + str(target), "-I" + str(ROOT / "include"),
                            str(ROOT / "test/unit/cpp/jc_ov02c10.cpp"), "-o", str(binary)],
                           timeout=60, check=True)
            subprocess.run([str(binary)], timeout=10, check=True)

    def test_sector_and_fs_budget(self):
        app, fs = 0x580000, 0x170000
        self.assertEqual(layout.fit(app - 1, fs - 256, 256), {"appSectorSlack": 0, "fsSlack": 0})
        for values in ((app + 1, fs), (app, fs, 1), (app, 0), (True, 1), (1, 1, -1), (0, 1)):
            with self.assertRaises(ValueError):
                layout.fit(*values)

    def test_recovery_boundaries(self):
        original = bytearray(b"\x77" * layout.CAPACITY)
        original[0x10000:0x10C00] = layout.table(layout.FACTORY)
        other = bytes(original)
        result = layout.rehearse(original, other)
        self.assertEqual(result["recoveryCases"], 6)
        self.assertEqual(result["protectedBytes"], 0x8FF000)
        for field in ("writeAllowed", "powerLossSafe", "physicalRestore", "ota"):
            self.assertFalse(result[field])
        for bad in (original, other[:-1], other[:-1] + b"x"):
            with self.assertRaises(ValueError):
                layout.rehearse(original, bad)
        dual = bytearray(original)
        dual[0x8000:0x8C00] = layout.table(layout.PLAN)
        with self.assertRaisesRegex(ValueError, "Ambiguous second partition table"):
            layout.rehearse(dual, bytes(dual))
        original[0x10010] ^= 1
        with self.assertRaises(ValueError):
            layout.rehearse(original, bytes(original))
        original[0x10000:0x10C00] = layout.table(layout.PLAN)
        with self.assertRaises(ValueError):
            layout.rehearse(original, bytes(original))
        for start, size in ((0x8000, 0x1000), (0x21000, 0x700000), (0x20000, 0x700001)):
            with self.assertRaises(ValueError):
                layout.table(dict(layout.FACTORY, factory=(0, 0, start, size)))
