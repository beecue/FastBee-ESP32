"""Inject bus faults into registered production drivers and the real lease manager."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
CPP = ROOT / "test/unit/cpp"


class DriverReliabilityTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        compiler = shutil.which("g++") or shutil.which("clang++")
        headers = sorted((ROOT / ".pio/libdeps").glob("*/ArduinoJson/src/ArduinoJson.h"))
        if not compiler or not headers:
            raise RuntimeError("Driver reliability tests require a C++17 compiler and ArduinoJson")
        (ROOT / "tmp").mkdir(exist_ok=True)
        temp = tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-drivers-")
        cls.addClassCleanup(temp.cleanup)
        cls.binary = Path(temp.name) / ("drivers.exe" if os.name == "nt" else "drivers")
        command = [compiler, "-std=c++17", "-pthread", "-Wall", "-Wextra", "-Werror",
                   "-DARDUINOJSON_ENABLE_ARDUINO_STRING=0", "-DARDUINOJSON_ENABLE_STD_STRING=1",
                   "-include", str(CPP / "sensor_mocks/Arduino.h"),
                   f"-I{CPP / 'i2c_sensor_transport_mocks'}", f"-I{CPP / 'io_expander_provider_mocks'}",
                   f"-I{ROOT / 'test/mocks'}", f"-I{ROOT / 'include'}", f"-I{headers[0].parent}",
                   str(CPP / "driver_reliability_harness.cpp"), str(ROOT / "src/core/I2CBusManager.cpp"),
                   *(str(ROOT / f"src/peripherals/drivers/{name}Driver.cpp")
                     for name in ("SHT31", "AHT20", "BH1750")), "-o", str(cls.binary)]
        subprocess.run(command, cwd=ROOT, check=True, timeout=90)

    def check(self, case):
        subprocess.run([str(self.binary), case], cwd=ROOT, check=True, timeout=10)


for _case in ("AHT20", "SHT30", "SHT31", "BH1750", "crc", "isolation", "conflict"):
    setattr(DriverReliabilityTests, f"test_{_case}",
            lambda self, case=_case: self.check(case))


if __name__ == "__main__":
    unittest.main()
