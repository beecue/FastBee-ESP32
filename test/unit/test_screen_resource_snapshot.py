"""Exercise final desktop image checks without depending on a board, ELF or LittleFS package."""
import gzip
import io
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

    @staticmethod
    def desktop_filesystem(files=None, declared=None, split=True):
        keys = meter.PANEL_ASSETS if files is None else files
        manifest = dict(resources=list(keys if declared is None else declared), compiledCapabilities=dict(screenPanel=True))
        assets = {f"/www/{key}.gz": dict(rawBytes=10, bytes=1) for key in keys}
        if meter.PANEL_STYLE in keys:
            assets[f"/www/{meter.PANEL_STYLE}.gz"]["bytes"] = 2048
        assets["/www/pages/screen-panel.html.gz"]["bytes"] += 55 * 1024 - sum(a["bytes"] for a in assets.values())
        return dict(assets=assets, **meter.panel_snapshot(assets, manifest, split))

    def test_designer_payload_and_budget_are_required(self):
        fs = self.desktop_filesystem()
        assets = fs["assets"]
        report = dict(environment="esp32s3-F16R8", filesystem=fs, lvglDrawCode=1, meetsF8Reserve=None)
        meter.check_desktop(report)
        self.assertEqual((fs["panelInitial"], fs["panelDeferred"], fs["panel"]), (54272, 2048, 56320))
        missing = dict(assets)
        missing["/www/old/screen-panel.js.gz"] = missing.pop("/www/js/modules/screen-panel.js.gz")
        for item in [dict(environment="esp32s3-F16R0"), dict(lvglDrawCode=0),
                     dict(environment=jc.ENVIRONMENT, filesystem=dict(fs, free=131071)),
                     dict(filesystem=dict(fs, panelDeclared=False)),
                     dict(filesystem=dict(fs, panelDeferred=0)),
                     dict(filesystem=dict(fs, panelInitial=fs["panel"])),
                     dict(filesystem=dict(fs, panel=fs["panel"] + 1)), dict(filesystem=dict(fs, assets=missing))]:
            with self.subTest(item=item), self.assertRaises(ValueError):
                meter.check_desktop(dict(report, **item))
        # Moving one byte from the deferred file to the initial page stays
        # within the total but violates the first-open limit.
        oversized = {path: dict(item) for path, item in assets.items()}
        oversized["/www/pages/screen-panel.html.gz"]["bytes"] += 1
        oversized[f"/www/{meter.PANEL_STYLE}.gz"]["bytes"] -= 1
        with self.assertRaisesRegex(ValueError, "53 KiB"):
            meter.check_desktop(dict(report, filesystem=dict(fs, assets=oversized,
                                                            panelInitial=54273, panelDeferred=2047)))
        # The initial transfer still fits. One additional deferred byte must
        # fail both a stale summary and a correctly recomputed aggregate.
        assets["/www/js/modules/screen-panel-style.js.gz"]["bytes"] += 1
        with self.assertRaisesRegex(ValueError, "byte counts"):
            meter.check_desktop(report)
        fs.update(panel=56321, panelDeferred=2049)
        with self.assertRaisesRegex(ValueError, "55 KiB"):
            meter.check_desktop(report)

    def test_lazy_file_and_manifest_must_agree_with_loader(self):
        initial = meter.PANEL_INITIAL
        full = meter.PANEL_ASSETS
        extra = full | {"js/modules/screen-panel-extra.js"}
        for files, declared, split in [(initial, full, True), (full, initial, True), (initial, initial, True),
                                       (full, full, False), (extra, full, True), (extra, extra, True),
                                       (full, [*full, meter.PANEL_STYLE], True)]:
            with self.subTest(files=files, declared=declared, split=split):
                fs = self.desktop_filesystem(files, declared, split)
                self.assertFalse(fs["panelDeclared"])
                self.assertEqual(fs["panel"], sum(a["bytes"] for a in fs["assets"].values()))
                with self.assertRaisesRegex(ValueError, "Incomplete"):
                    meter.check_desktop(dict(environment="esp32s3-F16R8", filesystem=fs, lvglDrawCode=1))
        fs = self.desktop_filesystem()
        fs["assets"]["/www/js/modules/screen-panel-style.js.gz"]["rawBytes"] = 0
        with self.assertRaisesRegex(ValueError, "Incomplete"):
            meter.check_desktop(dict(environment="esp32s3-F16R8", filesystem=fs, lvglDrawCode=1))

    def test_legacy_and_split_filesystems_use_physical_gzip_lengths(self):
        env = "esp32s3-F16R8"
        for references, present in [(False, False), (True, True), (True, False)]:
            keys = meter.PANEL_ASSETS if present else meter.PANEL_INITIAL
            geometry = b"load('screen-panel-style')" if references else b"inline style editor"
            files = {"/www/" + key + ".gz": gzip.compress(geometry if key == meter.PANEL_GEOMETRY else key.encode())
                     for key in keys | {"index.html", "js/modules/network.js"}}
            files["/www/web-resource-manifest.json"] = json.dumps(dict(
                environment=env, compiledCapabilities=dict(screenPanel=True), resources=[*keys, "index.html"]
            )).encode()
            image = SimpleNamespace(context=SimpleNamespace(), mount=lambda: None, unmount=lambda: None,
                                    used_block_count=1, open=lambda name, mode: io.BytesIO(files[name]),
                                    walk=lambda root: [(root, [], [name[len("/www/"):] for name in files])])
            with self.subTest(references=references, present=present), patch.dict(
                    sys.modules, littlefs=SimpleNamespace(LittleFS=lambda **kwargs: image)):
                fs = meter.web_snapshot(bytes(8192), env)
                initial = sum(len(files["/www/" + key + ".gz"]) for key in meter.PANEL_INITIAL)
                deferred = len(files.get("/www/js/modules/screen-panel-style.js.gz", b""))
                self.assertEqual((fs["panelInitial"], fs["panelDeferred"], fs["panel"]),
                                 (initial, deferred, initial + deferred))
                self.assertEqual(fs["panelDeclared"], references == present)
                if references == present:
                    meter.check_desktop(dict(environment=env, filesystem=fs, lvglDrawCode=1, meetsF8Reserve=None))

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
        fs = self.desktop_filesystem()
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
