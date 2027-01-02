"""Offline proof receiver and independently observed ROS messages."""
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(os.environ.get("FASTBEE_TEST_ROOT", Path(__file__).resolve().parents[2]))
SUPPORT = Path(os.environ.get("FASTBEE_TEST_SUPPORT_ROOT", ROOT))
CPP = ROOT / "test/unit/cpp"


def build(exe):
    compiler = shutil.which("g++") or shutil.which("clang++")
    if not compiler:
        raise RuntimeError("C++ compiler required")
    headers = os.environ.get("FASTBEE_TEST_ARDUINOJSON_INCLUDE") or next(
        path for path in (SUPPORT / ".pio/libdeps").glob("*/ArduinoJson/src")
        if (path / "ArduinoJson.h").is_file())
    flags = ["CONFIG_IDF_TARGET_ESP32S3", "FASTBEE_CUSTOM_FEATURES", "FASTBEE_USE_PSRAM",
             "FASTBEE_ROBOT_DEVELOPMENT"]
    flags += ["FASTBEE_ENABLE_" + name for name in (
        "ROBOT_PREVIEW", "ROBOT_CONSOLE", "MICRO_ROS", "MICRO_ROS_SCALAR", "MICRO_ROS_SERIAL",
        "MICRO_ROS_MOTION", "DC_MOTOR", "CHASSIS")]
    subprocess.run([compiler, "-std=c++17", "-DUNIT_TEST", "-DFASTBEE_ROBOT_PROFILE=4",
                    *("-D" + flag + "=1" for flag in flags), f"-I{headers}",
                    f"-I{CPP / 'robot_cache_mock'}", f"-I{ROOT / 'include'}",
                    str(CPP / "robot_ros_link.cpp"), str(ROOT / "src/robot/RobotRosGateway.cpp"),
                    str(ROOT / "src/robot/MicroRosValidation.cpp"), "-o", str(exe)],
                   check=True, cwd=ROOT, timeout=90)


def record(op, topic, x, y=0, *, sequence=None, issued=None):
    header = struct.pack("!4sBBHIIIIQQdd", b"FBR1", op, len(topic), 0, 9, 3, 7,
                         op if sequence is None else sequence,
                         1000000 + op * 10000 if issued is None else issued, 1000000, x, y)
    return header + topic


COMMANDS = [(1, b"/cmd_vel", 0.125, -0.25), (2, b"/servo_s1", 15, 0),
            (3, b"/servo_s2", -10, 0), (4, b"/beep", 1, 0)]
VALID = [record(*item) for item in COMMANDS]


class RobotRosLinkTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        (ROOT / "tmp").mkdir(exist_ok=True)
        temp = tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-robot-link-")
        cls.addClassCleanup(temp.cleanup)
        cls.exe = Path(temp.name) / ("link.exe" if os.name == "nt" else "link")
        build(cls.exe)

    def check_frames(self, *args, code=0):
        result = subprocess.run([str(self.exe), *args], timeout=10, cwd=ROOT)
        self.assertEqual(result.returncode, code)

    def test_fences_and_gateway(self):
        self.check_frames()
        self.check_frames(*(r.hex() for r in VALID))
        args = ["--live"]
        for frame, (op, _, x, y) in zip(VALID, COMMANDS):
            args.extend([frame.hex(), struct.pack("!Bdd", op, x, y).hex()])
        self.check_frames(*args)
        args[2] = struct.pack("!Bdd", 1, 0.125, 0.25).hex()
        self.check_frames(*args, code=1)

    def test_invalid_frames(self):
        start = VALID[0]
        cases = [start[:-1], start + b"x", start[:56], b"", start[:58] + b"\0" + start[59:]]
        for offset in (0, 4, 5, 6, 7, 11, 15, 19, 39):
            altered = bytearray(start)
            altered[offset] ^= 1
            cases.append(altered)
        for topic in (b"cmd_vel", b"/", b"/1/cmd_vel", b"//cmd_vel", b"/cmd_vel/", b"/bad$/cmd_vel"):
            cases.append(record(1, topic, 0.125, -0.25))
        for sequence in (0, 0xffffffff):
            cases.append(record(*COMMANDS[0], sequence=sequence))
        for issued in (1000000, 1050001):
            cases.append(record(*COMMANDS[0], issued=issued))
        for x in (float("inf"), float("nan"), 0.25):
            cases.append(record(1, b"/cmd_vel", x, -0.25))
        for frame in cases:
            with self.subTest(frame=frame.hex()):
                self.check_frames(frame.hex(), *(r.hex() for r in VALID[1:]), code=1)

    def test_cross_topic_replay_and_noncanonical_values(self):
        for second in (record(*COMMANDS[1], sequence=1), record(*COMMANDS[1], issued=1005000),
                       record(2, b"/servo_s1", 15.5), record(2, b"/servo_s1", 15, -0.0),
                       record(2, b"/servo_s1", 2**40), record(3, b"/servo_s1", 15)):
            self.check_frames(VALID[0].hex(), second.hex(), VALID[2].hex(), VALID[3].hex(), code=1)
        self.check_frames(*(r.hex() for r in VALID[:3]), record(4, b"/beep", 0).hex(), code=1)
