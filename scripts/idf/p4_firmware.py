"""Build the camera-off P4+C5 FastBee application. No device access.

Run under scripts/firmware-build-lock.ps1 with the pinned IDF Python.
The merged image is for offline inspection only. Never write it over a board.
"""
import argparse
from pathlib import Path
import shutil
import subprocess
import tempfile

import camera_bsp
import compare_images as images
import entry
import probe_p4_application as app
import probe_p4_arduino as host
import probe_p4_atomic
from build import _environment, job_limit


ENV = "esp32p4-F16R32"
CHIP = "esp32p4"
CAPACITY = 16 << 20
# Leave both documented vendor layouts untouched from NVS through the end
# of the original app. Never reuse the vendor NVS for FastBee credentials.
PARTITIONS = {
    "factory": dict(type=0, subtype=0, offset=0x800000, size=0x500000),
    "nvs": dict(type=1, subtype=2, offset=0xd00000, size=0x10000),
    "spiffs": dict(type=1, subtype=130, offset=0xd10000, size=0x2f0000),
}
OFFSETS = {"bootloader.bin": 0x2000, "partitions.bin": 0x8000,
           "firmware.bin": PARTITIONS["factory"]["offset"],
           "littlefs.bin": PARTITIONS["spiffs"]["offset"]}
IDF_FILES = {
    "bootloader": ("bootloader.bin", "bootloader/bootloader.bin"),
    "partition-table": ("partitions.bin", "partition_table/partition-table.bin"),
    "app": ("firmware.bin", "fastbee_p4_objects.bin"),
}


def settings(revision):
    if not (100 <= revision <= 199 or 300 <= revision <= 399):
        raise ValueError("Unsupported ESP32-P4 revision")
    minimum = 100 if revision < 300 else min(revision, 301)
    return {
        "ESP32P4_SELECTS_REV_LESS_V3": "y" if minimum == 100 else "n",
        f"ESP32P4_REV_MIN_{minimum}": "y",
        "ESP_CONSOLE_USB_SERIAL_JTAG": "y",
        "ARDUINO_LOOP_STACK_SIZE": "16384",
        "PARTITION_TABLE_CUSTOM": "y",
        "PARTITION_TABLE_CUSTOM_FILENAME": '"partitions.csv"',
        "PARTITION_TABLE_OFFSET": "0x8000",
        "SPIRAM_BOOT_INIT": "y",
        "SPIRAM_USE_MALLOC": "y",
        "SPIRAM_MEMTEST": "y",
    }


def partition_csv(parts=PARTITIONS):
    return "".join(f"{name},{p['type']:#x},{p['subtype']:#x},{p['offset']:#x},{p['size']:#x},\n"
                   for name, p in parts.items())


def check_files(args, offsets=OFFSETS):
    expected = {}
    for role, (name, filename) in IDF_FILES.items():
        field = args[role]
        if (field["file"] != filename or int(field["offset"], 0) != offsets[name]
                or field["encrypted"] != "false"):
            raise ValueError("Unexpected P4 IDF flash entry " + role)
        expected[offsets[name]] = filename
    files = args["flash_files"]
    if len(files) != len(expected) or {int(k, 0): v for k, v in files.items()} != expected:
        raise ValueError("Unexpected P4 IDF flash layout")


def merged(blobs, parts=PARTITIONS, offsets=OFFSETS):
    sizes = {"bootloader.bin": 0x6000, "partitions.bin": 0xc00,
             "firmware.bin": parts["factory"]["size"], "littlefs.bin": parts["spiffs"]["size"]}
    if blobs.keys() != sizes.keys() or len(blobs["littlefs.bin"]) != sizes["littlefs.bin"]:
        raise ValueError("Incomplete P4 images")
    if images.decode_partitions(blobs["partitions.bin"], CAPACITY) != parts:
        raise ValueError("Wrong P4 partition table")
    result = bytearray(b"\xff") * CAPACITY
    for name, offset in offsets.items():
        data = blobs[name]
        if not 0 < len(data) <= sizes[name]:
            raise ValueError("Invalid segment length " + name)
        result[offset:offset + len(data)] = data
    return result


