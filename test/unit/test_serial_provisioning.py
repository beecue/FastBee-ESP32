"""Serial WiFi provisioning must be bounded, secret-safe and independent of BLE."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class SerialProvisioningContractTests(unittest.TestCase):
    def test_framework_polls_serial_service_when_ble_is_disabled(self):
        source = (ROOT / 'src/core/FastBeeFramework.cpp').read_text(encoding='utf-8')
        include = source.index('#include "network/SerialProvisioningService.h"')
        include_if = source.rfind('#if ', 0, include)
        self.assertEqual(source[include_if:include].strip().splitlines()[0], '#if FASTBEE_ENABLE_SERIAL_PROVISION')
        update = source.index('serialProvisioner->update();')
        update_if = source.rfind('#if ', 0, update)
        self.assertEqual(source[update_if:update].strip().splitlines()[0], '#if FASTBEE_ENABLE_SERIAL_PROVISION')
        self.assertIn('-DFASTBEE_ENABLE_BLE=0', (ROOT / 'platformio.ini').read_text(encoding='utf-8'))

    def test_framework_starts_serial_service_for_sta_fallback(self):
        source = (ROOT / 'src/core/FastBeeFramework.cpp').read_text(encoding='utf-8')
        start = source.index('serialProvisioner.reset(new SerialProvisioningService())')
        end = source.index('#if FASTBEE_ENABLE_OTA', start)
        block = source[start:end]
        self.assertNotIn('getConfig().mode', block)
        self.assertIn('if (network) {', block)
        self.assertIn('serialProvisioner->begin(*network);', block)

    def test_serial_provisioning_lifecycle(self):
        compiler = shutil.which('g++') or shutil.which('clang++')
        if not compiler:
            self.skipTest('C++ compiler required')
        headers = list((ROOT / '.pio/libdeps').glob('*/ArduinoJson/src/ArduinoJson.h'))
        if not headers:
            self.fail('ArduinoJson headers required')
        with tempfile.TemporaryDirectory(prefix='fastbee-serial-provision-') as directory:
            binary = Path(directory) / 'serial-provisioning.exe'
            built = subprocess.run([
                compiler, '-std=c++17', '-Wall', '-Wextra',
                '-DARDUINOJSON_ENABLE_ARDUINO_STRING=1', '-DARDUINOJSON_ENABLE_STD_STRING=1',
                '-DFASTBEE_ENABLE_SERIAL_PROVISION=1',
                '-I' + str(ROOT / 'test/mocks'), '-I' + str(ROOT / 'include'),
                '-I' + str(headers[0].parent),
                str(ROOT / 'test/unit/cpp/serial_provisioning_harness.cpp'),
                '-o', str(binary),
            ], capture_output=True, text=True, encoding='utf-8', errors='replace', timeout=60)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            result = subprocess.run([str(binary)], capture_output=True, text=True, encoding='utf-8', errors='replace', timeout=10)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == '__main__':
    unittest.main()
