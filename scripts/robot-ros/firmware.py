"""Build isolated ESP32-S3 F4 serial telemetry candidates. No device or release operations."""
import csv
import json
from pathlib import Path
import shutil
import subprocess

from integration import HERE, LOCK, STANDALONE, contents, identity, profile, sha

ROOT = HERE.parents[1]
APP_OFFSET = 0x10000
APP_LIMIT = 0x340000
FILESYSTEM = 0x350000
FIRMWARE_INPUTS = [
    ROOT / "include/core/ChipConfig.h",
    ROOT / "include/robot/MicroRosClient.h",
    *(ROOT / "src/robot" / ("MicroRos" + name) for name in (
        "Client.cpp", "Transport.cpp", "Transport.h", "Validation.cpp", "Validation.h")),
    *(HERE / "standalone" / name for name in ("main.cpp", "Telemetry.h", "sdkconfig.defaults", "CMakeLists.txt")),
    ROOT / "partitions/4MB.csv", LOCK, HERE / "integration.py", HERE / "prepare.py",
    Path(__file__).resolve(),
]


def inputs():
    return {f.relative_to(ROOT).as_posix(): sha(f) for f in FIRMWARE_INPUTS}


def configure(project, plan):
    target = plan["target"]
    if target not in STANDALONE or profile("serial", ["scalar"], target) != plan:
        raise ValueError("unexpected standalone firmware profile")
    table = ROOT / "partitions/4MB.csv"
    with table.open(encoding="utf-8-sig") as f:
        layout = [tuple(cell.strip() for cell in row[:5]) for row in csv.reader(f)
                  if row and not row[0].lstrip().startswith("#")]
    if layout != [("nvs", "data", "nvs", "0x9000", "0x5000"),
                  ("otadata", "data", "ota", "0xe000", "0x2000"),
                  ("app0", "app", "ota_0", "0x10000", "0x340000"),
                  ("spiffs", "data", "spiffs", "0x350000", "0x0B0000")]:
        raise ValueError("review the 4 MiB partition layout before building")
    shutil.copyfile(table, project / "4MB.csv")
    with (project / "sdkconfig.defaults").open("a", encoding="utf-8") as f:
        f.write((HERE / "standalone/sdkconfig.defaults").read_text(encoding="utf-8"))
        if STANDALONE[target]:
            f.write("\nCONFIG_SPIRAM=y\nCONFIG_SPIRAM_MODE_QUAD=y\nCONFIG_SPIRAM_BOOT_INIT=y\n"
                    "CONFIG_SPIRAM_USE_CAPS_ALLOC=y\nCONFIG_SPIRAM_SPEED_40M=y\n")
        else:
            f.write("\n# CONFIG_SPIRAM is not set\n")
    (project / "inputs.json").write_text(json.dumps(inputs(), indent=2), encoding="utf-8")


def verify_image(folder, merged):
    manifest = json.loads((folder / "flasher_args.json").read_text(encoding="utf-8"))
    parts = {int(k, 0): v for k, v in manifest["flash_files"].items()}
    if set(parts) != {0, 0x8000, 0xe000, APP_OFFSET} or parts[APP_OFFSET] != "fastbee_ros.bin":
        raise ValueError("unexpected bootloader/partition/OTA/app placement")
    if merged.stat().st_size > FILESYSTEM:
        raise ValueError("merged file overlaps the reserved filesystem")
    image = merged.read_bytes()
    for offset, end in zip(sorted(parts), [0x8000, 0x9000, APP_OFFSET, FILESYSTEM]):
        file = (folder / parts[offset]).resolve(strict=True)
        if not file.is_relative_to(folder.resolve()) or not 0 < file.stat().st_size <= end - offset:
            raise ValueError("unexpected firmware segment size or path")
        if image[offset:offset + file.stat().st_size] != file.read_bytes():
            raise ValueError("merged firmware segment mismatch")
    size = (folder / parts[APP_OFFSET]).stat().st_size
    if len(image) != APP_OFFSET + size or image[0] != 0xe9 or image[APP_OFFSET] != 0xe9:
        raise ValueError("invalid bootloader or app")
    if size > 3066912:
        raise ValueError("standalone firmware exceeds the 4 MiB application budget")
    return size


