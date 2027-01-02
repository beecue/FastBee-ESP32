"""
PlatformIO hook for FastBee filesystem and release artifacts.

Responsibilities:
1. Build capability-matched web filesystem images.
2. Build a clean staging directory before buildfs/uploadfs.
3. Copy the latest per-environment binaries into dist/firmware/<env>/.
4. Generate merged factory images with esptool when the required pieces exist.
"""

import csv
import hashlib
import json
import os
import re
import runpy
import secrets
import shutil
import subprocess
import tempfile
from pathlib import Path
from datetime import datetime, timezone

from SCons.Script import COMMAND_LINE_TARGETS  # type: ignore

Import("env")  # type: ignore[name-defined]


FS_TARGETS = {"buildfs", "uploadfs", "uploadfsota"}
S3_N4 = "esp32s3-F4R0"
F4_CONTROL = {"esp32s3-F4R0-ros": 0, "esp32s3-F4R2-ros": 2}


def project_dir():
    return env.subst("$PROJECT_DIR")


def pio_env_name():
    return env.subst("$PIOENV")


def configure_riscv_codegen(build_env):
    # PlatformIO clones the project and library environments before post:
    # hooks run. Set the option in pre: so LTO sees it when compiling too.
    # Keep it in BUILD_FLAGS for the normal artifact identity check.
    target = build_env.get("PIOENV")
    if target == "esp32c6-F8R0":
        flags = ["-msave-restore"]
    elif target in ("esp32c3-F4R0", "esp32c6-F4R0"):
        # Reduce static data padding while retaining aligned memory accesses.
        # These targets already compile with -msave-restore in platformio.ini.
        flags = ["-malign-data=natural", "-mstrict-align"]
    else:
        return
    build_env.AppendUnique(BUILD_FLAGS=flags, LINKFLAGS=flags)


def configured_flash_size():
    """Return the flash size PlatformIO encodes into bootable image headers."""
    value = env.BoardConfig().get("upload.flash_size", "4MB")
    return str(value).strip() or "4MB"


def validate_robot_preview_board(flags):
    """Check the effective PIO board, including overrides made outside the selector."""
    if not any(flag in ("-DFASTBEE_ENABLE_ROBOT_PREVIEW", "-DFASTBEE_ENABLE_ROBOT_PREVIEW=1")
               for flag in flags):
        return
    if pio_env_name() == S3_N4:
        raise ValueError("Generic S3 N4 cannot use the robot preview")
    validate_s3_board(flags, "Robot preview")


def validate_s3_board(flags, label):
    target = pio_env_name()
    # Share IDF's reference wiring. BoardConfig includes board_* overrides
    # before pre: hooks run, even when only the filesystem is being built.
    reference = runpy.run_path(os.path.join(project_dir(), "scripts", "idf", "build.py"))
    if target == S3_N4:
        if has_target("upload", "uploadota", "uploadfs", "uploadfsota", "erase"):
            raise ValueError("S3 N4 is a build-only development target")
        reference["validate_s3_n4_flags"](flags)
    if target in F4_CONTROL:
        if any(str(name).lower().startswith(("upload", "erase", "program", "monitor", "debug"))
               for name in COMMAND_LINE_TARGETS):
            raise ValueError("F4 control is a build-only development target")
        if "-DFASTBEE_ENABLE_MICRO_ROS=1" not in flags:
            raise ValueError("F4 control requires a verified micro-ROS SDK")
        profile = dict(reference["board_profile"](S3_N4), psramMiB=F4_CONTROL[target])
    else:
        profile = reference["board_profile"](target)
    board = env.BoardConfig()
    if (profile["chip"] != "esp32s3" or env.subst("$BOARD") != profile["board"]
            or board.get("build.mcu", "") != profile["chip"] or board.get("build.variant", "") != profile["chip"]):
        raise ValueError(label + " board mismatch: " + target)
    flash = f"{profile['flashMiB']}MB"
    if board.get("build.flash_size", "") != flash or configured_flash_size() != flash:
        raise ValueError(label + " flash size mismatch: " + target)
    partition = f"partitions/{flash}.csv"
    if (board.get("build.filesystem", "") != "littlefs" or board.get("build.partitions", "") != partition
            or (env.get("PARTITIONS_TABLE_CSV") and project_relative_path(partition_table_path()) != partition)):
        raise ValueError(label + " partition mismatch: " + target)
    ram = bool(profile["psramMiB"])
    bus = board.get("build.flash_mode", "") + "_" + board.get("build.psram_type", "qspi")
    memory = board.get("build.memory_type", board.get("build.arduino.memory_type", bus))
    ram_flags = [f for f in flags if re.match(r"^-[DU]BOARD_HAS_PSRAM(?:=|$)", f)]
    if (board.get("build.psram", "") != ("enabled" if ram else "")
            or ram_flags != (["-DBOARD_HAS_PSRAM"] if ram else [])
            or bus != profile["memoryType"] or memory != bus):
        raise ValueError(label + " PSRAM or memory bus mismatch: " + target)


