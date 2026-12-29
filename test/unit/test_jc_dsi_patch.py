"""JC-only DSI transport deadlines and exact component selection, no hardware."""
import importlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[2]
with patch.object(sys, "path", [str(ROOT / "scripts/idf"), *sys.path]):
    dsi = importlib.import_module("jc_dsi_patch")


class JcDsiPatchTests(unittest.TestCase):
    def setUp(self):
        (ROOT / "tmp").mkdir(exist_ok=True)
        folder = tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-jc-dsi-")
        self.addCleanup(folder.cleanup)
        self.work = Path(folder.name)

    def test_phy_fifo_deadlines_packing_and_partial_transfer_lockout(self):
        cc = shutil.which("gcc") or shutil.which("clang") or shutil.which("g++")
        self.assertIsNotNone(cc, "C11 compiler required")
        binary = self.work / ("jc.exe" if os.name == "nt" else "jc")
        build = subprocess.run([
            cc, "-x", "c", "-std=c11", "-Wall", "-Wextra", "-Werror", f"-I{dsi.PATCH.parent}",
            str(ROOT / "test/unit/cpp/jc_dsi_deadlines.c"), "-o", str(binary)],
            capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=30)
        self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
        run = subprocess.run([str(binary)], capture_output=True, text=True, timeout=10)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def test_fails_closed_before_copy(self):
        with self.assertRaisesRegex(ValueError, "temporary probe"):
            dsi.stage(self.work / "not-the-probe", self.work)
        version = self.work / "version.txt"
        version.write_text("5.5.3", encoding="ascii")
        with self.assertRaisesRegex(ValueError, "5.5.4"):
            dsi.stage(self.work, self.work)
        version.write_text("5.5.4", encoding="ascii")
        with self.assertRaisesRegex(ValueError, "esp_lcd inputs"):
            dsi.stage(self.work, self.work)
        self.assertFalse((self.work / dsi.COMPONENT).exists())

    def test_staged_driver_and_build_selection(self):
        core = Path(os.environ.get("PLATFORMIO_CORE_DIR") or Path.home() / ".platformio")
        idf = core / "packages/framework-espidf"
        if not (idf / "version.txt").is_file():
            self.skipTest("ESP-IDF 5.5.4 component source is not installed")
        original = dsi._originals(idf)
        hashes = dsi.stage(self.work, idf)
        self.assertEqual(original, dsi._originals(idf))
        dest = self.work / dsi.COMPONENT
        with self.assertRaises(FileExistsError):
            dsi.stage(self.work, idf)
        bus = (dest / dsi.BUS).read_text(encoding="utf-8")
        io = (dest / dsi.DBI).read_text(encoding="utf-8")
        dpi = (dest / dsi.DPI).read_text(encoding="utf-8")
        self.assertNotIn("while (!mipi_dsi_phy", bus)
        self.assertIn("ESP_GOTO_ON_ERROR(jc_dsi_wait_phy(dsi_bus, num_data_lanes), err", bus)
        self.assertIn("esp_lcd_del_dsi_bus(dsi_bus);", bus)
        self.assertLess(bus.index("mipi_dsi_hal_deinit"), bus.index("mipi_dsi_ll_enable_phy_pllref_clock(bus_id, false)"))
        self.assertNotIn("mipi_dsi_hal_host_gen_", io)
        self.assertIn("return ESP_ERR_NOT_SUPPORTED;", io)
        self.assertIn("return jc_dsi_write(", io)
        self.assertLess(dpi.index("jc_dsi_begin_scan"), dpi.index("dw_gdma_channel_enable_ctrl(dma_chan, true)"))
        self.assertEqual((dest / "dsi" / dsi.PATCH.name).read_bytes(), dsi.PATCH.read_bytes())
        build = self.work / "build"
        build.mkdir()
        info = {"target": "esp32p4", "build_components": ["esp_lcd"],
                "build_component_info": {"esp_lcd": {"dir": str(dest)}}}
        commands = [{"file": str(dest / rel)} for rel in (dsi.BUS, dsi.DBI, dsi.DPI)]

        def verify():
            (build / "project_description.json").write_text(json.dumps(info), encoding="utf-8")
            (build / "compile_commands.json").write_text(json.dumps(commands), encoding="utf-8")
            dsi.verify(self.work, idf, hashes)

        verify()
        info["target"] = "esp32s3"
        with self.assertRaisesRegex(ValueError, "component"):
            verify()
        info["target"] = "esp32p4"
        commands.append(commands[0])
        with self.assertRaisesRegex(ValueError, "compile source"):
            verify()
        commands.pop()
        commands[0] = {"file": str(idf / dsi.COMPONENT / dsi.BUS)}
        with self.assertRaisesRegex(ValueError, "compile source"):
            verify()
        commands[0] = {"file": str(dest / dsi.BUS)}
        (dest / dsi.BUS).write_bytes(original[dsi.BUS])
        with self.assertRaisesRegex(ValueError, "source mismatch"):
            verify()


if __name__ == "__main__":
    unittest.main()
