"""Check the online-only release and legacy builds without starting workers or using a network."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

from test_sensor_publication import definition

ROOT = Path(__file__).resolve().parents[2]


class AiCompatibilityTests(unittest.TestCase):
    def test_local_worker_and_job_admission(self):
        manager = (ROOT / "src/core/RuntimeFeatureManager.cpp").read_text(encoding="utf-8")
        framework = (ROOT / "src/core/FastBeeFramework.cpp").read_text(encoding="utf-8")
        route = (ROOT / "src/network/handlers/AiRouteHandler.cpp").read_text(encoding="utf-8")
        config = (ROOT / "src/core/AiConfig.cpp").read_text(encoding="utf-8")
        # Only substitute unrelated registry entries. Revisit this test if local AI is reintroduced.
        self.assertNotIn('"aiAssistant"', definition(manager, "void RuntimeFeatureManager::generateDefaults()"))
        methods = [definition(manager, sig) for sig in (
            "const RuntimeFeatureManager::FeatureState* RuntimeFeatureManager::findFeature(",
            "bool RuntimeFeatureManager::shouldEnable(",
            "const char* RuntimeFeatureManager::admissionState(",
            "bool RuntimeFeatureManager::isUserEnabled(",
            "const char* RuntimeFeatureManager::runtimeDisableReason(",
        )]
        submit = definition(route, "void AiRouteHandler::handleJobSubmit(")
        # After request validation, before any provider submission.
        guard = submit[submit.index("{\n        AiConfigStore configStore;"):submit.index("String jobId;")]
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        with tempfile.TemporaryDirectory(prefix="fastbee-ai-compat-") as directory:
            tmp = Path(directory)
            (tmp / "registry.inc").write_text("\n".join(methods), encoding="utf-8")
            (tmp / "runtime.inc").write_text("\n".join((
                definition(framework, "void syncAiFeature()"),
                definition(framework, "AiConversationManager* FastBeeFramework::getAiConversationManager()"),
                definition(config, "void AiConfigStore::writePublicJson("),
                definition(route, "void AiRouteHandler::handleConfigGet("),
            )), encoding="utf-8")
            (tmp / "guard.inc").write_text(guard, encoding="utf-8")
            exe = tmp / ("compat.exe" if os.name == "nt" else "compat")
            shutil.copyfile(ROOT / "test/mocks/Arduino.h", tmp / "Arduino.h")
            command = [compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                       "-DFASTBEE_ENABLE_MCP_CONFIG=1",
                       "-DARDUINOJSON_ENABLE_ARDUINO_STRING=1", "-DARDUINOJSON_ENABLE_ARDUINO_STREAM=0",
                       "-DARDUINOJSON_ENABLE_ARDUINO_PRINT=0", "-DARDUINOJSON_ENABLE_PROGMEM=0",
                       f"-I{tmp}", f"-I{ROOT / 'include'}", f"-I{ROOT / '.pio/libdeps/native/ArduinoJson/src'}",
                       str(ROOT / "test/unit/cpp/ai_compatibility_harness.cpp"),
                       str(ROOT / "src/core/AiFeatureLifecycle.cpp"), "-o", str(exe)]
            for flag in (0, 1):
                build = [compiler, f"-DFASTBEE_ENABLE_AI={flag}", *command[1:]]
                for args in (build, [str(exe)]):
                    result = subprocess.run(args, capture_output=True, text=True, encoding="utf-8",
                                            errors="replace", timeout=60)
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
