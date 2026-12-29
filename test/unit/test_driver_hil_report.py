"""Independent synthetic traces, including stale cache and ambiguous recovery."""
from pathlib import Path
import json
import runpy
import unittest

evaluate = runpy.run_path(str(Path(__file__).resolve().parents[2] / "scripts/driver-hil-report.py"))["evaluate"]


class TraceTests(unittest.TestCase):
    def setUp(self):
        identity = dict(target="fixture", chip="ESP32-C6", firmwareSha256="a"*64, webSha256="b"*64,
                        revision="r1", driver="SHT31", instance="room", channel="temperature")
        self.plan = dict(identity, mode="A", count=4, minIntervalMs=1000, maxGapMs=2500,
                         minHeap=25600, minBlock=10000, min=0, max=50, minChange=1)
        self.rows = [dict(identity, compiled=True, enabled=True, present=True, initialized=True,
                          heapFree=40000-i, largestBlock=16000, uptimeMs=i*2000+50,
                          sampledAtMs=i*2000, maxAgeMs=2000, valueValid=True, value=value)
                     for i, value in enumerate([0, 20, 21, 21], 1)]

    def test_zero_is_a_valid_sample(self):
        result = evaluate(self.plan, self.rows)
        self.assertEqual((result["validSamples"], result["minHeap"]), (4, 39996))
        self.assertEqual(result["physicalConfirmed"], "NOT_RUN")

    def test_reject_drift_stale_missing_and_low_memory(self):
        for change in [dict(target="wrong"), dict(revision="r2"), dict(webSha256="c"*64),
                       dict(compiled=False), dict(present=False), dict(enabled=False), dict(initialized=False),
                       dict(valueValid=1), dict(value=None), dict(value=float("nan")), dict(value=51),
                       dict(heapFree=20000), dict(largestBlock=9999), dict(sampledAtMs=2000),
                       dict(maxAgeMs=50), dict(uptimeMs=10), dict(uptimeMs=99999)]:
            with self.subTest(change=change), self.assertRaises(ValueError):
                evaluate(self.plan, [self.rows[0], dict(self.rows[1], **change), *self.rows[2:]])

    def test_no_change_or_short_window(self):
        with self.assertRaisesRegex(ValueError, "CHANGE_MISSING"):
            evaluate(self.plan, [dict(r, value=2) for r in self.rows])
        with self.assertRaisesRegex(ValueError, "COUNT"):
            evaluate(self.plan, self.rows[:-1])

    def field_fault(self):
        ledger = Path(__file__).resolve().parents[2] / "docs/driver-reliability/inventory-evidence.json"
        app = next(r for r in json.loads(ledger.read_text(encoding="utf-8"))
                   if r["stage"] == "compiled" and r["target"] == "esp32-F8R8" and
                   self.plan["driver"] in r["drivers"])
        common = dict(bootId="boot01", scopeSha256="c"*64, chip="ESP32", firmwareSha256=app["appSha256"])
        self.plan.update(**common, mode="E", maxAgeMs=2000, minBlock=12000,
                         recoverySamples=2, maxRecoveryMs=1100)
        for row in self.rows:
            row.update(common)
        self.rows[1].update(value=None, valueValid=False, expectedFault=True, present=False,
                            initialized=False, sampledAtMs=None)
        self.rows[2].update(clearedAtMs=5000)

    def test_fault_window_requires_recovery(self):
        self.rows[1].update(value=None, valueValid=False, expectedFault=True)
        with self.assertRaisesRegex(ValueError, "INVALID_SAMPLE"):
            evaluate(self.plan, self.rows)
        self.field_fault()
        result = evaluate(self.plan, self.rows)
        self.assertEqual((result["recoveries"], result["worstRecoveryMs"]), (1, 1050))
        self.rows[-1].update(value=None, valueValid=False, expectedFault=True)
        with self.assertRaisesRegex(ValueError, "RECOVERY_UNSTABLE"):
            evaluate(self.plan, self.rows)
        self.plan["recoverySamples"] = 1
        with self.assertRaisesRegex(ValueError, "RECOVERY_MISSING"):
            evaluate(self.plan, self.rows)

    def test_cannot_reuse_sample_from_before_clearance(self):
        self.field_fault()
        for change, reason in [
                (dict(sampledAtMs=4900), "STALE_RECOVERY"),
                (dict(clearedAtMs=4050), "STALE_RECOVERY"),
                (dict(clearedAtMs=4800), "RECOVERY_TIMEOUT"),
                (dict(clearedAtMs=6000), "STALE_RECOVERY"),
                (dict(expectedFault=True), "NOT_READY"),
                (dict(maxAgeMs=9000), "AGE_LIMIT"),
                (dict(scopeSha256="d"*64), "TARGET_CHANGED"),
                (dict(bootId="new-boot"), "TARGET_CHANGED"),
                (dict(extra="unapproved"), "ROW_FIELDS")]:
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, reason):
                evaluate(self.plan, [*self.rows[:2], dict(self.rows[2], **change), self.rows[-1]])

    def test_reject_field_downgrades(self):
        self.field_fault()
        for change, reason in [
                (dict(firmwareSha256="a"*64), "APPLICATION"),
                (dict(minBlock=10000), "RESOURCE_LIMIT"),
                (dict(minHeap=1), "RESOURCE_LIMIT"),
                (dict(recoverySamples=3), "RECOVERY_MISSING"),
                (dict(scopeSha256="0"*64), "HASH"),
                (dict(maxRecoveryMs=True), "LIMIT")]:
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, reason):
                evaluate(dict(self.plan, **change), self.rows)

    def test_fault_must_be_explicit_and_cannot_hide_a_value(self):
        self.field_fault()
        for change in [dict(value=0), dict(expectedFault=False), dict(valueValid=True),
                       dict(clearedAtMs=4000), dict(enabled=False)]:
            with self.subTest(change=change), self.assertRaises(ValueError):
                evaluate(self.plan, [self.rows[0], dict(self.rows[1], **change), *self.rows[2:]])

    def test_readonly_has_no_fault_allowance(self):
        normal = [dict(row) for row in self.rows]
        self.field_fault()
        self.plan.update(mode="B")
        del self.plan["maxRecoveryMs"], self.plan["recoverySamples"]
        for row in normal:
            row.update({key: self.plan[key] for key in ("chip", "firmwareSha256", "bootId", "scopeSha256")})
        self.assertEqual(evaluate(self.plan, normal)["validSamples"], 4)
        with self.assertRaisesRegex(ValueError, "INVALID_SAMPLE"):
            evaluate(self.plan, self.rows)
        normal[1]["sampledAtMs"] = normal[1]["uptimeMs"] - self.plan["maxAgeMs"]
        with self.assertRaisesRegex(ValueError, "STALE"):
            evaluate(self.plan, normal)

    def test_repeated_outages_need_independent_recovery(self):
        self.field_fault()
        self.plan.update(count=7, maxRecoveryMs=1050)
        second = [dict(row, uptimeMs=row["uptimeMs"] + 6000) for row in self.rows[1:]]
        second[1].update(clearedAtMs=11000, sampledAtMs=12000)
        second[2].update(sampledAtMs=14000)
        result = evaluate(self.plan, self.rows + second)
        self.assertEqual((result["outages"], result["recoveries"]), (2, 2))
        second[1]["clearedAtMs"] = 10999
        with self.assertRaisesRegex(ValueError, "RECOVERY_TIMEOUT"):
            evaluate(self.plan, self.rows + second)
