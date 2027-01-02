"""Check offline image composition against both partition tables and the PIO Web tree."""

import csv
import gzip
import hashlib
import json
import operator
import struct
import subprocess
import sys
import zlib
from functools import reduce

if __package__:
    from .compare_sdk import header
else:
    from compare_sdk import header


def decode_partitions(blob, flash_bytes):
    if len(blob) != 0xc00:
        raise ValueError("Invalid partition table length")
    parts = {}
    previous = 0x9000
    for pos in range(0, len(blob), 32):
        magic, kind, subtype, offset, size, raw, flags = struct.unpack_from("<HBBII16sI", blob, pos)
        if magic == 0xebeb:
            options = {"usedforsecurity": False} if sys.version_info >= (3, 9) else {}
            checksum = hashlib.md5(blob[:pos], **options).digest()
            if (not parts or blob[pos + 2:pos + 16] != b"\xff" * 14
                    or blob[pos + 16:pos + 32] != checksum or blob[pos + 32:].strip(b"\xff")):
                raise ValueError("Invalid partition MD5 or padding")
            return parts
        name = raw.rstrip(b"\0").decode("ascii")
        if (magic != 0x50aa or not name or name in parts or flags or offset < previous
                or offset % (0x10000 if kind == 0 else 4096) or not size
                or size % 4096 or offset + size > flash_bytes):
            raise ValueError(f"Invalid or overlapping partition at {pos}")
        parts[name] = dict(type=kind, subtype=subtype, offset=offset, size=size)
        previous = offset + size
    raise ValueError("Missing partition MD5")


def check_layout(parts, source, mib):
    # Compare binary entries to the frozen CSV as well as to each other. A
    # stale table shared by both toolchains is not an independent reference.
    types = {"app": 0, "data": 1}
    subtypes = {"ota": 0, "phy": 1, "nvs": 2, "ota_0": 16, "ota_1": 17, "spiffs": 130}
    expected = {}
    for row in csv.reader(source.splitlines()):
        if not row or row[0].lstrip().startswith("#"):
            continue
        name, kind, subtype, offset, size, flags = (field.strip() for field in row)
        if flags or name in expected or kind not in types or subtype not in subtypes:
            raise ValueError("Unexpected partition definition")
        expected[name] = dict(type=types[kind], subtype=subtypes[subtype],
                              offset=int(offset, 0), size=int(size, 0))
    slots = 1 if mib == 4 else 2
    required = {"nvs": (1, 2), "otadata": (1, 0), "spiffs": (1, 130), "app0": (0, 16)}
    if slots == 2:
        required["app1"] = (0, 17)
    if mib == 16:
        required["phy_init"] = (1, 1)
    if (parts != expected or parts.keys() != required.keys()
            or any((parts[k]["type"], parts[k]["subtype"]) != v for k, v in required.items())
            or parts["otadata"]["offset"] != (0xd000 if mib == 16 else 0xe000)
            or parts["otadata"]["size"] != 8192 or parts["app0"]["offset"] != 0x10000
            or parts["spiffs"]["offset"] + parts["spiffs"]["size"] != mib << 20):
        raise ValueError("Partition layout differs from source or board")
    return slots


def factory_ota(blob, label, slots):
    # Verify both complete *factory* sectors. Arduino's second record has
    # sequence zero and no valid CRC. The erased IDF image has no sequence.
    if label not in ("pio", "idf") or slots not in (1, 2):
        raise ValueError("Unexpected OTA profile")
    expected = bytearray(b"\xff" * 8192)
    sequence = None
    if label == "pio":
        sequence = 1
        struct.pack_into("<I", expected, 0, sequence)
        struct.pack_into("<I", expected, 28, zlib.crc32(expected[:4], 0xffffffff))
        struct.pack_into("<I", expected, 4096, 0)
    if blob != expected:
        raise ValueError(f"Invalid {label} factory OTA selection")
    # Without a factory partition IDF tries OTA 0 and initializes the record
    # only after a successful load. This is not a live device slot reading.
    return dict(sequence=sequence, expectedFirstSlot="app0", slots=slots,
                initializeOnFirstBoot=sequence is None, fieldSlot="NOT_RUN")


