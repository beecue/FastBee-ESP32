"""Link the offline mapping adapter to both production validators without a ROS client or SDK."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(os.environ.get("FASTBEE_TEST_ROOT", Path(__file__).resolve().parents[2]))
SUPPORT = Path(os.environ.get("FASTBEE_TEST_SUPPORT_ROOT", ROOT))
CPP = ROOT / "test/unit/cpp"
ROBOT = ROOT / "src/robot"


class RobotRosMappingTests(unittest.TestCase):
    def run_profile(self, transport=None, *groups, explicit_off=False):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertTrue(compiler, "A C++17 host compiler is required")
        args = [compiler, "-std=c++17"]
        sources = [CPP / "robot_ros_mappings_harness.cpp", ROBOT / "RobotRosMappings.cpp"]
        if transport:
            explicit = os.environ.get("FASTBEE_TEST_ARDUINOJSON_INCLUDE")
            deps = SUPPORT / ".pio/libdeps"
            paths = [Path(explicit)] if explicit else [
                deps / "native/ArduinoJson/src", deps / "esp32s3-F16R8/ArduinoJson/src",
                *sorted(deps.glob("*/ArduinoJson/src")),
            ]
            headers = next((p for p in paths if (p / "ArduinoJson.h").is_file()), None)
            self.assertIsNotNone(headers, "Install the registered ArduinoJson dependency")
            features = ["ROBOT_PREVIEW", "ROBOT_CONSOLE", "MICRO_ROS", "MICRO_ROS_" + transport, *groups]
            args += ["-pthread", f"-I{headers}", f"-I{CPP / 'robot_config_mock'}",
                     "-DCONFIG_IDF_TARGET_ESP32S3=1", "-DFASTBEE_CUSTOM_FEATURES=1",
                     "-DFASTBEE_USE_PSRAM=1", "-DFASTBEE_ROBOT_PROFILE=4", "-DFASTBEE_ROBOT_DEVELOPMENT=1",
                     *("-DFASTBEE_ENABLE_" + feature + "=1" for feature in features)]
            sources += [ROBOT / "RobotConfig.cpp", ROBOT / "MicroRosValidation.cpp"]
        else:
            args.append("-DCONFIG_IDF_TARGET_ESP32C3=1")
            if explicit_off:
                args.append("-DFASTBEE_ENABLE_MICRO_ROS=0")
        args.append(f"-I{ROOT / 'include'}")
        scratch = ROOT / "tmp"
        scratch.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=scratch, prefix="fastbee-ros-mappings-") as temp:
            exe = Path(temp) / ("preview.exe" if os.name == "nt" else "preview")
            for step in ([*args, *map(str, sources), "-o", str(exe)], [str(exe)]):
                result = subprocess.run(step, cwd=temp, capture_output=True, timeout=120,
                                        text=True, encoding="utf-8", errors="replace")
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_disabled_no_arduinojson_or_sdk(self):
        self.run_profile()
        self.run_profile(explicit_off=True)

    def test_serial_scalar_light_no_motion_or_stamped_types(self):
        self.run_profile("SERIAL", "MICRO_ROS_SCALAR")

    def test_sensor_only_without_scalar_or_motion(self):
        self.run_profile("UDP", "IMU_ICM42670P", "MICRO_ROS_SENSORS")

    def test_udp_all_groups_full_and_standard_preserve_previous_on_error(self):
        self.run_profile("UDP", "MICRO_ROS_SCALAR", "DC_MOTOR", "PCNT", "CHASSIS", "ODOMETRY",
                         "IMU_ICM42670P", "LIDAR_MS200", "LIDAR_FULL_SCAN", "MICRO_ROS_MOTION",
                         "MICRO_ROS_SENSORS", "MICRO_ROS_ODOMETRY", "MICRO_ROS_SCAN")

    def test_serial_scan_blocked_even_with_compiled_message_group(self):
        self.run_profile("SERIAL", "LIDAR_MS200", "LIDAR_FULL_SCAN", "MICRO_ROS_SCAN")


if __name__ == "__main__":
    unittest.main()