def copy_sources(main):
    include = ROOT / "include"
    for source in FIRMWARE_INPUTS:
        if source.suffix in (".cpp", ".h"):
            relative = source.relative_to(include) if source.is_relative_to(include) else source.name
            dest = main / relative
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, dest)


def build(project, env, plan, pin):
    target = plan["target"]
    package = project / "package"
    original = json.loads((project / "inputs.json").read_text(encoding="utf-8"))

    def verify():
        if original != inputs() or sha(package / "manifest.json") != pin:
            raise ValueError("firmware or package inputs changed")
        manifest = json.loads((package / "manifest.json").read_text(encoding="utf-8"))
        if (manifest["profile"] != profile("serial", ["scalar"], target)
                or not identity(plan).items() <= manifest.items() or manifest["files"] != contents(package)):
            raise ValueError("mismatched standalone micro-ROS dependency")

    verify()
    app = project / "standalone"
    main = app / "main"
    main.mkdir(parents=True)
    shutil.copyfile(HERE / "standalone/CMakeLists.txt", app / "CMakeLists.txt")
    for name in ("4MB.csv", "sdkconfig.defaults"):
        shutil.copyfile(project / name, app / name)
    copy_sources(main)
    (main / "CMakeLists.txt").write_text(
        'idf_component_register(SRCS "main.cpp" "MicroRosClient.cpp" "MicroRosTransport.cpp" "MicroRosValidation.cpp"\n'
        '    INCLUDE_DIRS "." REQUIRES esp_driver_gpio esp_driver_uart esp_timer esp_psram spi_flash lwip)\n'
        'target_compile_definitions($' + '{COMPONENT_LIB} PRIVATE FASTBEE_ROS_STANDALONE_RAM_MB='
        + str(STANDALONE[target]) + ')\n', encoding="utf-8")
    subprocess.run(["idf.py", "build"], cwd=app, check=True, env=env)
    subprocess.run(["idf.py", "merge-bin"], cwd=app, check=True, env=env)
    folder = app / "build"
    merged = folder / "merged-binary.bin"
    size = verify_image(folder, merged)
    symbols = subprocess.check_output(["xtensa-esp32s3-elf-nm", "-g", "--defined-only",
                                       str(folder / "fastbee_ros.elf")], text=True, env=env)
    exported = {row.split()[-1] for row in symbols.splitlines() if row.strip()}
    if not {"rmw_publish", "rmw_uros_options_set_custom_transport", "uart_driver_install"} <= exported:
        raise ValueError("missing linked micro-ROS UART publishing path")
    verify()
    candidate = project / "candidate"
    candidate.mkdir()
    path = candidate / ("fastbee-" + target + "-UNVERIFIED.bin")
    shutil.copyfile(merged, path)
    if sha(path) != sha(merged):
        raise ValueError("firmware copy mismatch")
    receipt = {**identity(plan), "target": target, "board": plan["lock"]["sdk"]["board"], "status": "UNVERIFIED",
               "release": False, "device": "NOT_RUN", "agent": "NOT_RUN", "transport": "serial",
               "psramMiB": STANDALONE[target], "flashMiB": 4, "firmware": path.name, "sha256": sha(path),
               "bytes": path.stat().st_size, "appBytes": size, "appCapacity": APP_LIMIT,
               "appFreeBytes": APP_LIMIT - size, "sdkconfig": sha(app / "sdkconfig"),
               "packageManifest": pin, "inputs": original}
    (candidate / "receipt.json").write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
    print("FASTBEE_ROS_CANDIDATE=" + str(candidate), flush=True)
