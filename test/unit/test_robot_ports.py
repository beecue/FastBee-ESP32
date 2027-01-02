"""Host tests for the shared UART lease and the read-only sensor cache."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(os.environ.get("FASTBEE_TEST_ROOT", Path(__file__).resolve().parents[2]))
SUPPORT = Path(os.environ.get("FASTBEE_TEST_SUPPORT_ROOT", ROOT))
CPP = ROOT / "test/unit/cpp"


class RobotPorts(unittest.TestCase):
    def test_managed_uart_and_observations(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertTrue(compiler)
        headers = os.environ.get("FASTBEE_TEST_ARDUINOJSON_INCLUDE") or next(
            path for path in (SUPPORT / ".pio/libdeps").glob("*/ArduinoJson/src")
            if (path / "ArduinoJson.h").is_file())
        flags = ["CONFIG_IDF_TARGET_ESP32S3", "FASTBEE_CUSTOM_FEATURES", "FASTBEE_USE_PSRAM",
                 "FASTBEE_ROBOT_DEVELOPMENT"]
        flags += ["FASTBEE_ENABLE_" + f for f in ("ROBOT_PREVIEW", "ROBOT_CONSOLE", "MICRO_ROS",
                  "MICRO_ROS_SCALAR", "MICRO_ROS_SENSORS", "IMU_ICM42670P", "MICRO_ROS_SERIAL",
                  "MICRO_ROS_MOTION", "DC_MOTOR", "CHASSIS")]
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-robot-ports-") as work:
            exe = Path(work) / ("ports.exe" if os.name == "nt" else "ports")
            cmd = [compiler, "-std=c++17", "-DUNIT_TEST", "-DFASTBEE_ROBOT_PROFILE=4",
                   *("-D" + f + "=1" for f in flags), f"-I{headers}", f"-I{CPP / 'robot_cache_mock'}",
                   f"-I{ROOT / 'include'}", str(CPP / "robot_ports.cpp"),
                   *(str(ROOT / "src/robot" / f) for f in ("RobotRosCache.cpp", "RobotSerialPort.cpp",
                                                          "RobotRosGateway.cpp", "MicroRosValidation.cpp")),
                   "-o", str(exe)]
            for command in (cmd, [str(exe)]):
                result = subprocess.run(command, capture_output=True, cwd=ROOT, timeout=90,
                                        encoding="utf8", errors="replace")
                self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
