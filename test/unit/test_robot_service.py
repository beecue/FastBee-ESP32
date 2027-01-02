"""Exercise the real console service with memory storage and recording endpoints."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(os.environ.get("FASTBEE_TEST_ROOT", Path(__file__).resolve().parents[2]))
SUPPORT = Path(os.environ.get("FASTBEE_TEST_SUPPORT_ROOT", ROOT))
CPP = ROOT / "test/unit/cpp"
CHASSIS = ("DC_MOTOR", "CHASSIS", "PCNT")
ROS = ("MICRO_ROS", "MICRO_ROS_SCALAR", "MICRO_ROS_UDP")


class RobotServiceTests(unittest.TestCase):
    def exercise(self, *features, profile=4):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertTrue(compiler, "A C++17 host compiler is required")
        explicit = os.environ.get("FASTBEE_TEST_ARDUINOJSON_INCLUDE")
        deps = SUPPORT / ".pio/libdeps"
        candidates = [Path(explicit)] if explicit else [
            deps / "native/ArduinoJson/src", deps / "esp32s3-F16R8/ArduinoJson/src",
            *sorted(deps.glob("*/ArduinoJson/src")),
        ]
        headers = next((p for p in candidates if (p / "ArduinoJson.h").is_file()), None)
        self.assertIsNotNone(headers, "Install the registered ArduinoJson dependency")
        flags = ["-DCONFIG_IDF_TARGET_ESP32C6=1"]
        if features:
            flags = ["-DCONFIG_IDF_TARGET_ESP32S3=1", "-DFASTBEE_CUSTOM_FEATURES=1",
                     "-DFASTBEE_ENABLE_ROBOT_CONSOLE=1", "-DFASTBEE_ENABLE_ROBOT_PREVIEW=1",
                     f"-DFASTBEE_ROBOT_PROFILE={profile}", f"-DFASTBEE_USE_PSRAM={int(profile % 2 == 0)}"]
            flags.extend("-DFASTBEE_ENABLE_" + feature + "=1" for feature in features)
            if "MICRO_ROS" in features:
                flags.append("-DFASTBEE_ROBOT_DEVELOPMENT=1")
        scratch = ROOT / "tmp"
        scratch.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=scratch, prefix="fastbee-robot-service-") as tmp:
            exe = Path(tmp) / ("service.exe" if os.name == "nt" else "service")
            compile_command = [
                compiler, "-std=c++17", "-pthread", *flags, f"-I{headers}",
                f"-I{CPP / 'robot_service_mock'}", f"-I{CPP / 'robot_config_mock'}", f"-I{ROOT / 'include'}",
                str(CPP / "robot_service_harness.cpp"), str(ROOT / "src/robot/RobotConfig.cpp"),
                str(ROOT / "src/robot/RobotService.cpp"), "-o", str(exe),
            ]
            for command in (compile_command, [str(exe)]):
                result = subprocess.run(command, cwd=ROOT, capture_output=True, timeout=120,
                                        text=True, encoding="utf-8", errors="replace")
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_console_excluded(self):
        self.exercise()

    def test_sensors_only(self):
        self.exercise("ROBOT_BATTERY", profile=1)

    def test_pid_axes_without_motor_or_ros(self):
        self.exercise("PID_CONTROL", profile=1)

    def test_motion_only(self):
        self.exercise(*CHASSIS, profile=1)

    def test_agent_only(self):
        self.exercise(*ROS)

    def test_motion_sensors_and_agent(self):
        self.exercise(*CHASSIS, *ROS, "ROBOT_BATTERY")


if __name__ == "__main__":
    unittest.main()
