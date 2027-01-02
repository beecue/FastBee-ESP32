"""Validate fixed wiring and role sharing with both real S3 resource profiles."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class OsptekBoardTests(unittest.TestCase):
    def test_fixed_rgb_exception_precedes_generic_usb_rejection(self):
        # The planner, activation and setup paths must agree. A previous
        # build rejected the real panel on GPIO20 only at final setup.
        source = (ROOT / "src/core/PeripheralManager.cpp").read_text(encoding="utf-8")
        setup = source.split("bool PeripheralManager::setupHardware(", 1)[1]
        before, after = setup.split("if (!isValidPin(p))", 1)
        self.assertIn("if (config.osptekRgbPin(p)) continue;", before)
        self.assertIn("ScreenDevice::instance().configure", after)

    def test_planner(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        if not compiler:
            self.skipTest("Needs a C++17 compiler")
        (ROOT / "tmp").mkdir(exist_ok=True)
        for dedicated in (0, 1):
            with self.subTest(dedicated=dedicated), tempfile.TemporaryDirectory(
                    dir=ROOT / "tmp", prefix="fastbee-board-") as folder:
                binary = Path(folder) / ("board.exe" if os.name == "nt" else "board")
                command = [
                    compiler, "-std=c++17", "-DUNIT_TEST", "-DCONFIG_IDF_TARGET_ESP32S3=1",
                    "-DARDUINOJSON_ENABLE_STD_STRING=1", "-DARDUINOJSON_ENABLE_ARDUINO_STRING=0",
                    f"-DFASTBEE_BOARD_OSPTEK_4PRO={dedicated}", "-Itest/unit/cpp/mocks",
                    "-Itest/mocks", "-Iinclude", "test/unit/cpp/osptek_board_harness.cpp",
                    "src/core/BoardProfile.cpp", "src/core/PeripheralResourcePlanner.cpp",
                    "src/core/PeripheralNetworkResources.cpp", "-o", str(binary),
                ]
                for args in (command, [str(binary)]):
                    result = subprocess.run(args, cwd=ROOT, capture_output=True, text=True,
                                            encoding="utf-8", errors="replace", timeout=120)
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
