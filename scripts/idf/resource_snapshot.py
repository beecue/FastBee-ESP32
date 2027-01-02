"""Offline size report for a frozen, validated FastBee application and filesystem."""
import argparse
from collections import Counter
import gzip
import hashlib
import json
from pathlib import Path
import re

import entry
from compare_elf import memory_layout, linked_members
from compare_images import check_layout, decode_partitions, factory_image, image_header


# First visit to the designer, separate from device Web boot. Older firmware
# contains all style tools here. A split build must also ship its lazy module.
PANEL_GEOMETRY = "js/modules/screen-panel-geometry.js"
PANEL_STYLE = "js/modules/screen-panel-style.js"
PANEL_INITIAL = {"pages/screen-panel.html", "css/screen-panel.css", "js/modules/screen-panel.js",
                 PANEL_GEOMETRY, "js/modules/screen-panel-model.js"}
PANEL_ASSETS = PANEL_INITIAL | {PANEL_STYLE}
PANEL_BYTES = 55 * 1024


def panel_payload(web):
    # Include unexpected designer chunks in the total even when unlisted.
    # Reject them at the gate until their loading phase has been reviewed.
    return {key[len("/www/"):-3]: asset for key, asset in web.items()
            if key.startswith("/www/") and key.endswith(".gz") and key.rsplit("/", 1)[-1].startswith("screen-panel")}


def panel_snapshot(web, manifest, split):
    expected = PANEL_ASSETS if split else PANEL_INITIAL
    resources = manifest.get("resources", [])
    if not isinstance(resources, list) or not all(isinstance(key, str) for key in resources):
        raise ValueError("Invalid Web resource manifest")
    declared = [key for key in resources if key.rsplit("/", 1)[-1].startswith("screen-panel")]
    assets = panel_payload(web)
    complete = (manifest.get("compiledCapabilities", {}).get("screenPanel") is True
                and len(declared) == len(expected) and set(declared) == assets.keys() == expected
                and all(item["bytes"] and item["rawBytes"] for item in assets.values()))
    initial = sum(asset["bytes"] for key, asset in assets.items() if key in PANEL_INITIAL)
    total = sum(asset["bytes"] for asset in assets.values())
    return dict(panelInitial=initial, panelDeferred=total - initial, panel=total, panelDeclared=complete)


