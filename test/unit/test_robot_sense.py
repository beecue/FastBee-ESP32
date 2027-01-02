"""Offline S4 contracts. No ROS, live UART, bus, ADC, or device required."""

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
LOGIC = [ROBOT / f"Sense{module}.cpp" for module in ("Imu", "Battery", "Lidar")]
SERVICES = ROBOT / "SenseServices.cpp"
IMU = "IMU_ICM42670P"
PACK = "ROBOT_BATTERY"
LIDAR = "LIDAR_MS200"
SCAN = "LIDAR_FULL_SCAN"


def sensor_ready_source(output):
    if __package__:
        from .test_uart_transfer_quality import method
    else:
        from test_uart_transfer_quality import method
    source = (ROOT / "src/core/PeripheralManagerRuntime.cpp").read_text(encoding="utf-8")
    path = Path(output) / "sensor_ready.cpp"
    path.write_text("\n".join((
        '#include "robot/SenseServices.h"',
        '#include "core/PeripheralManager.h"',
        '#include "core/AsyncExecTypes.h"',
        '#include <cstring>',
        '#if FASTBEE_ENABLE_IMU_ICM42670P',
        method(source, "bool PeripheralManager::isRisingInterruptReadyByCStr("),
        '#endif',
        '#if FASTBEE_ENABLE_ROBOT_BATTERY && FASTBEE_ENABLE_I2C_SENSORS',
        method(source, "bool PeripheralManager::isI2cSensorReady("),
        '#endif',
    )), encoding="utf-8")
    return path


def uart_source(output):
    # Exercise the firmware's UART guards and accounting with the same
    # extraction as the UART suite. Transport and locks are host doubles.
    if __package__:
        from .test_uart_transfer_quality import method, uart_method
    else:
        from test_uart_transfer_quality import method, uart_method
    source = (ROOT / "src/core/PeripheralManagerIo.cpp").read_text(encoding="utf-8")
    path = Path(output) / "uart.cpp"
    path.write_text("\n".join((
        '#include "robot/SenseServices.h"',
        '#include "core/PeripheralManager.h"',
        '#include "core/AsyncExecTypes.h"',
        '#include "peripherals/BoundedStreamRead.h"',
        '#define LOG_WARNINGF(...) ((void)0)',
        method(source, "uint32_t saturatingAddUint32("),
        method(source, "uint16_t boundedUartAvailable("),
        uart_method(source, "bool PeripheralManager::writeData("),
        uart_method(source, "bool PeripheralManager::readData("),
    )), encoding="utf-8")
    return path


class RobotSenseTests(unittest.TestCase):
    def setUp(self):
        self.compiler = shutil.which("g++") or shutil.which("clang++")
        if not self.compiler:
            self.skipTest("S4 host cases require a C++17 compiler")

    def command(self, modules, *, chip="ESP32S3", psram=False, services=False):
        includes = [CPP / "robot_sense_mocks"]
        if services:
            explicit = os.environ.get("FASTBEE_TEST_ARDUINOJSON_INCLUDE")
            json = ([Path(explicit)] if explicit else sorted((SUPPORT / ".pio/libdeps").glob("*/ArduinoJson/src")))
            header = next((p for p in json if (p / "ArduinoJson.h").is_file()), None)
            if not header:
                self.fail("ArduinoJson required for the PM adapter fixture")
            includes.extend([CPP / "i2c_sensor_transport_mocks", header])
        includes.extend([CPP / "mocks", ROOT / "test/mocks", ROOT / "include"])
        args = [
            self.compiler, "-std=c++17", "-DUNIT_TEST", f"-DCONFIG_IDF_TARGET_{chip}=1",
            "-DARDUINOJSON_ENABLE_ARDUINO_STRING=0", "-DARDUINOJSON_ENABLE_STD_STRING=1",
            *[f"-I{path}" for path in includes],
        ]
        if modules:
            args.extend([
                "-DFASTBEE_CUSTOM_FEATURES=1", "-DFASTBEE_ENABLE_ROBOT_PREVIEW=1",
                "-DFASTBEE_ENABLE_ROBOT_CONSOLE=1", f"-DFASTBEE_USE_PSRAM={int(psram)}",
                f"-DFASTBEE_ROBOT_PROFILE={4 if psram else 3}",
                *[f"-DFASTBEE_ENABLE_{name}=1" for name in modules],
            ])
        return args

    def invoke(self, command, *, error=None):
        child = subprocess.run(command, cwd=ROOT, capture_output=True, text=True,
                               encoding="utf-8", errors="replace", timeout=120)
        output = child.stdout + child.stderr
        if error is None:
            self.assertEqual(child.returncode, 0, output)
        else:
            self.assertNotEqual(child.returncode, 0, output)
            self.assertIn(error, output)

    def test_disabled_and_invalid_profiles(self):
        self.invoke([*self.command(()), "-fsyntax-only", *map(str, LOGIC), str(SERVICES)])
        self.invoke([*self.command((IMU,), chip="ESP32C3"), "-fsyntax-only", str(LOGIC[0])],
                    error="ESP32-S3")
        self.invoke([*self.command((LIDAR, SCAN)), "-fsyntax-only", str(LOGIC[2])],
                    error="PSRAM")
        self.invoke([*self.command((SCAN,), psram=True), "-fsyntax-only", str(LOGIC[2])],
                    error="lidarMs200")

    def run_harness(self, modules, *, psram=False, services=False):
        work = ROOT / "tmp"
        work.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=work, prefix="fastbee-robot-sense-") as output:
            binary = Path(output) / ("sense.exe" if os.name == "nt" else "sense")
            args = self.command(modules, psram=psram, services=services)
            inputs = [*LOGIC, CPP / "robot_sense_harness.cpp"]
            if services:
                inputs.extend([SERVICES, ROOT / "src/core/I2CBusManager.cpp",
                               CPP / "robot_sense_adapters.cpp", uart_source(output), sensor_ready_source(output)])
                args.append("-DROBOT_SENSE_TEST_ADAPTERS=1")
            self.invoke([*args, *map(str, inputs), "-o", str(binary)])
            self.invoke([str(binary)])

    def test_standalone_offline_replay(self):
        for module in (IMU, PACK, LIDAR):
            with self.subTest(module=module):
                self.run_harness((module,))

    def test_combined_psram_and_services(self):
        self.run_harness((IMU, PACK, LIDAR, SCAN, "I2C_SENSORS"), psram=True, services=True)


if __name__ == "__main__":
    unittest.main()
