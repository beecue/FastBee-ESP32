"""Host simulation of the trial owner. No network, firmware, or camera device."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]


def json_include():
    roots = [ROOT / '.pio/libdeps']
    if os.environ.get('FASTBEE_IDF_LIBDEPS'):
        roots.insert(0, Path(os.environ['FASTBEE_IDF_LIBDEPS']))
    for root in roots:
        for pattern in ('*/ArduinoJson/src/ArduinoJson.h', 'ArduinoJson/src/ArduinoJson.h'):
            for header in sorted(root.glob(pattern)):
                return header.parent
    raise FileNotFoundError('ArduinoJson headers missing. Set FASTBEE_IDF_LIBDEPS.')


class CameraTrioService(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        (ROOT / 'tmp').mkdir(exist_ok=True)
        tmp = tempfile.TemporaryDirectory(dir=ROOT / 'tmp', prefix='fastbee-trio-service-')
        cls.addClassCleanup(tmp.cleanup)
        folder = Path(tmp.name)
        cls.exe = folder / 'camera_trio.exe'
        subprocess.run([
            'g++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-DNOMINMAX',
            '-DFASTBEE_ENABLE_CAMERA=1', '-DFASTBEE_ENABLE_CAMERA_PERSON=1',
            '-DFASTBEE_HIWONDER_CAMERA_TRIAL=1', '-DFASTBEE_BOARD_HIWONDER_P4C5_CAM=1',
            '-DCONFIG_IDF_TARGET_ESP32P4=1', '-DESP_PLATFORM=1',
            '-I', str(ROOT / 'test/unit/fixtures/camera_trio'),
            '-I', str(ROOT / 'include'), '-I', str(json_include()),
            str(ROOT / 'test/unit/cpp/camera_trio_service.cpp'), '-o', str(cls.exe),
            *(['-lws2_32'] if os.name == 'nt' else [])
        ], check=True, timeout=90)

    def scenario(self, name):
        subprocess.run([str(self.exe), name], check=True, timeout=20)

    def test_all_combinations_and_orders(self):
        self.scenario('orders')

    def test_retiring_consumers_and_reentry(self):
        self.scenario('release')

    def test_local_reader_and_memory_pressure(self):
        self.scenario('preview')

    def test_faults_and_recovery(self):
        self.scenario('faults')

    def test_dialog_cancel_timeout_bye_and_revocation(self):
        self.scenario('dialog')


if __name__ == '__main__':
    unittest.main()
