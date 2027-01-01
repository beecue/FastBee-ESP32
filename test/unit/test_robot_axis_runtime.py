"""Offline single-axis runtime with production config, PID, counter and drive code."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(os.environ.get("FASTBEE_TEST_ROOT", Path(__file__).resolve().parents[2]))
SUPPORT = Path(os.environ.get("FASTBEE_TEST_SUPPORT_ROOT", ROOT))
CPP = ROOT / "test/unit/cpp"


class RobotAxisRuntimeTests(unittest.TestCase):
    def write_pwm_guards(self, directory):
        # Compile both actual PM gates for ADC startup. Keep the SDK and PM
        # containers isolated, but never recreate the PID exception in mocks.
        pm = (ROOT / "src/core/PeripheralManager.cpp").read_text(encoding="utf-8")
        arb = (ROOT / "src/core/PeripheralControlArbitration.cpp").read_text(encoding="utf-8")
        def fragment(source, function, start, end):
            body = source.split("bool PeripheralManager::" + function + "(", 1)[1].split("\n}", 1)[0]
            pos = body.index(start)
            return body[pos:body.index(end, pos)]

        protected = fragment(arb, "ordinaryDigitalClaimedLocked", "#if FASTBEE_ENABLE_PID_CONTROL",
                             "    const auto runtime")
        init = fragment(pm, "initHardware", "    if (controlOutputIsClaimed(id))",
                        "    if (!_memoryRestoringDisplayId")
        pin = fragment(pm, "initHardware", "        if (FastBee::Robot::MotionPwm::protectedPin(", "#endif")
        setup = fragment(pm, "setupHardware", "    if (controlOutputIsClaimed(config.id))",
                         "    if (config.type == PeripheralType::PCA9685_PWM)")
        gpio = (ROOT / "src/core/PeripheralManagerGpio.cpp").read_text(encoding="utf-8")
        signal = fragment(gpio, "setupPWMPin", "#if FASTBEE_ENABLE_PID_CONTROL", "    auto state = runtimeStates.find")
        deinit = fragment(pm, "deinitHardware", "#if FASTBEE_ENABLE_PID_CONTROL", "    bool success = teardownHardware")
        teardown = fragment(pm, "teardownHardware", "#if FASTBEE_ENABLE_PID_CONTROL", "#if FASTBEE_ENABLE_CAMERA")
        Path(directory, "robot_pid_pm.inc").write_text(
            "bool ordinaryDigitalClaimedLocked(const String& id) const {\n" + protected + "    return false;\n}\n"
            "bool admitInit(const String& id) const {\n" + init + "    return true;\n}\n"
            "bool admitPin(const String& id, uint8_t configuredPin) const {\n" + pin + "    return true;\n}\n"
            "bool admitSetup(const PeripheralConfig& config) const {\n" + setup + "    return true;\n}\n"
            "bool setupSignal(const PeripheralConfig& config) {\n"
            "    const auto pin = config.pins[0], channel = config.params.gpio.pwmChannel;\n"
            + signal + "    return true;\n}\n"
            "bool admitDeinit(const String& id) const {\n" + deinit + "    return true;\n}\n"
            "bool teardownSignal(const PeripheralConfig& config) {\n" + teardown + "    return true;\n}\n",
            encoding="utf-8")

    def run_profile(self, *features, startup=False, real_jog=False):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertTrue(compiler, "C++17 host compiler required")
        paths = sorted((SUPPORT / ".pio/libdeps").glob("*/ArduinoJson/src"))
        if os.environ.get("FASTBEE_TEST_ARDUINOJSON_INCLUDE"):
            paths.insert(0, Path(os.environ["FASTBEE_TEST_ARDUINOJSON_INCLUDE"]))
        headers = next((path for path in paths if (path / "ArduinoJson.h").is_file()), None)
        self.assertIsNotNone(headers, "Install the project's ArduinoJson dependency")
        flags = ["-DCONFIG_IDF_TARGET_ESP32C3=1"]
        cases = ["ordinary"]
        if features:
            flags = ["-DCONFIG_IDF_TARGET_ESP32S3=1", "-DFASTBEE_ENABLE_ROBOT_PREVIEW=1",
                     "-DFASTBEE_CUSTOM_FEATURES=1", "-DFASTBEE_ENABLE_ROBOT_CONSOLE=1",
                     "-DFASTBEE_ROBOT_PROFILE=2", "-DFASTBEE_USE_PSRAM=1"]
            flags.extend(f"-DFASTBEE_ENABLE_{name}=1" for name in features)
            cases = ["admission", "lifecycle", "emergency", "version", "timeout", "quarantine"]
            if "CHASSIS" in features and "MOTOR_CLOSED_LOOP" in features:
                cases.extend(["jog", "jog-replaced", "jog-revoked", "jog-chassis", "rule-jog"])
            if "PID_CONTROL" in features:
                cases.extend(["rule", "rule-unit", "rule-owner", "rule-version", "rule-approval", "rule-stale",
                              "rule-engine", "rule-engine-stale"])
                if "MOTOR_CLOSED_LOOP" not in features:
                    cases.extend(["rule-replay", "rule-context", "rule-expiry"])
            if "DC_MOTOR" in features:
                cases.extend(["rollback", "task", "idle"])
            elif "PCNT" in features:
                cases.append("feedback")
            else:
                cases.extend(["feedback", "stale", "repeat", "actor", "write"])
            if "CHASSIS" in features and "PID_CONTROL" not in features:
                cases = ["chassis-duty-denied"]
        includes = [headers, CPP / "robot_axis_runtime_mock", CPP / "robot_motion_service_mocks",
                    CPP / "robot_axes_mock", CPP / "robot_config_mock", CPP / "robot_drive_mocks",
                    ROOT / "test/mocks", ROOT / "include"]
        units = ["RobotAxes", "RobotAxisRuntime"]
        extras = []
        if startup:
            flags.append("-DFASTBEE_TEST_MOTION_STARTUP=1")
            units.append("MotionStartup")
            extras.append(str(ROOT / "src/core/BoardProfile.cpp"))
            includes.insert(1, CPP / "robot_motion_startup_mock")
            cases = ["boot-direct", "boot-forged", "boot-pending", "boot-shutdown"]
            cases.extend(["boot", "boot-unprovisioned", "boot-no-board", "boot-disabled", "boot-stopped", "boot-rule",
                          "boot-button", "boot-action", "boot-revision", "boot-response", "boot-time",
                          "boot-inhibit", "boot-stale", "boot-actor", "boot-deadline", "boot-epoch",
                          "boot-busy", "boot-retained", "boot-id", "boot-identity-error", "boot-unknown-revision",
                          "boot-missing-record", "boot-record-source", "boot-interlock-swap",
                          "boot-record-expiry", "boot-record-replay", "boot-record-recovery",
                          "boot-record-scope", "boot-record-repeat", "boot-record-estop",
                          "boot-record-calibration", "boot-record-mixed", "boot-record-reused",
                          "boot-late", "boot-not-physical", "boot-record-order", "boot-contact-loss",
                          "boot-contact-output", "boot-contact-aliased", "boot-contact-unknown", "boot-contact-high"])
            if "MOTOR_CLOSED_LOOP" not in features:
                cases.extend(["boot-expiry", "boot-cutoff", "boot-occupied", "boot-adc-resolution", "boot-output-changed",
                              "boot-adc-pin", "boot-pwm-pin", "boot-pwm-unknown", "boot-pwm-level", "boot-pwm-early",
                              "boot-pwm-high", "boot-pwm-failed", "boot-pwm-race", "boot-pwm-claimed",
                              "boot-pwm-cut", "boot-pwm-passive", "boot-pwm-revoked", "boot-pwm-safety",
                              "boot-pwm-epoch", "boot-pwm-idle", "boot-pwm-ticker", "boot-pwm-remap", "boot-pwm-conflict",
                              "boot-pwm-switched", "boot-pwm-retained", "boot-pwm-attach-failed",
                              "boot-pwm-attached-estop", "boot-pwm-rollback-failed", "boot-pwm-estop",
                              "boot-pwm-detach-failed", "boot-pwm-foreign", "boot-pwm-detach-busy",
                              "boot-pwm-drift", "boot-pwm-lost", "boot-adc-failed", "boot-adc-suspended",
                              "boot-pwm-commit-estop", "boot-pwm-commit-revoke", "boot-pwm-commit-age",
                              "boot-pwm-write-denied", "boot-pwm-attach-unknown", "boot-pwm-attach-shared",
                              "boot-pwm-check-revoke", "boot-pwm-check-estop", "boot-pwm-check-rule",
                              "boot-pwm-no-idle", "boot-pwm-stop-stale", "boot-pwm-replaced"])
            if "CHASSIS" in features:
                cases = ["boot-jog-denied", "boot-direct", "boot-forged"]
            if real_jog:
                flags.append("-DFASTBEE_TEST_REAL_JOG=1")
                includes.insert(-2, CPP / "robot_aux_mock")
                units.extend(["RobotService", "RobotAux", "RobotAuxHardware"])
                cases = ["left", "right", "renew", "expire", "withdraw", "session", "physical", "wrong-operation",
                         "late", "stale", "stopped", "wrong-aux", "missing-aux", "missing-record", "pid",
                         "swapped", "shared", "wrong-gate", "direct", "invalidated", "stop", "emergency",
                         "gate-output", "wrong-revision", "pin-busy", "adc-busy", "replaced", "acceleration",
                         "physical-reset", "reset-race", "reset-stale", "reset-moving", "reset-rejected",
                         "reordered", "aux-feedback", "aux-expired", "low-memory", "controller", "lease",
                         "unapproved", "wrong-use", "early-pulse", "lost-consent",
                         "stop-feedback", "emergency-feedback"]
        for key, source in (("DC_MOTOR", "DriveMotor"), ("PCNT", "DrivePcnt"),
                            ("PID_CONTROL", "MotionPid"), ("MOTOR_CLOSED_LOOP", "MotionControl"),
                            ("CHASSIS", "RobotConfig"), ("CHASSIS", "MotionChassis")):
            if key in features:
                units.append(source)
        scratch = ROOT / "tmp"
        scratch.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="fastbee-axis-runtime-", dir=scratch) as directory:
            if startup and "MOTOR_CLOSED_LOOP" not in features:
                self.write_pwm_guards(directory)
                includes.insert(0, Path(directory))
            exe = Path(directory) / ("runtime.exe" if os.name == "nt" else "runtime")
            command = [compiler, "-std=c++17", "-pthread", "-DUNIT_TEST=1", "-DNOMINMAX",
                       "-DMALLOC_CAP_SPIRAM=4", *flags, "-DARDUINOJSON_ENABLE_ARDUINO_STRING=0",
                       "-DARDUINOJSON_ENABLE_STD_STRING=1", *(f"-I{path}" for path in includes),
                       str(CPP / "robot_axis_runtime_harness.cpp"), *extras,
                       *(str(ROOT / f"src/robot/{unit}.cpp") for unit in units), "-o", str(exe)]
            result = subprocess.run(command, cwd=ROOT, capture_output=True, timeout=180,
                                    text=True, encoding="utf-8", errors="replace")
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            for case in cases:
                with self.subTest(case=case):
                    result = subprocess.run([str(exe), case], cwd=ROOT, capture_output=True, timeout=12,
                                            text=True, encoding="utf-8", errors="replace")
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_ordinary(self):
        self.run_profile()

    def test_counter(self):
        self.run_profile("PCNT")

    def test_low_frequency_pid(self):
        self.run_profile("PID_CONTROL")

    def test_pid_boot_admission(self):
        self.run_profile("PID_CONTROL", startup=True)

    def test_speed_boot_admission(self):
        self.run_profile("DC_MOTOR", "PCNT", "PID_CONTROL", "MOTOR_CLOSED_LOOP", startup=True)

    def test_auxiliary_jog_cannot_substitute_for_startup(self):
        self.run_profile("DC_MOTOR", "PCNT", "PID_CONTROL", "MOTOR_CLOSED_LOOP", "CHASSIS", startup=True)

    def test_commissioning_boot_through_managed_auxiliary_and_speed_worker(self):
        self.run_profile("DC_MOTOR", "PCNT", "PID_CONTROL", "MOTOR_CLOSED_LOOP", "CHASSIS",
                         startup=True, real_jog=True)

    def test_engine_targets_only_from_admitted_local_triggers(self):
        manager = (ROOT / "src/core/PeriphExecManager.cpp").read_text(encoding="utf-8")
        self.assertEqual(manager.count("submitAdmittedPidRule("), 2)
        timer = manager.split("void PeriphExecManager::checkTimerTriggers(", 1)[1].split("\n}", 1)[0]
        button = manager.split("void PeriphExecManager::dispatchButtonEventRules(", 1)[1].split("\n}", 1)[0]
        self.assertLess(timer.index("dispatchByRuleId(c.id"), timer.index("submitAdmittedPidRule("))
        self.assertIn("it->second.enabled && !c.calendarDay", timer)
        self.assertIn("trigger.triggerType == static_cast<uint8_t>(ExecTriggerType::TIMER_TRIGGER)", timer)
        self.assertIn("!trigger.triggerPeriphId.isEmpty()", button)
        self.assertLess(button.index("if (!dispatchAndCommitTrigger("), button.index("submitAdmittedPidRule("))
        self.assertIn("MotionRuleSource::Button", button)

    def test_pid_reservation_is_checked_before_scalar_dispatch_and_reconfiguration(self):
        code = (ROOT / "src/core/PeripheralControlArbitration.cpp").read_text(encoding="utf-8")
        submit = code.split("bool PeripheralManager::submitOrdinaryScalar(", 1)[1].split("\n}", 1)[0]
        claimed = code.split("bool PeripheralManager::ordinaryDigitalClaimedLocked(", 1)[1].split("\n}", 1)[0]
        self.assertLess(submit.index("RecursiveMutexGuard lock"), submit.index("MotionPwm::allows"))
        self.assertLess(submit.index("MotionPwm::allows"), submit.index("commitOrdinaryControlLocked("))
        self.assertIn("MotionPwm::claimed(id.c_str())", claimed)
        self.assertIn("MotionPwm::protectedOutput(id.c_str())", claimed)
        self.assertNotIn("MotionPwm::initializing", claimed)
        pm = (ROOT / "src/core/PeripheralManager.cpp").read_text(encoding="utf-8")
        init = pm.split("bool PeripheralManager::initHardware(", 1)[1].split("\n}", 1)[0]
        setup = pm.split("bool PeripheralManager::setupHardware(", 1)[1].split("\n}", 1)[0]
        self.assertLess(init.index("ordinaryDigitalClaimedLocked(id)"), init.index("setupHardware(*config)"))
        self.assertLess(setup.index("ordinaryDigitalClaimedLocked(config.id)"), setup.index("setupGPIOPin(config)"))
        self.assertIn("actionTickers.count(id) || !FastBee::Robot::MotionPwm::initializing(id.c_str())", init)
        self.assertIn("actionTickers.count(config.id) || !FastBee::Robot::MotionPwm::initializing(config.id.c_str())", setup)
        self.assertLess(init.index("MotionPwm::protectedPin(configuredPin)"), init.index("setupHardware(*config)"))
        self.assertIn("checkPinConflict(configuredPin, id)", init)
        write = code.split("bool PeripheralManager::writeOrdinaryScalarLocked(", 1)[1].split("\n}", 1)[0]
        self.assertLess(write.index("MotionPwm::allowsCommit"), write.index("ledcWrite("))

    def test_single_motor(self):
        self.run_profile("DC_MOTOR")

    def test_chassis_without_speed_loop_cannot_borrow_jog(self):
        self.run_profile("DC_MOTOR", "CHASSIS")

    def test_single_speed_loop(self):
        self.run_profile("DC_MOTOR", "PCNT", "PID_CONTROL", "MOTOR_CLOSED_LOOP")

    def test_mutual_exclusion_with_chassis_and_jog(self):
        self.run_profile("DC_MOTOR", "PCNT", "PID_CONTROL", "MOTOR_CLOSED_LOOP", "CHASSIS")


if __name__ == "__main__":
    unittest.main()
