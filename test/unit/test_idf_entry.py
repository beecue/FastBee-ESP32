"""Framework selection must be proven by the resolved build, even after a rebuild."""
import importlib.util
import json
from pathlib import Path
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("fastbee_idf_entry", ROOT / "scripts/idf/entry.py")
entry = importlib.util.module_from_spec(spec)
spec.loader.exec_module(entry)


class HybridEntryTests(unittest.TestCase):
    def test_exact_build_matrix(self):
        text = (ROOT / "platformio.ini").read_text(encoding="utf-8-sig")
        entry.check_targets(text)
        for invalid in (text.replace("[env:esp32-F4R0]", "[env:esp32-F4R8]"),
                        text.replace("[env:esp32s3-F4R0]", "[env:esp32s3-F4R0-ros]"),
                        text + "\n[env:esp32s3-F4R2-ros]\n",
                        text + "\n[env:esp32-F4R0]\n"):
            with self.assertRaisesRegex(ValueError, "matrix"):
                entry.check_targets(invalid)

    def test_release_provenance(self):
        source = (ROOT / "scripts/test-build-artifacts.js").read_text(encoding="utf-8")
        paths = source.split("const BUILD_INPUT_PATHS = [")[1].split("];")[0]
        for name in ("scripts/idf", "scripts/optional-idf.js", "CMakeLists.txt", "dependencies.lock",
                     "vendor", "package-lock.json"):
            self.assertIn(repr(name), paths)

    def test_framework_substitution_and_wrong_target(self):
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="idf-entry-") as folder:
            root = Path(folder).resolve()
            for name in ("pio", "idf"):
                (root / name).mkdir()
            ctx = dict(env="esp32s3-F8R8", tools=dict(idf=root / "sdk", arduino=root / "arduino"),
                       work=root)
            core = "framework-arduinoespressif32"
            good = dict(target="esp32s3", build_type="flash_app", app_bin="firmware.bin",
                        app_elf="firmware.elf", idf_path=str(root / "sdk"), project_path=str(root / "c"),
                        build_components=["main", core], build_component_info={
                            "main": {"dir": str(root / "c/main")}, core: {"dir": str(root / "arduino")}})

            def check(framework="arduino", **changes):
                (root / "pio/build-options.txt").write_text(f"  'PIOFRAMEWORK': ['{framework}'],\n")
                (root / "idf/project_description.json").write_text(json.dumps({**good, **changes}))
                return entry.check_frameworks(ctx, root)

            self.assertEqual(check()["candidate"], "espidf")
            for change in (dict(target="esp32"), dict(framework="espidf"), dict(app_bin="other.bin"),
                           dict(idf_path=str(root)), dict(project_path=str(root / "pio")),
                           dict(build_components=["main"]), dict(build_components=["main", core, core]),
                           dict(build_component_info={core: {"dir": str(root)}})):
                with self.subTest(change=change), self.assertRaises(ValueError):
                    check(**change)
