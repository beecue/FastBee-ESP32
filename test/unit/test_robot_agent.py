"""Run the real task adapter, micro-ROS client and validation with a host transport."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(os.environ.get("FASTBEE_TEST_ROOT", Path(__file__).resolve().parents[2]))
SUPPORT = Path(os.environ.get("FASTBEE_TEST_SUPPORT_ROOT", ROOT))
CPP = ROOT / "test/unit/cpp"
SOURCE = ROOT / "src/robot"


class RobotAgentTests(unittest.TestCase):
    def exercise(self, transport=None, odometry=False, multi=False):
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
        args = [compiler, "-std=c++17", "-pthread", "-DUNIT_TEST", f"-I{headers}"]
        sources = [SOURCE / "RobotAgent.cpp", SOURCE / "MicroRosClient.cpp", SOURCE / "MicroRosValidation.cpp"]
        if transport:
            args.extend([f"-I{CPP / 'robot_agent_mock'}", "-DCONFIG_IDF_TARGET_ESP32S3=1", "-DFASTBEE_CUSTOM_FEATURES=1",
                         "-DFASTBEE_ROBOT_PROFILE=4", "-DFASTBEE_USE_PSRAM=1",
                         "-DFASTBEE_ROBOT_DEVELOPMENT=1", "-DFASTBEE_ENABLE_ROBOT_PREVIEW=1",
                         "-DFASTBEE_ENABLE_ROBOT_CONSOLE=1", "-DFASTBEE_ENABLE_MICRO_ROS=1",
                         "-DFASTBEE_ENABLE_MICRO_ROS_SCALAR=1", f"-DFASTBEE_ENABLE_MICRO_ROS_{transport}=1"])
            if multi:
                args.append(f"-I{CPP / 'robot_config_mock'}")
                args.extend(f"-DFASTBEE_ENABLE_{name}=1" for name in
                            ("ROBOT_BATTERY", "MICRO_ROS_MOTION", "MICRO_ROS_SENSORS", "MICRO_ROS_SCAN",
                             "IMU_ICM42670P", "LIDAR_MS200", "LIDAR_FULL_SCAN"))
                sources.extend(SOURCE / f"{name}.cpp" for name in
                               ("RobotRosRuntime", "RobotRosMappings", "RobotRosControl", "RobotConfig"))
                sources.append(CPP / "robot_ros_runtime_harness.cpp")
            else:
                sources.append(CPP / "robot_agent_harness.cpp")
            if odometry:
                args.extend(f"-DFASTBEE_ENABLE_{name}=1" for name in
                            ("MICRO_ROS_ODOMETRY", "DC_MOTOR", "PCNT", "CHASSIS", "ODOMETRY"))
        else:
            args.extend(["-DCONFIG_IDF_TARGET_ESP32C3=1", "-fsyntax-only"])
        scratch = ROOT / "tmp"
        scratch.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=scratch, prefix="fastbee-robot-agent-") as tmp:
            exe = Path(tmp) / ("agent.exe" if os.name == "nt" else "agent")
            command = [*args, f"-I{ROOT / 'include'}", f"-I{SOURCE}", *map(str, sources)]
            steps = [(command, 120)]
            if transport:
                command.extend(["-o", str(exe)])
                steps.append(([str(exe)], 15))
            for step, timeout in steps:
                result = subprocess.run(step, cwd=tmp, capture_output=True, timeout=timeout,
                                        text=True, encoding="utf-8", errors="replace")
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_disabled_without_sdk_or_mocks(self):
        self.exercise()

    def test_udp_admission_probe_session_and_quarantine(self):
        self.exercise("UDP")

    def test_serial_lease_probe_session_and_quarantine(self):
        self.exercise("SERIAL")

    def test_odometry_publishes_through_the_real_client(self):
        self.exercise("UDP", odometry=True)

    def test_full_map_persistence_and_live_agent_approval_expiration(self):
        self.exercise("UDP", odometry=True, multi=True)

    def test_multi_serial_rejects_scan_without_opening_transport(self):
        self.exercise("SERIAL", odometry=True, multi=True)


if __name__ == "__main__":
    unittest.main()
