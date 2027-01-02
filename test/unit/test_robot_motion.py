"""Build the isolated motion algorithms against real feature and admission headers."""

import os
import pathlib
import shutil
import subprocess
import tempfile
import unittest


ROOT = pathlib.Path(os.environ.get("FASTBEE_TEST_ROOT", pathlib.Path(__file__).resolve().parents[2]))
SOURCES = [ROOT / "src/robot" / f"Motion{name}.cpp" for name in ("Pid", "Chassis", "Control")]
HARNESS = ROOT / "test/unit/cpp/robot_motion_harness.cpp"
LOOP = ("PID_CONTROL", "DC_MOTOR", "PCNT", "MOTOR_CLOSED_LOOP")
CHASSIS = ("DC_MOTOR", "CHASSIS")


class RobotMotionTests(unittest.TestCase):
    def run_profile(self, *features, profile=4, report=False):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertTrue(compiler, "Motion harness requires a C++17 host compiler")
        flags = ["-DUNIT_TEST", "-DNOMINMAX", "-DCONFIG_IDF_TARGET_ESP32S3=1"]
        if features:
            flags.extend([
                "-DFASTBEE_CUSTOM_FEATURES=1",
                "-DFASTBEE_ENABLE_ROBOT_PREVIEW=1",
                "-DFASTBEE_ENABLE_ROBOT_CONSOLE=1",
                f"-DFASTBEE_ROBOT_PROFILE={profile}",
                f"-DFASTBEE_USE_PSRAM={int(profile in (2, 4))}",
                *(f"-DFASTBEE_ENABLE_{key}=1" for key in features),
            ])
        else:
            flags.append("-DMOTION_EXPECT_DISABLED=1")
        # FeatureFlags.h declares the shared JsonDocument aliases for every profile.
        deps = pathlib.Path(os.environ.get("FASTBEE_TEST_SUPPORT_ROOT", ROOT)) / ".pio/libdeps"
        explicit = os.environ.get("FASTBEE_TEST_ARDUINOJSON_INCLUDE")
        candidates = [pathlib.Path(explicit)] if explicit else [
            deps / "native/ArduinoJson/src", deps / "esp32s3-F16R8/ArduinoJson/src",
            *sorted(deps.glob("*/ArduinoJson/src")),
        ]
        headers = next((p for p in candidates if (p / "ArduinoJson.h").is_file()), None)
        self.assertIsNotNone(headers, "Install the registered ArduinoJson dependency")
        flags.extend(["-DARDUINOJSON_ENABLE_STD_STRING=1",
                      "-DARDUINOJSON_ENABLE_ARDUINO_STRING=0", f"-I{headers}"])
        if report:
            flags.extend(["-DMOTION_REPORT_TEST", f"-I{ROOT / 'src/robot'}"])
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="fastbee-motion-", dir=ROOT / "tmp") as directory:
            binary = pathlib.Path(directory) / ("motion.exe" if os.name == "nt" else "motion")
            command = [compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", *flags,
                       f"-I{ROOT / 'include'}", str(HARNESS), *map(str, SOURCES), "-o", str(binary)]
            for step in (command, [str(binary)]):
                result = subprocess.run(step, cwd=ROOT, capture_output=True, text=True,
                                        encoding="utf-8", errors="replace", timeout=60)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_disabled(self):
        self.run_profile()

    def test_pid_without_motor_or_ros(self):
        self.run_profile("PID_CONTROL")

    def test_motor_group_without_chassis(self):
        self.run_profile(*LOOP)

    def test_explicit_open_loop_without_feedback(self):
        self.run_profile(*CHASSIS)

    def test_odometry_without_pid(self):
        self.run_profile(*CHASSIS, "PCNT", "ODOMETRY", report=True)

    def test_two_wheel_capacity_without_psram(self):
        self.run_profile(*LOOP, "CHASSIS", profile=1)

    def test_four_wheel_closed_loop_and_odometry(self):
        self.run_profile(*LOOP, "CHASSIS", "ODOMETRY", report=True)


if __name__ == "__main__":
    unittest.main()
