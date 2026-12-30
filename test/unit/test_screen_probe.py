"""Probe contracts without downloading GUI packages or running a device."""
import importlib.util
import json
from pathlib import Path
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("screen_probe", ROOT / "scripts/screen-probe/run.py")
probe = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(probe)


class ScreenProbeTests(unittest.TestCase):
    def setUp(self):
        (ROOT / "tmp").mkdir(exist_ok=True)
        folder = tempfile.TemporaryDirectory(prefix="fastbee-screen-probe-", dir=ROOT / "tmp")
        self.addCleanup(folder.cleanup)
        self.path = Path(folder.name)

    def test_package_mismatch_stops_before_extraction(self):
        (self.path / "lvgl.zip").write_bytes(b"not a pinned release")
        with self.assertRaisesRegex(ValueError, "9.2.2"):
            probe.extract(self.path)
        self.assertFalse((self.path / "lvgl").exists())

    def test_launcher_fixture_and_icons(self):
        cards = [{"kind": "page-link", "visualType": "navigation", "id": f"card{i}",
                  "pageId": target, "iconId": "app-" + icon}
                 for i, (target, icon) in enumerate(zip(["desk", "health", "display", "media"],
                                                        ["home", "line", "settings", "local-audio"]))]
        fixture = self.path / "desktop.json"
        fixture.write_text(json.dumps({"settings": {"homePageId": "apps"}, "pages": [
            {"id": "apps", "layoutMode": "canvas", "cards": cards}]}), encoding="utf-8")
        probe.header(fixture, self.path)
        header = (self.path / "desktop.h").read_text()
        self.assertIn("{112, 216, 192, 168}", header)
        self.assertIn("{16, 152, 104, 168}", header)
        for side in (88, 112):
            packed = {bytes(probe.icon(side, index)) for index in range(4)}
            self.assertEqual(len(packed), 4)
            for bitmap in packed:
                self.assertEqual(len(bitmap), 16 + side * side // 4)
                self.assertEqual(bitmap[:4], bytes(4))

    def test_incomplete_capture_fails_closed(self):
        raw = self.path / "home.rgb565"
        raw.write_bytes(bytes(15))
        with self.assertRaisesRegex(ValueError, "Incomplete"):
            probe.capture(raw, self.path / "home.png", 4, 2)
        self.assertFalse((self.path / "home.png").exists())
