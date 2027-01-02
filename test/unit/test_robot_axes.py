"""Exercise actual bounded axis drafts, driver checks and storage failure paths."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(os.environ.get("FASTBEE_TEST_ROOT", Path(__file__).resolve().parents[2]))
SUPPORT = Path(os.environ.get("FASTBEE_TEST_SUPPORT_ROOT", ROOT))
CPP = ROOT / "test/unit/cpp"


class RobotAxesTests(unittest.TestCase):
    def run_profile(self, *features, profile=4):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertTrue(compiler, "C++17 host compiler required")
        paths = sorted((SUPPORT / ".pio/libdeps").glob("*/ArduinoJson/src"))
        if os.environ.get("FASTBEE_TEST_ARDUINOJSON_INCLUDE"):
            paths.insert(0, Path(os.environ["FASTBEE_TEST_ARDUINOJSON_INCLUDE"]))
        headers = next((path for path in paths if (path / "ArduinoJson.h").is_file()), None)
        self.assertIsNotNone(headers, "Install the project's ArduinoJson dependency")
        flags = ["-DCONFIG_IDF_TARGET_ESP32C3=1"]
        if features:
            flags = ["-DCONFIG_IDF_TARGET_ESP32S3=1", "-DFASTBEE_ENABLE_ROBOT_PREVIEW=1",
                     "-DFASTBEE_CUSTOM_FEATURES=1", "-DFASTBEE_ENABLE_ROBOT_CONSOLE=1",
                     f"-DFASTBEE_ROBOT_PROFILE={profile}", f"-DFASTBEE_USE_PSRAM={int(profile % 2 == 0)}"]
            flags.extend(f"-DFASTBEE_ENABLE_{name}=1" for name in features)
        includes = [headers, CPP / "robot_axes_mock", CPP / "robot_config_mock",
                    CPP / "robot_drive_mocks", ROOT / "test/mocks", ROOT / "include"]
        # Only build the selected dependencies. The linker must accept a
        # single driver without the chassis or middleware.
        units = ["RobotAxes"]
        for key, source in (("DC_MOTOR", "DriveMotor"), ("PCNT", "DrivePcnt"),
                            ("PID_CONTROL", "MotionPid"), ("CHASSIS", "RobotConfig")):
            if key in features:
                units.append(source)
        scratch = ROOT / "tmp"
        scratch.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="fastbee-robot-axes-", dir=scratch) as directory:
            exe = Path(directory) / ("axes.exe" if os.name == "nt" else "axes")
            command = [compiler, "-std=c++17", "-pthread", "-DUNIT_TEST=1", *flags,
                       "-DARDUINOJSON_ENABLE_ARDUINO_STRING=0", "-DARDUINOJSON_ENABLE_STD_STRING=1",
                       *(f"-I{path}" for path in includes), str(CPP / "robot_axes_harness.cpp"),
                       *(str(ROOT / f"src/robot/{unit}.cpp") for unit in units), "-o", str(exe)]
            for step in (command, [str(exe)]):
                result = subprocess.run(step, cwd=ROOT, capture_output=True, timeout=120,
                                        text=True, encoding="utf-8", errors="replace")
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_ordinary_build_has_no_axis_dependencies(self):
        self.run_profile()

    def test_motor_only_f8r0(self):
        self.run_profile("DC_MOTOR", profile=1)

    def test_pcnt_only(self):
        self.run_profile("PCNT")

    def test_independent_adc_pid(self):
        self.run_profile("PID_CONTROL")

    def test_closed_loop_without_chassis(self):
        self.run_profile("DC_MOTOR", "PCNT", "PID_CONTROL", "MOTOR_CLOSED_LOOP")

    def test_chassis_dependency_and_commissioned_parameters(self):
        self.run_profile("DC_MOTOR", "PCNT", "PID_CONTROL", "MOTOR_CLOSED_LOOP", "CHASSIS")


if __name__ == "__main__":
    unittest.main()
