"""Exercise the motion service with actual R2/R35 logic and host-only hardware boundaries."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(os.environ.get("FASTBEE_TEST_ROOT", Path(__file__).resolve().parents[2]))
SUPPORT = Path(os.environ.get("FASTBEE_TEST_SUPPORT_ROOT", ROOT))
CPP = ROOT / "test/unit/cpp"


class RobotMotionServiceTests(unittest.TestCase):
    def profile(self, feedback, screen=True, telemetry=False, startup=False, ros=False):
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
        features = ["DC_MOTOR", "CHASSIS", "ROBOT_PREVIEW", "ROBOT_CONSOLE"]
        sources = ["robot/RobotMotion", "robot/RobotMotionHardware"]
        cases = ["unavailable"]
        if feedback:
            features += ["PCNT", "PID_CONTROL", "MOTOR_CLOSED_LOOP", "ODOMETRY"]
            sources += ["robot/DriveMotor", "robot/DrivePcnt", "robot/DriveResources",
                        "robot/MotionControl", "robot/MotionChassis", "robot/MotionPid",
                        "core/BoardProfile", "core/PeripheralResourcePlanner", "core/PeripheralNetworkResources"]
            cases += ["admission", "lifecycle", "emergency", "session", "rollback", "quarantine",
                      "feedback", "contention", "revision", "deadline", "four", "approval", "stopping",
                      "distance", "signals", "calibration", "rule", "rule-epoch", "rule-expired", "rule-lost"]
            if screen:
                cases += ["touch", "touch-layout", "touch-lost"]
            if telemetry:
                features += ["MICRO_ROS", "MICRO_ROS_UDP", "MICRO_ROS_ODOMETRY"]
                cases = ["signals", "calibration"]
            if ros:
                features += ["MICRO_ROS_MOTION", "ROBOT_BATTERY"]
                cases = ["ros-lost", "ros-release", "ros-zero"]
            if startup:
                sources.append("robot/MotionStartup")
                cases = ["boot-direct", "boot-forged", "boot-pending", "boot-shutdown",
                         "boot", "boot-four", "boot-stop", "boot-stop-missing", "boot-wheel", "boot-diameter",
                         "boot-turn", "boot-wheel-source", "boot-geometry-source", "boot-distance", "boot-revision",
                         "boot-expired", "boot-session", "boot-wrong-grant", "boot-cutoff", "boot-duplicate",
                         "boot-unprovisioned"]
        scratch = ROOT / "tmp"
        scratch.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=scratch, prefix="fastbee-robot-motion-service-") as tmp:
            exe = Path(tmp) / ("motion.exe" if os.name == "nt" else "motion")
            command = [
                compiler, "-std=c++17", "-pthread", "-DUNIT_TEST", "-DNOMINMAX",
                "-DCONFIG_IDF_TARGET_ESP32S3=1", "-DFASTBEE_CUSTOM_FEATURES=1",
                f"-DFASTBEE_TEST_MOTION_STARTUP={int(startup)}", f"-I{ROOT / 'src/robot'}",
                f"-DFASTBEE_ROBOT_PROFILE={4 if telemetry else 2}", "-DFASTBEE_USE_PSRAM=1",
                f"-DFASTBEE_ROBOT_DEVELOPMENT={int(telemetry)}",
                f"-DFASTBEE_ENABLE_SCREEN_UI={int(screen)}", f"-DFASTBEE_ENABLE_SCREEN_PANEL={int(screen)}",
                "-DARDUINOJSON_ENABLE_STD_STRING=1", "-DARDUINOJSON_ENABLE_ARDUINO_STRING=0",
                *[f"-DFASTBEE_ENABLE_{name}=1" for name in features],
                f"-I{headers}", f"-I{CPP / 'robot_motion_startup_mock'}", f"-I{CPP / 'robot_motion_service_mocks'}",
                f"-I{CPP / 'robot_drive_mocks'}", f"-I{ROOT / 'test/mocks'}", f"-I{ROOT / 'include'}",
                str(CPP / "robot_motion_service.cpp"),
                *[str(ROOT / "src" / f"{name}.cpp") for name in sources], "-o", str(exe),
            ]
            result = subprocess.run(command, cwd=ROOT, capture_output=True, timeout=180,
                                    text=True, encoding="utf-8", errors="replace")
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            for case in cases:
                with self.subTest(case=case):
                    run = subprocess.run([str(exe), case], cwd=ROOT, capture_output=True, timeout=10,
                                         text=True, encoding="utf-8", errors="replace")
                    self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def test_chassis_no_signed_feedback(self):
        self.profile(False)

    def test_chassis_with_feedback(self):
        self.profile(True)

    def test_boot_admission_and_cutoff(self):
        self.profile(True, startup=True)
        self.profile(True, screen=False, telemetry=True, startup=True)

    def test_local_rule_without_screen(self):
        self.profile(True, screen=False)

    def test_export_uses_the_live_motion_group(self):
        self.profile(True, screen=False, telemetry=True)

    def test_ros_automatic_driver_battery_actor_identity_and_release(self):
        self.profile(True, screen=False, telemetry=True, ros=True)

    def test_motion_startup_has_no_linker_or_fixture_fallback(self):
        startup = (ROOT / "src/robot/MotionStartup.cpp").read_text(encoding="utf-8")
        header = (ROOT / "include/robot/MotionHardware.h").read_text(encoding="utf-8")
        self.assertIn("getCompiledBoardProfile()", startup)
        self.assertIn("MOTION_BOARD_REQUIRED", startup)
        for source in (startup, header):
            self.assertNotRegex(source, r"\bweak\b|\bweakref\b|\bTestGate\b|\bPowerFixture\b")
        for source in (startup, header, (CPP / "robot_motion_startup_pid.h").read_text(encoding="utf-8"),
                       (CPP / "robot_motion_startup_chassis.h").read_text(encoding="utf-8")):
            self.assertNotIn("compiledMotionInstallation", source)

    def test_hold_label_is_scoped_to_the_physical_drive_button(self):
        renderer = (ROOT / "src/screen/StripeRenderer.h").read_text(encoding="utf-8")
        action = renderer.split("void drawAction(", 1)[1].split("void drawNumberControl(", 1)[0]
        label = action.split("const char* label =", 1)[1].split(";", 1)[0]
        self.assertIn('unconfigured ? "待配置" : card.pending ? "执行中"', label)
        guard = ("#if FASTBEE_ENABLE_CHASSIS && FASTBEE_ENABLE_PCNT && "
                 "(FASTBEE_ENABLE_MOTOR_CLOSED_LOOP || FASTBEE_ENABLE_ODOMETRY)")
        gated = label.split(guard, 1)[1].split("#endif", 1)[0]
        self.assertIn('card.kind == ScreenCardKind::CONTROL && !strcmp(card.controlRef, "robot.hold") '
                      '? "松开即停"', gated)
        self.assertLess(label.index("执行中"), label.index("松开即停"))
        self.assertLess(label.index("松开即停"), label.index("执行一次"))

    def test_only_physical_input_paths_can_feed_local_ports(self):
        manager = (ROOT / "src/core/PeriphExecManager.cpp").read_text(encoding="utf-8")
        inputs = manager.split("void PeriphExecManager::checkButtonEvents() {", 1)[1].split("\n}", 1)[0]
        self.assertIn("motion.poll(this", inputs)
        self.assertIn("rule.outputActor == sample.actor", inputs)
        self.assertIn("rule.enabled && rule.runtimeRevision == sample.revision", inputs)
        self.assertEqual(manager.count("motion.poll("), 1)
        panel = (ROOT / "src/core/ScreenPanelManager.cpp").read_text(encoding="utf-8")
        self.assertIn('if (controlRef == "robot.hold")', panel)
        self.assertIn('card["requireConfirmation"] != true', panel)
        dispatch = panel.split("bool ScreenPanelManager::dispatchAction(", 1)[1]
        self.assertNotIn("robot.hold", dispatch)
        self.assertIn('!controlRef.startsWith("rule.")', dispatch)
        runtime = (ROOT / "src/screen/ScreenRuntime.cpp").read_text(encoding="utf-8")
        self.assertEqual(runtime.count("robotTouch.pressed("), 1)
        touch = runtime.split("const bool canHold =", 1)[1].split("robotTouch.pressed(", 1)[0]
        for guard in ("!sleeping", "shownRevision == snapshot->revision", "touch->poll(point)",
                      "point.pressed && !point.cancelled", "renderer.hitTest(", "holdCard->interactive",
                      'holdCard->controlRef, "robot.hold"', "holdCard->requiresConfirmation"):
            self.assertIn(guard, touch)


if __name__ == "__main__":
    unittest.main()
