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
from compare_images import decode_partitions, check_layout


def web_snapshot(image, env):
    from littlefs import LittleFS
    fs = LittleFS(block_size=4096, block_count=len(image) // 4096, mount=False)
    fs.context.buffer = bytearray(image)
    fs.mount()
    try:
        web = {}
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
                web[key] = {"bytes": len(payload), "rawBytes": len(contents),
                            "sha256": hashlib.sha256(contents).hexdigest()}
        with fs.open("/www/web-resource-manifest.json", "rb") as stream:
            manifest = json.loads(stream.read())
        if manifest["environment"] != env or "/www/index.html.gz" not in web:
            raise ValueError("Web environment mismatch")
        allocated = fs.used_block_count * 4096
        return dict(allocated=allocated, free=len(image) - allocated,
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
    matches = {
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
        for group, pattern in matches.items():
            if re.search(pattern, symbol.name):
                groups[group] += symbol["st_size"]
                seen.add(address)
                break
    return {key: groups[key] for key in matches}


def snapshot(folder, env):
    from elftools.elf.elffile import ELFFile
    if env not in entry.TARGETS:
        raise ValueError("Expected an official build environment")
    chip, size = env.split("-F")
    flash = int(size.split("R")[0])
    if entry.read(folder / "manifest.json")["environment"] != env:
        raise ValueError("Artifact identity mismatch")
    parts = decode_partitions((folder / "partitions.bin").read_bytes(), flash << 20)
    slots = check_layout(parts, (entry.ROOT / f"partitions/{flash}MB.csv").read_text(encoding="utf-8-sig"), flash)
    slot = min(item["size"] for item in parts.values() if item["type"] == 0)
    app = (folder / "firmware.bin").stat().st_size
    fs = (folder / "littlefs.bin").read_bytes()
    if app > slot or len(fs) != parts["spiffs"]["size"]:
        raise ValueError("Invalid image sizes")
    link_map = (folder / "firmware.map").read_text(encoding="utf-8", errors="replace").replace("\\", "/")
    with (folder / "firmware.elf").open("rb") as stream:
        elf = ELFFile(stream)
        profile, sections = memory_layout(elf, link_map, chip)
        members = linked_members(link_map, sections)
        groups = symbol_groups(elf, sections)
    files = ("firmware.bin", "firmware.map", "firmware.elf", "littlefs.bin", "partitions.bin", "factory-with-fs.bin")
    hashes = {name: entry.sha(folder / name) for name in files}
    with (folder / "firmware.bin").open("rb") as stream:
        stream.seek(0xb0)
        if stream.read(32).hex() != hashes["firmware.elf"]:
            raise ValueError("ESP application descriptor does not match the ELF")
    return dict(environment=env, app=app, slot=slot, free=slot-app, slots=slots,
                meetsF8Reserve=slot-app >= 128 * 1024 if flash == 8 else None,
                **profile, sections=sections, members=members, symbols=groups,
                filesystem=web_snapshot(fs, env), hashes=hashes)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path, help="Archive containing firmware.elf, firmware.map and dist binaries")
    parser.add_argument("environment", choices=entry.TARGETS)
    args = parser.parse_args()
    print(json.dumps(snapshot(args.folder, args.environment), indent=2))
