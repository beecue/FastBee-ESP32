"""Resolve a verified ESP-IDF build and its matching comparison under the repository lock."""
import json
import math
import os
import re
import sys
from datetime import datetime
from pathlib import Path

from build import IMAGES, _micro_ros, board_profile
from compare import pio_options, project_define
from compare_images import inspect_images
from entry import (BUILD_TARGETS, DEVELOPMENT_TARGETS, HERE, ROOT, digest, inputs, local, read,
                   require_lock, sha, tree, verify_files)


def check_robot_package(base, env, built, baseline):
    # Archive-only runs may happen after the isolated PIO tree was deleted.
    # Only a ROS image needs the current external SDK and its manifest pin.
    if built["defines"].get("FASTBEE_ENABLE_MICRO_ROS") != "1":
        if "microRosSha256" in baseline or "microRosSha256" in built:
            raise ValueError("Unexpected micro-ROS package receipt")
        return None
    ros = _micro_ros(env, built["defines"], base / "pio")
    pin = ros["sha256"]
    if (baseline.get("microRosSha256") != pin or built.get("microRosSha256") != pin
            or read(base / "idf/c0.lock.json").get("microRos") != pin):
        raise ValueError("IDF and PlatformIO micro-ROS receipts differ")
    return pin


def valid_ninja_command(argv, project, *, windows, micro_ros):
    if not project or len(argv) < 2 or Path(argv[1]).name != "idf.py":
        return False
    expected = ["-B", str(Path(project) / "b"), "-G", "Ninja"]
    if windows and micro_ros:
        expected.extend(["-D", "CMAKE_NINJA_FORCE_RESPONSE_FILE=ON"])
    return argv[2:] == [*expected, "build"]


def check_build(base, env, source, receipt, report):
    built, baseline = (read(base / name) for name in ("built.json", "baseline.json"))
    idf = base / "idf"
    if (baseline["env"] != env or baseline["source"] != source or built["target"] != env or
            built["source"] != source or built["boardProfile"] != board_profile(env) or
            type(built["exit"]) is not int or built["exit"] != 0 or
            built["cold"] is not True or built["changed"] != []):
        raise ValueError("Invalid IDF build or PlatformIO baseline")
    jobs = built["jobLimit"]
    if ((jobs is not None and (type(jobs) is not int or jobs <= 0)) or
            jobs != baseline["jobLimit"] or jobs != built["ninjaPool"]["depth"]):
        raise ValueError("Build job limits differ")
    for stage in (baseline, built):
        if not stage["commands"] or any(
                type(cmd["rc"]) is not int or cmd["rc"] != 0 or
                type(cmd["seconds"]) not in (float, int) or
                not math.isfinite(cmd["seconds"]) or cmd["seconds"] < 0 for cmd in stage["commands"]):
            raise ValueError("Missing or failed build command")
    pio_commands = baseline["commands"]
    if (len(pio_commands) != (3 if baseline["cached"] else 4) or
            pio_commands[-3]["argv"] != pio_commands[-1]["argv"] or
            pio_commands[-3]["argv"][-5:] != ["run", "-e", env, "-t", "envdump"] or
            pio_commands[-2]["argv"] != ["node", "scripts/run-firmware-tests.js", "--framework=pio", env]):
        raise ValueError("Invalid PlatformIO baseline commands")
    commands = built["commands"]
    if ([cmd["log"] for cmd in commands] != ["gcc.log", "build.log", "incremental.log"] or
            not valid_ninja_command(commands[1]["argv"], built.get("project"), windows=os.name == "nt",
                                    micro_ros=built["defines"].get("FASTBEE_ENABLE_MICRO_ROS") == "1") or
            commands[1]["argv"] != commands[2]["argv"] or
            commands[1]["seconds"] != built["build_seconds"] or
            commands[2]["seconds"] != built["incremental_seconds"] or
            read(idf / "commands.json") != commands):
        raise ValueError("Invalid cold or incremental build commands")
    fields = ("cold", "commands", "build_seconds", "incremental_seconds",
              "input_sha256", "build_sha256", "incremental_sha256")
    if report["build"] != {name: built[name] for name in fields}:
        raise ValueError("Comparison build record mismatch")

    hashes = built["hashes"]
    if (built["build_sha256"] != built["incremental_sha256"] or
            not IMAGES.keys() <= built["build_sha256"].keys() or
            not built["build_sha256"].items() <= hashes.items() or
            hashes["inputs.json"] != built["input_sha256"] or
            not built["input_count"] or len(read(idf / "inputs.json")) != built["input_count"] or
            hashes != report["digests"]["idf"] or read(idf / "outputs.json") != hashes or
            read(idf / "result.json") != built):
        raise ValueError("Inconsistent IDF input, cold or incremental build digests")
    # _archive hashes everything except the two receipts written afterwards.
    if (not {"firmware.map", "project_description.json", "build.ninja", "compile_commands.json",
             "c0.lock.json", "partitions.csv", "flasher_args.json", "sdkconfig"} <= hashes.keys() or
            hashes.keys() != receipt["idf"].keys() - {"outputs.json", "result.json"} or
            not hashes.items() <= receipt["idf"].items()):
        raise ValueError("IDF comparison digests differ from the build archive")
    pio = report["digests"]["pio"]
    required = {"manifest.json", "firmware.elf", "firmware.map", "firmware.bin", "sdkconfig.h",
                "partitions.bin", "bootloader.bin", "boot_app0.bin", "littlefs.bin",
                "factory-with-fs.bin", "build-options.txt"}
    if not required <= pio.keys() or not pio.items() <= receipt["pio"].items():
        raise ValueError("PlatformIO comparison digests differ from the build archive")
    web = {k: v for k, v in receipt["pio"].items() if k.startswith("www/")}
    files = report["images"]["filesystem"]["files"]
    if ("www/web-resource-manifest.json" not in web or
            web != {k: v for k, v in files.items() if k.startswith("www/")}):
        raise ValueError("Web archive differs from LittleFS report")
    flags, defines = pio_options(base / "pio")
    if not defines or defines != {k: v for k, v in built["defines"].items() if project_define(k)}:
        raise ValueError("Build capability definitions differ")
    return flags, check_robot_package(base, env, built, baseline)


