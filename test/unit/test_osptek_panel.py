"""OSPTEK display, shared PCA9557 and FT6336U with the production I2C lease manager."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from test.unit.test_screen_panel_contract import braced_block

ROOT = Path(__file__).resolve().parents[2]
CPP = ROOT / "test/unit/cpp"


class OsptekPanelTests(unittest.TestCase):
    def test_display_touch_and_shared_registers(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler, "C++17 compiler required")
        # Use the same fake LCD controller and heap as the Waveshare harness.
        rgb = (CPP / "rgb_display_backend_harness.cpp").read_text(encoding="utf-8")
        prefix = rgb[:rgb.index("struct TwoWire {")]
        prefix = prefix.replace("using String = std::string;",
                                "struct String : std::string { using std::string::string; "
                                "using std::string::operator=; bool isEmpty() const {return empty();} };")
        prefix = prefix.replace("void digitalWrite(int, int) {}", "void digitalWrite(int, int);")
        lcd = rgb[rgb.index("struct esp_lcd_rgb_panel_config_t"):rgb.index("#define private public")]
        work = ROOT / "tmp"
        work.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="fastbee-osptek-panel-", dir=work) as directory:
            base = Path(directory)
            for name in ("Arduino.h", "Wire.h", "core/FeatureFlags.h", "systems/LoggerSystem.h",
                         "esp_lcd_panel_ops.h", "esp_lcd_panel_rgb.h", "esp_rom_sys.h", "esp_timer.h",
                         "driver/gpio.h", "hal/usb_serial_jtag_ll.h", "esp_heap_caps.h", "sdkconfig.h"):
                stub = base / name
                stub.parent.mkdir(parents=True, exist_ok=True)
                stub.write_text("#pragma once\n", encoding="utf-8")
            config = (ROOT / "include/core/PeripheralConfig.h").read_text(encoding="utf-8")
            (base / "production_display_config.inc").write_text(
                "struct DisplayConfigParams {" + braced_block(config, "struct DisplayConfigParams") + "};",
                encoding="utf-8")
            (base / "screen").mkdir()
            backend = (ROOT / "include/screen/ScreenBackend.h").read_text(encoding="utf-8")
            (base / "screen/ScreenBackend.h").write_text(
                backend.replace('#include "core/PeripheralConfig.h"', ''), encoding="utf-8")
            (base / "lcd.inc").write_text(prefix + lcd, encoding="utf-8")
            exe = base / ("panel.exe" if os.name == "nt" else "panel")
            cmd = [compiler, "-std=c++17", "-pthread", "-Wall", "-Wextra", "-Werror",
                   "-DFASTBEE_BOARD_OSPTEK_4PRO=1", "-DFASTBEE_ENABLE_SCREEN_UI=1",
                   "-DARDUINO_ARCH_ESP32=1", "-DCONFIG_IDF_TARGET_ESP32S3=1", "-DESP_PLATFORM=1",
                   "-DFASTBEE_USE_PSRAM=1", "-DFASTBEE_RGB_RESTART_ON_DEMAND=1",
                   f"-I{base}", f"-I{CPP / 'io_expander_provider_mocks'}", f"-I{ROOT / 'include'}",
                   f"-I{ROOT / 'test/mocks'}", f"-I{ROOT / 'src'}",
                   str(CPP / "osptek_panel_harness.cpp"), "-o", str(exe)]
            for args in (cmd, [str(exe)]):
                result = subprocess.run(args, capture_output=True, text=True, timeout=60,
                                        encoding="utf-8", errors="replace")
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