def resolved_build_flags():
    """Return the BUILD_FLAGS already resolved by the active PlatformIO env."""
    try:
        flags = env.get("BUILD_FLAGS") or []
    except Exception:
        return []
    if isinstance(flags, str):
        flags = flags.split()

    flattened = []
    pending = list(flags)
    while pending:
        flag = pending.pop(0)
        if isinstance(flag, (list, tuple)):
            pending[0:0] = list(flag)
            continue
        text = str(flag).strip()
        if text:
            flattened.append(text)
    return flattened


def micro_ros_pin(flags, verify=False):
    if "-DFASTBEE_ENABLE_MICRO_ROS=1" not in flags:
        return None
    identity = env.get("__FASTBEE_MICRO_ROS")
    if (not isinstance(identity, (tuple, list)) or len(identity) != 2
            or not re.fullmatch(r"[0-9a-f]{64}", str(identity[1]))):
        raise ValueError("missing verified micro-ROS package identity")
    if verify:
        # The pre/post SCons scripts run before compilation. Recheck the
        # external package after linking before attesting the application.
        integration = os.path.join(project_dir(), "scripts", "robot-ros", "integration.py")
        pin = runpy.run_path(integration)["configure_platformio"](env, flags)
        if pin != identity[1]:
            raise ValueError("micro-ROS package changed during build")
    return identity[1]


def write_web_capability_input():
    """Persist the active build capabilities for the Node asset pipeline."""
    handle = tempfile.NamedTemporaryFile(
        mode="w",
        encoding="utf-8",
        newline="\n",
        prefix="fastbee-web-capabilities-",
        suffix=".json",
        delete=False,
    )
    try:
        with handle:
            json.dump(
                {
                    "environment": pio_env_name(),
                    "buildFlags": resolved_build_flags(),
                },
                handle,
                indent=2,
            )
            handle.write("\n")
    except Exception:
        try:
            os.remove(handle.name)
        except OSError:
            pass
        raise
    return handle.name


def has_target(*names):
    active = set(COMMAND_LINE_TARGETS)
    return any(name in active for name in names)


def normalize_path(path):
    return os.path.normpath(env.subst(str(path)))


def project_relative_path(path):
    path = normalize_path(path)
    try:
        rel_path = os.path.relpath(path, project_dir())
    except ValueError:
        return path.replace("\\", "/")

    if rel_path == os.curdir or rel_path.startswith("..{}".format(os.sep)) or os.path.isabs(rel_path):
        return path.replace("\\", "/")
    return rel_path.replace("\\", "/")


def copy_if_exists(src, dest_dir, dest_name=None):
    src = normalize_path(src)
    if not os.path.exists(src):
        return None
    os.makedirs(dest_dir, exist_ok=True)
    dest = os.path.join(dest_dir, dest_name or os.path.basename(src))
    shutil.copy2(src, dest)
    return dest


def resolve_image_path(path, out_dir=None, dest_name=None):
    path = normalize_path(path)
    if os.path.exists(path):
        return path
    if out_dir:
        fallback = os.path.join(out_dir, dest_name or os.path.basename(path))
        if os.path.exists(fallback):
            return fallback
    return None


def parse_int(value):
    if isinstance(value, int):
        return value
    text = str(value).strip()
    if not text:
        raise ValueError("empty integer")
    return int(text, 0)


