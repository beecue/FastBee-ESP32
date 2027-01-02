"""Exercise the production S3 direct RGB path with the shared IDF/heap fakes."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from test.unit.test_screen_panel_contract import braced_block

ROOT = Path(__file__).resolve().parents[2]
CPP = ROOT / "test/unit/cpp"


class Rgb800BackendTests(unittest.TestCase):
    def test_direct_rgb_profile_rotation_pressure_and_reuse(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        if not compiler:
            self.skipTest("A C++17 compiler is required")
        # Reuse the existing address leases, heap probes, panel driver and
        # fault injection. Only the mock's physical geometry changes here.
        fixture = (CPP / "rgb_display_backend_harness.cpp").read_text(encoding="utf-8")
        fixture = fixture[:fixture.index("class DefaultServiceDisplay")]
        for old, new in [
            ("frame[480*480]", "frame[800*480]"),
            ("x2<=480 && y2<=480", "x2<=800 && y2<=800"),
            ("px=479-px", "px=799-px"),
            ("panel->frame[py*480+px]", "assert(px>=0 && px<800 && py>=0 && py<480); "
                                       "panel->frame[py*800+px]"),
            ("void digitalWrite(int, int) {}", "void digitalWrite(int pin, int) { assert(pin>=0); }"),
        ]:
            self.assertIn(old, fixture)
            fixture = fixture.replace(old, new)
        config = (ROOT / "include/core/PeripheralConfig.h").read_text(encoding="utf-8")
        backend = (ROOT / "include/screen/ScreenBackend.h").read_text(encoding="utf-8")
        env = dict(os.environ)
        env["PATH"] = str(Path(compiler).parent) + os.pathsep + env.get("PATH", "")
        with tempfile.TemporaryDirectory(prefix="fastbee-rgb800-") as directory:
            tmp = Path(directory)
            for name in ("core/FeatureFlags.h", "core/I2CBusManager.h", "Arduino.h", "esp_heap_caps.h",
                         "esp_lcd_panel_ops.h", "esp_lcd_panel_rgb.h", "esp_rom_sys.h", "esp_timer.h",
                         "driver/gpio.h", "systems/LoggerSystem.h", "sdkconfig.h"):
                stub = tmp / name
                stub.parent.mkdir(parents=True, exist_ok=True)
                stub.write_text("#pragma once\n", encoding="utf-8")
            (tmp / "screen").mkdir()
            (tmp / "screen/ScreenBackend.h").write_text(
                backend.replace('#include "core/PeripheralConfig.h"', ''), encoding="utf-8")
            (tmp / "production_display_config.inc").write_text(
                '#include "core/ChipConfig.h"\nstruct DisplayConfigParams {' +
                braced_block(config, "struct DisplayConfigParams") + "};", encoding="utf-8")
            (tmp / "rgb800_fakes.inc").write_text(fixture, encoding="utf-8")
            exe = tmp / ("rgb800.exe" if os.name == "nt" else "rgb800")
            for enabled in (0, 1):
                with self.subTest(enabled=enabled):
                    args = [compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                            "-DFASTBEE_ENABLE_SCREEN_UI=1", "-DARDUINO_ARCH_ESP32=1",
                            "-DCONFIG_IDF_TARGET_ESP32S3=1", "-DFASTBEE_USE_PSRAM=1",
                            "-DFASTBEE_RGB_RESTART_ON_DEMAND=1", f"-DFASTBEE_ENABLE_RGB_800X480={enabled}",
                            f"-I{tmp}", f"-I{ROOT / 'src/screen'}", f"-I{ROOT / 'include'}",
                            str(CPP / "rgb800_backend.cpp"), "-o", str(exe)]
                    build = subprocess.run(args, capture_output=True, text=True, timeout=90,
                                           encoding="utf-8", errors="replace", env=env)
                    self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
                    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=10, env=env)
                    self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
