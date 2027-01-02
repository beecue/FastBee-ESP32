"""Exercise production section reads and atomic protocol recovery on the host."""

import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from test_config_storage_failed_commit import method

ROOT = Path(__file__).resolve().parents[2]


class ConfigStorageSectionTests(unittest.TestCase):
    def test_filtered_read_and_guarded_recovery(self):
        compiler = shutil.which('g++')
        headers = ROOT / '.pio/libdeps/esp32-F4R0/ArduinoJson/src'
        self.assertTrue(compiler and (headers / 'ArduinoJson.h').is_file())
        source = ROOT / 'src/systems/ConfigStorage.cpp'
        original = source.read_bytes()
        production = '\n'.join(method(original.decode('utf-8'), signature) for signature in (
            'bool ConfigStorage::loadProtocolSection(', 'bool ConfigStorage::loadConfigSection('))
        fixtures = ROOT / 'test/unit/cpp'
        shared = (fixtures / 'config_storage_load_ownership_harness.cpp.in').read_text(encoding='utf-8')
        prefix, marker, _ = shared.partition('@ORACLE@')
        self.assertTrue(marker)
        self.assertEqual(prefix.count('} LittleFS;'), 1)
        self.assertEqual(prefix.count('struct ConfigStorage {'), 1)
        size_method = 'size_t size() const { return text->size(); }'
        self.assertEqual(prefix.count(size_method), 1)
        # Reuse the ownership harness's allocator, File, Filesystem and cache stubs.
        # The section test also models bad size metadata and atomic replacement.
        prefix = prefix.replace(size_method, '''size_t reportedSize = SIZE_MAX;
    size_t size() const { return reportedSize == SIZE_MAX ? text->size() : reportedSize; }''')
        prefix = prefix.replace('} LittleFS;', '};').replace('struct ConfigStorage {', '''
struct ConfigStorage {
    bool loadConfigSection(const char*, const String&, JsonDocument&);
    bool loadProtocolSection(const String&, JsonDocument&);''')
        harness = (fixtures / 'config_storage_section_harness.cpp.in').read_text(encoding='utf-8')
        self.assertEqual(harness.count('@PRODUCTION@'), 1)
        root_tmp = ROOT / 'tmp'
        root_tmp.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='fastbee-section-', dir=root_tmp) as temporary:
            folder = Path(temporary)
            cpp = folder / 'section.cpp'
            cpp.write_text(prefix + harness.replace('@PRODUCTION@', production), encoding='utf-8')
            environment = dict(os.environ)
            environment['PATH'] = str(Path(compiler).parent) + os.pathsep + environment.get('PATH', '')
            for cache in (0, 1):
                with self.subTest(storage_cache=cache):
                    binary = folder / (f'section{cache}.exe' if os.name == 'nt' else f'section{cache}')
                    build = subprocess.run([compiler, '-std=c++17', '-Wall', '-Wextra', '-Werror',
                        f'-DFASTBEE_ENABLE_STORAGE_CACHE={cache}',
                        '-DARDUINOJSON_ENABLE_ARDUINO_STRING=0', '-DARDUINOJSON_ENABLE_STD_STRING=1',
                        '-I' + str(headers), str(cpp), '-Wl,--wrap=malloc,--wrap=realloc,--wrap=free',
                        '-o', str(binary)], capture_output=True, text=True, env=environment, timeout=60)
                    self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
                    run = subprocess.run([str(binary)], capture_output=True, text=True, env=environment, timeout=20)
                    self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
                    result = json.loads(run.stdout)
                    self.assertEqual(result['cache'], cache)
                    self.assertEqual(result['cases'], 22 + 3 * cache)
                    print(run.stdout.strip())
        self.assertEqual(hashlib.sha256(original).digest(), hashlib.sha256(source.read_bytes()).digest())


if __name__ == '__main__':
    unittest.main()