def web_image(work, flags, source, parts=PARTITIONS, camera=False, *, private_profile=None):
    from littlefs import LittleFS

    # Build inside a private copy. Do not publish into another task's data/www.
    site = work / "web"
    root = entry.ROOT
    shutil.copytree(source / "web-src", site / "web-src")
    shutil.copytree(source / "scripts", site / "scripts")
    for name in ("package.json", "package-lock.json"):
        shutil.copyfile(source / name, site / name)
    data = site / "data"
    (data / "www/assets").mkdir(parents=True)
    for name in ("logo.png", "favicon.ico"):
        shutil.copyfile(root / "data/www/assets" / name, data / "www/assets" / name)
    subprocess.run(["git", "diff", "--quiet", "HEAD", "--", "data/config"], cwd=root, check=True)
    tracked = subprocess.check_output(["git", "ls-files", "data/config"], cwd=root, text=True).splitlines()
    if not tracked or any(Path(f).parent != Path("data/config") or not f.endswith(".json") for f in tracked):
        raise ValueError("Unexpected factory configuration inventory")
    (data / "config").mkdir()
    for name in tracked:
        shutil.copyfile(root / name, site / name)
    if private_profile is not None:
        if "-DFASTBEE_JC_V3_APP=1" not in flags or parts == PARTITIONS or camera:
            raise ValueError("Private profile requires the isolated JC V3 image")
        private_profile(data / "config")
    entry.save(site / "flags.json", dict(environment=ENV, buildFlags=flags))
    subprocess.run(["node", "scripts/build-web-assets.js", "--env=" + ENV, "--capability-input=flags.json"],
                   cwd=site, check=True)
    files, _ = images.check_web(site, data, ENV, flags)
    files.update({"config/" + f.name: f.read_bytes() for f in (data / "config").glob("*.json")})
    fs = LittleFS(block_size=4096, block_count=parts["spiffs"]["size"] // 4096,
                  read_size=1, prog_size=1, cache_size=4096, lookahead_size=32,
                  block_cycles=500, name_max=64, disk_version=0x00020001, mount=False)
    fs.format()
    fs.mount()
    try:
        for name, payload in sorted(files.items()):
            fs.makedirs("/" + name.rsplit("/", 1)[0], exist_ok=True)
            with fs.open("/" + name, "wb") as stream:
                if stream.write(payload) != len(payload):
                    raise ValueError("Short LittleFS write")
    finally:
        fs.unmount()
    blob = bytes(fs.context.buffer)
    report = images.filesystem(dict(pio=site, artifacts=data, env=ENV), blob, flags)
    if report["free"] <= 0 or report["capabilities"]["camera"] != camera:
        raise ValueError("Invalid camera Web profile or full LittleFS")
    return blob, report


