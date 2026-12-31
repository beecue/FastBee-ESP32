"""Production PM pin arbitration, LEDC ledger and servo writes with a fake Arduino bus."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from test.unit.test_sensor_publication import definition


ROOT = Path(os.environ.get("FASTBEE_TEST_ROOT", Path(__file__).resolve().parents[2]))
SUPPORT = Path(os.environ.get("FASTBEE_TEST_SUPPORT_ROOT", ROOT))
CPP = ROOT / "test/unit/cpp"


class RobotPidPinGuardTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        def source(name):
            return (ROOT / "src/core" / f"PeripheralManager{name}.cpp").read_text(encoding="utf-8")

        gpio, ledc, servo = source("Gpio"), source("Ledc"), source("ServoControl")
        methods = [definition(source("Diagnostics"), "bool PeripheralManager::checkPinConflict(")]
        methods += [definition(gpio, "bool PeripheralManager::" + name + "(") for name in (
            "managedPinConflict", "managedPinAvailableForAdc", "prepareScriptPin", "scriptPinReady",
            "writeScriptGpio", "writeScriptDac")]
        # Keep the real guarded SDK ownership helpers alongside the ledger.
        methods.append("\n".join(line for line in ledc.splitlines() if not line.startswith("#include")))
        methods.append(definition(source(""), "bool PeripheralManager::attachServoSignal("))
        methods += [definition(servo, "bool PeripheralManager::" + name + "(") for name in (
            "submitOrdinaryServo", "releaseServoSignal")]
        template = (CPP / "robot_pid_pin_harness.cpp.in").read_text(encoding="utf-8")
        cls.code = template.replace("// @production@", "\n".join(methods))

    def profile(self, *features):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler, "A C++17 host compiler is required")
        explicit = os.environ.get("FASTBEE_TEST_ARDUINOJSON_INCLUDE")
        candidates = [Path(explicit)] if explicit else sorted((SUPPORT / ".pio/libdeps").glob("*/ArduinoJson/src"))
        headers = next((path for path in candidates if (path / "ArduinoJson.h").is_file()), None)
        self.assertIsNotNone(headers, "Install the project's ArduinoJson headers")
        flags = ["-DUNIT_TEST", "-DNOMINMAX", "-DFASTBEE_ENABLE_NEOPIXEL=0"]
        if features:
            flags += ["-DCONFIG_IDF_TARGET_ESP32S3=1", "-DFASTBEE_ENABLE_ROBOT_PREVIEW=1",
                      "-DFASTBEE_ENABLE_ROBOT_CONSOLE=1", "-DFASTBEE_CUSTOM_FEATURES=1",
                      "-DFASTBEE_ROBOT_PROFILE=2", "-DFASTBEE_USE_PSRAM=1"]
            flags += [f"-DFASTBEE_ENABLE_{flag}=1" for flag in features]
        else:
            flags.append("-DCONFIG_IDF_TARGET_ESP32C3=1")
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="fastbee-robot-pid-pin-", dir=ROOT / "tmp") as temp:
            cpp = Path(temp) / "pid-pin.cpp"
            cpp.write_text(self.code, encoding="utf-8")
            binary = Path(temp) / ("pid-pin.exe" if os.name == "nt" else "pid-pin")
            command = [compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", *flags,
                       "-I" + str(headers), "-I" + str(CPP / "robot_drive_mocks"),
                       "-I" + str(ROOT / "include"), str(cpp), "-o", str(binary)]
            built = subprocess.run(command, capture_output=True, text=True, timeout=90)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=20)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_pid_only(self):
        self.profile("PID_CONTROL")

    def test_chassis_without_pid(self):
        self.profile("CHASSIS", "DC_MOTOR")

    def test_pid_and_chassis(self):
        self.profile("PID_CONTROL", "CHASSIS", "DC_MOTOR")

    def test_ordinary_firmware_has_no_robot_or_periman_dependency(self):
        self.profile()
