"""Exercise the JC New Panel backend using its real profile and a host-only IDF shim."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from test.unit.test_screen_panel_contract import braced_block


ROOT = Path(__file__).resolve().parents[2]


class JcDisplayTests(unittest.TestCase):
    def test_rejected_persisted_config_cannot_release_board_pins(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler, "C++17 compiler required")
        manager = (ROOT / "src/core/PeripheralManager.cpp").read_text(encoding="utf-8")
        gate = braced_block(manager, "bool jcHardwareBlocked(")
        init = braced_block(manager, "bool PeripheralManager::initHardware(")
        self.assertLess(init.index("jcHardwareBlocked(*config)"), init.index("setupHardware(*config)"))
        teardown = braced_block(manager, "bool PeripheralManager::teardownHardware(")
        prefix = teardown[:teardown.index("if (isAdcInputType(config.type))")]
        one_wire = teardown[teardown.index("if (config.type == PeripheralType::ONE_WIRE)"):]
        # Exercise the production teardown guards and the old direct pinMode
        # path. A previously claimed display must still reach real cleanup.
        body = """
#include <cassert>
#include <cstdint>
enum class PeripheralType { ONE_WIRE, SCREEN_DISPLAY, MODBUS };
struct PeripheralConfig {
    PeripheralType type;
    int pinCount, id, pin;
    int getPrimaryPin() const { return pin; }
};
namespace FastBee::Screen {
struct ScreenDevice {
    int owner = 0;
    bool configured() const { return owner != 0; }
    int peripheralId() const { return owner; }
    static ScreenDevice& instance() { static ScreenDevice device; return device; }
};
}
bool claimed, ordinary;
int retired, cleanup, writes, _nextOrdinaryControlOperation;
bool controlOutputIsClaimed(int) { return claimed; }
bool ordinaryDigitalClaimedLocked(int) { return ordinary; }
bool retireOrdinaryDigitalLocked(int, int) { ++retired; return false; }
constexpr int INPUT = 0;
void pinMode(int, int) { ++writes; }
bool jcHardwareBlocked(const PeripheralConfig& config) { """ + gate + """ }
bool teardownHardware(const PeripheralConfig& config) {
""" + prefix + """
    ++cleanup;
""" + one_wire + """
}
int main() {
    PeripheralConfig c{PeripheralType::ONE_WIRE, 1, 7, 54};
    for (int pin = 0; pin <= 54; ++pin) {
        c.pin = pin;
        assert(jcHardwareBlocked(c) && teardownHardware(c) && !writes && !cleanup);
    }
    claimed = true;
    assert(!teardownHardware(c));
    claimed = false;
    ordinary = true;
    assert(!teardownHardware(c) && retired == 1 && !writes && !cleanup);
    ordinary = false;
    c = {PeripheralType::SCREEN_DISPLAY, 0, 7, -1};
    assert(jcHardwareBlocked(c) && teardownHardware(c) && !cleanup);
    FastBee::Screen::ScreenDevice::instance().owner = 8;
    assert(teardownHardware(c) && !cleanup);
    FastBee::Screen::ScreenDevice::instance().owner = 7;
    assert(teardownHardware(c) && cleanup == 1);
    c.type = PeripheralType::MODBUS;
    assert(!jcHardwareBlocked(c) && teardownHardware(c) && cleanup == 2 && !writes);
}
"""
        tmp = ROOT / "tmp"
        tmp.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=tmp, prefix="fastbee-jc-teardown-") as directory:
            source = Path(directory) / "teardown.cpp"
            source.write_text(body, encoding="utf-8")
            binary = Path(directory) / ("teardown.exe" if os.name == "nt" else "teardown")
            subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                            "-DFASTBEE_BOARD_JC1060P470C=1", str(source), "-o", str(binary)],
                           check=True, timeout=30)
            subprocess.run([str(binary)], check=True, timeout=10)

    def test_backend_lifecycle_rotation_and_failures(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler, "C++17 compiler required")
        tmp = ROOT / "tmp"
        tmp.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=tmp, prefix="fastbee-jc-display-") as directory:
            work = Path(directory)
            for name in ("Arduino.h", "core/FeatureFlags.h", "driver/gpio.h", "esp32-hal-periman.h",
                         "esp_cache.h", "esp_heap_caps.h", "esp_lcd_mipi_dsi.h", "esp_lcd_panel_io.h",
                         "esp_lcd_panel_ops.h", "esp_ldo_regulator.h"):
                path = work / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text("#pragma once\n", encoding="utf-8")
            config = (ROOT / "include/core/PeripheralConfig.h").read_text(encoding="utf-8")
            (work / "core/PeripheralConfig.h").write_text(
                "#pragma once\nstruct DisplayConfigParams {" + braced_block(config, "struct DisplayConfigParams") +
                "};\n", encoding="utf-8")
            binary = work / ("panel.exe" if os.name == "nt" else "panel")
            command = [
                compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                "-DFASTBEE_JC_P4_DISPLAY=1", "-DFASTBEE_BOARD_JC1060P470C=1",
                "-DCONFIG_IDF_TARGET_ESP32P4=1", "-DCHIP_IS_ESP32P4=1",
                "-DFASTBEE_ENABLE_SCREEN_UI=1", "-DARDUINO_ARCH_ESP32=1", "-DCHIP_MAX_PWM_CH=8",
                f"-I{work}", f"-I{ROOT / 'src/screen'}", f"-I{ROOT / 'include'}",
                str(ROOT / "test/unit/cpp/jc_display_harness.cpp"), "-o", str(binary)]
            for mode, marker in [(0, "JC display: 4 rotations, lifecycle and faults passed"),
                                 (1, "JC V3: board reset 0, conflicts, cleanup and command order passed")]:
                with self.subTest(v3=mode):
                    build = subprocess.run([*command, f"-DFASTBEE_JC_V3_APP={mode}"],
                                           capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=60)
                    self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
                    run = subprocess.run([str(binary)], capture_output=True, text=True, timeout=15)
                    self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
                    self.assertIn(marker, run.stdout)


if __name__ == "__main__":
    unittest.main()
