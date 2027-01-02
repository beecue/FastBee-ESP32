"""Host-only S2 driver and SDK adapter contracts, with no ROS or device I/O."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(os.environ.get("FASTBEE_TEST_ROOT", Path(__file__).resolve().parents[2]))
SUPPORT = Path(os.environ.get("FASTBEE_TEST_SUPPORT_ROOT", ROOT))
CPP = ROOT / "test/unit/cpp"
DRIVERS = sorted((ROOT / "src/robot").glob("Drive*.cpp"))
PLANNER = [ROOT / "src/core" / f"{name}.cpp" for name in (
    "BoardProfile", "PeripheralResourcePlanner", "PeripheralNetworkResources"
)]


class RobotDriveTests(unittest.TestCase):
    def setUp(self):
        self.compiler = shutil.which("g++") or shutil.which("clang++")
        if not self.compiler:
            self.skipTest("The robot drive harness requires a C++17 compiler")

    def command(self, motor, pcnt, chip="ESP32S3", *, motion=False, axis=False):
        args = [
            self.compiler, "-std=c++17", "-DUNIT_TEST", f"-DCONFIG_IDF_TARGET_{chip}=1",
            "-DARDUINOJSON_ENABLE_STD_STRING=1", "-DARDUINOJSON_ENABLE_ARDUINO_STRING=0",
        ]
        if motion or axis:
            explicit = os.environ.get("FASTBEE_TEST_ARDUINOJSON_INCLUDE")
            candidates = [Path(explicit)] if explicit else sorted((SUPPORT / ".pio/libdeps").glob("*/ArduinoJson/src"))
            json = next((path for path in candidates if (path / "ArduinoJson.h").is_file()), None)
            self.assertIsNotNone(json, "Install the registered ArduinoJson dependency")
            args += ["-pthread", "-DNOMINMAX", f"-I{json}"]
            if axis:
                args += ["-DMALLOC_CAP_SPIRAM=4", f"-I{CPP / 'robot_drive_mocks/axis'}",
                         f"-I{CPP / 'robot_axis_runtime_mock'}"]
            args.append(f"-I{CPP / 'robot_motion_service_mocks'}")
            if motor and pcnt:
                args += ["-DFASTBEE_ENABLE_PID_CONTROL=1", "-DFASTBEE_ENABLE_MOTOR_CLOSED_LOOP=1"]
            if motion:
                args += [f"-I{ROOT / 'src/robot'}", "-DFASTBEE_ENABLE_CHASSIS=1",
                         "-DFASTBEE_ENABLE_ODOMETRY=1"]
            else:
                args += [f"-I{CPP / 'robot_axes_mock'}", f"-I{CPP / 'robot_config_mock'}"]
        else:
            args.append(f"-I{CPP / 'mocks'}")
        if motor or pcnt:
            args += [
                "-DFASTBEE_CUSTOM_FEATURES=1", "-DFASTBEE_USE_PSRAM=1",
                "-DFASTBEE_ENABLE_ROBOT_PREVIEW=1", "-DFASTBEE_ENABLE_ROBOT_CONSOLE=1",
                "-DFASTBEE_ROBOT_PROFILE=2", f"-DFASTBEE_ENABLE_DC_MOTOR={int(motor)}",
                f"-DFASTBEE_ENABLE_PCNT={int(pcnt)}", f"-I{CPP / 'robot_drive_mocks'}",
            ]
        # The generic native clock deliberately rejects device timing. The
        # group uses the service clock, and direct drive tests use their own.
        args += [f"-I{ROOT / 'test/mocks'}", f"-I{ROOT / 'include'}"]
        return args

    def invoke(self, args, success=True):
        run = subprocess.run(args, cwd=ROOT, capture_output=True, text=True, encoding="utf-8",
                             errors="replace", timeout=180)
        self.assertEqual(run.returncode == 0, success, run.stdout + run.stderr)
        return run

    def test_default_build_needs_no_idf_drivers(self):
        self.invoke(self.command(False, False) + ["-fsyntax-only", *map(str, DRIVERS)])

    def test_unsupported_target_rejected(self):
        result = self.invoke(self.command(True, True, "ESP32C3") +
                             ["-fsyntax-only", str(ROOT / "src/robot/DriveMotor.cpp")], False)
        self.assertIn("ESP32-S3", result.stderr)

    def build_harness(self, args, harness, *sources, cases=()):
        scratch = ROOT / "tmp"
        scratch.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=scratch, prefix="fastbee-robot-drive-") as output:
            binary = Path(output) / ("drive.exe" if os.name == "nt" else "drive")
            self.invoke(args + [str(CPP / harness), *map(str, DRIVERS), *map(str, PLANNER),
                                *map(str, sources), "-o", str(binary)])
            self.invoke([str(binary)])
            for case in cases:
                self.invoke([str(binary), case])

    def test_independent_and_combined(self):
        for motor, pcnt in ((True, False), (False, True), (True, True)):
            with self.subTest(motor=motor, pcnt=pcnt):
                self.build_harness(self.command(motor, pcnt), "robot_drive_harness.cpp",
                                   cases=("failed-startup-cleanup",))

    def test_motion_group_with_driver_adapters(self):
        sources = [ROOT / "src/robot" / f"{name}.cpp" for name in (
            "RobotMotionHardware", "MotionControl", "MotionChassis", "MotionPid"
        )]
        self.build_harness(self.command(True, True, motion=True), "robot_drive_motion.cpp", *sources)

    def test_axis_service_with_driver_adapters(self):
        sources = [ROOT / "src/robot" / f"{name}.cpp" for name in (
            "RobotAxes", "RobotAxisRuntime", "MotionControl", "MotionPid"
        )]
        self.build_harness(self.command(True, True, axis=True), "robot_drive_axis.cpp", *sources,
                           cases=("pwm-quarantine", "pcnt-quarantine"))

    def test_axis_guard_independent_profiles(self):
        for motor, pcnt in ((True, False), (False, True)):
            with self.subTest(motor=motor, pcnt=pcnt):
                self.invoke(self.command(motor, pcnt, axis=True) + [
                    "-include", "robot/DriveAxisGuard.h", "-fsyntax-only", str(ROOT / "src/robot/DriveResources.cpp")
                ])


if __name__ == "__main__":
    unittest.main()