def partition_table_path():
    return normalize_path(env.subst("$PARTITIONS_TABLE_CSV"))


def partition_rows():
    with open(partition_table_path(), "r", encoding="utf-8-sig") as fp:
        lines = (raw.split("#", 1)[0].strip() for raw in fp)
        return [[cell.strip() for cell in row[:5]] for row in csv.reader(line for line in lines if line)
                if len(row) >= 5]


def partition_size(text):
    text = text.upper()
    multiplier = {"K": 1024, "M": 1024 * 1024}.get(text[-1:], 1)
    return parse_int(text[:-1] if multiplier != 1 else text) * multiplier


def find_partition_offset(*subtypes):
    if not os.path.exists(partition_table_path()):
        return None
    for name, part_type, subtype, offset, _size in partition_rows():
        if part_type == "data" and subtype in subtypes:
            return offset
        if name in subtypes:
            return offset
    return None


def osptek_profile():
    name = pio_env_name()
    if name == "esp32s3-F16R8-osptek4pro":
        return True  # Read old candidate metadata without broadening compatibility.
    if "-DFASTBEE_BOARD_OSPTEK_4PRO=1" not in resolved_build_flags():
        return False
    if name != "esp32s3-F16R8":
        raise ValueError("OSPTEK requires esp32s3-F16R8")
    return True


def boot_selection_offset(image_path):
    # The SDK default 0xe000 overlaps phy_init on the 16 MB layout.
    entries = [row for row in partition_rows() if row[1].lower() in ("data", "1", "0x1", "0x01")
               and row[2].lower() in ("ota", "0", "0x0", "0x00")]
    if len(entries) != 1:
        raise ValueError("Expected one otadata partition for boot selection")
    offset = parse_int(entries[0][3])
    capacity = partition_size(entries[0][4])
    actual = os.path.getsize(image_path)
    if osptek_profile() and (offset != 0xd000 or actual != 0x2000):
        raise ValueError("OSPTEK boot selection image does not fit otadata")
    if offset <= 0 or offset % 0x1000 or actual != 0x2000 or actual > capacity:
        raise ValueError("Boot selection image does not fit otadata")
    return offset


def validate_firmware_capacity(firmware_path):
    """Check the final BIN, including image headers/digest, before publishing it."""
    slots = []
    for name, part_type, subtype, _, size_text in partition_rows():
        if part_type.lower() not in ("app", "0", "0x00", "0x0"):
            continue
        # A dedicated test image is not a factory/OTA destination.
        if subtype.lower() in ("test", "0x20", "32"):
            continue
        size = partition_size(size_text)
        if size <= 0:
            raise RuntimeError("Invalid application partition size: {}".format(name))
        slots.append((name, size))
    if not slots:
        raise RuntimeError("No factory/OTA application partition found")
    name, capacity = min(slots, key=lambda slot: slot[1])
    actual = os.path.getsize(firmware_path)
    if "env" in globals() and pio_env_name() in F4_CONTROL:
        if capacity != 0x340000 or actual > 3066912:
            raise RuntimeError(f"F4 control application exceeds budget or wrong slot: {actual} / 3066912")
        with open(firmware_path, "rb") as firmware:
            header = firmware.read(4)
        if len(header) != 4 or header[0] != 0xe9 or header[3] >> 4 != 2:
            raise RuntimeError("F4 control requires the 4 MiB application header")
    if actual <= 0 or actual > capacity:
        raise RuntimeError(
            "Firmware BIN {} bytes does not fit application partition {} ({} bytes; excess {} bytes)".format(
                actual, name, capacity, max(0, actual - capacity)
            )
        )
    print("[FastBee] Final BIN capacity: {} / {} bytes ({} bytes free)".format(
        actual, capacity, capacity - actual))
    return capacity - actual


