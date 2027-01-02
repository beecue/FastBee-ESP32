"""JC7 sender and optional FastBee-Edge receiver tests, entirely in memory or local files.

For the receiver cases set FASTBEE_EDGE_DIR to a trusted checkout and
FASTBEE_CAMERA_FFMPEG to FFmpeg with libx264. PyAV decodes synthetic video.
"""
import asyncio
import importlib.util
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
EDGE = os.getenv("FASTBEE_EDGE_DIR")
FFMPEG = os.getenv("FASTBEE_CAMERA_FFMPEG")


def load_receiver():
    path = Path(EDGE).resolve(strict=True) / "modules/edge/video/gb_rtp.py"
    spec = importlib.util.spec_from_file_location("jc_edge_rtp", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.Receiver


class JcGbReceiverTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        headers = next((ROOT / ".pio/libdeps").glob("*/ArduinoJson/src/ArduinoJson.h"))
        (ROOT / "tmp").mkdir(exist_ok=True)
        temp = tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-jc-rtp-")
        cls.addClassCleanup(temp.cleanup)
        cls.work = Path(temp.name)
        cls.exe = cls.work / "sender.exe"
        subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-DFASTBEE_JC_V3_GB=1",
                        "-I", str(headers.parent), "-I", str(ROOT / "include"),
                        str(ROOT / "test/unit/cpp/jc_gb_receiver.cpp"), "-o", str(cls.exe)],
                       timeout=90, check=True)

    def packetize(self, units):
        with (self.work / "input").open("wb") as source:
            for unit in units:
                source.write(struct.pack("=I", len(unit)))
                source.write(unit)
        subprocess.run([str(self.exe), "input", "rtp"], cwd=self.work, timeout=20, check=True)
        groups, current = [], []
        seq = 65534
        with (self.work / "rtp").open("rb") as packets:
            while size := packets.read(2):
                length, = struct.unpack("=H", size)
                data = packets.read(length)
                self.assertTrue(12 < len(data) == length <= 1212)
                version, kind, number, timestamp, ssrc = struct.unpack_from("!BBHII", data)
                self.assertEqual((version, kind & 127, number, timestamp, ssrc),
                                 (128, 96, seq & 65535, (0xfffffff0 + len(groups) * 18000) & 0xffffffff, 42))
                seq += 1
                current.append(data)
                if kind & 128:
                    groups.append(current)
                    current = []
        self.assertFalse(current)
        self.assertEqual(len(groups), len(units))
        return groups

    def test_stop_replay_revoke_and_wrap(self):
        key = bytes.fromhex("000001670100000168010000016501") + b"x" * 66000
        groups = self.packetize([key, bytes.fromhex("0000014101"), key])
        self.assertEqual([len(g) for g in groups], [56, 1, 56])

    def video(self):
        raw = subprocess.run([FFMPEG, "-nostdin", "-v", "error", "-xerror", "-f", "lavfi", "-i",
                              "testsrc2=size=640x368:rate=5", "-frames:v", "11", "-c:v", "libx264",
                              "-profile:v", "baseline", "-bf", "0", "-g", "5", "-sc_threshold", "0",
                              "-x264-params", "aud=1:repeat-headers=1", "-f", "h264", "-"],
                             check=True, stdout=subprocess.PIPE, timeout=30).stdout
        starts = [m.start() for m in re.finditer(b"\x00\x00\x00\x01\x09", raw)]
        self.assertEqual(len(starts), 11)
        return [raw[a:b] for a, b in zip(starts, starts[1:] + [len(raw)])]

    async def replay(self, groups, units, hold=()):
        import av
        receiver = load_receiver()(42, self.fail)
        receiver.peer = ("127.0.0.1", 12345)
        decoder = None
        frames, decoded, skipped, resets, changes = [], [], [], [], []
        dropped = 0
        for i, group in enumerate(groups):
            for packet in group:
                receiver.datagram_received(packet, receiver.peer)
            if i in hold:
                continue
            while not receiver.frames.empty():
                unit = receiver.frames.get_nowait()
                index = units.index(unit)  # Test pattern changes on every frame.
                frames.append(index)
                # The field runner samples the cumulative counter on dequeue.
                # A jump can cover multiple drops before the next visible unit.
                if receiver.dropped != dropped:
                    changes.append((index, receiver.dropped - dropped))
                    dropped = receiver.dropped
                    decoder = None
                if decoder is None:
                    nal = [m[1][0] & 31 for m in re.finditer(rb"\x00\x00\x01(.)", unit, re.S)]
                    if 5 not in nal:
                        skipped.append(index)
                        continue
                    self.assertLess(nal.index(7), nal.index(8))
                    self.assertLess(nal.index(8), nal.index(5))
                    if decoded:
                        resets.append(index)
                    decoder = av.CodecContext.create("h264", "r")
                    decoder.thread_count = 1
                pictures = decoder.decode(av.Packet(unit))
                self.assertEqual(len(pictures), 1)
                picture = pictures[0]
                self.assertEqual((picture.width, picture.height, picture.is_corrupt, picture.key_frame),
                                 (640, 368, False, index % 5 == 0))
                decoded.append(index)
        self.assertEqual(dropped, receiver.dropped)
        receiver.finish()
        receiver.datagram_received(groups[0][0], ("127.0.0.1", 12345))
        self.assertIsNone(receiver.frames.get_nowait())
        self.assertTrue(receiver.frames.empty() and not receiver.buffer)
        return frames, decoded, skipped, resets, changes

    @unittest.skipUnless(EDGE and FFMPEG, "set FASTBEE_EDGE_DIR and FASTBEE_CAMERA_FFMPEG for interop")
    def test_edge_loss_reordering_and_decoder_recovery(self):
        units = self.video()
        original = self.packetize(units)
        self.assertGreaterEqual(len(original[1]), 3)
        self.assertGreaterEqual(len(original[2]), 5)
        indices = list(range(len(units)))
        for case, missing, counts in [
                ("clean", [], []), ("duplicate", [], []), ("middle", [1], [(2, 1)]),
                ("reordered", [1], [(2, 1)]), ("two_gaps", [2], [(3, 2)]),
                ("bad_ps", [1], [(2, 1)]), ("tail", [1, 2], [(3, 2)]),
                ("late_tail", [1, 2], [(3, 2)]), ("queue", [1, 2], [(3, 2)])]:
            with self.subTest(case=case):
                groups = [g.copy() for g in original]
                if case == "duplicate":
                    groups[1].insert(1, groups[1][0])
                elif case == "middle":
                    del groups[1][1]
                elif case == "reordered":
                    groups[1][1:3] = groups[1][1:3][::-1]
                elif case == "two_gaps":
                    # Two discontinuities in one access unit both increment dropped.
                    del groups[2][3]
                    del groups[2][1]
                elif case == "bad_ps":
                    groups[1][0] = groups[1][0][:12] + b"x" + groups[1][0][13:]
                elif case == "tail":
                    groups[1].pop()
                elif case == "late_tail":
                    groups[2].insert(1, groups[1].pop())
                result = asyncio.run(self.replay(groups, units, (1, 2, 3) if case == "queue" else ()))
                frames, decoded, skipped, resets, changes = result
                self.assertEqual(frames, [i for i in indices if i not in missing])
                self.assertEqual(decoded, indices[:missing[0]] + indices[5:] if missing else indices)
                self.assertEqual(skipped, list(range(missing[-1] + 1, 5)) if missing else [])
                self.assertEqual(resets, [5] if missing else [])
                self.assertEqual(changes, counts)
                print(f"{case} sent={len(groups)} frames={len(frames)} decoded={len(decoded)} "
                      f"dropsAtDequeue={changes} skipped={skipped} resyncAt={resets}")
