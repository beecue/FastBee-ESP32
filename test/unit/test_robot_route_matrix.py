"""Check both the robot route wrapper and its concrete method registrations."""
from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]


class RobotRouteMatrixTests(unittest.TestCase):
    def test_explicit_verb_registration(self):
        (ROOT / "tmp").mkdir(exist_ok=True)
        source = (ROOT / "src/network/handlers/FeatureRouteHandler.cpp").read_text(encoding="utf-8")
        source += '\n// robotRoute("/api/robot/fake", RobotRequest::Status, false);\n'
        source += '/*\nrobotRoute("/api/robot/control", RobotRequest::Control, false);\n*/\n'
        with tempfile.TemporaryDirectory(prefix="fastbee-api-", dir=ROOT / "tmp") as folder:
            for variant, registration in (
                ("real", "server->on(path, write ? HTTP_POST : HTTP_GET"),
                ("unused", "unused(path, write ? HTTP_POST : HTTP_GET"),
                ("swapped", "server->on(path, write ? HTTP_GET : HTTP_POST"),
            ):
                with self.subTest(variant=variant):
                    text = source.replace("server->on(path, write ? HTTP_POST : HTTP_GET", registration)
                    (Path(folder) / "Routes.cpp").write_text(text, encoding="utf-8")
                    subprocess.run(["node", "-e", """
const assert = require('node:assert/strict');
const {collectRegisteredApiPaths, routeExists} = require('./scripts/validate-device-api-matrix.js');
const routes = collectRegisteredApiPaths(process.argv[1]);
for (const path of ['status', 'config', 'control', 'axes', 'sensors', 'fake']) {
    for (const method of ['GET', 'POST']) {
        const excluded = method === 'GET' ? 'control' : 'status';
        assert.equal(routeExists('/api/robot/' + path, routes, method),
            process.argv[2] === 'real' && path !== 'fake' && path !== excluded, method + ' ' + path);
    }
}
""", folder, variant], cwd=ROOT, check=True, timeout=45)