def prepare_filesystem_staging():
    if not has_target(*FS_TARGETS):
        return
    if env.get("__FASTBEE_FS_STAGE_READY"):
        return

    stamp = datetime.now().strftime("%Y%m%d-%H%M%S")
    stage_dir = os.path.join(
        project_dir(),
        ".pio",
        "fs-staging",
        "{}-{}-{}-{}".format(
            pio_env_name(),
            stamp,
            os.getpid(),
            secrets.token_hex(4),
        ),
    )
    script = os.path.join(project_dir(), "scripts", "gzip-www.js")
    capability_input = write_web_capability_input()
    cmd = [
        "node",
        script,
        "--no-upload",
        "--no-monitor",
        "--env={}".format(pio_env_name()),
        "--capability-input={}".format(capability_input),
        "--stage-dir={}".format(stage_dir),
    ]

    print("[FastBee] Preparing filesystem staging for {}...".format(pio_env_name()))
    try:
        subprocess.check_call(cmd, cwd=project_dir())
    finally:
        try:
            os.remove(capability_input)
        except OSError:
            pass
    env.Replace(PROJECT_DATA_DIR=stage_dir)
    env.Replace(__FASTBEE_FS_STAGE_READY=True)
    print("[FastBee] PROJECT_DATA_DIR -> {}".format(stage_dir))


def build_dist_dir():
    out_dir = os.path.join(project_dir(), "dist", "firmware", pio_env_name())
    os.makedirs(out_dir, exist_ok=True)
    return out_dir


def archive_web_assets(out_dir):
    """Archive the exact target-specific Web tree used by the filesystem build."""
    stage_root = normalize_path(env.subst("$PROJECT_DATA_DIR"))
    source_www = os.path.join(stage_root, "www")
    if not os.path.isdir(source_www):
        raise RuntimeError("Missing staged Web assets for {}: {}".format(pio_env_name(), source_www))

    verifier = os.path.join(project_dir(), "scripts", "verify-web-release-assets.js")
    capability_input = write_web_capability_input()
    try:
        subprocess.check_call(
            ["node", verifier, "--env={}".format(pio_env_name()), "--www-dir={}".format(source_www),
             "--capability-input={}".format(capability_input)],
            cwd=project_dir(),
            env=dict(os.environ, FASTBEE_WEB_CAPABILITY_INPUT=capability_input),
        )
    finally:
        try:
            os.remove(capability_input)
        except OSError:
            pass

    destination_www = os.path.join(out_dir, "www")
    temp_parent = tempfile.mkdtemp(prefix=".www-archive-", dir=out_dir)
    temp_www = os.path.join(temp_parent, "www")
    try:
        shutil.copytree(source_www, temp_www)
        if os.path.isdir(destination_www):
            shutil.rmtree(destination_www)
        elif os.path.exists(destination_www):
            os.remove(destination_www)
        os.replace(temp_www, destination_www)
    finally:
        shutil.rmtree(temp_parent, ignore_errors=True)
    print("[FastBee] Archived target Web assets: {}".format(destination_www))


def collect_flash_images(firmware_path, include_fs=False, out_dir=None):
    images = []
    for item in env.get("FLASH_EXTRA_IMAGES", []):
        if not item or len(item) != 2:
            continue
        offset, image_path = item
        image_path = resolve_image_path(image_path, out_dir=out_dir)
        if image_path:
            if os.path.basename(image_path) == "boot_app0.bin":
                offset = boot_selection_offset(image_path)
            images.append((parse_int(offset), image_path))

    firmware_path = resolve_image_path(firmware_path, out_dir=out_dir, dest_name="firmware.bin")
    if firmware_path:
        images.append((parse_int(env.subst("$ESP32_APP_OFFSET")), firmware_path))

    if include_fs:
        fs_path = os.path.join(normalize_path(env.subst("$BUILD_DIR")), "{}.bin".format(env.subst("$ESP32_FS_IMAGE_NAME")))
        fs_offset = find_partition_offset("spiffs", "fat", "littlefs")
        fs_path = resolve_image_path(fs_path, out_dir=out_dir, dest_name="littlefs.bin")
        if fs_offset and fs_path:
            images.append((parse_int(fs_offset), fs_path))

    deduped = {}
    for offset, image_path in images:
        deduped[offset] = image_path
    return sorted(deduped.items(), key=lambda item: item[0])


