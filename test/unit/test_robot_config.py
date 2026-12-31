"""Compile the production robot draft parser with a memory-only commit boundary."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(os.environ.get("FASTBEE_TEST_ROOT", Path(__file__).resolve().parents[2]))
SUPPORT = Path(os.environ.get("FASTBEE_TEST_SUPPORT_ROOT", ROOT))
CPP = ROOT / "test/unit/cpp"


class RobotConfigTests(unittest.TestCase):
    def run_profile(self, *features, profile=4):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertTrue(compiler, "A C++17 host compiler is required")
        deps = SUPPORT / ".pio/libdeps"
        explicit = os.environ.get("FASTBEE_TEST_ARDUINOJSON_INCLUDE")
        candidates = [Path(explicit)] if explicit else [
            deps / "native/ArduinoJson/src", deps / "esp32s3-F16R8/ArduinoJson/src",
            *sorted(deps.glob("*/ArduinoJson/src")),
        ]
        headers = next((p for p in candidates if (p / "ArduinoJson.h").is_file()), None)
        self.assertIsNotNone(headers, "Install the registered ArduinoJson dependency")
        flags = ["-DCONFIG_IDF_TARGET_ESP32C3=1"]
        if features:
            flags = ["-DCONFIG_IDF_TARGET_ESP32S3=1", "-DFASTBEE_ENABLE_ROBOT_PREVIEW=1",
                     "-DFASTBEE_CUSTOM_FEATURES=1", "-DFASTBEE_ENABLE_ROBOT_CONSOLE=1",
                     f"-DFASTBEE_ROBOT_PROFILE={profile}", f"-DFASTBEE_USE_PSRAM={int(profile % 2 == 0)}"]
            flags.extend("-DFASTBEE_ENABLE_" + name + "=1" for name in features)
            if "MICRO_ROS" in features:
                flags.append("-DFASTBEE_ROBOT_DEVELOPMENT=1")
        scratch = ROOT / "tmp"
        scratch.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=scratch, prefix="fastbee-robot-config-") as tmp:
            exe = Path(tmp) / ("draft.exe" if os.name == "nt" else "draft")
            command = [compiler, "-std=c++17", "-pthread", *flags, f"-I{headers}",
                       f"-I{CPP / 'robot_config_mock'}", f"-I{ROOT / 'include'}",
                       str(CPP / "robot_config_harness.cpp"), str(ROOT / "src/robot/RobotConfig.cpp"),
                       "-o", str(exe)]
            for step in (command, [str(exe)]):
                result = subprocess.run(step, cwd=ROOT, capture_output=True, timeout=120,
                                        text=True, encoding="utf-8", errors="replace")
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_console_excluded(self):
        self.run_profile()

    def test_sensor_only_preserves_foreign_config(self):
        self.run_profile("ROBOT_BATTERY")

    def test_chassis_only(self):
        self.run_profile("DC_MOTOR", "PCNT", "CHASSIS")

    def test_f8r0_two_wheel_capacity_on_preflight_save_and_reload(self):
        self.run_profile("DC_MOTOR", "PCNT", "CHASSIS", profile=1)

    def test_scalar_only_serial(self):
        self.run_profile("MICRO_ROS", "MICRO_ROS_SERIAL", "MICRO_ROS_SCALAR")

    def test_combined_udp(self):
        self.run_profile("DC_MOTOR", "PCNT", "CHASSIS", "MICRO_ROS", "MICRO_ROS_UDP", "MICRO_ROS_SCALAR")

    def test_single_raw_odometry_publisher(self):
        self.run_profile("DC_MOTOR", "PCNT", "CHASSIS", "ODOMETRY", "MICRO_ROS", "MICRO_ROS_UDP",
                         "MICRO_ROS_SCALAR", "MICRO_ROS_ODOMETRY")


if __name__ == "__main__":
    unittest.main()
