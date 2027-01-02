"""Boot-only BSP registration and independent battery inhibit, without hardware."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(os.environ.get("FASTBEE_TEST_ROOT", Path(__file__).resolve().parents[2]))
SUPPORT = Path(os.environ.get("FASTBEE_TEST_SUPPORT_ROOT", ROOT))
CPP = ROOT / "test/unit/cpp"


class RobotBoardTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        compiler = shutil.which("g++") or shutil.which("clang++")
        if not compiler:
            raise AssertionError("A C++17 host compiler is required")
        explicit = os.environ.get("FASTBEE_TEST_ARDUINOJSON_INCLUDE")
        paths = [Path(explicit)] if explicit else sorted((SUPPORT / ".pio/libdeps").glob("*/ArduinoJson/src"))
        headers = next((path for path in paths if (path / "ArduinoJson.h").is_file()), None)
        if not headers:
            raise AssertionError("Install the registered ArduinoJson dependency")
        scratch = ROOT / "tmp"
        scratch.mkdir(exist_ok=True)
        folder = tempfile.TemporaryDirectory(prefix="fastbee-robot-board-", dir=scratch)
        cls.addClassCleanup(folder.cleanup)
        cls.exe = Path(folder.name) / ("board.exe" if os.name == "nt" else "board")
        features = ["DC_MOTOR", "CHASSIS", "ROBOT_PREVIEW", "ROBOT_CONSOLE", "PID_CONTROL", "PCNT",
                    "MOTOR_CLOSED_LOOP", "ODOMETRY", "ROBOT_BATTERY", "IMU_ICM42670P", "LIDAR_MS200",
                    "MICRO_ROS", "MICRO_ROS_SERIAL", "MICRO_ROS_MOTION"]
        mocks = ["robot_board_mock", "robot_motion_startup_mock", "robot_motion_service_mocks", "robot_drive_mocks"]
        command = [
            compiler, "-std=c++17", "-pthread", "-DUNIT_TEST", "-DNOMINMAX",
            "-DCONFIG_IDF_TARGET_ESP32S3=1", "-DCONFIG_SPIRAM_MODE_OCT=1", "-DFASTBEE_CUSTOM_FEATURES=1",
            "-DFASTBEE_ROBOT_PROFILE=4", "-DFASTBEE_USE_PSRAM=1", "-DFASTBEE_ROBOT_DEVELOPMENT=1",
            "-DARDUINOJSON_ENABLE_STD_STRING=1", "-DARDUINOJSON_ENABLE_ARDUINO_STRING=0",
            *[f"-DFASTBEE_ENABLE_{name}=1" for name in features],
            f"-I{headers}", *[f"-I{CPP / name}" for name in mocks],
            f"-I{ROOT / 'test/mocks'}", f"-I{ROOT / 'include'}",
            str(ROOT / "src/robot/RobotBoard.cpp"), str(CPP / "robot_board.cpp"), "-o", str(cls.exe),
        ]
        result = subprocess.run(command, cwd=ROOT, capture_output=True, timeout=120, text=True,
                                encoding="utf-8", errors="replace")
        if result.returncode:
            raise AssertionError(result.stdout + result.stderr)
        cls.factory = cls.exe.with_name("local-" + cls.exe.name)
        command.insert(1, "-DFASTBEE_LOCAL_ROBOT_BSP=1")
        command[-1] = str(cls.factory)
        subprocess.run(command, cwd=ROOT, check=True, timeout=120)

    def run_case(self, name, binary=None):
        result = subprocess.run([str(binary or self.exe), name], cwd=ROOT, capture_output=True, timeout=10,
                                text=True, encoding="utf-8", errors="replace")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_board_boot_profiles(self):
        for name in ("none", "full", "pid", "sensors", "conflict", "jog", "capacity", "ram", "missing",
                     "unreadable", "identity", "revision", "placeholder", "quarantine", "relabel",
                     "interlock", "aux", "terminals", "width", "partial", "duplicate",
                     "counter", "counter-off", "counter-conflict"):
            with self.subTest(name=name):
                self.run_case(name)

    def test_battery_cutoff(self):
        self.run_case("battery")

    def test_compiled_board_factory(self):
        for name in ("full", "pid", "sensors", "counter", "preloaded", "null", "recursive",
                     "capacity", "identity", "quarantine", "relabel", "missing", "partial"):
            with self.subTest(name=name):
                self.run_case(name, self.factory)


if __name__ == "__main__":
    unittest.main()
