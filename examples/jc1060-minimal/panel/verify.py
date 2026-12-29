"""Host checks, offline ELF admission and factory recovery for JC T04/T05."""
import hashlib
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

from build_panel import PANEL, ROOT, STAGES, base, directory, entry, inputs, PREFLIGHT
from audit import baseline, settings, symbols
from compare_sdk import header
from preservation import image_info, rehearse, require
from test_preservation import cases


def save_preview(raw, path):
    """Serialize the actual little-endian RGB565 output of the C++ test renderer."""
    require(len(raw) == 1024 * 600 * 2, "Unexpected frame length")
    def chunk(tag, body):
        return struct.pack(">I", len(body)) + tag + body + struct.pack(">I", zlib.crc32(tag+body))
    rgb = bytearray()
    for i, (p,) in enumerate(struct.iter_unpack("<H", raw)):
        if i % 1024 == 0:
            rgb.append(0)
        rgb.extend(((p >> 11)*255//31, ((p >> 5) & 63)*255//63, (p & 31)*255//31))
    data = struct.pack(">IIBBBBB", 1024, 600, 8, 2, 0, 0, 0)
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", data) +
                     chunk(b"IDAT", zlib.compress(rgb, 9)) + chunk(b"IEND", b""))


def host(dest):
    cc = shutil.which("g++") or shutil.which("clang++")
    require(cc, "Host C++17 compiler required")
    with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-jc-chart-") as temp:
        # Stand-ins for the IDF headers used only by test/hardware.cpp.
        stub = Path(temp) / "test"
        for name in ("driver/gpio.h", "driver/ledc.h", "driver/i2c_master.h", "esp_cache.h", "esp_check.h",
                     "esp_heap_caps.h", "esp_lcd_mipi_dsi.h", "esp_lcd_panel_io.h", "esp_lcd_panel_ops.h",
                     "esp_ldo_regulator.h", "freertos/FreeRTOS.h", "freertos/semphr.h", "freertos/task.h",
                     "esp_err.h", "esp_timer.h"):
            (stub / name).parent.mkdir(parents=True, exist_ok=True)
            (stub / name).touch()
        with (dest / "host.log").open("xb") as log:
            for name in ("check", "hardware"):
                target = Path(temp) / (name + ".exe")
                cmd = [cc, "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror",
                       "-I", stub, "-I", ROOT / "include", "-I", ROOT / "src", "-I", PANEL / "main",
                       PANEL / "test" / (name + ".cpp"), "-o", target]
                for argv in (cmd, [target]):
                    subprocess.run(argv, cwd=temp, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=90)
            subprocess.run([sys.executable, "-B", "-m", "unittest", "-v", "test.unit.test_jc_dsi_patch"],
                           cwd=ROOT, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=90)
        require("skipped" not in (dest / "host.log").read_text(encoding="utf-8"), "DSI test skipped")
        save_preview((Path(temp) / "chart.rgb565").read_bytes(), dest / "chart.png")


def inspect(out, stage, receipt, blob):
    elf = out / (receipt["project"] + ".elf")
    linked = symbols(elf)
    require(linked.get("esp_app_desc") == struct.unpack_from("<I", blob, 24)[0] and "app_main" in linked and
            any("getCompiledBoardProfile" in s for s in linked) and any("findBoardPin" in s for s in linked),
            "Missing T03 preflight or application descriptor")
    objects = {"BoardProfile", "entry", "display"} | ({"touch"} if stage == "T05" else set())
    app = set()
    for obj in objects:
        app.update(symbols(out / (obj + ".cpp.obj"), True))
    required = {"esp_chip_info", "esp_flash_get_physical_size", "esp_psram_get_size", "esp_partition_find",
                "spi_flash_cache2phys", "esp_lcd_new_dsi_bus", "esp_lcd_new_panel_dpi", "esp_cache_msync",
                "esp_lcd_dpi_panel_register_event_callbacks", "esp_lcd_panel_io_tx_param", "esp_lcd_panel_init",
                "ledc_timer_config", "ledc_set_duty_and_update", "ledc_stop", "esp_ldo_acquire_channel",
                "esp_ldo_release_channel", "esp_lcd_panel_del", "esp_lcd_del_dsi_bus"}
    require(required <= app, "Missing display or startup calls " + str(sorted(required - app)))
    touch = {"i2c_new_master_bus", "i2c_master_transmit_receive", "i2c_master_transmit", "i2c_del_master_bus"}
    require(touch <= app if stage == "T05" else not (app & touch), "Unexpected touch linkage")
    forbidden = ("nvs_flash_", "nvs_set_", "nvs_commit", "nvs_erase_", "esp_partition_write",
                 "esp_partition_erase", "esp_vfs_spiffs_register", "esp_vfs_littlefs_register",
                 "esp_ota_", "esp_wifi_init", "esp_hosted_init", "initArduino")
    bad = {s for s in app | linked.keys() if s.startswith(forbidden)} - {"esp_ota_get_running_partition"}
    require(not bad, "Unexpected SDK storage/network functions " + str(sorted(bad)))
    require(not any(s.startswith(("esp_flash_write", "esp_flash_erase", "spi_flash_write", "spi_flash_erase",
                                  "esp_rom_spiflash_", "esp_efuse_", "esp_lcd_panel_io_rx_param"))
                    for s in app), "Unsafe direct application dependency")
    sources = set()
    for row in entry.read(out / "compile_commands.json"):
        command = row["command"].replace("\\", "/")
        if "CMakeFiles/__idf_main.dir/" in command:
            require({"-DJC_STAGE=" + stage[-1], "-DFASTBEE_BOARD_JC1060P470C=1", "-DFASTBEE_ENABLE_AUDIO=0",
                     "-DFASTBEE_ENABLE_CAMERA=0", "-DFASTBEE_ENABLE_SCREEN_UI=0",
                     "-DFASTBEE_BOARD_HIWONDER_P4C5_CAM=0"} <= set(command.split()), "Wrong flags")
            sources.add(Path(row["file"]).stem)
    require(sources == objects, "Unexpected compilation inventory")
    return dict(applicationImports=sorted(app), sources=sorted(sources), sdkOta=sorted(
        s for s in linked if s.startswith("esp_ota_")))


def check(out, stage, reads, identity, dest):
    receipt = entry.read(out / "build.json")
    require(receipt["written"] is False and receipt["release"] is False and receipt["idf"] == "5.5.4",
            "Unexpected build receipt")
    before = entry.read(out / "inputs.json")
    entry.validate_inputs(before, base.inputs() if stage == "T03" else inputs())
    require(receipt["inputs"] == entry.digest(before), "Build input mismatch")
    entry.verify_files(out, receipt["files"])
    name = "fastbee-jc-" + stage.lower()
    blob = (out / (name + ".bin")).read_bytes()
    table = (out / "partition-table.bin").read_bytes()
    elf_hash = receipt["files"][name + ".elf"]
    info = image_info(blob, elf_hash, stage)
    settings(out / "sdkconfig.h", info)
    checks = {}
    if stage != "T03":
        staged = entry.read(out / "staged.json")
        require(receipt["stage"] == stage and receipt["project"] == name and
                receipt["staged"] == entry.digest(staged), "Staged source mismatch")
        require(header(out / "sdkconfig.h")["CONFIG_FREERTOS_HZ"] == "1000", "Wrong DSI scheduler")
        guard = (base.HERE / "main/startup.cpp").read_bytes().partition(PREFLIGHT.encode())[0]
        require(staged["main/t03_check.inc"] == hashlib.sha256(guard).hexdigest(), "Preflight changed")
        checks = inspect(out, stage, receipt, blob)
    result = rehearse(*reads, table, blob, elf_hash, stage)
    require(result["factoryEfuseHeader"] == [0, 199] and info["efuseBlockRevision"] ==
            dict(minFull=0, maxFull=199), "Unexpected eFuse revision range")
    with (dest / (stage + ".log")).open("x", encoding="utf8") as stream:
        suite = cases(*reads, table, blob, elf_hash, identity, stage)
        test = unittest.TextTestRunner(stream=stream, verbosity=2).run(suite)
    require(test.wasSuccessful() and test.testsRun >= 15 and not test.skipped, "Preservation regression")
    entry.verify_files(out, receipt["files"])
    return dict(**result, **checks, tests=test.testsRun, elfSha256=elf_hash, stage=stage,
                inputs=receipt["inputs"], dsi=receipt.get("dsi"), tableSha256=entry.sha(out / "partition-table.bin"))


def verify(run, source):
    entry.require_lock()
    entry.check_python()
    out = directory(run)
    dest = out / ("audit-" + entry.stamp())
    dest.mkdir()
    print("Evidence", dest.relative_to(ROOT), flush=True)
    files = [PANEL / "verify.py", PANEL / "test/check.cpp", PANEL / "test/hardware.cpp",
             ROOT / "test/unit/test_jc_dsi_patch.py",
             ROOT / "test/unit/cpp/jc_dsi_deadlines.c",
             *(base.HERE / n for n in ("audit.py", "preservation.py", "test_preservation.py")),
             *(entry.HERE / n for n in ("jc1060_layout.py", "p4_firmware.py", "compare_images.py", "compare_sdk.py"))]
    before = {**inputs(), **{p.relative_to(ROOT).as_posix(): entry.sha(p) for p in files}}
    entry.save(dest / "inputs.json", before)
    host(dest)
    data = baseline(source)
    identity = entry.read(directory(source) / "ram/result.json")
    items = {}
    for stage in ("T03", *STAGES):
        build = directory("jc1060-20261227-1511") if stage == "T03" else out / stage
        items[stage] = check(build, stage, data, identity, dest)
        print(stage, items[stage]["firmware"]["bytes"], items[stage]["eraseEndExclusive"], flush=True)
    require(items["T04"]["inputs"] == items["T05"]["inputs"] and
            items["T04"]["dsi"] == items["T05"]["dsi"], "Different panel sources")
    for field in ("tableSha256", "rollbackSha256"):
        require(len({item[field] for item in items.values()}) == 1, "Inconsistent " + field)
    entry.verify_files(ROOT, before)
    entry.require_lock()
    entry.save(dest / "report.json", dict(inputs=entry.digest(before), stages=items, baseline=source,
               host="PASS", previewSha256=entry.sha(dest / "chart.png"), writeAllowed=False, hardware="NOT_RUN"))
    print("JC panel offline checks passed")


if __name__ == "__main__":
    verify(*sys.argv[1:])
