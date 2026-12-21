"""Migration JSON documents must use actual bounded allocations, not raw-file estimates."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class ConfigMigrationJsonAllocatorTests(unittest.TestCase):
    def test_actual_allocation_budget_and_failure_paths(self):
        compiler = shutil.which('g++') or shutil.which('clang++')
        if not compiler:
            self.skipTest('C++ compiler required')
        headers = list((ROOT / '.pio/libdeps').glob('*/ArduinoJson/src/ArduinoJson.h'))
        if not headers:
            self.fail('ArduinoJson headers required')
        with tempfile.TemporaryDirectory(prefix='fastbee-migration-json-') as directory:
            mocks = Path(directory) / 'mocks'
            mocks.mkdir()
            (mocks / 'esp_heap_caps.h').write_text('''#pragma once
#include <cstddef>
#include <cstdint>
constexpr uint32_t MALLOC_CAP_INTERNAL = 1;
constexpr uint32_t MALLOC_CAP_8BIT = 2;
size_t heap_caps_get_free_size(uint32_t);
size_t heap_caps_get_largest_free_block(uint32_t);
void* heap_caps_malloc(size_t, uint32_t);
void* heap_caps_realloc(void*, size_t, uint32_t);
void heap_caps_free(void*);
''', encoding='utf-8')
            binary = Path(directory) / 'migration-json.exe'
            built = subprocess.run([compiler, '-std=c++17', '-Wall', '-Wextra', '-Werror',
                '-DARDUINOJSON_ENABLE_ARDUINO_STRING=0', '-DARDUINOJSON_ENABLE_STD_STRING=1',
                '-DARDUINOJSON_POOL_CAPACITY=64',
                '-I' + str(mocks), '-I' + str(ROOT / 'include'), '-I' + str(headers[0].parent),
                str(ROOT / 'test/unit/cpp/config_migration_json_allocator_harness.cpp'),
                '-o', str(binary)], capture_output=True, text=True, timeout=60)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_successful_parse_does_not_add_a_second_reserve_gate(self):
        allocator = (ROOT / 'include/systems/ConfigMigrationJsonDocument.h').read_text(encoding='utf-8')
        self.assertIn('constexpr size_t reserve = 32768;', allocator)
        validation = (ROOT / 'src/systems/ConfigMigrationValidation.cpp').read_text(encoding='utf-8')
        read_json = validation[validation.index('bool readJson('):validation.index('bool text(')]
        self.assertNotIn('heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)<32768', read_json)
        peripheral = (ROOT / 'src/core/PeripheralManagerPersistence.cpp').read_text(encoding='utf-8')
        prepare = peripheral[peripheral.index('bool PeripheralManager::prepareConfigurationImportFile('):
                               peripheral.index('bool PeripheralManager::commitConfigurationImport(')]
        self.assertNotIn('heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) < 32768', prepare)

    def test_c3_target_uses_the_verified_bounded_json_pool(self):
        configuration = (ROOT / 'platformio.ini').read_text(encoding='utf-8')
        section = configuration.split('[esp32c3_runtime_flags]', 1)[1].split('[esp32c6_runtime_flags]', 1)[0]
        self.assertIn('-DARDUINOJSON_POOL_CAPACITY=64', section)
        self.assertIn('-DFASTBEE_PERIPH_NODE_BLOCK_COUNT=16', section)
        self.assertIn('-DFASTBEE_SMALL_NODE_BLOCK_COUNT=32', section)
        self.assertIn('-DFASTBEE_SENSOR_NODE_BLOCK_COUNT=12', section)


if __name__ == '__main__':
    unittest.main()
