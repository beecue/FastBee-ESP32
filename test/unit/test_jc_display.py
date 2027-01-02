"""Exercise the JC New Panel backend using its real profile and a host-only IDF shim."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from scripts.idf.jc1060_acceptance import display_window, voice_window
from test.unit.test_screen_panel_contract import braced_block


ROOT = Path(__file__).resolve().parents[2]


class JcDisplayTests(unittest.TestCase):
    def test_voice_reboot_is_not_a_completed_turn(self):
        def sample():
            baseline = dict(at=400, turns=2, cloud=1, degraded=1, bound=True, pending=False,
                            released=True, failed=False)
            final = dict(baseline, at=9000, turns=3, cloud=2, playback="CLOUD", reason="OK", playbackMs=1750)
            return (dict(alerts=[], stages=[[1000 + i * 700, s] for i, s in enumerate(
                        ("warm", "renew", "begin", "rx", "send", "reply", "pa", "done"))]),
                    dict(pages=["apps", "voice"], problems=[], voice=[baseline, final],
                         time=[dict(at=0, uptime=80000), dict(at=10000, uptime=90002)]))

        serial, field = sample()
        self.assertEqual(voice_window(serial, field), dict(telemetryOk=True, failed=[], physicalConfirmed=False))
        field["time"][0]["uptime"] = 2**32 - 6000
        field["time"][1]["uptime"] = 4000
        self.assertTrue(voice_window(serial, field)["telemetryOk"])
        # A restarted device can have a larger uptime at the end of a long capture.
        field["time"][0]["uptime"] = 3000
        self.assertIn("UPTIME_DISCONTINUITY", voice_window(serial, field)["failed"])
        serial["alerts"] = [[4250, "brownout"]]
        self.assertIn("BROWNOUT", voice_window(serial, field)["failed"])
        for change in (lambda s, d: s["stages"].pop(2), lambda s, d: s["stages"].reverse(),
                       lambda s, d: s["stages"][-1].__setitem__(0, 11000),
                       lambda s, d: s.update(alerts=[[3500, "reset"]]), lambda s, d: d.pop("time"),
                       lambda s, d: d.update(error="TimeoutError"), lambda s, d: d.update(pages=[]),
                       lambda s, d: d["voice"][-1].update(cloud=1), lambda s, d: d["voice"][-1].update(pending=True),
                       lambda s, d: d["voice"][-1].update(playbackMs=0), lambda s, d: d["voice"][-1].update(at=4500)):
            serial, field = sample()
            change(serial, field)
            self.assertFalse(voice_window(serial, field)["telemetryOk"])

    def desktop(self, level=58, duty=636):
        return dict(alerts=[],
                    scan=[[i * 15000, 15000, 914, 0, 0] for i in range(1, 5)],
                    light=[[i * 15000 + 40, 19531, level, duty, duty, 9, 0, 1] for i in range(1, 5)])

    def test_edge_flicker_is_not_overruled_by_healthy_counters(self):
        receipt = self.desktop()
        receipt["passed"] = True
        self.assertEqual(display_window(receipt)["failed"], ["VISUAL_PENDING"])
        observed = display_window(receipt, "flicker", "steady")
        self.assertTrue(observed["telemetryOk"])
        self.assertFalse(observed["ready"])
        self.assertEqual(observed["failed"], ["VISIBLE_FLICKER"])
        dim = self.desktop(40, 471)
        self.assertEqual(display_window(dim, "steady")["failed"], ["VISUAL_PENDING"])
        self.assertEqual(display_window(dim, "steady", "flicker")["failed"], ["CENTER_FLICKER"])
        for level, duty in [(54, 599), (58, 636), (100, 1024)]:
            self.assertTrue(display_window(self.desktop(level, duty), "steady", "steady")["ready"])

    def test_edge_check_rejects_blind_spots_and_mixed_brightness(self):
        for key, column, value in [("scan", 0, 79000), ("scan", 2, 730), ("scan", 3, 1),
                                   ("light", 1, 625), ("light", 2, 54), ("light", 3, 634),
                                   ("light", 4, 637), ("light", 5, 11), ("light", 7, 0)]:
            with self.subTest(key=key, column=column):
                receipt = self.desktop()
                receipt[key][-1][column] = value
                self.assertFalse(display_window(receipt, "steady", "steady")["ready"])
        for field in ("scan", "light", "alerts"):
            receipt = self.desktop()
            del receipt[field]
            self.assertFalse(display_window(receipt, "steady", "steady")["ready"])
        receipt = self.desktop()
        for row in receipt["scan"]:
            row[4] = 614400
        self.assertIn("NO_IDLE_WINDOW", display_window(receipt, "steady")["failed"])
        receipt = self.desktop()
        for row in receipt["light"]:
            row[0] += 60000
        self.assertIn("WINDOW_MISMATCH", display_window(receipt, "steady")["failed"])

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
