"""Exercise production TFT/XPT2046 shared SPI, fault cancellation and rotation."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest
from test.unit.test_panel_runtime_regressions import block

ROOT = Path(__file__).resolve().parents[2]


class Xpt2046BackendTests(unittest.TestCase):
    def test_calibrated_touch_and_shared_spi(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler, "C++17 compiler required")
        config = (ROOT / "include/core/PeripheralConfig.h").read_text(encoding="utf-8")
        backend = (ROOT / "include/screen/ScreenBackend.h").read_text(encoding="utf-8")
        with tempfile.TemporaryDirectory(prefix="fastbee-xpt2046-") as directory:
            base = Path(directory)
            (base / "config.inc").write_text("struct DisplayConfigParams " + block(config, "struct DisplayConfigParams") + ";", encoding="utf-8")
            for name in ["Arduino.h", "core/FeatureFlags.h", "core/SpiBusInitializer.h", "SPI.h", "esp_idf_version.h"]:
                target = base / name
                target.parent.mkdir(exist_ok=True, parents=True)
                target.write_text("#pragma once\n", encoding="utf-8")
            (base / "screen").mkdir()
            (base / "screen/ScreenBackend.h").write_text(backend.replace('#include "core/PeripheralConfig.h"', ''), encoding="utf-8")
            cpp = ROOT / "test/unit/cpp/xpt2046_backend_harness.cpp"
            exe = base / ("test.exe" if os.name == "nt" else "test")
            result = subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-DFASTBEE_ENABLE_SCREEN_UI=1", "-DARDUINO_ARCH_ESP32=1",
                                     "-DCHIP_IS_ESP32S3=1", f"-I{base}", f"-I{ROOT / 'include'}", f"-I{ROOT / 'src/screen'}", str(cpp), "-o", str(exe)],
                                    capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=40)
            self.assertEqual(result.returncode, 0,
                             f"compile exit={result.returncode} compiler={compiler}\n{result.stdout or ''}{result.stderr or ''}")
            result = subprocess.run([str(exe)], capture_output=True, text=True,
                                    encoding="utf-8", errors="replace", timeout=10)
            self.assertEqual(result.returncode, 0,
                             f"runtime exit={result.returncode}\n{result.stdout or ''}{result.stderr or ''}")


if __name__ == "__main__":
    unittest.main()