def check_images(base, latest, env, flags, report):
    # Reuse the original image checks against the matching source tree. The
    # temporary PIO build directory may already have been reclaimed.
    ctx = dict(pio=ROOT, artifacts=base / "pio", env=env)
    images = inspect_images(ctx, base / "idf", flags, report["digests"])
    filename = "idf-factory-with-fs.bin"
    images["idf"]["file"] = filename
    if images != report["images"]:
        raise ValueError("Factory images, LittleFS or Web differ from comparison")
    for framework in ("pio", "idf"):
        expected = dict(app=images[framework]["app"], slotFree=images[framework]["slotFree"],
                        fs=images["filesystem"]["allocated"], fsFree=images["filesystem"]["free"])
        if not expected.items() <= report[framework].items():
            raise ValueError("Comparison resource sizes differ from images")
    if report["delta"] != {key: report["idf"][key] - value if value is not None else None
                           for key, value in report["pio"].items()}:
        raise ValueError("Comparison resource delta mismatch")
    expected = images["idf"]["mergedSHA256"]
    verify_files(latest, {filename: expected})
    return expected


def resolve(env):
    require_lock()
    if env not in BUILD_TARGETS:
        raise ValueError("Unknown firmware target")
    folder = local(ROOT / "artifacts/idf" / env)
    receipt = read(local(folder / "latest.json"))
    stamp = receipt["run"]
    if not re.fullmatch(r"\d{8}T\d{12}Z", stamp):
        raise ValueError("Invalid build identifier")
    base = local(folder / stamp)
    latest = local(max(p for p in folder.iterdir() if re.fullmatch(r"\d{8}T\d{12}Z", p.name)))
    manifest = inputs(ROOT)
    source = digest(manifest)
    if (receipt["env"] != env or receipt["source"] != source or
            read(local(base / "receipt.json")) != receipt):
        raise ValueError("Stale IDF receipt. Rebuild this environment.")
    frameworks = dict(target=env.split("-")[0], reference="platformio/arduino", candidate="espidf",
                      component="framework-arduinoespressif32")
    for directory, mode in ((base, "build"), (latest, "compare")):
        status = read(local(directory / "status.json"))
        start, end = (datetime.strptime(status[k], "%Y%m%dT%H%M%S%fZ") for k in ("start", "end"))
        if (type(status["exit"]) is not int or status["exit"] != 0 or end < start or
                status["mode"] != mode or status["source"] != source or
                status["env"] != env or status["frameworks"] != frameworks or
                read(local(directory / "inputs.json")) != manifest):
            raise ValueError("A successful IDF build and comparison are required")
    if (status["build"] != stamp or
            status["analysis"] != {p.name: sha(p) for p in HERE.glob("compare*.py")}):
        raise ValueError("Comparison references a different build or analysis")
    verify_files(latest, {"compare.json": status["reportSHA256"]})
    verify_files(base, {"baseline.json": receipt["baseline"], "built.json": receipt["result"]})
    for name in ("idf", "pio"):
        if not receipt[name] or tree(base / name) != receipt[name]:
            raise ValueError(f"{name} archive differs from receipt")
    report = read(latest / "compare.json")
    if (report["source"] != source or report["env"] != env or
            report["frameworks"] != status["frameworks"]):
        raise ValueError("Comparison identity mismatch")
    flags, pin = check_build(base, env, source, receipt, report)
    expected = check_images(base, latest, env, flags, report)
    if (inputs(ROOT) != manifest or
            status["analysis"] != {p.name: sha(p) for p in HERE.glob("compare*.py")}):
        raise ValueError("Inputs changed during artifact validation")
    idf, pio = base / "idf", base / "pio"
    paths = dict(app=idf / "firmware.bin", bootloader=idf / "bootloader.bin",
                 partitions=idf / "partitions.bin", littlefs=pio / "littlefs.bin",
                 ota=idf / "ota_data_initial.bin", elf=idf / "firmware.elf",
                 map=idf / "firmware.map", manifest=pio / "manifest.json", www=pio / "www",
                 merged=latest / "idf-factory-with-fs.bin", compare=latest / "compare.json")
    result = dict(env=env, source=source, build=stamp, run=base, sha256=expected, **paths)
    if env in DEVELOPMENT_TARGETS:
        if read(paths["manifest"]).get("developmentOnly") is not True:
            raise ValueError("Missing development-only PlatformIO manifest")
        result["developmentOnly"] = True
    if pin:
        result["microRosSha256"] = pin
    return result


if __name__ == "__main__":
    try:
        if len(sys.argv) != 2:
            raise ValueError("Expected one environment")
        print(json.dumps(resolve(sys.argv[1]), default=str))
    except Exception as error:
        sys.exit(f"IDF artifacts: {error}")
