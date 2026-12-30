"""Probe contracts without downloading GUI packages or running a device."""
import importlib.util
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile

ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("screen_probe", ROOT / "scripts/screen-probe/run.py")
probe = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(probe)
sys.path.insert(0, str(ROOT / "scripts/idf"))
try:
    import lvgl_desktop
finally:
    sys.path.pop(0)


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

    def test_firmware_and_probe_use_same_verified_archive(self):
        _, version, digest = probe.ARCHIVES["lvgl"]
        self.assertEqual((version, digest), (lvgl_desktop.VERSION, lvgl_desktop.DIGEST))
        archive = self.path / "lvgl.zip"
        archive.write_bytes(b"partial download")
        with self.assertRaisesRegex(ValueError, "SHA-256"):
            lvgl_desktop.stage(archive, self.path / "lvgl")
        self.assertFalse((self.path / "lvgl").exists())

    def test_lvgl_stage_keeps_c_headers_without_cpp_rapidjson(self):
        archive = self.path / "fixture.zip"
        with zipfile.ZipFile(archive, "w") as package:
            package.writestr("src/libs/thorvg/rapidjson/error/en.h", '"$ref"')
            package.writestr("src/libs/thorvg/thorvg_capi.h", "/* API */")
            package.writestr("src/core/lv_obj.c", "/* unit */")
        dest = self.path / "lvgl"
        with patch.object(lvgl_desktop, "DIGEST", lvgl_desktop.entry.sha(archive)):
            self.assertEqual(lvgl_desktop.stage(archive, dest), [dest / "src/core/lv_obj.c"])
        self.assertTrue((dest / "src/libs/thorvg/thorvg_capi.h").is_file())
        self.assertFalse((dest / "src/libs/thorvg/rapidjson").exists())

    def test_renderer_build_matrix(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler, "screen regression requires a host C++ compiler")
        json_header = next((ROOT / ".pio/libdeps").glob("*/ArduinoJson/src/ArduinoJson.h"))
        for target, ram, screen, enable, supported in (
                ("ESP32S3", 1, 1, None, True), ("ESP32S3", 1, 1, 1, True),
                ("ESP32P4", 1, 1, 1, True), ("ESP32S3", 0, 1, 1, False),
                ("ESP32P4", 0, 1, 1, False), ("ESP32C6", 1, 1, 1, False),
                ("ESP32S3", 1, 0, 1, False), ("ESP32S3", 0, 1, 0, True)):
            with self.subTest(target=target, ram=ram, screen=screen, enable=enable):
                flags = [] if enable is None else [f"-DFASTBEE_SCREEN_LVGL={enable}"]
                cmd = [compiler, "-std=c++17", "-E", "-x", "c++", "-DUNIT_TEST",
                       f"-I{ROOT / 'include'}", f"-I{ROOT / 'test/mocks'}", f"-I{json_header.parent}",
                       f"-DCONFIG_IDF_TARGET_{target}=1", f"-DFASTBEE_USE_PSRAM={ram}",
                       f"-DFASTBEE_ENABLE_SCREEN_UI={screen}", *flags, "-"]
                source = ('#include "core/FeatureFlags.h"\n'
                          f'#if !defined(FASTBEE_SCREEN_LVGL) || FASTBEE_SCREEN_LVGL != {enable or 0}\n'
                          '#error unexpected default renderer\n#endif\n')
                check = subprocess.run(cmd, input=source, text=True, stderr=subprocess.PIPE,
                                       stdout=subprocess.DEVNULL, timeout=20)
                self.assertEqual(check.returncode == 0, supported, check.stderr)
                if not supported:
                    self.assertIn("LVGL desktop requires", check.stderr)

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