def configure(work, tools, args, env, includes, compiled, trial=None):
    (work / "tools").mkdir()
    (work / "t").mkdir()
    shutil.copyfile(tools["constraints"], work / "tools/espidf.constraints.v5.5.txt")
    required = settings(args.revision)
    if trial:
        trial.prepare(work, tools, args, includes, compiled, required)
    else:
        app.prepare(work, tools, args.root, includes, compiled, elf=True)
    (work / "partitions.csv").write_text(partition_csv(trial.parts if trial else PARTITIONS), encoding="ascii")
    # The installed factory loader and application both encode 40 MHz DIO.
    # The vendor source defaults and the old offline probe target 80 MHz.
    defaults = work / "sdkconfig.defaults"
    text = defaults.read_text(encoding="utf-8")
    if text.count("CONFIG_ESPTOOLPY_FLASHFREQ_80M=y") != 1:
        raise ValueError("Review P4 flash clock selection")
    defaults.write_text(text.replace("CONFIG_ESPTOOLPY_FLASHFREQ_80M=y", "CONFIG_ESPTOOLPY_FLASHFREQ_40M=y"),
                        encoding="utf-8")
    required.update(ESPTOOLPY_FLASHFREQ_40M="y", ESPTOOLPY_FLASHFREQ_80M="n")
    with (work / "sdkconfig.defaults").open("a", encoding="utf-8") as stream:
        for key, value in required.items():
            stream.write(f"CONFIG_{key}={value}\n")
    # Apply USB serial consistently to Arduino itself and every consumer.
    with (work / "components/framework-arduinoespressif32/CMakeLists.txt").open("a", encoding="utf-8") as stream:
        stream.write("\ntarget_compile_definitions(${COMPONENT_LIB} PUBLIC ARDUINO_USB_MODE=1 ARDUINO_USB_CDC_ON_BOOT=1)\n")
    lock = entry.HERE / "p4-application.lock"
    shutil.copyfile(lock, work / "dependencies.lock")
    subprocess.run([tools["cmake"], "-G", "Ninja", "-B", "build", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
                    "-DPYTHON=" + str(tools["python"])], cwd=work, env=env, check=True)
    if trial:
        trial.check_components(work, lock)
    elif (work / "dependencies.lock").read_text(encoding="utf-8") != lock.read_text(encoding="utf-8"):
        raise ValueError("P4 dependency lock changed")
    lines = (work / "sdkconfig").read_text(encoding="utf-8").splitlines()
    camera_bsp.validate_probe(lines)
    camera_bsp.require_config(lines, {**host.ARDUINO, **app.ELF_TLS, **required,
                                     "SPIRAM_MODE_HEX": "y", "SPIRAM_IGNORE_NOTFOUND": "n",
                                     "AUTOSTART_ARDUINO": "y", "ESP_WIFI_REMOTE_ENABLED": "y",
                                     **{"ARDUINO_SELECTIVE_" + k: "y" for k in app.EXTRA | host.LIBRARIES}})
    database = entry.read(work / "build/compile_commands.json")
    app.check_inventory(database, compiled)
    for command in database:
        if Path(command["file"]).resolve() == includes[1] / "main.cpp":
            tokens = command["command"].split()
            if not {"-DARDUINO_USB_MODE=1", "-DARDUINO_USB_CDC_ON_BOOT=1",
                    f"-DFASTBEE_ENABLE_CAMERA={int(bool(trial))}", f"-DFASTBEE_ENABLE_CAMERA_PERSON={int(bool(trial))}"} <= set(tokens):
                raise ValueError("Wrong FastBee USB or camera selection")
    if trial:
        app.check_commands(database, compiled, trial.flags)
    probe_p4_atomic.verify(tools, work / "build/toolchain/cxxflags", env, "-Os" if trial else "-Og")