def image_header(blob, chip, mib, elf_hash=None):
    chip_id = {"esp32": 0, "esp32c3": 5, "esp32s3": 9, "esp32c6": 13, "esp32p4": 18}[chip]
    if (len(blob) < 56 or blob[0] != 0xe9 or blob[23] != 1
            or int.from_bytes(blob[12:14], "little") != chip_id
            or (1 << (blob[3] >> 4)) != mib
            or hashlib.sha256(blob[:-32]).digest() != blob[-32:]):
        raise ValueError(f"Invalid {chip} image header or digest")
    # Validate the segment boundaries, padding and XOR independently from
    # the appended SHA. A partial or wrongly assembled image can be rehashed.
    if not 1 <= blob[1] <= 16:
        raise ValueError("Invalid segment count")
    pos, checksum = 24, 0xef
    for index in range(blob[1]):
        if pos + 8 > len(blob) - 33:
            raise ValueError("Missing segment header")
        length = struct.unpack_from("<I", blob, pos + 4)[0]
        pos += 8
        if length % 4 or pos + length > len(blob) - 33 or (index == 0 and elf_hash and length < 180):
            raise ValueError("Invalid image segment length")
        checksum = reduce(operator.xor, memoryview(blob)[pos:pos + length], checksum)
        pos += length
    if ((pos | 15) != len(blob) - 33 or any(blob[pos:-33]) or blob[-33] != checksum):
        raise ValueError("Invalid image padding or checksum")
    # ESP-IDF esp_app_desc_t starts after the image and first segment headers.
    if elf_hash and (blob[32:36] != bytes.fromhex("3254cdab") or blob[176:208].hex() != elf_hash):
        raise ValueError("Application descriptor ELF SHA-256 mismatch")
    # C6 ROM workaround: esptool uses the same nibble for 40m and 80m.
    freq = {0: "40/80", 2: "20"} if chip == "esp32c6" else {0: "40", 15: "80", 2: "20", 1: "26.7"}
    if blob[2] not in range(4) or (blob[3] & 15) not in freq:
        raise ValueError("Unknown flash mode or frequency encoding")
    legacy, low, high = struct.unpack_from("<BHH", blob, 14)
    result = dict(header=blob[:4].hex(), frequencyMHz=freq[blob[3] & 15],
                  mode=["qio", "qout", "dio", "dout"][blob[2]],
                  chipRevision=dict(legacyMin=legacy, minFull=low, maxFull=high))
    if elf_hash:
        low, high = struct.unpack_from("<HH", blob, 208)
        result["efuseBlockRevision"] = dict(minFull=low, maxFull=high)
    return result


def sdk_revision(settings, prefix):
    low = int(settings.get(f"CONFIG_{prefix}_REV_MIN_FULL", "-1"))
    high = int(settings.get(f"CONFIG_{prefix}_REV_MAX_FULL", "-1"))
    # IDF treats zero and 0xffff as absent upper bounds. Neither is the
    # supported maximum of a target in this pinned SDK.
    if not 0 <= low <= high < 0xffff or high == 0:
        raise ValueError(f"Missing or invalid {prefix} SDK revision bounds")
    return dict(minFull=low, maxFull=high)


