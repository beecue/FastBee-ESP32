"""Exercise the firmware state machine with a deterministic, host-only transport."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / "src/robot"
CPP = ROOT / "test/unit/cpp"


class RobotRosTests(unittest.TestCase):
    def compile_case(self, transport=None, full=False):
        compiler = shutil.which("g++") or shutil.which("clang++")
        if not compiler:
            self.skipTest("C++17 compiler required")
        args = [compiler, "-std=c++17", "-DUNIT_TEST", f"-I{CPP / 'mocks'}",
                f"-I{ROOT / 'include'}", f"-I{SOURCE}"]
        sources = [SOURCE / "MicroRosClient.cpp", SOURCE / "MicroRosValidation.cpp"]
        if transport:
            flags = ["ROBOT_PREVIEW", "ROBOT_CONSOLE", "MICRO_ROS", "MICRO_ROS_SCALAR", "MICRO_ROS_" + transport]
            if full:
                flags += ["DC_MOTOR", "CHASSIS", "PCNT", "ODOMETRY", "LIDAR_MS200", "LIDAR_FULL_SCAN",
                          "IMU_ICM42670P", "MICRO_ROS_MOTION", "MICRO_ROS_SENSORS", "MICRO_ROS_ODOMETRY",
                          "MICRO_ROS_SCAN"]
            args += ["-DCONFIG_IDF_TARGET_ESP32S3=1", "-DFASTBEE_CUSTOM_FEATURES=1", "-DFASTBEE_USE_PSRAM=1",
                     "-DFASTBEE_ROBOT_PROFILE=4", "-DFASTBEE_ROBOT_DEVELOPMENT=1",
                     *("-DFASTBEE_ENABLE_" + flag + "=1" for flag in flags)]
            sources.append(CPP / "robot_ros_harness.cpp")
        else:
            sources.append(SOURCE / "MicroRosTransport.cpp")
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-ros-test-") as temp:
            exe = Path(temp) / ("ros.exe" if os.name == "nt" else "ros")
            out = ["-o", str(exe)] if transport else ["-fsyntax-only"]
            result = subprocess.run([*args, *map(str, sources), *out], cwd=ROOT, capture_output=True,
                                    text=True, encoding="utf-8", errors="replace", timeout=90)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            if transport:
                result = subprocess.run([str(exe)], cwd=temp, capture_output=True, text=True, timeout=15)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_disabled_does_not_require_ros_or_esp_sdk(self):
        self.compile_case()

    def test_udp_scalar_reentry_revoke_and_cleanup(self):
        self.compile_case("UDP")

    def test_udp_full_mapping_budgets_and_stamps(self):
        self.compile_case("UDP", True)

    def test_serial_requires_exclusive_lease_and_no_console(self):
        self.compile_case("SERIAL")


if __name__ == "__main__":
    unittest.main()