def archive_flash_images(out_dir, images):
    """Archive every merge input and return portable manifest entries."""
    entries = []
    used_names = set()
    for offset, image_path in images:
        base_name = os.path.basename(image_path)
        dest_name = base_name
        if dest_name in used_names:
            stem, extension = os.path.splitext(base_name)
            dest_name = "{}-{:x}{}".format(stem, offset, extension)
        used_names.add(dest_name)

        dest_path = os.path.join(out_dir, dest_name)
        if os.path.normcase(os.path.abspath(image_path)) != os.path.normcase(os.path.abspath(dest_path)):
            shutil.copy2(image_path, dest_path)
        entries.append({"offset": hex(offset), "file": dest_name})
    return entries


def esptool_path():
    tool = env.subst("$OBJCOPY")
    if tool and os.path.exists(tool):
        return tool
    platform = env.PioPlatform()
    package_dir = platform.get_package_dir("tool-esptoolpy")
    if not package_dir:
        return None
    candidate = os.path.join(package_dir, "esptool.py")
    return candidate if os.path.exists(candidate) else None


def merge_factory(output_path, firmware_path, include_fs=False):
    images = collect_flash_images(
        firmware_path,
        include_fs=include_fs,
        out_dir=os.path.dirname(output_path),
    )
    if len(images) < 3:
        print("[FastBee] Skip factory merge, missing bootloader/partition/app images")
        return False

    tool = esptool_path()
    if not tool:
        print("[FastBee] Skip factory merge, esptool not found")
        return False

    cmd = [
        env.subst("$PYTHONEXE"),
        tool,
        "--chip",
        env.BoardConfig().get("build.mcu", "esp32"),
        "merge-bin",
        "-o",
        output_path,
        "--flash-mode",
        "keep",
        "--flash-freq",
        "keep",
        "--flash-size",
        configured_flash_size(),
    ]
    for offset, image_path in images:
        cmd.extend([hex(offset), image_path])

    subprocess.check_call(cmd, cwd=project_dir())
    return True


def s3_psram_bus():
    # Read the SDK header selected by the compiler, not the module capacity.
    dep = Path(normalize_path(env.subst("$BUILD_DIR"))) / "FrameworkArduino/main.cpp.d"
    text = dep.read_text(encoding="utf-8").replace("\\:", ":").replace("\\ ", " ").replace("\\", "/")
    headers = {Path(line.strip().rstrip("/").strip()).resolve() for line in text.splitlines()
               if line.strip().rstrip("/").strip().endswith("/sdkconfig.h")}
    if len(headers) != 1:
        raise ValueError("Cannot identify the compiled ESP32-S3 SDK configuration")
    flags = headers.pop().read_text(encoding="utf-8").splitlines()
    quad = "#define CONFIG_SPIRAM_MODE_QUAD 1" in flags
    octal = "#define CONFIG_SPIRAM_MODE_OCT 1" in flags
    if quad == octal or octal != (pio_env_name() == "esp32s3-F16R8"):
        raise ValueError("Unexpected ESP32-S3 PSRAM bus for " + pio_env_name())
    return "opi" if octal else "qspi"


