import os
import pathlib
import shutil
import subprocess
import tempfile
import unittest
from test.unit.test_screen_panel_contract import braced_block

ROOT = pathlib.Path(__file__).resolve().parents[2]
SUPPORT = pathlib.Path(os.environ.get('FASTBEE_TEST_SUPPORT_ROOT', ROOT))


class ImportChunkRouteTests(unittest.TestCase):
    def test_rule_list_filters_all_members_before_paging(self):
        route = (ROOT / 'src/network/handlers/PeriphExecRouteHandler.cpp').read_text(encoding='utf-8')
        body = route.split('void PeriphExecRouteHandler::handleGetRules(', 1)[1]
        marker = 'if (!listFilter.isEmpty())'
        self.assertLess(body.index(marker), body.index('total = static_cast<int>(ptrs.size())'))
        program = r"""
#include <Arduino.h>
#include <cassert>
enum class ExecTriggerType : uint8_t { EVENT_TRIGGER = 4 };
struct Trigger { uint8_t triggerType; String eventId; };
struct Action { String targetPeriphId; };
struct PeriphExecRule { std::vector<Trigger> triggers; std::vector<Action> actions; };
struct PeripheralConfig { String name; };
struct {
    std::map<String, PeripheralConfig> targets;
    bool ready = true;
    bool getMutex() { return ready; }
    const PeripheralConfig* getPeripheral(const String& id) {
        auto it = targets.find(id);
        return it == targets.end() ? nullptr : &it->second;
    }
} pm;
struct RecursiveMutexGuard {
    bool locked;
    RecursiveMutexGuard(bool value, unsigned) : locked(value) {}
    bool isLocked() const { return locked; }
};
int pdMS_TO_TICKS(int ms) { return ms; }
int request = 0;
namespace HandlerUtils {
    void sendJsonError(int, int status, const char*, int) { request = status; }
}
std::map<String, PeriphExecRule> ruleMap;
std::vector<const PeriphExecRule*> ptrs;
void filter(const String& listFilter) {
    request = 0;
    ptrs.clear();
    for (const auto& entry : ruleMap) ptrs.push_back(&entry.second);
    if (!listFilter.isEmpty()) {
""" + braced_block(body, marker) + r"""
    }
}
int main() {
    pm.targets["A"].name = pm.targets["B"].name = "lamp";
    pm.targets["C"].name = "other";
    ruleMap["a"] = {{{4, "wifi_connected"}, {1, ""}}, {{"C"}}};
    ruleMap["b"] = {{{0, ""}, {4, "a"}, {4, "a"}}, {{"missing"}, {"A"}, {"B"}}};
    ruleMap["c"] = {{{4, "periph_exec_completed"}}, {{"B"}}};
    ruleMap["d"] = {{{6, ""}, {4, "missing"}}, {}};
    filter(""); assert(ptrs.size() == 4);
    filter("trigger:6"); assert(ptrs.size() == 2 && ptrs[0] == &ruleMap["b"] && ptrs[1] == &ruleMap["c"]);
    filter("trigger:1"); assert(ptrs.size() == 1 && ptrs[0] == &ruleMap["a"]);
    filter("trigger:4"); assert(ptrs.size() == 4);
    filter("trigger:0"); assert(ptrs.size() == 1 && ptrs[0] == &ruleMap["b"]);
    filter("lamp"); assert(ptrs.size() == 2 && ptrs[0] == &ruleMap["b"] && ptrs[1] == &ruleMap["c"]);
    filter("other"); assert(ptrs.size() == 1 && ptrs[0] == &ruleMap["a"]);
    filter("absent"); assert(ptrs.empty());
    pm.ready = false;
    filter("lamp"); assert(request == 503);
    filter("trigger:1"); assert(request == 0 && ptrs.size() == 1);
}
"""
        compiler = shutil.which('g++') or 'D:/msys64/ucrt64/bin/g++.exe'
        with tempfile.TemporaryDirectory(prefix='fastbee-rule-filter-') as directory:
            src = pathlib.Path(directory) / 'filter.cpp'
            src.write_text(program, encoding='utf-8')
            exe = src.with_suffix('.exe')
            env = dict(os.environ)
            env['PATH'] = str(pathlib.Path(compiler).parent) + os.pathsep + env.get('PATH', '')
            compiled = subprocess.run([compiler, '-std=c++17', '-I'+str(SUPPORT / 'test/mocks'),
                                       str(src), '-o', str(exe)], capture_output=True, text=True, timeout=60, env=env)
            self.assertEqual(0, compiled.returncode, compiled.stdout + compiled.stderr)
            result = subprocess.run([str(exe)], capture_output=True, text=True, timeout=10, env=env)
            self.assertEqual(0, result.returncode, result.stdout + result.stderr)

    def test_load_failure_is_not_reported_as_empty_rules_success(self):
        route = (ROOT / 'src/network/handlers/PeriphExecRouteHandler.cpp').read_text(encoding='utf-8')
        body = route.split('void PeriphExecRouteHandler::handleGetRules(', 1)[1].split(
            'void PeriphExecRouteHandler::handleAddRule(', 1)[0]
        guard = 'if (mgr.hasConfigurationLoadError())'
        # Both single-rule and list reads must hit the failure response before
        # accessing or serializing an empty in-memory collection.
        self.assertLess(body.index(guard), body.index('if (request->hasParam("id"))'))
        self.assertLess(body.index(guard), body.index('mgr.getRules()'))
        failure = braced_block(body, guard)
        self.assertRegex(failure, r'ctx->sendError\(request,\s*409,\s*"CONFIG_LOAD_FAILED:')
        self.assertIn('return;', failure)

    def test_production_route_preserves_primary_and_has_idempotent_commit(self):
        route = (ROOT / 'src/network/handlers/PeriphExecRouteHandler.cpp').read_text(encoding='utf-8')
        header = (ROOT / 'include/network/handlers/PeriphExecRouteHandler.h').read_text(encoding='utf-8')
        signature = 'void PeriphExecRouteHandler::handleImportChunk(AsyncWebServerRequest* request)'
        fields = header[header.index('    String importSession;'):header.index('    void handleImportChunk(')]
        compiler = shutil.which('g++') or 'D:/msys64/ucrt64/bin/g++.exe'
        with tempfile.TemporaryDirectory(prefix='fastbee-import-chunk-') as directory:
            temporary = pathlib.Path(directory)
            (temporary / 'production_import_fields.inc').write_text(fields, encoding='utf-8')
            (temporary / 'production_import_chunk.inc').write_text(signature + ' {' + braced_block(route, signature) + '}\n', encoding='utf-8')
            exe = temporary / 'route.exe'
            env = dict(os.environ)
            env['PATH'] = str(pathlib.Path(compiler).parent) + os.pathsep + env.get('PATH', '')
            compiled = subprocess.run([compiler, '-std=c++17', '-Wall', '-Wextra', '-Werror', '-I'+str(temporary),
                                       '-DARDUINOJSON_ENABLE_ARDUINO_STRING=0', '-DARDUINOJSON_ENABLE_STD_STRING=1',
                                       '-I'+str(ROOT / 'include'), '-I'+str(SUPPORT / '.pio/libdeps/native/ArduinoJson/src'),
                                       str(ROOT / 'test/unit/cpp/periph_exec_import_chunk_harness.cpp'),
                                       str(ROOT / 'src/network/FixedJsonField.cpp'), '-o', str(exe)],
                                      capture_output=True, text=True, timeout=60, env=env)
            self.assertEqual(0, compiled.returncode, compiled.stdout + compiled.stderr)
            result = subprocess.run([str(exe)], capture_output=True, text=True, timeout=10, env=env)
            self.assertEqual(0, result.returncode, result.stdout + result.stderr)
            # The old committed branch acknowledged different retry bytes as
            # success. Remove only its validation to prove the test catches it.
            body = braced_block(route, signature)
            committed = braced_block(body, 'if (importCommitted)')
            mutant = body.replace(committed, '', 1)
            self.assertNotEqual(mutant, body)
            (temporary / 'production_import_chunk.inc').write_text(signature + ' {' + mutant + '}\n', encoding='utf-8')
            compiled = subprocess.run([compiler, '-std=c++17', '-Wall', '-Wextra', '-Werror', '-I'+str(temporary),
                                       '-DARDUINOJSON_ENABLE_ARDUINO_STRING=0', '-DARDUINOJSON_ENABLE_STD_STRING=1',
                                       '-I'+str(ROOT / 'include'), '-I'+str(SUPPORT / '.pio/libdeps/native/ArduinoJson/src'),
                                       str(ROOT / 'test/unit/cpp/periph_exec_import_chunk_harness.cpp'),
                                       str(ROOT / 'src/network/FixedJsonField.cpp'), '-o', str(exe)],
                                      capture_output=True, text=True, timeout=60, env=env)
            self.assertEqual(0, compiled.returncode, compiled.stdout + compiled.stderr)
            result = subprocess.run([str(exe)], capture_output=True, text=True, timeout=10, env=env)
            self.assertEqual(86, result.returncode, result.stdout + result.stderr)
