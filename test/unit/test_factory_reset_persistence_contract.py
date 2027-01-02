"""Contracts for durable and fail-safe factory reset behavior."""

import json
import pathlib
import re
import unittest

from test_periph_exec_config_persistence import cpp_function


ROOT = pathlib.Path(__file__).resolve().parents[2]
STORAGE = (ROOT / "src/systems/ConfigStorage.cpp").read_text(encoding="utf-8")
SYSTEM_ROUTE = (ROOT / "src/network/handlers/SystemRouteHandler.cpp").read_text(
    encoding="utf-8"
)
EXECUTOR = (ROOT / "src/core/PeriphExecExecutor.cpp").read_text(encoding="utf-8")


def function_body(source, signature, next_signature):
    start = source.index(signature)
    end = source.index(next_signature, start + len(signature))
    return source[start:end]


def braced_block(source, marker):
    marker_at = source.index(marker)
    block_start = source.index("{", marker_at + len(marker))
    depth = 0
    for index in range(block_start, len(source)):
        char = source[index]
        if char == "{":
            depth += 1
        elif char == "}":
            depth -= 1
            if depth == 0:
                return source[block_start + 1 : index]
    raise AssertionError(f"unterminated block after {marker!r}")


class FactoryResetPersistenceContractTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.save_factory = function_body(
            STORAGE,
            "bool ConfigStorage::saveFactoryJSONConfig(",
            "bool ConfigStorage::deleteJSONConfigGenerations(",
        )
        cls.delete_generations = function_body(
            STORAGE,
            "bool ConfigStorage::deleteJSONConfigGenerations(",
            "bool ConfigStorage::loadJSONConfig(",
        )
        # HTTP 包装与恢复出厂业务分离后，直接检查实际执行函数。
        cls.web_reset = cpp_function(
            SYSTEM_ROUTE,
            "SystemRouteHandler::FactoryResetResult SystemRouteHandler::executeFactoryResetForMcp(",
        )
        cls.exec_reset = braced_block(
            EXECUTOR, "case ExecActionType::ACTION_SYS_FACTORY_RESET:"
        )

    def test_factory_description_matches_project_and_preserves_device_name(self):
        config = json.loads((ROOT / "data/config/device.json").read_text(encoding="utf-8"))
        declaration = function_body(
            self.web_reset, "static const char DEFAULT_DEVICE[] PROGMEM =", "writeDefault("
        )
        literals = re.findall(r'"(?:\\.|[^"\\])*"', declaration)
        reset = json.loads("".join(json.loads(part) for part in literals))
        for source in (config, reset):
            self.assertEqual(source["description"], "FastBee-ESP32")
        self.assertEqual(config["deviceName"], "fastbee")
        self.assertEqual(reset["deviceName"], "FastBee")
        for name in ("package.json", "package-lock.json"):
            package = json.loads((ROOT / name).read_text(encoding="utf-8"))
            self.assertEqual(package["name"], "fastbee-esp32")
        self.assertEqual(package["packages"][""]["name"], "fastbee-esp32")
        self.assertIn("project(FastBee-ESP32)", (ROOT / "CMakeLists.txt").read_text(encoding="utf-8"))

    def test_factory_write_validates_and_removes_older_generations(self):
        body = self.save_factory
        self.assertIn("deserializeJson(parsed, jsonContent)", body)
        self.assertIn("findInCache(filename)", body)
        self.assertIn('filename + ".factory.tmp"', body)
        self.assertIn("verifyJsonFile(stagedPath)", body)
        self.assertIn("atomicReplaceFromTmp(stagedPath, filename)", body)
        self.assertIn('filename + ".bak"', body)
        self.assertIn('filename + ".tmp"', body)
        self.assertIn("verifyJsonFile(filename)", body)

    def test_factory_protocol_candidate_uses_shared_validation_before_write(self):
        body = self.save_factory
        self.assertIn("validateProtocolConfigDocument(parsed", body)
        self.assertLess(
            body.index("validateProtocolConfigDocument(parsed"),
            body.index('filename + ".factory.tmp"'),
        )

    def test_generation_delete_covers_main_backup_and_both_temp_files(self):
        body = self.delete_generations
        self.assertIn("findInCache(filename)", body)
        self.assertIn("filename,", body)
        self.assertIn('filename + ".bak"', body)
        self.assertIn('filename + ".tmp"', body)
        self.assertIn('filename + ".factory.tmp"', body)
        self.assertIn("LittleFS.exists(path) && !LittleFS.remove(path)", body)

    def test_web_reset_covers_every_known_json_config(self):
        source_files = list((ROOT / "src").rglob("*.cpp"))
        source_files += list((ROOT / "include").rglob("*.h"))
        all_source = "\n".join(path.read_text(encoding="utf-8") for path in source_files)
        known = set(
            re.findall(r'"(/config/[A-Za-z0-9_.-]+\.json)"', all_source)
        )
        covered = set(
            re.findall(r'"(/config/[A-Za-z0-9_.-]+\.json)"', self.web_reset)
        )
        self.assertEqual(known, covered)
        self.assertIn("RuntimeFeatureManager::instance().resetToDefaults()", self.web_reset)
        self.assertIn("networkManager->clearPersistentFallback()", self.web_reset)
        self.assertIn('"/config/screen_panel.json.touch-v1.bak"', self.web_reset)

    def test_robot_reset_requires_shutdown_and_clears_all_generations_even_when_trimmed(self):
        reset = self.web_reset
        gate = reset.index("ConfigTransaction::mutex()")
        self.assertIn("|| FASTBEE_ENABLE_ROBOT_CONSOLE", reset[:gate])
        self.assertLess(reset.index("verifyCurrentUserPassword"), gate)
        stop = reset.index("if (!FastBee::Robot::shutdownRobotServices())")
        self.assertLess(gate, stop)
        self.assertLess(stop, reset.index("pauseWrites("))
        self.assertLess(stop, reset.index("saveFactoryJSONConfig("))
        busy = braced_block(reset, "if (!FastBee::Robot::shutdownRobotServices())")
        self.assertIn("result.status = 409", busy)
        self.assertIn("return result", busy)
        files = braced_block(reset, "const char* optionalFiles[]")
        self.assertNotIn("#if", files)
        for name in ("robot", "robot-axes", "robot-sensors"):
            self.assertIn(f'"/config/{name}.json"', files)
        loop = braced_block(reset, "for (const char* optFile : optionalFiles)")
        self.assertIn("!configStorage.deleteJSONConfigGenerations(optFile)", loop)
        self.assertIn("recordFailure(optFile)", loop)

    def test_camera_credentials_removed_on_authorized_factory_reset(self):
        reset = self.web_reset
        gate = reset.index("ConfigTransaction::mutex()")
        retire = reset.index("slot->owner->shutdown()")
        erase = reset.index("eraseChannelForFactoryReset()")
        self.assertLess(reset.index("verifyCurrentUserPassword"), gate)
        self.assertLess(gate, retire)
        self.assertLess(retire, erase)
        self.assertIn('#if FASTBEE_ENABLE_CAMERA || CHIP_IS_ESP32P4', reset[:gate])
        self.assertIn('recordFailure("NVS:fb_camera")', reset[erase:])

    def test_web_reset_reports_partial_failure_without_scheduling_reboot(self):
        self.assertIn("result.success = resetFailureCount == 0", self.web_reset)
        self.assertIn("Factory reset incomplete; retry before rebooting", self.web_reset)
        self.assertNotIn("SystemRebooter::scheduleReboot", self.web_reset)
        route = braced_block(
            SYSTEM_ROUTE,
            "void SystemRouteHandler::handleFactoryReset(AsyncWebServerRequest* request)",
        )
        self.assertIn("result.success ? 200 : result.status", route)
        self.assertLess(route.index("if (result.success)"), route.index("SystemRebooter::scheduleReboot"))

    def test_mcp_reset_uses_structured_partial_failure_outcome(self):
        self.assertIn("result.partial = true", self.web_reset)
        mcp_route = (ROOT / "src/network/handlers/McpConfigRouteHandler.cpp").read_text(encoding="utf-8")
        self.assertIn("result.partial", mcp_route)
        self.assertIn("OUTCOME_UNKNOWN", mcp_route)

    def test_rule_triggered_reset_aborts_reboot_on_any_cleanup_failure(self):
        body = self.exec_reset
        self.assertIn("Factory reset rejected: use authenticated reset endpoint", body)
        self.assertIn("return false;", body)
        self.assertNotIn("deleteJSONConfigGenerations", body)
        self.assertNotIn("SystemRebooter::scheduleReboot", body)


if __name__ == "__main__":
    unittest.main()
