"""Exercise final desktop image checks without depending on a board, ELF or LittleFS package."""
import json
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/idf"))
try:
    import jc1060_fit as layout
    import jc1060_slot as slot
    import probe_jc1060 as jc
    import resource_snapshot as meter
finally:
    sys.path.pop(0)


class ScreenResourceSnapshotTests(unittest.TestCase):
    def setUp(self):
        (ROOT / "tmp").mkdir(exist_ok=True)
        tmp = tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-screen-resources-")
        self.addCleanup(tmp.cleanup)
        self.folder = Path(tmp.name)

    def test_linked_drawing_excludes_pool_discarded_objects_and_aliases(self):
        class Symbol(dict):
            def __init__(self, name, addr, section=0, kind="STT_FUNC"):
                super().__init__(st_value=addr, st_shndx=section, st_size=8, st_info={"type": kind})
                self.name = name

        symbols = [Symbol("fastbee_lv_pool", 20, kind="STT_OBJECT"),
                   Symbol("lv_draw_rect", 30, section="SHN_UNDEF"),
                   Symbol("lv_draw_rect", 32, section=1),
                   Symbol("lv_draw_cache", 40, kind="STT_OBJECT")]
        table = SimpleNamespace(iter_symbols=lambda: iter(symbols))
        elf = SimpleNamespace(get_section_by_name=lambda name: table,
                              iter_sections=lambda: iter([SimpleNamespace(name=".flash.text")]))
        sections = {".flash.text": (16, 256)}
        groups, draw = meter.symbol_groups(elf, sections)
        self.assertEqual((groups["lvgl"], draw), (16, 0))
        symbols.extend([Symbol("lv_draw_rect", 50), Symbol("lv_draw_alias", 50)])
        groups, draw = meter.symbol_groups(elf, sections)
        self.assertEqual((groups["lvgl"], draw), (24, 8))

    def test_designer_payload_and_budget_are_required(self):
        assets = {f"/www/{key}.gz": dict(rawBytes=1) for key in meter.PANEL_ASSETS}
        fs = dict(panel=55 * 1024, panelDeclared=True, assets=assets)
        report = dict(environment="esp32s3-F16R8", filesystem=fs, lvglDrawCode=1, meetsF8Reserve=None)
        meter.check_desktop(report)
        missing = dict(assets)
        missing["/www/old/screen-panel.js.gz"] = missing.pop("/www/js/modules/screen-panel.js.gz")
        for item in [dict(environment="esp32s3-F16R0"), dict(lvglDrawCode=0),
                     dict(environment=jc.ENVIRONMENT, filesystem=dict(fs, free=131071)),
                     dict(filesystem=dict(fs, panelDeclared=False)),
                     dict(filesystem=dict(fs, panel=fs["panel"] + 1)), dict(filesystem=dict(fs, assets=missing))]:
            with self.subTest(item=item), self.assertRaises(ValueError):
                meter.check_desktop(dict(report, **item))

    def test_two_ota_slots_reject_bad_factory_and_one_byte_over_reserve(self):
        env = "esp32s3-F8R8"
        parts = {"nvs": (1, 2, 0x9000, 0x5000), "otadata": (1, 0, 0xe000, 0x2000),
                 "app0": (0, 16, 0x10000, 0x3a0000), "app1": (0, 17, 0x3b0000, 0x3a0000),
                 "spiffs": (1, 130, 0x750000, 0xb0000)}
        offsets = {"bootloader.bin": 0, "partitions.bin": 0x8000, "boot_app0.bin": 0xe000,
                   "firmware.bin": 0x10000, "littlefs.bin": 0x750000}
        images = dict.fromkeys(offsets, b"x")
        images.update({"littlefs.bin": bytes(0xb0000), "partitions.bin": layout.table(parts)})
        (self.folder / "manifest.json").write_text(json.dumps(dict(environment=env)))
        for name in ("firmware.elf", "firmware.map"):
            (self.folder / name).write_bytes(b"fixture")
        merged = self.folder / "factory-with-fs.bin"
        assets = {f"/www/{key}.gz": dict(rawBytes=1) for key in meter.PANEL_ASSETS}
        fs = dict(panelDeclared=True, assets=assets, panel=1)
        with patch.object(meter, "linked_profile", return_value={"lvglDrawCode": 1}), \
                patch.object(meter, "image_header"), patch.object(meter, "web_snapshot", return_value=fs):
            for extra in (0, 1):
                images["firmware.bin"] = bytes(0x3a0000 - 131072 + extra)
                for name, data in images.items():
                    (self.folder / name).write_bytes(data)
                merged.write_bytes(meter.factory_image(8 << 20, offsets, images))
                report = meter.snapshot(self.folder, env)
                self.assertEqual((report["slots"], report["free"]), (2, 131072 - extra))
                if extra:
                    with self.assertRaisesRegex(ValueError, "128 KiB"):
                        meter.check_desktop(report)
                else:
                    meter.check_desktop(report)
            (self.folder / "bootloader.bin").write_bytes(b"y")
            with self.assertRaisesRegex(ValueError, "Factory image"):
                meter.snapshot(self.folder, env)

    def test_jc_private_slot_identity_padding_and_filesystem_receipt(self):
        app, fs = b"app", bytes(layout.PLAN["spiffs"][3])
        elf = self.folder / jc.ELF
        elf.write_bytes(b"elf")
        elf.with_suffix(".map").write_bytes(b"map")
        elf.with_suffix(".bin").write_bytes(app)
        usage = dict(free=len(fs) - 4096, allocated=4096)
        header = dict(mode="dio", frequencyMHz="80", chipRevision=dict(minFull=301, maxFull=399))
        with patch.object(slot, "image_header", return_value=header), patch.object(slot, "boot_layout", return_value={}), \
                patch.object(meter, "linked_profile", return_value={}), patch.object(meter, "web_snapshot", return_value=usage):
            blob, info = slot.pack(app, fs, meter.entry.sha(elf))
            receipt = dict(environment=jc.ENVIRONMENT, board=jc.PROFILE, rev=302,
                           web=dict(sha256=info["fsSha"], **usage), **info)
            path, data = self.folder / "slot.json", self.folder / "jc-v3.factory-slot"
            path.write_text(json.dumps(receipt))
            data.write_bytes(blob)
            report = meter.jc_snapshot(self.folder, self.folder)
            self.assertEqual((report["slots"], report["free"]), (1, 0x580000 - len(app)))
            self.assertEqual(report["appSectorSlack"], 0x580000 - 4096)
            for change in (dict(rev=301), dict(board="other"), dict(slotSha="old"),
                           dict(web=dict(receipt["web"], free=0))):
                path.write_text(json.dumps(dict(receipt, **change)))
                with self.subTest(change=change), self.assertRaises(ValueError):
                    meter.jc_snapshot(self.folder, self.folder)
            path.write_text(json.dumps(receipt))
            with data.open("r+b") as stream:
                stream.seek(len(app))
                stream.write(b"x")
            with self.assertRaisesRegex(ValueError, "JC slot"):
                meter.jc_snapshot(self.folder, self.folder)