def write_manifest(out_dir, firmware_path, include_fs=False):
    images = collect_flash_images(
        firmware_path,
        include_fs=include_fs,
        out_dir=out_dir,
    )
    manifest = {
        "environment": pio_env_name(),
        "generatedAt": datetime.now(timezone.utc).isoformat(),
        "partitionTable": project_relative_path(partition_table_path()),
        "appOffset": env.subst("$ESP32_APP_OFFSET"),
        "filesystemOffset": find_partition_offset("spiffs", "fat", "littlefs"),
        "flashImages": archive_flash_images(out_dir, images),
    }
    if pio_env_name() in ("esp32s3-F8R8", "esp32s3-F16R8", "esp32s3-F4R2-ros"):
        manifest["psramBus"] = s3_psram_bus()
    if pio_env_name() == S3_N4:
        manifest["developmentOnly"] = True
    flags = resolved_build_flags()
    if pio_env_name() in F4_CONTROL:
        serial = "-DFASTBEE_ENABLE_MICRO_ROS_SERIAL=1" in flags
        mode = ("vehicle-serial" if serial else "vehicle" if "-DFASTBEE_ENABLE_MICRO_ROS_SCAN=1" in flags else
                "vehicle-no-scan" if "-DFASTBEE_ENABLE_MICRO_ROS_MOTION=1" in flags else "compact")
        manifest.update(developmentOnly=True, releaseApproved=False, status="UNVERIFIED",
                        application="fastbee-control", flashMiB=4, psramMiB=F4_CONTROL[pio_env_name()],
                        imageId=pio_env_name() + "/fastbee-control" + ("" if mode == "compact" else "/" + mode),
                        controlMode=mode, transport="serial" if serial else "udp")
    if "-DFASTBEE_CUSTOM_FEATURES=1" in flags:
        manifest["customFeatures"] = True
    pin = micro_ros_pin(flags)
    if pin:
        manifest["microRosSha256"] = pin
    if osptek_profile():
        manifest.update(environment="esp32s3-F16R8", boardProfile="osptek-touch-lcd-4-pro",
                        imageId="esp32s3-F16R8/osptek4pro", releaseApproved=False)
    with open(os.path.join(out_dir, "manifest.json"), "w", encoding="utf-8") as fp:
        json.dump(manifest, fp, indent=2)
        fp.write("\n")


def archive_common_outputs(out_dir):
    build_dir = normalize_path(env.subst("$BUILD_DIR"))
    copy_if_exists(os.path.join(build_dir, "bootloader.bin"), out_dir)
    copy_if_exists(os.path.join(build_dir, "partitions.bin"), out_dir)
    copy_if_exists(os.path.join(build_dir, "ota_data_initial.bin"), out_dir)


def application_receipt(firmware_path):
    # Keep the raw flags local. Include exclusions and board settings even
    # when they have no effect on the Web capability manifest.
    flags = resolved_build_flags()
    if not flags:
        raise RuntimeError("Missing application build flags")
    inputs = {
        "environment": pio_env_name(),
        "board": env.subst("$BOARD"),
        "flash": configured_flash_size(),
        "offset": env.subst("$ESP32_APP_OFFSET"),
        "partitions": hashlib.sha256(Path(partition_table_path()).read_bytes()).hexdigest(),
        "flags": flags,
        "unflags": list(env.get("BUILD_UNFLAGS") or []),
        "srcFlags": list(env.get("SRC_BUILD_FLAGS") or []),
    }
    pin = micro_ros_pin(flags, verify=True)
    if pin:
        inputs["microRosSha256"] = pin
    return {
        "firmwareSha256": hashlib.sha256(Path(firmware_path).read_bytes()).hexdigest(),
        "inputsSha256": hashlib.sha256(json.dumps(inputs, sort_keys=True).encode("utf-8")).hexdigest(),
    }


def has_matching_application(firmware_path):
    try:
        previous = json.loads(Path(firmware_path + ".fastbee.json").read_text(encoding="utf-8"))
        return previous == application_receipt(firmware_path)
    except (OSError, ValueError):
        return False


def archive_firmware(target, source, env):
    firmware_path = normalize_path(target[0])
    validate_firmware_capacity(firmware_path)
    receipt = application_receipt(firmware_path)
    out_dir = build_dist_dir()
    archive_common_outputs(out_dir)
    copy_if_exists(firmware_path, out_dir, "firmware.bin")
    write_manifest(out_dir, firmware_path, include_fs=False)
    # Only the application post-action may attest the compiler inputs.
    Path(firmware_path + ".fastbee.json").write_text(json.dumps(receipt), encoding="utf-8")

    factory_path = os.path.join(out_dir, "factory.bin")
    try:
        if merge_factory(factory_path, firmware_path, include_fs=False):
            print("[FastBee] Archived factory image: {}".format(factory_path))
    except Exception as exc:
        print("[FastBee] WARNING: factory merge failed: {}".format(exc))


