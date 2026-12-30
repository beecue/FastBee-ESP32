"""Run the production bounded grouping/execution and panel source collector."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from test.unit.test_sensor_publication import definition

ROOT = Path(__file__).resolve().parents[2]


class SensorGroupExecutionTests(unittest.TestCase):
    def test_production_group_boundaries_failures_and_panel_sources(self):
        self._exercise_group(lcd=0)

    def test_pending_oled_target_and_group_publication(self):
        self._exercise_group(lcd=1)

    def test_single_read_forwards_pending_oled_target(self):
        executor = (ROOT / "src/core/PeriphExecExecutor.cpp").read_text(encoding="utf-8")
        header = (ROOT / "include/core/PeriphExecExecutor.h").read_text(encoding="utf-8")
        self.assertRegex(header, r"executeSensorReadAction\([^;]*const String\s*\*\s*pendingOledTarget\s*=\s*nullptr\s*\);")
        actions = definition(executor, "std::vector<ActionExecResult> PeriphExecExecutor::executeAllActions(")
        self.assertRegex(actions, r"#if FASTBEE_ENABLE_LCD\s+pendingOledTarget\s*=\s*pendingSensorOledTarget\(rule, actionIndex\);\s*#endif")
        self.assertRegex(actions, r"executeSensorReadAction\(\s*action\s*,\s*ar\s*,[^;]*,\s*pendingOledTarget\s*\)")
        read = definition(executor, "bool PeriphExecExecutor::executeSensorReadAction(")
        self.assertRegex(read, r"updateSensorEntry\([^;]*,\s*pendingOledTarget\s*\)")
        self.assertLess(read.index("updateSensorReadCache("), read.index("updateSensorEntry("))

    def _exercise_group(self, lcd):
        compiler = shutil.which("g++") or shutil.which("clang++")
        if not compiler:
            self.skipTest("C++17 compiler required")
        json = ROOT / ".pio/libdeps/esp32s3-F16R8/ArduinoJson/src"
        executor = (ROOT / "src/core/PeriphExecExecutor.cpp").read_text(encoding="utf-8")
        panel = (ROOT / "src/core/ScreenPanelManager.cpp").read_text(encoding="utf-8")
        header = (ROOT / "include/core/PeriphExecManager.h").read_text(encoding="utf-8")
        methods = "\n".join([
            definition(header, "enum class ObservationQuality") + ";",
            definition(header, "struct ObservationUpdate") + ";",
            definition(header, "struct ObservationSnapshot") + ";",
            definition(executor, "struct PreparedSensorRead") + ";",
        ])
        display_methods = ""
        if lcd:
            lcd_header = (ROOT / "include/peripherals/LCDManager.h").read_text(encoding="utf-8")
            display = (ROOT / "src/peripherals/LCDManager.cpp").read_text(encoding="utf-8")
            methods += "\n" + definition(lcd_header, "struct SensorDisplayEntry") + ";"
            display_methods = "\n".join([
                definition(executor, "const String* pendingSensorOledTarget("),
                definition(display, "void LCDManager::updateSensorEntry("),
            ])
        functions = "\n".join([
            definition(executor, "size_t sensorReadGroupSize("),
            display_methods,
            definition(executor, "bool PeriphExecExecutor::executeSensorReadGroup("),
            definition(panel, "std::vector<ObservationSnapshot> panelObservationSnapshots("),
        ])
        with tempfile.TemporaryDirectory(prefix="fastbee-sensor-group-") as directory:
            target = Path(directory)
            (target / "sensor_group_types.inc").write_text(methods, encoding="utf-8")
            (target / "sensor_group_methods.inc").write_text(functions, encoding="utf-8")
            executable = target / "group.exe"
            environment = dict(os.environ)
            environment["PATH"] = str(Path(compiler).parent) + os.pathsep + environment.get("PATH", "")
            build = subprocess.run([compiler, "-std=c++17", "-O2", "-fstack-usage", "-Wall", "-Wextra", "-Werror",
                f"-DFASTBEE_ENABLE_LCD={lcd}",
                "-DARDUINOJSON_ENABLE_ARDUINO_STRING=0", "-DARDUINOJSON_ENABLE_STD_STRING=1",
                f"-I{target}", f"-I{json}", f"-I{ROOT / 'include'}",
                str(ROOT / "test/unit/cpp/sensor_group_execution_harness.cpp"), "-o", str(executable)],
                capture_output=True, text=True, timeout=60, env=environment)
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            result = subprocess.run([str(executable)], capture_output=True, text=True, timeout=10, env=environment)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            print(result.stdout.strip())
            for usage in target.glob("*.su"):
                for line in usage.read_text().splitlines():
                    if any(name in line for name in ("executeSensorReadGroup", "sensorReadGroupSize", "pendingSensorOledTarget", "panelObservationSnapshots")):
                        print("host stack (-O2, mocked hardware): " + line)
            broken = functions.replace('initial.targetPeriphId != (parameters["periphId"] | "")',
                '(parameters["periphId"] | "") != initial.targetPeriphId')
            self.assertNotEqual(broken, functions)
            (target / "sensor_group_methods.inc").write_text(broken, encoding="utf-8")
            invalid = subprocess.run([compiler, "-std=c++17", "-fsyntax-only",
                f"-DFASTBEE_ENABLE_LCD={lcd}",
                "-DARDUINOJSON_ENABLE_ARDUINO_STRING=0", "-DARDUINOJSON_ENABLE_STD_STRING=1",
                f"-I{target}", f"-I{json}", f"-I{ROOT / 'include'}", str(ROOT / "test/unit/cpp/sensor_group_execution_harness.cpp")],
                capture_output=True, text=True, timeout=60, env=environment)
            self.assertNotEqual(invalid.returncode, 0)
            self.assertIn("deleted", invalid.stderr)
        snapshot = definition(panel, "bool ScreenPanelManager::getSnapshotImpl(")
        self.assertEqual(snapshot.count("panelObservationSnapshots("), 1)
        self.assertNotIn(".getObservation(", snapshot)
        action = definition(executor, "bool PeriphExecExecutor::executeSensorReadAction(")
        self.assertLess(action.index("if (prepared)"), action.index("updateSensorReadCache("))
        self.assertIn("value.sampleTimestamp = sensorSampleTimestamp", action)
        self.assertIn("value.maxAgeMs = sensorMaxAgeMs", action)


if __name__ == "__main__":
    unittest.main()
