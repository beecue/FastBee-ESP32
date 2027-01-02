import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(os.environ.get("FASTBEE_TEST_ROOT", Path(__file__).resolve().parents[2]))
sys.path.insert(0, str(ROOT / "scripts/robot-validation"))
import robot_matrix as matrix


def sample(profile="F4R2-vehicle-battery"):
    s = matrix.template(profile)
    s.update(runId="batch-1", boardId="fixture-1", firmwareSha256="a"*64, configSha256="b"*64,
             webSha256="c"*64 if s["web"] else None)
    rows = []
    for t in s["topics"]:
        pub = t["direction"] == "pub"
        rows.append(dict(t, instances=1, received=t["hz"]*10 if pub else None,
                         ageMs=0 if pub else None, maxGapMs=1000//t["hz"] if pub else None))
    return s, dict(scopeSha256=hashlib.sha256(matrix.canonical(s).encode()).hexdigest(),
                   windowMs=10000, endpoints=rows)


class RobotMatrixTest(unittest.TestCase):
    def test_all_reference_profiles(self):
        self.assertEqual(len(matrix.PROFILES), 16)
        for name in matrix.PROFILES:
            with self.subTest(name=name):
                s, report = sample(name)
                result = matrix.check(s, report)
                self.assertEqual(result["preflight"], "CONSISTENT")
                self.assertEqual(result["release"], "HOLD")
                self.assertEqual(result["physicalConfirmed"], "NOT_RUN")
                if s["transport"] == "serial":
                    self.assertFalse(any(t["topic"] == "/scan" for t in s["topics"]))

    def test_contract(self):
        for change in (dict(instances=2), dict(instances=True), dict(hz=True), dict(ageMs=101),
                       dict(received=189), dict(received=211), dict(depth=2), dict(maxGapMs=0),
                       dict(reliability="RELIABLE"), dict(topic="/scan"), dict(direction="sub"),
                       dict(durability="TRANSIENT_LOCAL"), dict(type="sensor_msgs/msg/LaserScan")):
            s, r = sample()
            r["endpoints"][0].update(change)
            with self.subTest(change=change), self.assertRaises(matrix.Blocked):
                matrix.check(s, r)
        s, r = sample()
        r["endpoints"][3].update(received=0)
        with self.assertRaises(matrix.Blocked):
            matrix.check(s, r)

    def test_binding(self):
        for change in (dict(boardId="other"), dict(runId="batch-2"), dict(domain=21),
                       dict(namespace="/other"), dict(psramMiB=0), dict(web=1), dict(webSha256=None),
                       dict(profile="F4R2-vehicle"), dict(profile="esp32c3"), dict(namespace="//")):
            s, r = sample()
            s.update(change)
            with self.subTest(change=change), self.assertRaises(matrix.Blocked):
                matrix.check(s, r)
        with self.assertRaises(matrix.Blocked):
            matrix.template("F4R0-telemetry", "/robot")
        s, r = sample()
        r["endpoints"].pop()
        with self.assertRaises(matrix.Blocked):
            matrix.check(s, r)

    def test_cli(self):
        with tempfile.TemporaryDirectory() as directory:
            def save(key, data):
                path = Path(directory) / (key + ".json")
                path.write_bytes(json.dumps(data).encode())
                return [str(path), hashlib.sha256(path.read_bytes()).hexdigest()]

            def run(*args, code=0):
                proc = subprocess.run([sys.executable, "-B", matrix.__file__, *args],
                                      capture_output=True, text=True)
                self.assertEqual(proc.returncode, code, proc.stderr)
                return json.loads(proc.stdout)

            s, r = sample()
            scope = save("scope", s)
            self.assertEqual(run("draft", *scope)["scopeSha256"], r["scopeSha256"])
            report = save("report", r)
            self.assertEqual(run("check", *scope, *report)["release"], "HOLD")
            report[-1] = "1"*64
            self.assertEqual(run("check", *scope, *report, code=1)["reason"], "DIGEST")
