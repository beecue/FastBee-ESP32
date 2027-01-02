"""Offline protocol tests. Test packets never enter the private evidence tree."""
import io
import os
import shutil
import struct
import subprocess
import tempfile
import time
import unittest
from pathlib import Path
import zlib

import receive


class Port(io.BytesIO):
    command = b""

    def write(self, data):
        self.command += data
        return len(data)

    def read(self, n):
        return super().read(min(n, 128))


def packet(kind, body, seq=0, stamp=0):
    header = struct.pack("<4sIIIQ", b"FBC4", ord(kind), seq, len(body), stamp)
    return header + struct.pack("<I", zlib.crc32(header + body)) + body


APP = bytes(range(32))
HELLO = packet("H", APP)
FFMPEG = os.getenv("FASTBEE_CAMERA_FFMPEG") or shutil.which("ffmpeg")


class WireTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory(dir=receive.entry.ROOT / "tmp", prefix="fastbee-capture-test-")
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)

    def test_wrong_image_never_writes(self):
        port = Port(HELLO)
        with self.assertRaises(ValueError):
            receive.capture(port, self.folder, bytes(32), False)
        self.assertEqual(port.command, b"")

    def test_sample_timing(self):
        def box(name, payload):
            return struct.pack(">I4s", len(payload) + 8, name) + payload
        stamps = [100000000000 + i * 80000 + (i > 0) for i in range(90)]
        timing, intervals = receive.timestamp_filter(stamps)
        self.assertIn("setts=ts=", timing)
        self.assertEqual(intervals, [80001] + [80000] * 89)
        header = box(b"mdhd", bytes(12) + struct.pack(">I", 1000000))
        table = box(b"stts", struct.pack(">6I", 0, 2, 1, 80001, 89, 80000))
        media = box(b"mdia", header + box(b"minf", box(b"stbl", table)))
        video = box(b"moov", box(b"trak", media))
        receive.verify_timing(video, intervals)
        for invalid in (video[:-1], video[:-1] + b"x", bytes(8)):
            with self.assertRaises(ValueError):
                receive.verify_timing(invalid, intervals)
        for bad in (stamps[:-1], [0] * 90, stamps[::-1]):
            with self.assertRaises(ValueError):
                receive.timestamp_filter(bad)

    @unittest.skipUnless(FFMPEG, "FFmpeg unavailable")
    def test_variable_rate_remux(self):
        subprocess.run([FFMPEG, "-nostdin", "-v", "error", "-f", "lavfi", "-i", "color=s=640x480:r=15",
                        "-frames:v", "90", "-c:v", "libx264", "-preset", "ultrafast", "-bf", "0", "stream.h264"],
                       cwd=self.folder, check=True, timeout=60)
        (self.folder / "first.rgb565le").write_bytes(bytes(614400))
        stamps = [100000000000 + i * 80000 + i * i for i in range(90)]
        self.assertEqual(receive.decode(self.folder, FFMPEG, stamps), stamps[-1] - stamps[-2])

    def test_inference_requires_complete_valid_sequence(self):
        def metrics(stage):
            return packet("M", struct.pack("<15I", 103, 0x2145, *([0] * 13)), stage)
        start = HELLO + b"".join(metrics(i) for i in [0, 1, 10, 2])
        outputs = b"".join(packet("P", struct.pack("<9I", 4200, 500, i % 2, *([0] * 6)), i, i * 500000)
                           for i in range(130))
        end = metrics(6) + packet("E", bytes(4))
        port = Port(start + outputs + end)
        result = receive.capture(port, self.folder, APP, False, True)
        self.assertEqual(port.command, b"PERSON!!")
        self.assertEqual(result["positives"], 65)
        self.assertEqual(result["observedFps"], 2)
        for bad in (start + end, start + packet("P", bytes(36)), start + packet("E", struct.pack("<I", 43))):
            with tempfile.TemporaryDirectory(dir=self.folder) as test, self.assertRaises(ValueError):
                receive.capture(Port(bad), Path(test), APP, False, True)

    def test_corruption_and_bounds(self):
        for sample in (HELLO[:-1] + b"!", packet("R", b"tiny"), packet("V", b""),
                       packet("V", bytes(460801)), packet("X", b"x")):
            with self.subTest(size=len(sample)), self.assertRaises(ValueError):
                receive.packet(Port(sample), time.monotonic() + 1)
        with self.assertRaises(TimeoutError):
            receive.packet(Port(HELLO[:-1]), time.monotonic() + 0.01)

    def test_incomplete_cycle(self):
        for sequence, exception in ((packet("V", b"x", 1), ValueError),
                                    (packet("E", struct.pack("<I", 2)), RuntimeError),
                                    (packet("E", bytes(4)), ValueError)):
            with tempfile.TemporaryDirectory(dir=self.folder) as test, self.assertRaises(exception):
                receive.capture(Port(HELLO + sequence), Path(test), APP, False)

    def test_panic_prefix_and_trailing_trace_survive_disconnect(self):
        class FailingPort(Port):
            timeout = 0.15

            def read(self, n):
                data = super().read(n)
                if not data:
                    raise OSError("disconnected")
                return data
        trace = b"Guru Meditation Error\nStack memory:\n"
        with self.assertRaisesRegex(ValueError, "synchronization"):
            receive.capture(FailingPort(HELLO + trace), self.folder, APP, False)
        self.assertTrue((self.folder / "panic-tail.bin").read_bytes().endswith(trace))

    def test_short_capture(self):
        def metrics(stage):
            return packet("M", struct.pack("<15I", 103, 0x2145, 90, 5933333, *([0] * 11)), stage)
        wire = b"boot\n" + HELLO * 2 + b"".join(metrics(n) for n in (0, 1, 10, 2, 11, 3))
        wire += b"".join(packet("V", b"\x00\x00\x01" + (b"\x65" if i % 15 == 0 else b"\x41"),
                                i, 66667 * i) for i in range(90))
        wire += metrics(5) + packet("R", bytes(614400)) + metrics(6) + packet("E", bytes(4), 90)
        port = Port(wire)
        result = receive.capture(port, self.folder, APP, False)
        self.assertEqual(port.command, b"CAPTURE!")
        self.assertEqual(result["encodedFrames"], 90)
        self.assertEqual(result["sampleIdrIndices"], list(range(0, 90, 15)))
        self.assertEqual(result["sampleBitrateBps"], 480)
        self.assertFalse(result["decoded"])
        self.assertAlmostEqual(result["observedFps"], 15, places=3)
        with tempfile.TemporaryDirectory(dir=self.folder) as test, self.assertRaises(ValueError):
            receive.capture(Port(wire), Path(test), APP, True)


if __name__ == "__main__":
    unittest.main()
