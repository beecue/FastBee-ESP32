"""Regression checks for non-intrusive serial log capture."""

from __future__ import annotations

import pathlib
import importlib.util
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch


ROOT = pathlib.Path(__file__).resolve().parents[2]
SOURCE = (ROOT / "scripts" / "serial-diagnostics.py").read_text(encoding="utf-8")


class SerialDiagnosticsContractTests(unittest.TestCase):
    def setUp(self):
        spec = importlib.util.spec_from_file_location("serial_diagnostics", ROOT / "scripts/serial-diagnostics.py")
        self.module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(self.module)
        self.args = SimpleNamespace(port="COM4", baud=115200, duration=1, open_timeout=5)

    def test_modem_control_is_deasserted_before_open(self):
        start = SOURCE.index("def open_serial")
        end = SOURCE.index("def capture_logs", start)
        block = SOURCE[start:end]
        create = block.index("stream = serial.Serial()")
        dtr = block.index('stream.dtr = getattr(args, "assert_dtr", False)')
        rts = block.index("stream.rts = False")
        opened = block.index("stream.open()")
        self.assertLess(create, dtr)
        self.assertLess(dtr, opened)
        self.assertLess(rts, opened)
        self.assertNotIn("serial.Serial(\n                args.port", block)

    def test_native_cdc_dtr_is_opt_in_and_rts_stays_inactive(self):
        module = self.module
        for explicit in (False, True):
            stream = SimpleNamespace()
            observed = []
            stream.open = lambda: observed.append((stream.dtr, stream.rts, stream.dsrdtr, stream.rtscts))
            args = SimpleNamespace(port="COM9", baud=115200)
            if explicit:
                args.assert_dtr = True
            with patch.object(module.serial, "Serial", return_value=stream):
                self.assertIs(module.open_serial(args, module.time.monotonic() + 5), stream)
            self.assertEqual(observed, [(explicit, False, False, False)])

    def test_c3_windows_device_error_is_not_port_busy(self):
        # pyserial wraps WinError 31 as PermissionError(errno=13), even with a visible COM port.
        for code in (31, 5):
            with self.subTest(code=code):
                stream = Mock()
                stream.open.side_effect = self.module.SerialException(
                    f"could not open port 'COM4': PermissionError(13, 'Windows error', None, {code})"
                )
                with patch.object(self.module.serial, "Serial", return_value=stream):
                    with self.assertRaisesRegex(SystemExit, f"WinError {code}"):
                        self.module.open_serial(self.args, self.module.time.monotonic() + 1)
                stream.open.assert_called_once()
                stream.close.assert_called_once()

    def test_c3_empty_capture_cannot_confirm_boot(self):
        stream = Mock()
        stream.read.return_value = b""
        with patch.object(self.module, "open_serial", return_value=stream), \
             patch.object(self.module.time, "monotonic", side_effect=[0, 0, 0, 2]), \
             self.assertRaisesRegex(SystemExit, "no serial data"):
            self.module.capture_logs(self.args)
        stream.close.assert_called_once()

    def test_c3_reenumeration_reopens_without_reset_and_preserves_deadline(self):
        old, new = Mock(), Mock()
        old.read.side_effect = self.module.SerialException("detached")
        new.read.return_value = b"boot"
        with patch.object(self.module, "open_serial", side_effect=[old, new]) as opened, \
             patch.object(self.module.time, "sleep"), \
             patch.object(self.module.time, "monotonic", side_effect=[0, 0, 0, 0.5, 0.6, 2]), \
             patch.object(self.module, "reset_board") as reset:
            self.module.capture_logs(self.args)
        old.close.assert_called_once()
        new.close.assert_called_once()
        self.assertEqual(opened.call_args.args[1], 1)
        reset.assert_not_called()


if __name__ == "__main__":
    unittest.main()
