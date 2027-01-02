"""Offline USB contract tests. Never imports pyserial or opens a port."""
from collections import deque
from contextlib import redirect_stdout
import importlib.util
from io import StringIO
from pathlib import Path
import unittest
from unittest.mock import patch


spec = importlib.util.spec_from_file_location("bench_pair", Path(__file__).parents[1] / "pair.py")
bench = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bench)

IDS = ("020000000001", "020000000002")
HELLO = b"FB_NOW_READY 020000000002 6 12345678\r\n"
FRESH = b"FB_NOW_READY 020000000002 6 ABCDEF01\n"


class Port:
    """Simulate sketch greetings or one firmware response per probe."""

    def __init__(self, index, responses=None):
        self.mac = IDS[index]
        self.responses = None if responses is None else deque(responses)
        self.pending = deque()
        self.events = []
        self.ack = b"PAIRED_LOCAL\r\n"
        self.stop_ack = b"STOPPED\n"
        self.configured = self.queries = self.stops = 0
        self.prefix = None
        self.short = False
        self.delay = 0

    def reset_input_buffer(self):
        self.pending.clear()

    def read_until(self, end, limit):
        bench.time.now += 0.3
        if self.pending:
            event = self.pending.popleft()
            if event is KeyboardInterrupt:
                raise KeyboardInterrupt
            return event
        if self.responses is None and not self.configured:
            return b"FB_READY " + self.mac.encode() + b"\r\n"
        return b""

    def write(self, data):
        if data == b"FB_NOW?\n":
            self.queries += 1
            if self.responses:
                self.pending.append(self.responses.popleft())
        elif data == b"X":
            self.stops += 1
            self.pending.append(self.stop_ack)
        else:
            self.configured += 1
            if data[-32:] != bytes(range(32)):
                raise AssertionError("unexpected synthetic key material")
            self.prefix = bytes(data[:-32])
            bench.time.now += self.delay
            self.pending.extend([self.ack, *self.events])
            if self.short:
                return len(data) - 1
        return len(data)


class PairTests(unittest.TestCase):
    def setUp(self):
        self.node = Port(0)
        self.collector = Port(1, [HELLO, FRESH])
        self.output = StringIO()
        self.clock = patch.object(bench, "time").start()
        self.clock.now = 0
        self.clock.monotonic.side_effect = lambda: self.clock.now
        self.random = patch.object(bench.secrets, "token_bytes", return_value=bytes(range(32))).start()
        self.addCleanup(patch.stopall)

    def pair(self, firmware=True, answer="YES"):
        with patch("builtins.input", return_value=answer), redirect_stdout(self.output):
            bench.pair([self.node, self.collector], IDS, 6, firmware)

    def test_original_sketch_frames(self):
        self.collector = Port(1)
        self.collector.events = [b"STOPPED\r\n"]
        self.pair(False)
        self.assertEqual(self.collector.queries, 0)
        self.assertEqual(self.node.prefix, b"FBP1\x00\x06" + bytes.fromhex(IDS[0] + IDS[1]))
        self.assertEqual(self.collector.prefix, b"FBP1\x01\x06" + bytes.fromhex(IDS[1] + IDS[0]))

    def test_sta_boot_delay_and_fresh_little_endian_challenge(self):
        self.collector.responses.appendleft(b"")
        self.collector.events = [b"private boot log\n", b"UPTIME_S 10 extra\n",
                                 b"UPTIME_S 11\r\n", b"STOPPED\n"]
        self.pair()
        self.assertEqual(self.collector.queries, 3)
        self.assertEqual(self.collector.prefix, b"FBN1\x01\xef\xcd\xab\x01\x06" + bytes.fromhex(IDS[1] + IDS[0]))
        self.assertEqual(self.node.prefix, b"FBP1\x00\x06" + bytes.fromhex(IDS[0] + IDS[1]))
        self.random.assert_called_once_with(32)
        self.assertIn("collector UPTIME_S 11", self.output.getvalue())
        for word in ("private", "extra", "ABCDEF01", *IDS, bytes(range(32)).hex()):
            self.assertNotIn(word, self.output.getvalue())
        self.assertEqual(self.node.stops, 1)

    def test_cancel_never_sends_pairing_material(self):
        self.pair(answer="yes")
        self.assertEqual(self.collector.queries, 1)
        self.random.assert_not_called()
        self.assertEqual(self.node.configured + self.collector.configured, 0)

    def test_bad_identity_channel_mode_format_and_replay(self):
        self.node.mac = IDS[1]
        with self.assertRaises(SystemExit):
            self.pair()
        self.assertEqual(self.collector.queries, 0)
        self.node.mac = IDS[0]
        for bad in (HELLO, FRESH.replace(b"ABCDEF01", b"00000000"),
                    FRESH.replace(b"02 ", b"03 "), FRESH.replace(b" 6 ", b" 11 "),
                    FRESH.replace(b"ABCDEF", b"abcdef"), b"FB_READY 020000000002\n"):
            self.collector = Port(1, [HELLO, bad])
            with self.assertRaises(SystemExit):
                self.pair()
            self.assertEqual(self.collector.configured, 0)
        self.random.assert_not_called()
        self.assertEqual(self.node.configured, 0)

    def test_node_swap_after_confirmation_and_nonlocal_ports(self):
        self.assertIsNone(bench.local_port("socket://example.invalid:1152"))
        self.assertEqual(bench.local_port("com8"), bench.local_port("COM8"))
        with patch.object(self.node, "reset_input_buffer", side_effect=lambda: setattr(self.node, "mac", IDS[1])):
            with self.assertRaisesRegex(SystemExit, "Wrong board"):
                self.pair()
        self.random.assert_not_called()

    def test_silent_collector_retries_are_bounded(self):
        self.collector = Port(1, [])
        with self.assertRaisesRegex(SystemExit, "No firmware greeting"):
            self.pair()
        self.assertEqual(self.collector.queries, 18)
        self.random.assert_not_called()

    def test_expired_nonce_stops_only_started_node(self):
        self.node.delay = 31
        with self.assertRaisesRegex(SystemExit, "expired"):
            self.pair()
        self.assertEqual(self.node.stops, 1)
        self.assertEqual(self.collector.configured + self.collector.stops, 0)

    def test_failed_write_and_rejection_do_not_retry(self):
        for short in (True, False):
            self.node = Port(0)
            self.collector = Port(1, [HELLO, FRESH])
            self.collector.short = short
            self.collector.ack = b"PAIR_FAILED\n"
            with self.assertRaisesRegex(SystemExit, "Incomplete USB write" if short else "PAIR_FAILED"):
                self.pair()
            self.assertEqual(self.collector.configured, 1)
            self.assertEqual((self.node.stops, self.collector.stops), (1, 1))

    def test_interrupt_and_missing_or_failed_stop(self):
        self.collector.events = [KeyboardInterrupt]
        self.pair()
        self.assertEqual((self.node.stops, self.collector.stops), (1, 1))
        for ack in (b"CLEANUP_FAILED\n", b""):
            self.node = Port(0)
            self.collector = Port(1, [HELLO, FRESH])
            self.collector.stop_ack = ack
            with self.assertRaisesRegex(SystemExit, "CLEANUP_FAILED|Shutdown unconfirmed"):
                self.pair()
            self.assertEqual((self.node.stops, self.collector.stops), (1, 1))
            self.assertLess(self.clock.now, 310)
            self.clock.now = 0


if __name__ == "__main__":
    unittest.main()
