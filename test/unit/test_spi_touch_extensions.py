"""Production ST7796 and CST816D against host-only SPI/I2C transports."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class SpiTouchExtensionTests(unittest.TestCase):
    def run_backend(self, name, sources, enabled=True):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler, "C++17 compiler required")
        with tempfile.TemporaryDirectory(prefix="fastbee-spi-touch-") as directory:
            base = Path(directory)
            (base / "core").mkdir()
            (base / "core/I2CBusManager.h").write_text("#pragma once\n", encoding="utf-8")
            exe = base / ("panel.exe" if os.name == "nt" else "panel")
            command = [compiler, "-std=c++17", "-pthread", "-Wall", "-Wextra", "-Werror",
                       "-DUNIT_TEST", "-DARDUINO_ARCH_ESP32", "-DFASTBEE_ENABLE_SCREEN_UI=1",
                       "-DCONFIG_IDF_TARGET_ESP32S3=1", "-DFASTBEE_ENABLE_RGB_800X480=0",
                       f"-DFASTBEE_ENABLE_ST7796={int(enabled and name == 'st7796')}",
                       f"-DFASTBEE_ENABLE_CST816D={int(enabled and name == 'cst816d')}",
                       "-include", "math.h", f"-I{base}"]
            command.extend(f"-I{ROOT / path}" for path in (
                "test/unit/cpp/tft_bus_mocks", "test/unit/cpp/spi_bus_mocks",
                "test/unit/cpp/mocks", "test/mocks", "include", "src/screen"))
            command.append(str(ROOT / f"test/unit/cpp/{name}_backend_harness.cpp"))
            command.extend(str(ROOT / source) for source in sources)
            command.extend(["-o", str(exe)])
            for invocation, timeout in ((command, 90), ([str(exe)], 15)):
                result = subprocess.run(invocation, cwd=ROOT, capture_output=True, text=True,
                                        encoding="utf-8", errors="replace", timeout=timeout)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_cst816d_protocol_and_recovery(self):
        self.run_backend("cst816d", [])

    def test_st7796_windows_and_cleanup(self):
        sources = ["src/screen/SpiTftDisplayBackend.cpp", "src/core/SpiBusInitializer.cpp"]
        for enabled in (True, False):
            with self.subTest(enabled=enabled):
                self.run_backend("st7796", sources, enabled)

    def test_display_driver_build_matrix(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler, "C++17 compiler required")
        # Restore the recommended profiles in memory only. Exercise the real
        # selector for the screen-off case, including build_unflags.
        profile = subprocess.run(["node", "-e", """
const { official } = require('./scripts/lib/firmware-identity');
const { plan } = require('./scripts/configure-build-features');
const { PLATFORMIO_INI, resolveBuildFlagsFromIni } = require('./scripts/web-profile');
const raw = require('fs').readFileSync(PLATFORMIO_INI, 'utf8');
const ini = official.reduce((text, env) => plan(text, [env, '--reset']).text, raw);
const flags = Object.fromEntries(official.map(env => [env, resolveBuildFlagsFromIni(ini, env).buildFlags]));
const env = 'esp32s3-F16R8';
const trimmed = plan(ini, [env, '--off', 'screenPanel']).text;
flags.screenOff = resolveBuildFlagsFromIni(trimmed, env).buildFlags;
process.stdout.write(JSON.stringify(flags));
"""], cwd=ROOT, capture_output=True, encoding="utf-8", timeout=30)
        self.assertEqual(profile.returncode, 0, profile.stderr)
        flags = json.loads(profile.stdout)
        screen_off = flags.pop("screenOff")
        # P4 has no regular release environment. Use only its offline display flags.
        sys.path.insert(0, str(ROOT / "scripts/idf"))
        try:
            import probe_jc1060
            p4 = probe_jc1060.options((ROOT / "platformio.ini").read_text(encoding="utf-8"),
                                      display=True, audio=False)
        finally:
            sys.path.pop(0)

        drivers = ("CST816D", "ST7796", "RGB_800X480")

        def check(name, chip, options, expected, rejected=None):
            with self.subTest(profile=name):
                source = '#include "core/PeripheralConfig.h"\n'
                for driver, enabled in zip(drivers, expected):
                    macro = "FASTBEE_ENABLE_" + driver
                    source += (f"#if !defined({macro}) || ({macro}) != {int(enabled)}\n"
                               f'#error "unexpected {macro}"\n#endif\n')
                command = [compiler, "-E", "-x", "c++", "-std=c++17", "-DUNIT_TEST",
                           "-DARDUINO_ARCH_ESP32", f"-DCONFIG_IDF_TARGET_{chip}=1",
                           "-Itest/unit/cpp/mocks", "-Itest/mocks", "-Iinclude"]
                command.extend(opt for opt in options if opt.startswith(("-DFASTBEE_", "-UFASTBEE_")))
                result = subprocess.run(command + ["-"], input=source, cwd=ROOT, stdout=subprocess.DEVNULL,
                                        stderr=subprocess.PIPE, encoding="utf-8", errors="replace", timeout=30)
                if rejected:
                    self.assertNotEqual(result.returncode, 0)
                    self.assertIn(rejected, result.stderr)
                else:
                    self.assertEqual(result.returncode, 0, result.stderr)

        off = (0, 0, 0)
        for env, options in flags.items():
            chip = env.split("-")[0].upper()
            s3 = chip == "ESP32S3"
            check(env, chip, options, (s3, s3, s3 and env.endswith("R8")))
        s3 = flags["esp32s3-F16R8"]
        check("P4 display", "ESP32P4", p4, off)
        check("OSPTek", "ESP32S3", s3 + ["-DFASTBEE_BOARD_OSPTEK_4PRO=1"], off)
        for disabled in drivers:
            check(f"only {disabled} off", "ESP32S3", s3 + [f"-DFASTBEE_ENABLE_{disabled}=0"],
                  tuple(key != disabled for key in drivers))
        check("explicit off", "ESP32S3", s3 + [f"-DFASTBEE_ENABLE_{key}=0" for key in drivers], off)
        check("screen off", "ESP32S3", screen_off, off)
        check("forced RGB without PSRAM", "ESP32S3",
              flags["esp32s3-F16R0"] + ["-DFASTBEE_ENABLE_RGB_800X480=1"],
              (1, 1, 1), "800x480 RGB requires a PSRAM build")
        check("forced SPI on P4", "ESP32P4", p4 + ["-DFASTBEE_ENABLE_ST7796=1"],
              (0, 1, 0), "Optional display drivers require a generic S3 screen build")


if __name__ == "__main__":
    unittest.main()
