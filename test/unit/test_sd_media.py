"""Compile production SD, I²S worker and renderer against host-only fixtures."""
import io
import os
from pathlib import Path
import runpy
import shutil
import struct
import subprocess
import tempfile
import unittest
import wave

ROOT = Path(__file__).resolve().parents[2]
PREPARE = runpy.run_path(str(ROOT / 'scripts/prepare-sd-media.py'))
PINS = ('FASTBEE_SD_I2S_BCLK', 'FASTBEE_SD_I2S_WS', 'FASTBEE_SD_I2S_DOUT')


def bmp(height=2):
    header = struct.pack('<2sIHHIIiiHHI', b'BM', 62, 0, 0, 54, 40, 1, height, 1, 24, 0)
    return header.ljust(54, b'\0') + bytes.fromhex('ff000000 0000ff00')


def wav(channels=1):
    stream = io.BytesIO()
    with wave.open(stream, 'wb') as output:
        output.setnchannels(channels)
        output.setsampwidth(2)
        output.setframerate(16000)
        output.writeframes(struct.pack('<h', -32768) + bytes(1278) + struct.pack('<h', 32767))
    return stream.getvalue()


class SdMediaTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.compiler = shutil.which('g++') or shutil.which('clang++')
        if not cls.compiler:
            raise RuntimeError('C++17 compiler required')
        (ROOT / 'tmp').mkdir(exist_ok=True)
        folder = tempfile.TemporaryDirectory(prefix='fastbee-sd-media-', dir=str(ROOT / 'tmp'))
        cls.addClassCleanup(folder.cleanup)
        cls.folder = Path(folder.name)

    def test_prepare(self):
        convert = PREPARE['rgb565']
        self.assertEqual(convert(bmp(), 1, 2)[12:], bytes.fromhex('00f8 1f00'))
        self.assertEqual(convert(bmp(-2), 1, 2)[12:], bytes.fromhex('1f00 00f8'))
        for value, w, h in ((bmp(), 2, 1), (bmp(), 801, 480), (bmp()[:-1], 1, 2)):
            with self.assertRaises(ValueError):
                convert(value, w, h)
        for value in (wav(2), wav()[:-2]):
            with self.assertRaises(ValueError):
                PREPARE['canonical_wav'](value)

    def test_wav_checks_source_format_before_repacking(self):
        convert = PREPARE['canonical_wav']
        source = wav()
        # Include a fake fmt signature inside odd-length metadata, with padding.
        extra = struct.pack('<4sI', b'JUNK', 5) + b'fmt x\0'
        tagged = bytearray(source[:12] + extra + source[12:])
        struct.pack_into('<I', tagged, 4, len(tagged) - 8)
        self.assertEqual(convert(tagged), source)
        for offset, code, value in ((34, 'H', 12), (32, 'H', 4), (28, 'I', 1)):
            with self.subTest(offset=offset):
                broken = tagged.copy()
                struct.pack_into('<' + code, broken, offset + len(extra), value)
                with self.assertRaises(ValueError):
                    convert(broken)

    def test_wav_duration(self):
        for frames, valid in ((0, False), (1, True), (16000 * 300, True), (16000 * 300 + 1, False)):
            with self.subTest(frames=frames):
                source = bytearray(wav()[:44]) + bytes(frames * 2)
                struct.pack_into('<I', source, 4, len(source) - 8)
                struct.pack_into('<I', source, 40, frames * 2)
                if valid:
                    self.assertEqual(PREPARE['canonical_wav'](source), source)
                else:
                    with self.assertRaises(ValueError):
                        PREPARE['canonical_wav'](source)

    def test_pin_guards(self):
        for pins, valid in (((14, 15, 16), True), ((14, 14, 16), False), ((), False),
                            ((19, 15, 16), False), ((14, 0, 16), False), ((14, 15, 37), False),
                            ((14, 15, 45), False), ((14, 15, 9), False), ((14, 15, '1.5'), False)):
            with self.subTest(pins=pins):
                command = [self.compiler, '-std=c++17', '-fsyntax-only', '-x', 'c++',
                           '-Iinclude', '-DFASTBEE_ENABLE_SD_AUDIO=1',
                           *['-D%s=%s' % pair for pair in zip(PINS, pins)], '-']
                result = subprocess.run(command, cwd=ROOT, capture_output=True, text=True, timeout=30,
                                        input='#include "peripherals/SdAudioPins.h"\n')
                self.assertEqual(result.returncode == 0, valid, result.stderr)

    def test_media(self):
        executable = self.folder / ('media.exe' if os.name == 'nt' else 'media')
        image, song = self.folder / 'bg.rgb', self.folder / 'music.wav'
        image.write_bytes(PREPARE['rgb565'](bmp(), 1, 2))
        song.write_bytes(PREPARE['canonical_wav'](wav()))
        includes = ['test/unit/cpp/sd_media_mocks', 'test/unit/cpp/sd_bus_mocks',
                    'test/unit/cpp/spi_bus_mocks', 'test/mocks', 'include']
        sources = ['test/unit/cpp/sd_media_harness.cpp', 'src/core/AudioService.cpp',
                   'src/peripherals/SDCardManager.cpp', 'src/core/SpiBusInitializer.cpp']
        command = [self.compiler, '-std=c++17', '-pthread', '-Wall', '-Wextra', '-Werror',
                   '-DFASTBEE_ENABLE_SD_BACKGROUND=1', '-DFASTBEE_ENABLE_SD_AUDIO=1',
                   *['-D%s=%s' % pair for pair in zip(PINS, (14, 15, 16))],
                   *['-I' + name for name in includes], *sources, '-o', str(executable)]
        for args in (command, [str(executable), str(image), str(song)]):
            result = subprocess.run(args, cwd=ROOT, capture_output=True, text=True, timeout=90)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == '__main__':
    unittest.main()
