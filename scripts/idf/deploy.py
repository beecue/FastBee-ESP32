"""Same-board deployment using audited app and Web bytes. Never flash a merged image."""
import argparse
import contextlib
import hashlib
import io
import json
import os
import struct
import sys
import zlib
from datetime import datetime, timezone
from pathlib import Path, PurePosixPath
from types import SimpleNamespace

from artifacts import resolve
from compare_images import check_layout, decode_partitions, image_header
from entry import ROOT, TARGETS, check_python, local, read, require_lock


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def contents(data):
    from littlefs import LittleFS

    fs = LittleFS(block_size=4096, block_count=len(data) // 4096, mount=False)
    fs.context.buffer = bytearray(data)
    fs.mount()
    files, dirs = {}, set()
    try:
        for path, _, names in fs.walk("/"):
            dirs.add(path)
            for name in names:
                key = str(PurePosixPath(path, name))
                require(key not in files and ".." not in PurePosixPath(key).parts, "Invalid device path")
                with fs.open(key, "rb") as stream:
                    files[key] = stream.read()
    finally:
        fs.unmount()
    return files, dirs


def preserve(original, candidate, env):
    from littlefs import LittleFS

    files, dirs = contents(original)
    web, web_dirs = contents(candidate)
    manifest = "/www/web-resource-manifest.json"
    for tree in (files, web):
        require(json.loads(tree[manifest])["environment"] == env, "Wrong Web environment")
    require({"/config/network.json", "/config/device.json"} <= files.keys(), "Missing field config")
    kept = {k: v for k, v in files.items() if not k.startswith("/www/")}
    kept.update({k: v for k, v in web.items() if k.startswith("/www/")})
    added_dirs = {k for k in web_dirs if k.startswith("/www/")} - dirs
    dirs.update(added_dirs)
    if kept == files:
        return original
    # Edit only Web entries on a copy. Reformatting loses private file attributes
    # (including esp_littlefs mtime) and directory metadata.
    fs = LittleFS(block_size=4096, block_count=len(original) // 4096, read_size=1, prog_size=1,
                  cache_size=4096, lookahead_size=32, block_cycles=500, name_max=64,
                  disk_version=0x00020001, mount=False)
    fs.context.buffer = bytearray(original)
    fs.mount()
    try:
        for path in sorted(files):
            if path.startswith("/www/") and files[path] != kept.get(path):
                fs.remove(path)
        for path in sorted(added_dirs):
            fs.makedirs(path, exist_ok=True)
        for name, data in sorted(kept.items()):
            if not name.startswith("/www/") or files.get(name) == data:
                continue
            with fs.open(name, "wb") as stream:
                require(stream.write(data) == len(data), "Short LittleFS write")
        require(fs.used_block_count * 4096 < len(original), "No free filesystem block")
    finally:
        fs.unmount()
    result = bytes(fs.context.buffer)
    require(len(result) == len(original) and contents(result) == (kept, dirs), "Remount mismatch")
    return result


def active_slot(data, slots):
    seqs = []
    for offset in (0, 4096):
        seq, state, crc = struct.unpack_from("<I20xII", data, offset)
        # The bootloader excludes INVALID and ABORTED entries after rollback.
        if seq in (0, 0xffffffff) or state in (3, 4):
            continue
        require(state in (2, 0xffffffff) and crc == zlib.crc32(data[offset:offset + 4], 0xffffffff),
                "Unconfirmed OTA selection")
        seqs.append(seq)
    require(seqs or data == b"\xff" * 8192, "Ambiguous OTA selection")
    return "app" + str((max(seqs or [1]) - 1) % slots)


def segment(data, part):
    return data[part["offset"]:part["offset"] + part["size"]]


def apply(raw, writes):
    result = bytearray(raw)
    end = 0x10000
    for start, blob in writes:
        require(start >= end and start % 4096 == 0 and blob and len(blob) % 4096 == 0, "Unsafe range")
        end = start + len(blob)
        require(end <= len(raw), "Outside Flash")
        result[start:end] = blob
    return bytes(result)


def changed_sectors(raw, planned):
    """Keep only changed 4 KiB sectors, without joining separate partitions."""
    expected = apply(raw, planned)
    writes = []
    for start, blob in planned:
        first = None
        for offset in range(0, len(blob), 4096):
            pos = start + offset
            if raw[pos:pos + 4096] != blob[offset:offset + 4096]:
                if first is None:
                    first = offset
            elif first is not None:
                writes.append((start + first, blob[first:offset]))
                first = None
        if first is not None:
            writes.append((start + first, blob[first:]))
    require(apply(raw, writes) == expected, "Sector plan mismatch")
    return writes, expected


def plan(args, raw, info, images):
    chip, profile = args.env.split("-F")
    flash, psram = map(int, profile.split("R"))
    require(psram == args.psram and len(raw) == flash << 20 and sha(raw) == args.backup_hash.lower(),
            "Backup digest or memory profile mismatch")
    factory = info["merged"] if args.framework == "idf" else info["run"] / "pio/factory-with-fs.bin"
    target = factory.read_bytes()
    require(len(target) == len(raw) and sha(target) == images[args.framework]["mergedSHA256"],
            "Candidate digest mismatch")
    table = raw[0x8000:0x8c00]
    require(table == target[0x8000:0x8c00], "Partition mismatch")
    parts = decode_partitions(table, len(raw))
    slots = check_layout(parts, (ROOT / f"partitions/{flash}MB.csv").read_text(encoding="utf-8-sig"), flash)
    slot = active_slot(segment(raw, parts["otadata"]), slots)
    start = images["offsets"]["bootloader.bin"]
    require(any(raw[start:0x8000] == (info["run"] / kind / "bootloader.bin").read_bytes().ljust(
        0x8000 - start, b"\xff") for kind in ("pio", "idf")), "Unknown installed bootloader")
    current = segment(raw, parts[slot])
    end = 24
    require(1 <= current[1] <= 16, "Invalid installed app")
    for _ in range(current[1]):
        end += 8 + struct.unpack_from("<I", current, end + 4)[0]
    old = current[:(end | 15) + 33]
    image_header(old, chip, flash)
    app = segment(target, parts["app0"])[:images[args.framework]["app"]]
    image_header(app, chip, flash)
    require(app[2:4] == old[2:4] and len(app) <= len(current), "Incompatible app")
    writes = []
    if not args.skip_firmware and app != old:
        writes.append((parts[slot]["offset"], app.ljust((len(app) + 4095) & ~4095, b"\xff")))
    fs = segment(raw, parts["spiffs"])
    merged = preserve(fs, fs if args.skip_fs else segment(target, parts["spiffs"]), args.env)
    if fs != merged:
        writes.append((parts["spiffs"]["offset"], merged))
    writes, expected = changed_sectors(raw, writes)
    reverse = [(s, raw[s:s + len(v)]) for s, v in writes]
    require(apply(expected, reverse) == raw, "Reverse simulation failed")
    damaged = apply(expected, [(start, b"\xff" * len(blob)) for start, blob in writes])
    require(apply(damaged, reverse) == raw, "Recovery simulation failed")
    return slot, writes, expected


def check_identity(esp, args):
    chip = args.env.split("-")[0]
    require(esp.CHIP_NAME.lower().replace("-", "") == chip and
            sha(bytes(esp.read_mac())) == args.mac_hash.lower(), "Wrong physical device")


def check_chip(esp, args, images):
    chip = args.env.split("-")[0]
    require(not esp.secure_download_mode and not esp.get_secure_boot_enabled()
            and not esp.get_flash_encryption_enabled(), "Protected Flash")
    for feature in esp.get_chip_features():
        if "PSRAM" in feature:
            require(args.psram > 0 and (chip != "esp32s3" or
                    feature.startswith(f"Embedded PSRAM {args.psram}MB")), "Embedded PSRAM mismatch")
    rev = 100 * esp.get_major_chip_version() + esp.get_minor_chip_version()
    bounds = images[args.framework]["revisionAdmission"]
    require(bounds["requiredChip"]["minFull"] <= rev <= bounds["requiredChip"]["maxFull"],
            "Unsupported chip revision")
    block = bounds["requiredEfuseBlock"]
    if block:
        word = esp.read_reg(esp.EFUSE_BASE + 0x50)
        if chip == "esp32c6":
            version = 100 * ((word >> 30) & 3) + ((word >> 27) & 7)
        else:
            version = 100 * (esp.read_reg(esp.EFUSE_BASE + 0x6c) & 3) + ((word >> 24) & 7)
        require(block["minFull"] <= version <= block["maxFull"], "Unsupported eFuse revision")


def readback(esp, size):
    # One in-flight sector limits Windows native USB receive pressure.
    result = bytearray()
    for start in range(0, size, 262144):
        esp.check_command("read flash", esp.ESP_READ_FLASH, struct.pack("<IIII", start, 262144, 4096, 1))
        for index in range(1, 65):
            esp._port.timeout = 10
            packet = esp.read()
            require(len(packet) == 4096, "Short sector")
            result.extend(packet)
            esp.write(struct.pack("<I", index * 4096))
        require(esp.read() == hashlib.md5(result[start:]).digest(), "Read transport mismatch")
    return bytes(result)


def deploy(args, receipt):
    require(args.env in TARGETS, "Deployment requires an official build environment")
    require_lock()
    # Existing builds must use the same pinned esptool API as new builds.
    check_python()
    from esptool import loader
    from esptool.cmds import detect_chip, detect_flash_size, write_flash

    info = resolve(args.env)
    require(info["build"] == args.build, "Build changed")
    raw = Path(args.backup).read_bytes()
    images = read(info["compare"])["images"]
    slot, writes, expected = plan(args, raw, info, images)
    receipt.update(slot=slot, source=info["source"], before=sha(raw), expected=sha(expected),
                   ranges=[dict(offset=s, size=len(v), sha256=sha(v)) for s, v in writes])
    receipt.update(stage="connect", resetIssued=False)
    esp = detect_chip(port=args.port, connect_attempts=2)
    reset = False
    try:
        receipt["stage"] = "identity"
        check_identity(esp, args)
        reset = True
        receipt["stage"] = "admission"
        check_chip(esp, args, images)
        esp = esp.run_stub()
        require(detect_flash_size(esp) == f"{len(raw) >> 20}MB", "Flash size mismatch")
        esp.flash_set_parameters(len(raw))
        receipt["stage"] = "backup-check"
        require(readback(esp, len(raw)) == raw, "Live Flash differs from supplied backup")
        require(resolve(args.env) == info and Path(args.backup).read_bytes() == raw, "Changed inputs")
        reset = False
        check_identity(esp, args)
        reset = True
        check_chip(esp, args, images)
        if writes:
            files = []
            for start, data in writes:
                stream = io.BytesIO(data)
                stream.name = "verified-sector-range.bin"
                files.append((start, stream))
            esp.WRITE_FLASH_ATTEMPTS = 1
            # esptool 4.x retries serial disconnects and failed blocks separately.
            previous_attempts = loader.WRITE_BLOCK_ATTEMPTS
            loader.WRITE_BLOCK_ATTEMPTS = 1
            receipt["stage"] = "write"
            receipt["writeStarted"] = True
            reset = False
            try:
                write_flash(esp, SimpleNamespace(addr_filename=files, compress=True, force=False, no_stub=False,
                                                encrypt=False, encrypt_files=None, erase_all=False, flash_size="keep",
                                                flash_mode="keep", flash_freq="keep"))
            finally:
                loader.WRITE_BLOCK_ATTEMPTS = previous_attempts
            receipt["written"] = True
            receipt["stage"] = "readback"
            require(readback(esp, len(raw)) == expected, "Whole Flash readback mismatch")
        receipt.update(verified=True, wholeMatch=True, unchangedOutsideRanges=True, stage="reset")
        reset = True
    finally:
        try:
            if reset:
                esp.hard_reset()
                receipt["resetIssued"] = True
                if receipt["verified"]:
                    receipt["stage"] = "complete"
        finally:
            esp._port.close()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("env")
    parser.add_argument("framework", choices=("idf", "pio"))
    for name in ("build", "port", "backup", "backup_hash", "mac_hash"):
        parser.add_argument(name)
    parser.add_argument("psram", type=int)
    parser.add_argument("--skip-fs", action="store_true")
    parser.add_argument("--skip-firmware", action="store_true")
    args = parser.parse_args()
    require_lock()
    require(not (args.skip_fs and args.skip_firmware), "Nothing requested")
    directory = local(ROOT / "artifacts/flash-readback" / datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%S%fZ"))
    directory.mkdir(parents=True, exist_ok=False)
    receipt = dict(env=args.env, framework=args.framework, build=args.build, writeStarted=False,
                   written=False, verified=False, stage="plan", boot="NOT_RUN")
    try:
        with open(os.devnull, "w", encoding="utf-8") as sink, contextlib.redirect_stdout(sink), contextlib.redirect_stderr(sink):
            deploy(args, receipt)
    except Exception as error:
        receipt["failure"] = type(error).__name__
        return 1
    finally:
        (directory / "result.json").write_text(json.dumps(receipt, indent=2), encoding="utf-8")
        print("Deployment receipt:", directory / "result.json")
    return 0


if __name__ == "__main__":
    sys.exit(main())