def web_snapshot(image, env):
    from littlefs import LittleFS
    fs = LittleFS(block_size=4096, block_count=len(image) // 4096, mount=False)
    fs.context.buffer = bytearray(image)
    fs.mount()
    try:
        web = {}
        split = False
        for root, _, names in fs.walk("/www"):
            for name in names:
                key = root.rstrip("/") + "/" + name
                with fs.open(key, "rb") as handle:
                    payload = handle.read()
                if key.endswith(".gz"):
                    contents = gzip.decompress(payload)
                elif key in {"/www/web-resource-manifest.json", "/www/assets/favicon.ico", "/www/assets/logo.png"}:
                    contents = payload
                else:
                    raise ValueError("Unexpected published asset " + key)
                if key == f"/www/{PANEL_GEOMETRY}.gz":
                    # A dangling import must not pass as an intact five-file image
                    # if both the lazy file and its manifest entry are missing.
                    split = b"screen-panel-style" in contents
                web[key] = {"bytes": len(payload), "rawBytes": len(contents),
                            "sha256": hashlib.sha256(contents).hexdigest()}
        with fs.open("/www/web-resource-manifest.json", "rb") as stream:
            manifest = json.loads(stream.read())
        if manifest["environment"] != env or "/www/index.html.gz" not in web:
            raise ValueError("Web environment mismatch")
        allocated = fs.used_block_count * 4096
        return dict(capacity=len(image), allocated=allocated, free=len(image) - allocated,
                    **panel_snapshot(web, manifest, split),
                    gzip=sum(v["bytes"] for k, v in web.items() if k.endswith(".gz")),
                    web=sum(v["bytes"] for v in web.values()), assets=web)
    finally:
        fs.unmount()


def symbol_groups(elf, sections):
    # An indicative subset of final symbols. Ignore aliases with the same
    # section and address. LTO inlining and pooled strings prevent attribution
    # of the complete binary to individual source files.
    groups = Counter()
    seen = set()
    draw_code = 0
    matches = {
        "lvgl": r"^_?lv_|LvglDesktop|^fastbee_lv_pool",
        "p4": r"esp_video_|esp_hosted_|esp_h264_|esp_lcd_new_panel_ek79007|WaveshareP4Touch7B",
        "xpt": r"Xpt2046|XPT2046|xpt2046",
        "fonts": r"u8g2_font|FontData|BitmapFont|font_data|FontRenderer|ScreenFont",
        "screen": r"ScreenPanel|StripeRenderer|TouchBackend|DisplayBackend|ScreenRuntime",
        "network": r"NetworkManager|SerialProvisioningService",
        "mqtt": r"Mqtt|MQTT",
        "modbus": r"Modbus",
        "tls": r"mbedtls_|esp_tls_",
    }
    table = elf.get_section_by_name(".symtab")
    if not table:
        raise ValueError("An unstripped ELF is required")
    section_ids = {i: part.name for i, part in enumerate(elf.iter_sections()) if part.name in sections}
    for symbol in table.iter_symbols():
        sid = symbol["st_shndx"]
        address = (sid, symbol["st_value"])
        if sid not in section_ids or not symbol["st_size"] or address in seen:
            continue
        if symbol["st_info"]["type"] == "STT_FUNC" and symbol.name.startswith("lv_draw_"):
            draw_code += symbol["st_size"]
        for group, pattern in matches.items():
            if re.search(pattern, symbol.name):
                groups[group] += symbol["st_size"]
                seen.add(address)
                break
    return {key: groups[key] for key in matches}, draw_code


def linked_profile(elf_file, map_file, chip):
    from elftools.elf.elffile import ELFFile
    link_map = map_file.read_text(encoding="utf-8", errors="replace").replace("\\", "/")
    with elf_file.open("rb") as stream:
        elf = ELFFile(stream)
        expected = "EM_XTENSA" if chip in {"esp32", "esp32s3"} else "EM_RISCV"
        if elf["e_machine"] != expected or elf.elfclass != 32 or not elf.little_endian:
            raise ValueError("ELF target mismatch")
        profile, sections = memory_layout(elf, link_map, chip)
        members = linked_members(link_map, sections)
        groups, draw_code = symbol_groups(elf, sections)
    return dict(**profile, sections=sections, members=members, symbols=groups, lvglDrawCode=draw_code)


def check_desktop(report):
    # The compiler flag alone cannot prove that the renderer survived LTO.
    if report["environment"] not in ("esp32s3-F8R8", "esp32s3-F16R8", "esp32p4-F16R32"):
        raise ValueError("Unsupported LVGL desktop profile")
    if not report["lvglDrawCode"]:
        raise ValueError("No linked LVGL drawing functions")
    fs = report["filesystem"]
    panel = panel_payload(fs["assets"])
    if (not fs["panelDeclared"] or panel.keys() not in (PANEL_INITIAL, PANEL_ASSETS)
            or not all(item.get("bytes") and item.get("rawBytes") for item in panel.values())):
        raise ValueError("Incomplete Web screen designer")
    total = sum(item["bytes"] for item in panel.values())
    deferred = panel.get(PANEL_STYLE, {}).get("bytes", 0)
    if (fs["panel"] != total or fs["panelInitial"] != total - deferred or fs["panelDeferred"] != deferred):
        raise ValueError("Web screen designer byte counts disagree")
    if total > PANEL_BYTES:
        raise ValueError("Web screen designer exceeds 55 KiB")
    if deferred and fs["panelInitial"] > 53 * 1024:
        raise ValueError("Initial Web screen designer exceeds 53 KiB")
    if report["environment"] == "esp32p4-F16R32" and fs["free"] < 128 * 1024:
        raise ValueError("Less than 128 KiB left in the JC filesystem")
    if report["meetsF8Reserve"] is False:
        raise ValueError("Less than 128 KiB left in an 8 MiB application slot")


def snapshot(folder, env):
    if env not in entry.BUILD_TARGETS:
        raise ValueError("Expected a registered build environment")
    chip, size = env.split("-F")
    flash = int(size.split("R")[0])
    manifest = entry.read(folder / "manifest.json")
    if (manifest["environment"] != env
            or (env in entry.DEVELOPMENT_TARGETS and manifest.get("developmentOnly") is not True)):
        raise ValueError("Artifact identity mismatch")
    parts = decode_partitions((folder / "partitions.bin").read_bytes(), flash << 20)
    slots = check_layout(parts, (entry.ROOT / f"partitions/{flash}MB.csv").read_text(encoding="utf-8-sig"), flash)
    slot = min(item["size"] for item in parts.values() if item["type"] == 0)
    offsets = {"bootloader.bin": 0x1000 if chip == "esp32" else 0, "partitions.bin": 0x8000,
               "boot_app0.bin": parts["otadata"]["offset"], "firmware.bin": parts["app0"]["offset"],
               "littlefs.bin": parts["spiffs"]["offset"]}
    images = {name: (folder / name).read_bytes() for name in offsets}
    fs = images["littlefs.bin"]
    app = len(images["firmware.bin"])
    if app > slot or len(fs) != parts["spiffs"]["size"]:
        raise ValueError("Invalid image sizes")
    if factory_image(flash << 20, offsets, images) != (folder / "factory-with-fs.bin").read_bytes():
        raise ValueError("Factory image differs from its components")
    files = [*offsets, "firmware.map", "firmware.elf", "factory-with-fs.bin"]
    hashes = {name: entry.sha(folder / name) for name in files}
    image_header(images["firmware.bin"], chip, flash, hashes["firmware.elf"])
    profile = linked_profile(folder / "firmware.elf", folder / "firmware.map", chip)
    return dict(environment=env, app=app, slot=slot, free=slot - app, slots=slots,
                meetsF8Reserve=slot - app >= 128 * 1024 if flash == 8 else None,
                **profile, filesystem=web_snapshot(fs, env), hashes=hashes)


def jc_snapshot(folder, build):
    """Verify the JC V3 private slot, never treat it as a complete flash dump."""
    import jc1060_slot as slot
    import probe_jc1060 as jc
    receipt = entry.read(folder / "slot.json")
    if (receipt["environment"], receipt["board"], receipt["rev"]) != (jc.ENVIRONMENT, jc.PROFILE, 302):
        raise ValueError("Expected the P4 JC V3 board receipt")
    elf = build / jc.ELF
    app = elf.with_suffix(".bin").read_bytes()
    blob = (folder / "jc-v3.factory-slot").read_bytes()
    fs = blob[slot.PARTS["spiffs"]["offset"] - slot.PARTS["factory"]["offset"]:]
    rebuilt, expected = slot.pack(app, fs, entry.sha(elf))
    if blob != rebuilt or any(receipt.get(k) != v for k, v in expected.items()):
        raise ValueError("JC slot or build receipt mismatch")
    filesystem = web_snapshot(fs, jc.ENVIRONMENT)
    if (receipt["web"]["sha256"] != expected["fsSha"] or
            any(filesystem[k] != receipt["web"][k] for k in ("allocated", "free"))):
        raise ValueError("JC filesystem usage mismatch")
    profile = linked_profile(elf, elf.with_suffix(".map"), "esp32p4")
    capacity = slot.PARTS["factory"]["size"]
    hashes = {file.name: entry.sha(file) for file in (elf, elf.with_suffix(".map"), elf.with_suffix(".bin"))}
    hashes["jc-v3.factory-slot"] = expected["slotSha"]
    hashes["littlefs"] = expected["fsSha"]
    return dict(environment=jc.ENVIRONMENT, board=jc.PROFILE, app=len(app), slot=capacity,
                slots=1, free=capacity - len(app), appSectorSlack=expected["appSectorSlack"],
                meetsF8Reserve=None, **profile, filesystem=filesystem, hashes=hashes)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path, help="Archive containing firmware.elf, firmware.map and dist binaries")
    import probe_jc1060 as jc
    parser.add_argument("environment", choices=(*entry.BUILD_TARGETS, jc.ENVIRONMENT))
    parser.add_argument("--jc-build", type=Path, help="JC V3 Ninja build with ELF, MAP and BIN")
    parser.add_argument("--require-lvgl", action="store_true", help="Check linked LVGL, Web panel and F8 margin")
    args = parser.parse_args()
    if bool(args.jc_build) != (args.environment == jc.ENVIRONMENT):
        parser.error("Use --jc-build only and always with the P4 JC V3 slot archive")
    report = jc_snapshot(args.folder, args.jc_build) if args.jc_build else snapshot(args.folder, args.environment)
    if args.require_lvgl:
        check_desktop(report)
    print(json.dumps(report, indent=2))
