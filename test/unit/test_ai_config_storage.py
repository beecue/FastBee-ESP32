"""Execute the production AI store against an in-memory two-file backend."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class AiConfigStorageTests(unittest.TestCase):
    def test_legacy_fallback_merge_and_failure_recovery(self):
        compiler = shutil.which('g++') or shutil.which('clang++')
        self.assertIsNotNone(compiler)
        arduino_json = ROOT / '.pio/libdeps/native/ArduinoJson/src/ArduinoJson.h'
        self.assertTrue(arduino_json.is_file())
        with tempfile.TemporaryDirectory(prefix='fastbee-ai-config-storage-') as directory:
            binary = Path(directory) / ('ai-config-storage.exe' if os.name == 'nt' else 'ai-config-storage')
            mocks = Path(directory) / 'include'
            mocks.mkdir()
            shutil.copyfile(ROOT / 'test/mocks/Arduino.h', mocks / 'Arduino.h')
            result = subprocess.run([
                compiler, '-std=c++17', '-Wall', '-Wextra', '-Werror',
                '-DFASTBEE_ENABLE_MCP_CONFIG=1',
                '-DARDUINOJSON_ENABLE_ARDUINO_STRING=1',
                '-DARDUINOJSON_ENABLE_ARDUINO_STREAM=0',
                '-DARDUINOJSON_ENABLE_ARDUINO_PRINT=0',
                '-DARDUINOJSON_ENABLE_PROGMEM=0',
                f'-I{mocks}', f'-I{ROOT / "include"}',
                f'-I{arduino_json.parent}',
                str(ROOT / 'test/unit/cpp/ai_config_storage_harness.cpp'),
                '-o', str(binary),
            ], capture_output=True, text=True, encoding='utf-8', errors='replace', timeout=120)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=15)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == '__main__':
    unittest.main()
