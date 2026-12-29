"""Exercise the production cross-section preflight against ArduinoJson objects."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]


class ScreenCandidateDependenciesTest(unittest.TestCase):
    def test_screen_preflight_is_pruned_only_for_headless_firmware(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        if not compiler:
            self.skipTest("C++ preprocessor required")
        source = (ROOT / "src/core/ManagedConfigApplyService.cpp").read_text(encoding="utf-8")
        start = source.index("bool ManagedConfigApplyService::combinedPreflight(")
        end = source.index("bool ManagedConfigApplyService::preflight(", start)
        for panel, unit in ((0, False), (1, False), (0, True)):
            with self.subTest(panel=panel, unit=unit):
                args = [compiler, "-E", "-P", "-x", "c++", f"-DFASTBEE_ENABLE_SCREEN_PANEL={panel}"]
                if unit:
                    args.append("-DUNIT_TEST")
                body = subprocess.run(args + ["-"], input=source[start:end], encoding="utf-8",
                                      capture_output=True, check=True, timeout=20).stdout
                if panel or unit:
                    self.assertIn("FastBee::Screen::dependenciesReady(", body)
                    self.assertIn('"SCREEN_BINDINGS_REQUIRE_REFRESH"', body)
                else:
                    self.assertNotIn("dependenciesReady(", body)
                    self.assertNotIn("SCREEN_BINDINGS_REQUIRE_REFRESH", body)
                    self.assertIn('"CAPABILITY_UNSUPPORTED"', body)
                if not unit:
                    self.assertIn("panel.adapter->preflight(", body)
                self.assertIn("reviewMigrationCandidates(", body)

    def test_only_bind_verified_sources(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        if not compiler:
            self.skipTest("C++17 compiler required")
        header = next((ROOT / ".pio/libdeps").glob("*/ArduinoJson/src/ArduinoJson.h"), None)
        if header is None:
            self.skipTest("ArduinoJson dependency required")
        with tempfile.TemporaryDirectory(prefix="screen-dependencies-") as tmp:
            binary = Path(tmp) / ("candidate.exe" if os.name == "nt" else "candidate")
            subprocess.run([compiler, "-std=c++17", "-Wall", "-Werror",
                            f"-I{ROOT / 'include'}", f"-I{header.parent}",
                            str(ROOT / "test/unit/cpp/screen_candidate_harness.cpp"),
                            "-o", str(binary)], timeout=90, check=True)
            subprocess.run([str(binary)], timeout=10, check=True)
