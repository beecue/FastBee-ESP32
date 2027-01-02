"""Offline, synthetic evidence only. No real ports, devices or stored traces."""
from contextlib import redirect_stdout
from datetime import datetime, timedelta, timezone
import hashlib
import importlib.util
import io
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("d6_review", ROOT / "scripts/review-d6-window.py")
reviewer = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(reviewer)
BASE = datetime(2026, 1, 1, tzinfo=timezone.utc)


def stamp(seconds):
    return dict(at=(BASE + timedelta(seconds=seconds)).isoformat(), monotonic=seconds)


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def capture(uart=True, minimum=640):
    serial, ticks = [], []
    for i in range(1441):
        when = stamp(i * 60)
        serial.append(dict(**when, frame=len(serial) + 1, event="sta", matched=True))
        if i % 6 == 0:
            serial.append(dict(**when, frame=len(serial) + 1, event="d6Task", task=2, owner="ipc-core0",
                               priority=1, state=2, hwm=minimum))
            serial.append(dict(**when, frame=len(serial) + 1, event="d6Low", count=12, lowCount=1,
                               hwm=minimum, us=1500))
        tick = dict(**when, slot=i + 1, usb=True)
        if uart:
            tick.update(d6=i // 6 + 1, sta=i + 1)
        else:
            tick.update(ok=True, request=True, complete=True, http=200, length=64, bytes=64, ms=120,
                        gzip=i != 0, exact=True, match=True)
        ticks.append(tick)
    result = dict(port="COM1", serial=dict(open=True, bytes=500000, d6Task=241, d6Low=241, sta=1441,
                                         minD6=minimum), readbackApp="a" * 64, inputUnchanged=True,
                  exit=int(minimum < 512), formalAcceptance=False, source="b" * 64, continuousD6=True,
                  completed=True, seconds=86400, d6Valid=241, d6Minimum=minimum, skipped=0)
    docs = {"serial.jsonl": serial, "pre.json": {"matched": True}, "result.json": result,
            "inputs.json": dict(port="COM1", diagnostic=True, formalAcceptance=False, intervalSec=60,
                                inputs={"never-follow-this-path": "d" * 64}, readback="a" * 64, web="c" * 64)}
    if uart:
        result.update(beats=len(ticks), bound=True, verifiedSpan=True, serialHealthy=True)
        docs["beats.jsonl"] = ticks
        docs["serial-load.json"] = dict(activeHttpDuringCapture=False)
        docs["pre-http.jsonl"] = [dict(complete=True, http=200, length=12, bytes=12, ms=30,
                                       match=True, exact=True) for _ in range(3)]
    else:
        result.update(scheduled=len(ticks), timely=len(ticks), matchedGzip=len(ticks) - 1, validIdentity=True)
        docs["http.jsonl"] = ticks
    return docs


def write(folder, docs):
    hashes = {}
    for name, value in docs.items():
        if name == "result.json":
            continue
        path = folder / name
        body = (''.join(json.dumps(row) + '\n' for row in value) if name.endswith(".jsonl")
                else json.dumps(value))
        path.write_bytes(body.encode())
        hashes[name] = sha(path)
    if "result.json" in docs:
        receipt = dict(docs["result.json"])
        receipt.setdefault("files", hashes)
        (folder / "result.json").write_bytes(json.dumps(receipt).encode())


class D6WindowReviewTests(unittest.TestCase):
    def setUp(self):
        (ROOT / "tmp").mkdir(exist_ok=True)
        temp = tempfile.TemporaryDirectory(prefix="d6-review-", dir=ROOT / "tmp")
        self.addCleanup(temp.cleanup)
        self.folder = Path(temp.name)

    def run_cli(self, *args):
        with redirect_stdout(io.StringIO()) as stream:
            rc = reviewer.main([str(self.folder), *args])
        report = json.loads(stream.getvalue())
        self.assertEqual(rc, report["exit"])
        self.assertFalse(report["formalAcceptance"])
        self.assertNotIn("never-follow", stream.getvalue())
        return report

    def test_complete_uart_without_http_result_fields(self):
        data = capture()
        data["serial.jsonl"][0]["extra"] = "never-follow-this-path"
        write(self.folder, data)
        self.assertIn("missingResultAnchor", self.run_cli()["issues"])
        result = self.run_cli("--result-sha256", sha(self.folder / "result.json").upper())
        self.assertEqual(result["issues"], [])
        self.assertTrue(result["resultAnchorMatch"] and result["fileReceiptMatch"])
        self.assertTrue(result["continuousD6"])
        self.assertEqual(result["exit"], 0)
        self.assertIsNone(result["http"])
        self.assertEqual(result["serial"]["boots"][0]["validGroups"], 241)
        self.assertFalse(result["frozenSourceFilesRehashed"])

    def test_gate_rollover_short_write_and_reader_exception_do_not_add_groups(self):
        data = capture()
        data["window.json"] = {"gates": [dict(gate=4294900000, flags=0), dict(gate=292704, flags=0)]}
        write(self.folder, data)
        self.assertEqual(self.run_cli()["gateObservations"]["minGapMs"], 360000)
        data["window.json"]["gates"][0]["flags"] = 4
        data["window.json"]["gates"][1]["gate"] += 300000
        data["result.json"].update(error="never-follow-this-path", completed=False, exit=1)
        write(self.folder, data)
        result = self.run_cli("--result-sha256", sha(self.folder / "result.json"))
        self.assertEqual(result["gateObservations"]["initialFlags"], 4)
        self.assertEqual(result["gateObservations"]["shortWrites"], 1)
        self.assertEqual(result["serial"]["boots"][0]["validGroups"], 241)
        for issue in ("gateOutputFailure", "invalidGateInterval", "sourceException"):
            self.assertIn(issue, result["issues"])
        self.assertFalse(result["continuousD6"])

    def test_two_clocks_and_coverage_are_distinct_from_low_stack(self):
        data = capture(minimum=300)
        write(self.folder, data)
        result = self.run_cli("--result-sha256", sha(self.folder / "result.json"))
        self.assertTrue(result["continuousD6"])
        self.assertEqual(result["observedMinimum"], 300)
        self.assertIn("below512", result["issues"])
        self.assertEqual(result["exit"], 1)
        data["serial.jsonl"][-1]["at"] = stamp(86399)["at"]
        write(self.folder, data)
        result = self.run_cli()
        self.assertFalse(result["continuousD6"])
        self.assertIn("insufficientD6Coverage", result["issues"])

    def test_bad_summary_discards_tasks_and_exposes_720s_gap(self):
        data = capture()
        rows = data["serial.jsonl"]
        summary = [r for r in rows if r["event"] == "d6Low"][1]
        summary.update(event="badFrame", hasPrefix=False, hasEnd=True, d6Markers=0, d6Kind="summary")
        rows[summary["frame"] - 2]["hwm"] = 80
        write(self.folder, data)
        result = self.run_cli()
        self.assertIn("badFrame", result["issues"])
        self.assertEqual(result["serial"]["damaged"]["missingPrefix"], 1)
        group = result["serial"]["boots"][0]
        self.assertEqual(group["validGroups"], 240)
        self.assertEqual(group["incompleteGroups"], 1)
        self.assertEqual(group["unmatchedTaskRows"], 1)
        self.assertEqual(group["observedMinimum"], 80)
        self.assertEqual(group["ownersInValidGroups"]["ipc-core0"], dict(rows=240, minimum=640))
        self.assertEqual(group["invalidIntervals"][0]["monotonicSeconds"], 720)
        self.assertEqual(group["timing"]["wall"]["maxGap"], 720)
        self.assertFalse(result["continuousD6"])

    def test_same_task_number_after_boot_is_not_the_same_owner(self):
        data = capture()
        rows = data["serial.jsonl"]
        rows[3].update(event="boot")
        rows[9].update(owner="unknown")
        write(self.folder, data)
        result = self.run_cli()
        first, after = result["serial"]["boots"]
        self.assertEqual(first["ownersInValidGroups"]["ipc-core0"]["rows"], 1)
        self.assertEqual(after["unknownOwnerRows"], 1)
        self.assertEqual(after["ownersInValidGroups"]["unknown"]["rows"], 1)
        self.assertEqual(result["exit"], 1)
        self.assertIn("boot", result["issues"])

    def test_duplicate_task_role_timing_and_skip_barrier(self):
        rows = capture()["serial.jsonl"]
        detail, summary = rows[1], rows[2]
        summary["lowCount"] = 2
        for other in (dict(detail, task=3), dict(detail, owner="timer-daemon"),
                      dict(detail, owner="timer-daemon", task=3, monotonic=2)):
            result, stamps = reviewer.epoch([detail, other, summary])
            self.assertFalse(stamps)
            self.assertEqual(result["incompleteGroups"], 1)
        result, _ = reviewer.epoch([detail, {"event": "d6Skip"}, summary])
        self.assertEqual(result["skipped"], 1)
        self.assertEqual(result["validGroups"], 0)
        self.assertEqual(result["incompleteGroups"], 2)
        ok = dict(**stamp(300), event="d6OK", frame=2, hwm=1024, count=8, us=40)
        self.assertEqual(reviewer.epoch([ok])[0]["validGroups"], 1)

    def test_interrupted_window_and_partial_jsonl_never_become_success(self):
        data = capture()
        del data["result.json"]
        write(self.folder, data)
        with (self.folder / "serial.jsonl").open("ab") as handle:
            handle.write(b'{"event":"never-follow')
        result = self.run_cli()
        self.assertEqual(result["exit"], 1)
        self.assertIsNone(result["sourceCompleted"])
        self.assertIn("unterminatedRecord", result["issues"])
        self.assertIn("missingEndReceipt", result["issues"])
        self.assertIsNone(result["fileReceiptMatch"])

    def test_digest_changed_receipt_and_input_drift(self):
        data = capture()
        data["result.json"]["inputUnchanged"] = False
        write(self.folder, data)
        with (self.folder / "pre.json").open("ab") as handle:
            handle.write(b" ")
        result = self.run_cli("--result-sha256", "0" * 64)
        self.assertFalse(result["resultAnchorMatch"])
        self.assertFalse(result["fileReceiptMatch"])
        self.assertIn("inputEvidenceMissingOrChanged", result["issues"])
        first = reviewer.read_files(self.folder, set())
        with patch.object(reviewer, "read_files", side_effect=[first, ({}, {})]):
            self.assertIn("fileChanged", self.run_cli()["issues"])

    def test_heartbeat_usb_sta_and_unknown_identity_fail_closed(self):
        data = capture()
        data["inputs.json"]["port"] = "COM2"
        data["serial.jsonl"][0]["matched"] = False
        data["beats.jsonl"][42].update(usb=False, slot=45, d6=0)
        data["beats.jsonl"][55]["monotonic"] += 40
        write(self.folder, data)
        result = self.run_cli()
        self.assertFalse(result["continuousD6"])
        for issue in ("unknownIdentity", "staMismatch", "usbMismatch", "invalidHeartbeat",
                      "heartbeatCountMismatch", "insufficientHeartbeats"):
            self.assertIn(issue, result["issues"])
        self.assertEqual(result["heartbeat"]["monotonic"]["longGaps"], 1)
        self.assertEqual(result["heartbeat"]["wall"]["longGaps"], 0)

    def test_http_rows_cannot_substitute_for_usb_or_gzip_evidence(self):
        data = capture(uart=False)
        write(self.folder, data)
        result = self.run_cli("--result-sha256", sha(self.folder / "result.json"))
        self.assertEqual(result["exit"], 0)
        self.assertEqual(result["http"]["matchedGzip"], 1440)
        data["http.jsonl"][1].update(exact=False)
        data["http.jsonl"][2].update(bytes=63)
        data["http.jsonl"][3].update(ms=7001)
        del data["http.jsonl"][4]["usb"]
        del data["result.json"]["completed"]
        data["result.json"]["files"] = {}
        write(self.folder, data)
        result = self.run_cli()
        self.assertEqual(result["http"]["timely"], 1438)
        self.assertEqual(result["exit"], 1)
        for issue in ("missingUsbHeartbeat", "httpReceiptMismatch", "httpIncompleteOrLate",
                      "missingFileReceipt", "incompleteCapture"):
            self.assertIn(issue, result["issues"])


if __name__ == "__main__":
    unittest.main()
