"""Read-only inspection of one authenticated, development-only S3 F4 control build."""
import argparse
import hashlib
import json
from pathlib import Path


RAM = {"esp32s3-F4R0-ros": 0, "esp32s3-F4R2-ros": 2}
SLOT = 0x340000
LIMIT = 3066912
FILESYSTEM = 0x350000


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def static_memory(path):
    from elftools.elf.elffile import ELFFile

    with path.open("rb") as stream:
        elf = ELFFile(stream)
        if elf.elfclass != 32 or not elf.little_endian or elf.header.e_machine not in ("EM_XTENSA", 94):
            raise ValueError("expected Xtensa ELF32")
        sizes = {s.name: s["sh_size"] for s in elf.iter_sections() if s["sh_flags"] & 2}
    return dict(staticDramBytes=sizes[".dram0.data"] + sizes[".dram0.bss"],
                iramBytes=sizes[".iram0.vectors"] + sizes[".iram0.text"],
                noinitBytes=sizes.get(".noinit", 0), elfSha256=digest(path))


def check_mode(target, mode):
    if mode != "compact" and (target != "esp32s3-F4R2-ros" or
                              mode not in ("vehicle", "vehicle-no-scan", "vehicle-serial")):
        raise ValueError("invalid F4 control mode")


def inspect_web(www, target, mode="compact"):
    check_mode(target, mode)
    manifest = json.loads((www / "web-resource-manifest.json").read_text(encoding="utf-8"))
    caps = manifest["compiledCapabilities"]
    required = ("webServer", "webApi", "webStatic", "auth", "session", "periphExec",
                "robotConsole", "robotPreview", "dcMotor", "pcnt", "pidControl", "motorClosedLoop",
                "chassis", "odometry", "robotBattery", "lidarMs200", "imuIcm42670p",
                "microRos", "microRosScalar", "microRosOdometry")
    if (manifest["environment"] != target or not all(caps.get(k) is True for k in required)
            or any(caps.get(k, False) is not (mode != "compact") for k in ("microRosMotion", "microRosSensors"))
            or any(caps.get(k, False) is not (mode == "vehicle") for k in ("microRosScan", "lidarFullScan"))
            or caps.get("microRosSerial", False) is not (mode == "vehicle-serial")
            or caps.get("microRosUdp", False) is not (mode != "vehicle-serial")
            or any(caps.get(k) for k in ("ota", "otaFs"))):
        raise ValueError("F4 control Web capabilities mismatch")
    for name in ("pages/robot.html", "pages/features.html", "js/modules/robot.js", "js/modules/robot-axes.js", "js/modules/robot-video.js"):
        if name not in manifest["resources"] or not (www / (name + ".gz")).is_file():
            raise ValueError("missing compressed Web resource " + name)
    return sum(p.stat().st_size for p in www.rglob("*.gz") if p.is_file())


def inspect_image(folder, target):
    manifest = json.loads((folder / "manifest.json").read_text(encoding="utf-8"))
    mode = manifest.get("controlMode", "compact")
    check_mode(target, mode)
    pin = manifest.get("microRosSha256", "")
    if (manifest["environment"] != target or manifest["application"] != "fastbee-control"
            or manifest["releaseApproved"] is not False or manifest["developmentOnly"] is not True
            or manifest["customFeatures"] is not True or manifest["status"] != "UNVERIFIED"
            or manifest["transport"] != ("serial" if mode == "vehicle-serial" else "udp")
            or manifest["psramMiB"] != RAM[target]
            or manifest["flashMiB"] != 4 or (RAM[target] and manifest["psramBus"] != "qspi")
            or len(pin) != 64 or any(c not in "0123456789abcdef" for c in pin)):
        raise ValueError("invalid F4 control identity")
    parts = manifest["flashImages"]
    offsets = [0, 0x8000, 0xe000, 0x10000, FILESYSTEM]
    if [int(item["offset"], 0) for item in parts] != offsets:
        raise ValueError("expected boot, partition table, OTA selection, application and LittleFS")
    image = folder / "factory-with-fs.bin"
    blob = image.read_bytes()
    if len(blob) != 4 << 20:
        raise ValueError("expected a complete 4 MiB image")
    for item, start, end in zip(parts, offsets, [0x8000, 0x9000, 0x10000, FILESYSTEM, 4 << 20]):
        if Path(item["file"]).name != item["file"]:
            raise ValueError("unexpected segment path")
        fragment = (folder / item["file"]).read_bytes()
        if not 0 < len(fragment) <= end - start or fragment != blob[start:start + len(fragment)]:
            raise ValueError("merged segment mismatch at " + hex(start))
        if start in (0, 0x10000) and (len(fragment) < 4 or fragment[0] != 0xe9 or fragment[3] >> 4 != 2):
            raise ValueError("expected a 4 MiB ESP image")
        if start in (0xe000, FILESYSTEM) and len(fragment) != end - start:
            raise ValueError("incomplete selection or filesystem image")
    app = folder / "firmware.bin"
    used = app.stat().st_size
    if parts[3]["file"] != app.name or parts[4]["file"] != "littlefs.bin" or used > LIMIT:
        raise ValueError("F4 control application budget or component mismatch")
    return dict(environment=target, application="fastbee-control", controlMode=mode, status="UNVERIFIED", releaseApproved=False,
                appBytes=used, appSha256=digest(app), slotBytes=SLOT, slotFreeBytes=SLOT - used,
                budgetBytes=LIMIT, budgetFreeBytes=LIMIT - used, imageSha256=digest(image),
                filesystemBytes=len(blob) - FILESYSTEM, microRosSha256=pin, runtimeHeap="NOT_RUN",
                hardware="NOT_RUN", agent="NOT_RUN")


def measure(folder, elf, target):
    result = inspect_image(folder, target)
    app = elf.with_suffix(".bin")
    receipt = json.loads(elf.with_suffix(".bin.fastbee.json").read_text(encoding="utf-8"))
    if receipt["firmwareSha256"] != result["appSha256"] or digest(app) != result["appSha256"]:
        raise ValueError("application receipt mismatch")
    result.update(inputsSha256=receipt["inputsSha256"], webGzipBytes=inspect_web(folder / "www", target, result["controlMode"]),
                  **static_memory(elf))
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("target", choices=tuple(RAM))
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[2]
    print(json.dumps(measure(root / "dist/firmware" / args.target,
                             root / ".pio/build" / args.target / "firmware.elf", args.target), indent=2))
