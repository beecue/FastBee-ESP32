"""P4 application selection, syntax-only, inventory and ELF contracts."""
import importlib.util
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[2]
IDF = ROOT / "scripts/idf"
with patch.object(sys, "path", [str(IDF), *sys.path]):
    spec = importlib.util.spec_from_file_location("probe_p4_application", IDF / "probe_p4_application.py")
    probe = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(probe)


class P4ApplicationTests(unittest.TestCase):
    def test_hiwonder_driver_revision_cannot_select_partitions(self):
        with patch.object(sys, "path", [str(IDF), *sys.path]):
            settings = probe.driver_settings(103)
            self.assertEqual(settings["ESP32P4_SELECTS_REV_LESS_V3"], "y")
            self.assertEqual(settings["ESP32P4_REV_MIN_100"], "y")
            self.assertEqual(settings["ESPTOOLPY_FLASHFREQ_40M"], "y")
            self.assertEqual(settings["ESPTOOLPY_FLASHFREQ_80M"], "n")
            self.assertFalse(any(key.startswith("PARTITION_") for key in settings))
            self.assertEqual(probe.driver_settings(301)["ESP32P4_SELECTS_REV_LESS_V3"], "n")
            with self.assertRaises(ValueError):
                probe.driver_settings(200)
            self.assertEqual(probe.host.ARDUINO["ESPTOOLPY_FLASHFREQ_80M"], "y")

    def test_driver_receipt_checks_actual_camera_flags(self):
        source = ROOT / "src/core/BoardProfile.cpp"
        flags = probe.options((ROOT / "platformio.ini").read_text(encoding="utf-8-sig"))
        for options in (flags, probe.syntax_flags(flags)):
            def check(args):
                probe.check_commands([dict(file=str(source), command=" ".join(args))], [source], options)
            check(options)
            for bad in (options[:-1], options + ["-DFASTBEE_ENABLE_CAMERA=0"],
                        options + ["-DFASTBEE_BOARD_JC1060P470C=1"], options + ["-UFASTBEE_ENABLE_CAMERA"],
                        options + ["-DFASTBEE_CAMERA_PROFILE_VERIFIED=1"], options + ["-fsyntax-only"]):
                with self.assertRaisesRegex(ValueError, "compile options"):
                    check(bad)

    def test_driver_proof_rejects_nonloaded_and_nonexecutable_symbols(self):
        from p4_driver_proof import definition

        class Record(dict):
            name = "fixture"

        sym = Record(st_info={"type": "STT_FUNC"}, st_value=0x4100, st_size=16)
        section = Record(sh_type="SHT_PROGBITS", sh_flags=6, sh_addr=0x4100, sh_size=16)
        loads = [(0x4000, 0x110, 5)]
        self.assertEqual(definition(sym, section, loads)["size"], 16)
        for change in (dict(st_size=0), dict(st_value=0x40ff), dict(st_size=17),
                       dict(st_info={"type": "STT_NOTYPE"})):
            self.assertIsNone(definition(Record(sym, **change), section, loads))
        for change in (dict(sh_type="SHT_NOBITS"), dict(sh_flags=2), dict(sh_flags=4)):
            self.assertIsNone(definition(sym, Record(section, **change), loads))
        for bad in ([], [(0x4000, 0x10f, 5)], [(0x4000, 0x110, 4)]):
            self.assertIsNone(definition(sym, section, bad))

    def test_gc2145_control_requires_sdk_without_fastbee_camera(self):
        sdk = "40000100 T gc2145_detect\n"
        with patch.object(probe, "verify_elf") as check, patch.object(probe, "witness"), \
                patch.object(probe.entry, "sha", return_value="test"):
            for extra in ("fastbee_camera_link_probe", "_ZL8csiProbe", "_ZL13endpointProbe",
                          "_ZN8CameraDriverI", "_ZN14CameraPlatformI", "gc2145_detect_extra"):
                check.return_value = ("" if extra.startswith("gc") else sdk) + "40000200 T " + extra + "\n"
                with self.assertRaises(ValueError):
                    probe.link_proof(Path("candidate"), {}, {}, False)
            check.return_value = sdk
            self.assertEqual(probe.link_proof(Path("candidate"), {}, {}, False)["elfSha256"], "test")

    def test_dormant_camera_symbols_and_model_pins(self):
        source = probe.component_source()
        self.assertNotIn("app_main()", source)
        self.assertNotIn("PROFILE_VERIFIED", source)
        self.assertIn("void fastbee_camera_link_probe()", source)
        self.assertIn("virtual uint8_t* reserveCapture(size_t, size_t) = 0;", source)
        self.assertIn("virtual bool releaseCapture() = 0;", source)
        names = ["app_main", "_Z5setupv", "_Z4loopv", "__wrap_dns_clear_cache", "esp_hosted_init",
                 "fastbee_camera_link_probe", "esp_video_init", "esp_h264_enc_hw_new",
                 "_ZL8csiProbe", "_ZL13endpointProbe"]
        with patch.object(probe.subprocess, "check_output") as nm, patch.object(
                probe.subprocess, "run") as run, patch.object(probe.entry, "sha", return_value="test"):
            for missing in names[5:]:
                nm.return_value = "".join(f"40000000 T {name}\n" for name in names if name != missing)
                with self.assertRaisesRegex(ValueError, "Missing P4"):
                    probe.verify_elf({"compiler_bin": Path("tools")}, Path("candidate"), {}, True)
            run.assert_not_called()
        camera = probe.probe_camera
        lock = {"dependencies": {k: {"version": version, "component_hash": digest}
                                 for k, (version, digest) in camera.MODEL_PINS.items()}}
        settings = [f"CONFIG_{k}=y" for k in camera.MODEL_SETTINGS]
        camera.check_model(lock, settings)
        with self.assertRaises(ValueError):
            camera.check_model(lock, settings[:-1])
        lock["dependencies"]["espressif/pedestrian_detect"]["component_hash"] = "0" * 64
        with self.assertRaisesRegex(ValueError, "Unexpected model"):
            camera.check_model(lock, settings)

    def test_model_link_needs_exact_symbols_and_loadable_model_bytes(self):
        symbols = "40000000 T fastbee_pedestrian_probe\n40000100 T PedestrianDetect::load_model()\n"
        check = probe.probe_camera.check_model_link
        with tempfile.TemporaryDirectory(prefix="fastbee-p4-model-") as name:
            root = Path(name)
            model = root / "pedestrian_detect_pico_s8_v1.espdl"
            model.write_bytes(b"fixture")
            with self.assertRaisesRegex(ValueError, "loadable"):
                check(symbols, root, [b"other"])
            with self.assertRaisesRegex(ValueError, "adapter"):
                check(symbols.replace("_probe", "_probe_extra"), root, [b"fixture"])
            self.assertEqual(check(symbols, root, [b"", b"_fixture_"]), probe.entry.sha(model))
            (root / "pico_s8_v1.espdl").write_bytes(b"fixture")
            with self.assertRaisesRegex(ValueError, "ambiguous"):
                check(symbols, root, [b"fixture"])

    def test_elf_requires_main_and_hosted_before_section_report(self):
        names = ("app_main", "_Z5setupv", "_Z4loopv", "__wrap_dns_clear_cache", "esp_hosted_init")
        symbols = "".join(f"40000000 T {name}\n" for name in names)
        with patch.object(probe.subprocess, "check_output") as nm, patch.object(
                probe.subprocess, "run") as run, patch.object(probe.entry, "sha", return_value="test"):
            tools = {"compiler_bin": Path("tools")}
            for name in names:
                nm.return_value = symbols.replace(name, "missing")
                with self.assertRaisesRegex(ValueError, "Missing P4 application symbol"):
                    probe.verify_elf(tools, Path("candidate"), {})
            run.assert_not_called()
            nm.return_value = symbols
            with patch("builtins.print"):
                probe.verify_elf(tools, Path("candidate"), {})
            command = run.call_args.args[0]
            self.assertEqual(command[0].stem, "riscv32-esp-elf-size")
            self.assertEqual(command[1:], ["-A", "fastbee_p4_objects.elf"])
            self.assertTrue(run.call_args.kwargs["check"])

    def test_p4_atomic_codegen_rejects_fallback(self):
        fixture = {"retiring": "lbu", "retire": "sb", "resetFlag": "sb", "readWord": "lw",
                   "clearWord": "amoswap.w", "claim": "lr.w\n sc.w", "advance": "lr.w\n sc.w",
                   "releaseWord": "amoadd.w"}
        assembly = "".join(f"{name}:\n {op} a1,0(a0)\n .size {name},.-{name}\n"
                           for name, op in fixture.items())
        probe.probe_p4_atomic.check(assembly)
        for bad in ("call __atomic_load_1", "tail critical_enter", "call locking_helper", "nop"):
            with self.assertRaises(ValueError):
                probe.probe_p4_atomic.check(assembly.replace("lbu", bad))

    def test_shared_application_flags(self):
        ini = (ROOT / "platformio.ini").read_text(encoding="utf-8-sig")
        options = probe.options(ini)
        for feature in ("WEB_SERVER", "MQTT", "MODBUS", "PERIPH_EXEC"):
            self.assertIn("-DFASTBEE_ENABLE_" + feature + "=1", options)
        for feature in ("CAMERA", "CAMERA_PERSON", "SCREEN_PANEL", "ETHERNET", "CELLULAR", "OTA"):
            self.assertIn("-DFASTBEE_ENABLE_" + feature + "=0", options)
            self.assertNotIn("-DFASTBEE_ENABLE_" + feature + "=1", options)
        self.assertIn("-DFASTBEE_BOARD_HIWONDER_P4C5_CAM=1", options)
        with self.assertRaises(ValueError):
            probe.options(ini.replace("-DFASTBEE_ENABLE_CAMERA=0", "-DFASTBEE_ENABLE_CAMERA=1"))

    def test_every_translation_unit_exactly_once(self):
        files = probe.units(ROOT / "src")
        self.assertIn(ROOT / "src/screen/RgbPanelDriver.c", files)
        self.assertIn(ROOT / "src/core/PeripheralManagerPersistence.cpp", files)
        db = [{"file": str(path)} for path in files]
        probe.check_inventory(db, files)
        with self.assertRaises(ValueError):
            probe.check_inventory(db[1:], files)
        with self.assertRaises(ValueError):
            probe.check_inventory(db + db[:1], files)

    def test_synthetic_camera_cannot_link(self):
        flags = probe.options((ROOT / "platformio.ini").read_text(encoding="utf-8-sig"))
        syntax = probe.syntax_flags(flags)
        self.assertIn("-fsyntax-only", syntax)
        self.assertIn("-DFASTBEE_ENABLE_CAMERA=1", syntax)
        self.assertNotIn("-DFASTBEE_ENABLE_CAMERA=0", syntax)
        self.assertIn("-DFASTBEE_ENABLE_CAMERA=0", flags)
        self.assertFalse(any("PROFILE_VERIFIED" in flag for flag in flags))
        with self.assertRaisesRegex(ValueError, "forbidden"):
            probe.prepare(None, None, None, [], [], elf=True, camera_syntax=True)
        source = ROOT / "src/main.cpp"
        output = "esp-idf/main/CMakeFiles/__idf_main.dir/main.cpp.obj"
        row = dict(file=str(source), output=output, command=" ".join(syntax))
        self.assertEqual(probe.syntax_targets([row], [source]), [output])
        for overrides in (dict(command=" ".join(flags)), dict(output="fastbee_p4_objects.elf"),
                          dict(output=output.replace("main.cpp", "../other.cpp"))):
            with self.assertRaises(ValueError):
                probe.syntax_targets([{**row, **overrides}], [source])

    def test_third_party_arduino_layouts(self):
        with tempfile.TemporaryDirectory(prefix="fastbee-p4-layout-") as name:
            path = Path(name)
            for rel in ("Legacy/Old.cpp", "Legacy/examples/demo.cpp", "New/src/sub/driver.c", "New/src/header.h"):
                dest = path / rel
                dest.parent.mkdir(parents=True, exist_ok=True)
                dest.touch()
            folders = [path / "Legacy", path / "New/src"]
            self.assertEqual(probe.third_party(folders), [path / "Legacy/Old.cpp", path / "New/src/sub/driver.c"])
            with self.assertRaises(ValueError):
                probe.third_party(folders * 2)
            with self.assertRaisesRegex(ValueError, "missing or ambiguous"):
                probe.stage_onewire(path, [])

    def test_header_versions_fail_closed(self):
        with tempfile.TemporaryDirectory(prefix="fastbee-p4-app-") as name:
            directory = Path(name)
            (directory / "PubSubClient").mkdir()
            (directory / "PubSubClient/library.properties").write_text("version=2.7\n", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "PubSubClient"):
                probe.library_headers(directory, ["knolleary/PubSubClient@2.8.0"])


if __name__ == "__main__":
    unittest.main()