def check_revisions(label, chip, headers, app_sdk, boot_sdk=None):
    if label not in ("pio", "idf") or (boot_sdk is None) != (label == "pio"):
        raise ValueError("Unexpected bootloader SDK revision source")
    # PIO archives the stock app SDK only. Its two legacy images encode an
    # unrestricted range, which cannot expand the supported hardware range.
    sdk = {}
    for role, settings in (("app", app_sdk), ("boot", app_sdk if boot_sdk is None else boot_sdk)):
        bounds = sdk_revision(settings, "ESP")
        if (settings.get("CONFIG_IDF_TARGET") != f'"{chip}"'
                or sdk_revision(settings, chip.upper()) != bounds):
            raise ValueError(f"Inconsistent {label} {role} SDK chip revision")
        sdk[role] = bounds
        # esptool_py/project_include.cmake retains the old major byte on
        # ESP32 and the minor byte on C3 for earlier bootloaders.
        major, minor = divmod(bounds["minFull"], 100)
        legacy = {"esp32": major, "esp32c3": minor}.get(chip, 0)
        encoded = headers[role]["chipRevision"]
        if label == "pio" and encoded == dict(legacyMin=0, minFull=0, maxFull=0xffff):
            continue
        if encoded != dict(bounds, legacyMin=legacy):
            raise ValueError(f"Unexpected {label} {role} chip revision header")
    efuse = sdk_revision(app_sdk, "ESP_EFUSE_BLOCK")
    if headers["app"]["efuseBlockRevision"] != efuse:
        raise ValueError(f"Unexpected {label} application eFuse block revision")
    # Require verified hardware in the SDK intersection even if a particular
    # loader skips a maximum check. ESP32 has no eFuse block revision check.
    low = max(item["minFull"] for item in sdk.values())
    high = min(item["maxFull"] for item in sdk.values())
    if low > high:
        raise ValueError(f"Disjoint {label} boot and app chip revision ranges")
    return dict(appSdk=sdk["app"], bootSdk=sdk["boot"] if boot_sdk is not None else None,
                requiredChip=dict(minFull=low, maxFull=high),
                requiredEfuseBlock=efuse if chip != "esp32" else None, fieldCheck="NOT_RUN")


def check_idf_flash_settings(args, headers, mib, chip):
    settings = args["flash_settings"]
    flags = args["write_flash_args"]
    frequency = settings.get("flash_freq")
    if (settings.get("flash_mode") != "dio" or settings.get("flash_size") != f"{mib}MB"
            or frequency != ("40m" if chip in ("esp32", "esp32p4") else "80m")):
        raise ValueError("Unexpected IDF Flash settings")
    if (len(flags) != 6 or dict(zip(flags[::2], flags[1::2])) !=
            {"--" + key: settings[key] for key in ("flash_mode", "flash_size", "flash_freq")}):
        raise ValueError("Inconsistent IDF write_flash_args")
    for name in ("boot", "app"):
        header = headers[name]
        encoded = "40/80" if chip == "esp32c6" else frequency[:-1]
        if header["mode"] != settings["flash_mode"] or encoded != header["frequencyMHz"]:
            raise ValueError(f"IDF Flash settings disagree with {name} header")


def check_web(pio, archive, env, build_flags):
    web = archive / "www"
    manifest = json.loads((web / "web-resource-manifest.json").read_text(encoding="utf-8"))
    # Reuse the production capability mapping including the OTA_FS exception
    # and JS localeCompare ordering used by the capability fingerprint.
    js = """
const {resolveWebBuildContext} = require('./scripts/web-profile.js');
const input = JSON.parse(require('fs').readFileSync(0,'utf8'));
process.stdout.write(JSON.stringify(resolveWebBuildContext(input)));
"""
    result = subprocess.run(["node", "-e", js], cwd=pio, check=True, timeout=30, capture_output=True,
                            input=json.dumps({"environment": env, "buildFlags": build_flags}).encode())
    expected = json.loads(result.stdout)
    for key in ("environment", "compiledCapabilities", "capabilityFingerprint"):
        if manifest[key] != expected[key]:
            raise ValueError(f"Web build mismatch: {key}")
    files = {}
    resources = set()
    for path in web.rglob("*"):
        if path.is_file():
            name = path.relative_to(web).as_posix()
            payload = path.read_bytes()
            if name.endswith(".gz"):
                gzip.decompress(payload)
            elif name.endswith((".html", ".css", ".js")):
                raise ValueError(f"Uncompressed Web text: {name}")
            logical = name[:-3] if name.endswith(".gz") else name
            if logical in resources:
                raise ValueError(f"Duplicate Web asset: {logical}")
            resources.add(logical)
            files["www/" + name] = payload
    listed = manifest["resources"]
    if len(set(listed)) != len(listed) or resources != set(listed) | {"web-resource-manifest.json"}:
        raise ValueError("Web asset inventory mismatch")
    return files, dict(capabilities=manifest["compiledCapabilities"], fingerprint=manifest["capabilityFingerprint"],
                       webBytes=sum(map(len, files.values())), webFiles=len(files))