def archive_filesystem(target, source, env):
    fs_path = normalize_path(target[0])
    firmware_path = os.path.join(normalize_path(env.subst("$BUILD_DIR")), "{}.bin".format(env.subst("$PROGNAME")))
    if not has_matching_application(firmware_path):
        if pio_env_name() in F4_CONTROL:
            raise RuntimeError("F4 control requires a matching application before buildfs")
        # uploadfs can legitimately run first. Keep its LittleFS and verified
        # Web files in the build directory, leaving any prior PIO/IDF archive
        # intact. Never infer the identity of an old app from buildfs flags.
        build_dir = os.path.dirname(fs_path)
        archive_web_assets(build_dir)
        print("[FastBee] WARNING: filesystem only in {}. No matching application receipt; "
              "build the application and rerun buildfs for a merged archive.".format(build_dir))
        return
    validate_firmware_capacity(firmware_path)
    out_dir = build_dist_dir()
    archive_common_outputs(out_dir)
    copy_if_exists(fs_path, out_dir, "littlefs.bin")
    copy_if_exists(fs_path, out_dir, "factory-littlefs.bin")
    archive_web_assets(out_dir)
    write_manifest(out_dir, firmware_path, include_fs=True)
    factory_fs_path = os.path.join(out_dir, "factory-with-fs.bin")
    if pio_env_name() in F4_CONTROL:
        if not merge_factory(factory_fs_path, firmware_path, include_fs=True):
            raise RuntimeError("F4 control requires the complete Web filesystem and boot images")
        verify = runpy.run_path(os.path.join(project_dir(), "scripts", "robot-ros", "control_image.py"))
        evidence = verify["measure"](Path(out_dir), Path(firmware_path).with_suffix(".elf"), pio_env_name())
        Path(out_dir, "control.json").write_text(json.dumps(evidence, indent=2) + "\n", encoding="utf-8")
        return
    try:
        if merge_factory(factory_fs_path, firmware_path, include_fs=True):
            print("[FastBee] Archived factory+fs image: {}".format(factory_fs_path))
    except Exception as exc:
        print("[FastBee] WARNING: factory+fs merge failed: {}".format(exc))


def install_archive_hooks():
    builders = env.get("BUILDERS", {})
    if "ElfToBin" not in builders:
        return
    if env.get("__FASTBEE_ARTIFACT_HOOKS_READY"):
        return

    firmware_target = "$BUILD_DIR/${PROGNAME}.bin"
    filesystem_target = "$BUILD_DIR/${ESP32_FS_IMAGE_NAME}.bin"
    # Upgrade pre-receipt caches on the next app build, never on buildfs.
    if not has_target(*FS_TARGETS, "nobuild") and not has_matching_application(normalize_path(firmware_target)):
        env.AlwaysBuild(firmware_target)
    env.AddPostAction(firmware_target, archive_firmware)
    env.AddPostAction(filesystem_target, archive_filesystem)
    env.Replace(__FASTBEE_ARTIFACT_HOOKS_READY=True)


# PlatformIO injects ``env`` before evaluating extra_scripts. Keeping the
# import-time work guarded also lets host-side unit tests load helper
# functions without a live SCons environment.
if "env" in globals():
    flags = resolved_build_flags()
    if env.get("PIOENV") == S3_N4:
        validate_s3_board(flags, "S3 N4")
    if env.get("PIOENV") in F4_CONTROL and "-DFASTBEE_ENABLE_ROBOT_PREVIEW=1" not in flags:
        raise ValueError("F4 control requires an authenticated robot console")
    if any(re.search(r'FASTBEE_(?:ROBOT|ENABLE_(?:ROBOT|MICRO_?ROS|DC_MOTOR|PCNT|MCPWM|PID_CONTROL|MOTOR_CLOSED_LOOP|IMU_|LIDAR|CHASSIS|ODOMETRY))', f) for f in flags):
        subprocess.run(["node", os.path.join(project_dir(), "scripts", "product-profiles.js"), pio_env_name()],
                       input=json.dumps(flags), text=True, check=True)
        validate_robot_preview_board(flags)
        if "-DFASTBEE_ENABLE_MICRO_ROS=1" in flags:
            integration = os.path.join(project_dir(), "scripts", "robot-ros", "integration.py")
            runpy.run_path(integration)["configure_platformio"](env, flags)
    configure_riscv_codegen(env)
    prepare_filesystem_staging()
    install_archive_hooks()
