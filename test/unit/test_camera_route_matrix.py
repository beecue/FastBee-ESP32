"""Check that the API audit resolves camera registrations, not just URL strings."""
from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]


class CameraRouteMatrixTests(unittest.TestCase):
    def test_requires_registration_and_matching_method(self):
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="fastbee-api-", dir=ROOT / "tmp") as folder:
            text = (ROOT / "src/network/handlers/FeatureRouteHandler.cpp").read_text(encoding="utf-8")
            (Path(folder) / "Camera.cpp").write_text(
                text.replace("server->on(path, HTTP_POST", "unused(path, HTTP_POST")
                + '\n// cameraGet("/api/camera/fake", "unused");\n', encoding="utf-8")
            subprocess.run(["node", "-e", """
const assert = require('node:assert/strict');
const { collectRegisteredApiPaths, routeExists } = require('./scripts/validate-device-api-matrix.js');
const routes = collectRegisteredApiPaths(process.argv[1]);
assert.equal(routeExists('/api/camera/status', routes, 'GET'), true);
assert.equal(routeExists('/api/camera/status', routes, 'POST'), false);
assert.equal(routeExists('/api/camera/stop', routes, 'POST'), false);
assert.equal(routeExists('/api/camera/fake', routes, 'GET'), false);
""", folder], cwd=ROOT, check=True, timeout=45)