def filesystem(ctx, image, build_flags):
    from littlefs import LittleFS

    pio = ctx["pio"]
    expected, report = check_web(pio, ctx["artifacts"], ctx["env"], build_flags)
    for path in (pio / "data/config").glob("*.json"):
        expected["config/" + path.name] = path.read_bytes()
    if "config/features.json" not in expected or "config/network.json" not in expected:
        raise ValueError("Missing factory configuration")
    fs = LittleFS(block_size=4096, block_count=len(image) // 4096, mount=False)
    fs.context.buffer = bytearray(image)
    fs.mount()
    hashes = {}
    try:
        for root, _, names in fs.walk("/"):
            for name in names:
                key = (root.rstrip("/") + "/" + name).lstrip("/")
                if key not in expected or key in hashes:
                    raise ValueError(f"Unexpected LittleFS file: {key}")
                with fs.open("/" + key, "rb") as stream:
                    actual = stream.read()
                # gzip-www.js turns off mDNS in R0 factory configurations.
                if ctx["env"].endswith("R0") and key in {"config/features.json", "config/network.json"}:
                    doc = json.loads(expected[key])
                    if key == "config/features.json":
                        doc["features"]["mdns"]["enabled"] = False
                    else:
                        doc["enableMDNS"] = False
                    valid = json.loads(actual) == doc
                else:
                    valid = actual == expected[key]
                if not valid:
                    raise ValueError(f"LittleFS payload mismatch: {key}")
                hashes[key] = hashlib.sha256(actual).hexdigest()
        if hashes.keys() != expected.keys():
            raise ValueError(f"LittleFS missing files: {sorted(expected.keys() - hashes.keys())}")
        used = fs.used_block_count * 4096
    finally:
        fs.unmount()
    report.update(files=hashes, allocated=used, free=len(image) - used)
    return report


def check_flash_offsets(manifest, args, offsets):
    pio_offsets = {item["file"]: int(item["offset"], 0) for item in manifest["flashImages"]}
    if (len(manifest["flashImages"]) != 5 or pio_offsets != offsets
            or int(manifest["appOffset"], 0) != offsets["firmware.bin"]
            or int(manifest["filesystemOffset"], 0) != offsets["littlefs.bin"]):
        raise ValueError("PIO partition and image offsets disagree")
    expected = {}
    for role, filename, key in (
            ("bootloader", "bootloader/bootloader.bin", "bootloader.bin"),
            ("app", "firmware.bin", "firmware.bin"),
            ("partition-table", "partition_table/partition-table.bin", "partitions.bin"),
            ("otadata", "ota_data_initial.bin", "boot_app0.bin")):
        entry = args[role]
        if (entry["file"] != filename or int(entry["offset"], 0) != offsets[key]
                or entry["encrypted"] != "false"):
            raise ValueError(f"Invalid IDF {role} flash entry")
        expected[offsets[key]] = filename
    actual = {int(offset, 0): filename for offset, filename in args["flash_files"].items()}
    if len(args["flash_files"]) != 4 or actual != expected:
        raise ValueError("IDF partition and image offsets disagree")


def factory_image(capacity, offsets, files):
    if offsets.keys() != files.keys() or len(offsets) != 5:
        raise ValueError("Incomplete factory image")
    merged = bytearray()
    for key, start in sorted(offsets.items(), key=lambda item: item[1]):
        if start < len(merged) or not files[key] or start + len(files[key]) > capacity:
            raise ValueError(f"Invalid factory segment: {key}")
        merged.extend(b"\xff" * (start - len(merged)))
        merged.extend(files[key])
    if len(merged) != capacity:
        raise ValueError("Incomplete factory filesystem")
    return merged


def write_candidate(ctx, report):
    # Re-open the checked inputs only after the SDK, ELF and source checks.
    # Promotion to dist requires a successful comparison and verified receipts.
    details = report["images"]
    candidate = details["idf"]
    run = ctx["build_run"]
    files = {key: (run / ("pio" if key == "littlefs.bin" else "idf") /
                   ("ota_data_initial.bin" if key == "boot_app0.bin" else key)).read_bytes()
             for key in details["offsets"]}
    merged = factory_image(details["capacity"], details["offsets"], files)
    if hashlib.sha256(merged).hexdigest() != candidate["mergedSHA256"]:
        raise ValueError("Candidate inputs changed before export")
    path = ctx["run"] / "idf-factory-with-fs.bin"
    with path.open("xb") as stream:
        stream.write(merged)
    if path.read_bytes() != merged:
        raise ValueError("Candidate factory image readback mismatch")
    candidate["file"] = path.name


def inspect_images(ctx, directory, build_flags, digests):
    env = ctx["env"]
    chip, profile = env.split("-F")
    mib = int(profile.split("R")[0])
    capacity = mib * 1024 * 1024
    archive = ctx["artifacts"]
    manifest = json.loads((archive / "manifest.json").read_text(encoding="utf-8-sig"))
    args = json.loads((directory / "flasher_args.json").read_text(encoding="utf-8"))
    if manifest["environment"] != env or args["extra_esptool_args"]["chip"] != chip:
        raise ValueError("Wrong image target")
    partition_path = f"partitions/{mib}MB.csv"
    if (manifest["partitionTable"] != partition_path
            or (ctx["pio"] / partition_path).read_bytes() != (directory / "partitions.csv").read_bytes()):
        raise ValueError("Partition source mismatch")
    table = (archive / "partitions.bin").read_bytes()
    if table != (directory / "partitions.bin").read_bytes():
        raise ValueError("PIO and IDF partition tables differ")
    parts = decode_partitions(table, capacity)
    slots = check_layout(parts, (directory / "partitions.csv").read_text(encoding="utf-8-sig"), mib)
    slot = min(p["size"] for p in parts.values() if p["type"] == 0)
    offsets = {"bootloader.bin": 0x1000 if chip == "esp32" else 0, "partitions.bin": 0x8000,
               "firmware.bin": parts["app0"]["offset"], "boot_app0.bin": parts["otadata"]["offset"],
               "littlefs.bin": parts["spiffs"]["offset"]}
    check_flash_offsets(manifest, args, offsets)
    fs = (archive / "littlefs.bin").read_bytes()
    if len(fs) != parts["spiffs"]["size"]:
        raise ValueError("LittleFS capacity mismatch")
    report = {"offsets": offsets, "capacity": capacity, "partitions": parts,
              "filesystem": filesystem(ctx, fs, build_flags)}
    for label, base, ota in [("pio", archive, "boot_app0.bin"), ("idf", directory, "ota_data_initial.bin")]:
        app = (base / "firmware.bin").read_bytes()
        boot = (base / "bootloader.bin").read_bytes()
        selection = (base / ota).read_bytes()
        initial = factory_ota(selection, label, slots)
        if len(app) > slot or len(boot) + offsets["bootloader.bin"] > offsets["partitions.bin"]:
            raise ValueError("Application or bootloader too large")
        headers = {"app": image_header(app, chip, mib, digests[label]["firmware.elf"]),
                   "boot": image_header(boot, chip, mib)}
        # Both toolchains must produce the board's expected ROM encoding.
        check_idf_flash_settings(args, headers, mib, chip)
        revisions = check_revisions(label, chip, headers, header(base / "sdkconfig.h"),
                                    header(base / "bootloader-sdkconfig.h") if label == "idf" else None)
        merged = factory_image(capacity, offsets, {"firmware.bin": app, "bootloader.bin": boot,
                               "partitions.bin": table, "boot_app0.bin": selection, "littlefs.bin": fs})
        if label == "pio" and merged != (archive / "factory-with-fs.bin").read_bytes():
            raise ValueError("Arduino factory image mismatch")
        report[label] = dict(headers=headers, revisionAdmission=revisions, app=len(app),
                             slotFree=slot - len(app), factoryOTA=initial,
                             otaSHA256=hashlib.sha256(selection).hexdigest(),
                             mergedSHA256=hashlib.sha256(merged).hexdigest())
    report["idfFlashSettings"] = args["flash_settings"]
    return report
