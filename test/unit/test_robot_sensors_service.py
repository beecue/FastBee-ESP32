"""Exercise the RS service, ConfigStorage boundary, R4 drivers and live lease checks offline."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(os.environ.get("FASTBEE_TEST_ROOT", Path(__file__).resolve().parents[2]))
SUPPORT = Path(os.environ.get("FASTBEE_TEST_SUPPORT_ROOT", ROOT))
CPP = ROOT / "test/unit/cpp"


class RobotSensorsServiceTests(unittest.TestCase):
    def exercise(self, *features, psram=False, task_control_bytes=None, storage_cache=True):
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
        command = [compiler, "-std=c++17", "-pthread", "-DUNIT_TEST", "-DESP_PLATFORM=1",
                   "-DARDUINOJSON_ENABLE_ARDUINO_STRING=0", "-DARDUINOJSON_ENABLE_STD_STRING=1",
                   f"-I{headers}", f"-I{CPP / 'robot_sensors_service_mocks'}",
                   f"-I{CPP / 'robot_sense_mocks'}", f"-I{CPP / 'robot_config_mock'}",
                   f"-I{ROOT / 'test/mocks'}", f"-I{ROOT / 'include'}"]
        sources = ["RobotSensors", "RobotSensorsConfig", "RobotSensorEvents"]
        if task_control_bytes:
            command += ["-DconfigSUPPORT_STATIC_ALLOCATION=1", f"-DROBOT_TEST_TCB_BYTES={task_control_bytes}"]
        if not storage_cache:
            command.append("-DFASTBEE_ENABLE_STORAGE_CACHE=0")
        if features:
            command += ["-DCONFIG_IDF_TARGET_ESP32S3=1", "-DFASTBEE_CUSTOM_FEATURES=1",
                        "-DFASTBEE_ENABLE_ROBOT_CONSOLE=1", "-DFASTBEE_ENABLE_ROBOT_PREVIEW=1",
                        f"-DFASTBEE_ROBOT_PROFILE={4 if psram else 3}", f"-DFASTBEE_USE_PSRAM={int(psram)}"]
            command.extend(f"-DFASTBEE_ENABLE_{name}=1" for name in features)
            sources += ["SenseBattery", "SenseImu", "SenseLidar", "SenseServices"]
            command.append(str(ROOT / "src/core/I2CBusManager.cpp"))
            if "I2C_SENSORS" in features:
                command.extend([str(ROOT / "src/core/SensorConfigSupport.cpp"),
                                str(ROOT / "src/core/SensorDriverCache.cpp"),
                                str(ROOT / "src/peripherals/drivers/INA226Driver.cpp")])
        else:
            command.append("-DCONFIG_IDF_TARGET_ESP32C3=1")
        command.extend(str(ROOT / f"src/robot/{src}.cpp") for src in sources)
        command.append(str(CPP / "robot_sensors_service.cpp"))
        scratch = ROOT / "tmp"
        scratch.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=scratch, prefix="fastbee-robot-sensors-") as tmp:
            if features and not psram:
                storage = (ROOT / "src/systems/ConfigStorage.cpp").read_text(encoding="utf-8")
                start = storage.index("ConfigStorage::JsonLoad ConfigStorage::readBoundedStream(")
                end = storage.index("\n}\n#endif", start) + 2
                production = storage[start:end]
                for call, stub in (("open", "testOpen"), ("fstat", "testStat"),
                                   ("read", "testRead"), ("close", "testClose")):
                    production = production.replace(f"::{call}(", f"{stub}(")
                template = (CPP / "robot_sensors_service_stream.cpp.in").read_text(encoding="utf-8")
                stream = Path(tmp) / "recovery.cpp"
                stream.write_text(template.replace("@PRODUCTION@", production), encoding="utf-8")
                command.append(str(stream))
            if "I2C_SENSORS" in features or "IMU_ICM42670P" in features:
                if __package__:
                    from .test_robot_sense import sensor_ready_source
                else:
                    from test_robot_sense import sensor_ready_source
                command.append(str(sensor_ready_source(tmp)))
            exe = Path(tmp) / ("sensors.exe" if os.name == "nt" else "sensors")
            steps = [command + ["-o", str(exe)], [str(exe)]]
            if features:
                steps.append([str(exe), "recovery-and-alarms"])
            for step in steps:
                result = subprocess.run(step, cwd=ROOT, capture_output=True, timeout=120,
                                        text=True, encoding="utf-8", errors="replace")
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_disabled_has_no_sensor_dependencies(self):
        self.exercise()

    def test_adc_only_without_ina_or_ros(self):
        self.exercise("ROBOT_BATTERY")

    def test_imu_only(self):
        self.exercise("IMU_ICM42670P")

    def test_uart_only_without_scan_buffer(self):
        self.exercise("LIDAR_MS200")

    def test_imu_and_ina_single_stack_without_psram(self):
        self.exercise("ROBOT_BATTERY", "I2C_SENSORS", "IMU_ICM42670P")

    def test_imu_and_ina_six_kib_boundary_with_synthetic_rtos_sizes(self):
        self.exercise("ROBOT_BATTERY", "I2C_SENSORS", "IMU_ICM42670P", task_control_bytes=384,
                      storage_cache=False)

    def test_imu_and_ina_s3_idf_554_rtos_sizes_without_psram(self):
        self.exercise("ROBOT_BATTERY", "I2C_SENSORS", "IMU_ICM42670P", task_control_bytes=352)

    def test_managed_ina_does_not_build_another_parameter_document(self):
        binding = (ROOT / "src/robot/RobotSensorsBattery.h").read_text(encoding="utf-8")
        driver = (ROOT / "src/peripherals/drivers/INA226Driver.cpp").read_text(encoding="utf-8")
        managed = driver.split("bool INA226Driver::initManaged(", 1)[1].split("#endif", 1)[0]
        for source in (binding, managed):
            for operation in ("buildSensorDriverParams", "JsonDocument", "serializeJson", "new ("):
                self.assertNotIn(operation, source)
        self.assertIn("openManaged(", managed)

    def test_all_sensors_and_full_scan(self):
        self.exercise("ROBOT_BATTERY", "I2C_SENSORS", "IMU_ICM42670P", "LIDAR_MS200",
                      "LIDAR_FULL_SCAN", psram=True)


if __name__ == "__main__":
    unittest.main()