def package(work, output, revision, fs, parts=PARTITIONS, offsets=OFFSETS):
    build = work / "build"
    flash = entry.read(build / "flasher_args.json")
    check_files(flash, offsets)
    blobs = {name: (build / filename).read_bytes() for name, filename in IDF_FILES.values()}
    blobs["littlefs.bin"] = fs
    elf = build / "fastbee_p4_objects.elf"
    headers = {"app": images.image_header(blobs["firmware.bin"], CHIP, 16, entry.sha(elf)),
               "boot": images.image_header(blobs["bootloader.bin"], CHIP, 16)}
    images.check_idf_flash_settings(flash, headers, 16, CHIP)
    bounds = images.check_revisions("idf", CHIP, headers, images.header(build / "config/sdkconfig.h"),
                                    images.header(build / "bootloader/config/sdkconfig.h"))
    limits = bounds["requiredChip"]
    if not limits["minFull"] <= revision <= limits["maxFull"]:
        raise ValueError("P4 revision outside image bounds")
    full = merged(blobs, parts, offsets)
    for name, payload in blobs.items():
        (output / name).write_bytes(payload)
    target = output / ("fastbee-" + ENV + ".bin")
    target.write_bytes(full)
    if target.read_bytes() != full or any((output / k).read_bytes() != v for k, v in blobs.items()):
        raise ValueError("P4 image readback mismatch")
    shutil.copyfile(elf, output / "firmware.elf")
    for name in ("sdkconfig", "sdkconfig.defaults", "partitions.csv", "dependencies.lock", "build/flasher_args.json"):
        shutil.copyfile(work / name, output / Path(name).name)
    return dict(headers=headers, revisionAdmission=bounds, offsets=offsets, partitions=parts,
                applicationFree=parts["factory"]["size"] - len(blobs["firmware.bin"]),
                lengths={name: len(data) for name, data in blobs.items()})


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path, help="Vendor BSP root")
    parser.add_argument("--libraries", type=Path, required=True)
    parser.add_argument("--snapshot", type=Path, help="Frozen src, include, web-src and scripts under tmp/fastbee-*")
    parser.add_argument("--revision", type=int, required=True, help="Chip major * 100 + minor")
    args = parser.parse_args()
    settings(args.revision)
    entry.require_lock()
    entry.check_python()
    tools = entry.find_tools(CHIP)
    root = entry.ROOT
    source = root
    if args.snapshot:
        source = entry.local(args.snapshot.resolve())
        if source.parent != root / "tmp" or not source.name.startswith("fastbee-"):
            raise ValueError("Unexpected frozen source directory")
    output = entry.local(root / "artifacts/p4-camera" / entry.stamp() / ENV)
    output.mkdir(parents=True)
    print("P4 output", output, flush=True)
    libs = entry.local(args.libraries.resolve())
    includes = [source / "include", source / "src", *app.library_headers(
        libs, entry.read(entry.HERE / "libraries.json")["common"])]
    sources = app.units(source / "src")
    library_sources = app.third_party(includes[2:])
    flags = app.options((root / "platformio.ini").read_text(encoding="utf-8-sig"))

    def inputs():
        paths = [root / p for p in ("platformio.ini",
                                     "data/www/assets/logo.png", "data/www/assets/favicon.ico",
                                     "scripts/apply-libdeps-patches.py")]
        paths.extend(p for p in entry.HERE.iterdir() if p.suffix in (".py", ".lock", ".json", ".txt"))
        for folder in ("data/config", "patches"):
            paths.extend(entry.files(root / folder))
        return {**{p.relative_to(root).as_posix(): entry.sha(p) for p in paths},
                **{name: entry.sha(source / name) for name in ("package.json", "package-lock.json")},
                **{p.relative_to(source).as_posix(): entry.sha(p) for p in (source / "scripts").glob("*.js")},
                **{p.relative_to(source).as_posix(): entry.sha(p)
                   for folder in ("src", "include", "web-src") for p in entry.files(source / folder)},
                "libraries": entry.digest(entry.tree(libs)), "bsp": entry.digest(camera_bsp.audit(args.root))}

    before = inputs()
    entry.save(output / "inputs.json", before)
    with tempfile.TemporaryDirectory(dir=root / "tmp", prefix="fastbee-p") as folder:
        work = Path(folder)
        env = _environment(tools, work, CHIP)
        env.update(ESP_IDF_VERSION="5.5", IDF_COMPONENT_MANAGER="1", IDF_COMPONENT_CHECK_NEW_VERSION="0",
                   IDF_COMPONENT_CACHE_PATH=str(root / "tmp/p4cache"))
        app.verify_patches(work, libs)
        compiled = sources + app.stage_onewire(work, library_sources)
        fs, web = web_image(work, flags, source)
        entry.save(output / "filesystem.json", web)
        configure(work, tools, args, env, includes, compiled)
        generated = ("sdkconfig", "dependencies.lock", "build/compile_commands.json",
                     "build/build.ninja", "main/CMakeLists.txt", "partitions.csv")
        effective = {name: entry.sha(work / name) for name in generated}
        entry.save(output / "effective.json", effective)
        subprocess.run([tools["ninja"], "-C", "build", f"-j{min(10, job_limit() or 4)}", "all"],
                       cwd=work, env=env, check=True)
        app.verify_elf(tools, work, env)
        entry.verify_files(work, effective)
        try:
            result = package(work, output, args.revision, fs)
        except Exception:
            # Retain the failed inputs for diagnosis. No receipt is created.
            for path in ("config/sdkconfig.h", "bootloader/config/sdkconfig.h", "flasher_args.json",
                         "fastbee_p4_objects.elf", *[item[1] for item in IDF_FILES.values()]):
                dest = output / "incomplete" / path
                dest.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(work / "build" / path, dest)
            raise
        entry.validate_inputs(before, inputs())
        entry.require_lock()
        entry.save(output / "receipt.json", dict(environment=ENV, inputs=entry.digest(before),
                   hashes=entry.tree(output), camera=False, mergedOfflineOnly=True, releaseApproved=False,
                   written=False, verified=False, hardware="NOT_RUN", **result))
        print("P4 build verified", output / "receipt.json", flush=True)


if __name__ == "__main__":
    main()
