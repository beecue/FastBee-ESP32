"""Exercise the real auxiliary command gate with host-only authority boundaries."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(os.environ.get("FASTBEE_TEST_ROOT", Path(__file__).resolve().parents[2]))
SUPPORT = Path(os.environ.get("FASTBEE_TEST_SUPPORT_ROOT", ROOT))
CPP = ROOT / "test/unit/cpp"


class RobotAuxTest(unittest.TestCase):
    def test_auxiliary_service(self):
        self.profile("robot_aux_harness", ("binding", "access", "limits", "jog", "expiry", "interlock",
                                           "interrupt", "emergency"))

    def test_managed_without_closed_loop(self):
        self.profile("robot_aux_hardware", ("review", "video", "yahboom", "cameraV2", "ptz",
                                            "receipt", "lostGate", "wiredCamera", "runtime", "detach"))

    def test_managed_with_speed_axis(self):
        self.profile("robot_aux_hardware", ("review", "gimbal", "partial", "beep", "mute", "guard",
                                            "trip", "video", "axis", "yahboom", "cameraV2", "ptz",
                                            "receipt", "lostGate", "jogGate", "wiredCamera", "runtime",
                                            "detach"), closed=True)

    def test_ros_servo_and_short_beep_use_automatic_managed_outputs(self):
        self.profile("robot_aux_hardware", ("ros",), ros=True)

    def profile(self, harness, cases, closed=False, ros=False):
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
        extra = []
        if harness == "robot_aux_hardware":
            extra += [f"-I{CPP / 'robot_aux_mock'}", str(ROOT / "src/robot/RobotAuxHardware.cpp")]
        if closed:
            extra += [f"-DFASTBEE_ENABLE_{flag}=1" for flag in ("PCNT", "PID_CONTROL", "MOTOR_CLOSED_LOOP")]
        if ros:
            extra += ["-DFASTBEE_ROBOT_DEVELOPMENT=1"]
            extra += [f"-DFASTBEE_ENABLE_{flag}=1" for flag in
                      ("MICRO_ROS", "MICRO_ROS_UDP", "MICRO_ROS_SCALAR", "MICRO_ROS_MOTION")]
        scratch = ROOT / "tmp"
        scratch.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=scratch, prefix="fastbee-robot-aux-") as tmp:
            exe = Path(tmp) / ("robot_aux.exe" if os.name == "nt" else "robot_aux")
            command = [
                compiler, "-std=c++17", "-pthread", "-DUNIT_TEST", "-DNOMINMAX",
                "-DCONFIG_IDF_TARGET_ESP32S3=1", "-DFASTBEE_CUSTOM_FEATURES=1",
                f"-DFASTBEE_ROBOT_PROFILE={4 if ros else 2}", "-DFASTBEE_USE_PSRAM=1",
                "-DARDUINOJSON_ENABLE_STD_STRING=1", "-DARDUINOJSON_ENABLE_ARDUINO_STRING=0",
                "-DFASTBEE_ENABLE_CHASSIS=1", "-DFASTBEE_ENABLE_DC_MOTOR=1",
                "-DFASTBEE_ENABLE_ROBOT_PREVIEW=1", "-DFASTBEE_ENABLE_ROBOT_CONSOLE=1",
                f"-I{headers}", *extra, f"-I{CPP / 'robot_motion_service_mocks'}",
                f"-I{CPP / 'robot_drive_mocks'}", f"-I{ROOT / 'test/mocks'}", f"-I{ROOT / 'include'}",
                str(CPP / f"{harness}.cpp"), str(ROOT / "src/robot/RobotAux.cpp"), "-o", str(exe),
            ]
            result = subprocess.run(command, cwd=ROOT, capture_output=True, timeout=120,
                                    text=True, encoding="utf-8", errors="replace")
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            for case in cases:
                with self.subTest(case=case):
                    run = subprocess.run([str(exe), case], cwd=ROOT, capture_output=True, timeout=10,
                                         text=True, encoding="utf-8", errors="replace")
                    self.assertEqual(run.returncode, 0, run.stdout + run.stderr)


if __name__ == "__main__":
    unittest.main()
