"""Build an isolated camera measurement app for the ESP32-P4 v1.3 bench. No flashing."""
import argparse
import datetime
import json
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
import camera_bsp
import compare_images
import entry
import probe_camera
from build import _environment, job_limit

PARTITIONS = """factory,app,factory,0x800000,0x500000
nvs,data,nvs,0xd00000,0x10000
spiffs,data,spiffs,0xd10000,0x2f0000
"""
SETTINGS = {
    **{k: v for k, v in {**camera_bsp.SHARED, **camera_bsp.PROBE}.items()
       if k.startswith(("ESP_VIDEO_", "CAMERA_"))},
    "ESP32P4_SELECTS_REV_LESS_V3": "y", "ESP32P4_REV_MIN_100": "y",
    "ESPTOOLPY_FLASHMODE_DIO": "y", "ESPTOOLPY_FLASHFREQ_40M": "y", "ESPTOOLPY_FLASHSIZE_16MB": "y",
    "SPIRAM": "y", "SPIRAM_SPEED_200M": "y", "SPIRAM_MODE_HEX": "y",
    "ESP_CONSOLE_USB_SERIAL_JTAG": "y", "ESP_CONSOLE_SECONDARY_NONE": "y", "ESP_MAIN_TASK_STACK_SIZE": "16384",
    "LOG_DEFAULT_LEVEL_ERROR": "y", "ESP_SYSTEM_PANIC_PRINT_REBOOT": "y",
    "ESP_SYSTEM_PANIC_REBOOT_DELAY_SECONDS": "3",
    "PARTITION_TABLE_CUSTOM": "y", "PARTITION_TABLE_CUSTOM_FILENAME": '"camera.csv"',
    "COMPILER_OPTIMIZATION_PERF": "y",
}

PERSON = {
    **probe_camera.MODEL_PINS,
    "espressif/dl_fft": ("0.8.0", "965be7152132b365061abf5fc5fc7b85e525f73b94a204cdda61cfe9572c0d77"),
    "espressif/esp_new_jpeg": ("1.0.2", "e1e7e6991193c41ed6c9fc386702aa7821433319e7aa9c3147cd3236310cd69c"),
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bsp", type=Path)
    parser.add_argument("--person", action="store_true", help="Isolated live inference instead of encoding")
    args = parser.parse_args()
    entry.require_lock()
    entry.check_python()
    import yaml
    tools = entry.find_tools("esp32p4")
    root = entry.ROOT
    work = root / ("tmp/fastbee-person" if args.person else "tmp/fastbee-capture")
    settings = dict(SETTINGS)
    if args.person:
        settings.update({key: "y" for key in probe_camera.MODEL_SETTINGS})
        settings["ESP_MAIN_TASK_STACK_SIZE"] = "32768"
    if work.resolve() != work:
        raise ValueError("Unexpected work directory")
    base = root / "include"
    headers = sorted((base / "camera").rglob("*.h"))
    headers.extend(base / "core" / name for name in
                   ("CameraService.h", "FeatureInstanceRegistry.h", "MemoryBudget.h", "BoardProfile.h", "ChipConfig.h"))
    headers.append(base / "peripherals/drivers/P4CameraDriver.h")
    lock = HERE.parent / "p4-application.lock"
    sources = [*headers, HERE / "main.cpp", Path(__file__), lock, HERE.parent / "camera_bsp.py",
               HERE.parent / "entry.py", HERE.parent / "build.py", HERE.parent / "compare_images.py", tools["constraints"]]

    sources.append(HERE.parent / "probe_camera.py")
    if args.person:
        sources.append(HERE / "person.cpp")

    def fingerprint():
        return {p.relative_to(root).as_posix(): entry.sha(p) for p in sources}

    inputs = fingerprint()
    vendor = camera_bsp.audit(args.bsp)["inputSha256"]
    out = root / "artifacts/p4-camera" / datetime.datetime.now().strftime("%Y%m%d-%H%M%S-%f") / "capture"
    out.mkdir(parents=True)
    print(out, flush=True)
    (out / "inputs.json").write_text(json.dumps({"project": inputs, "bsp": vendor}, indent=2))
    for sub in ("t", "tools", "main"):
        (work / sub).mkdir(parents=True, exist_ok=True)
    files = {
        "tools/espidf.constraints.v5.5.txt": tools["constraints"].read_bytes(),
        "camera.csv": PARTITIONS.encode(),
        "sdkconfig.defaults": "".join(f"CONFIG_{k}={v}\n" for k, v in settings.items()).encode(),
        "CMakeLists.txt": b"""cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
set(COMPONENTS main)
project(p4_capture)
""",
        "main/CMakeLists.txt": b'idf_component_register(SRCS "main.cpp" INCLUDE_DIRS ".")\n',
        "main/idf_component.yml": b'dependencies:\n  espressif/esp_h264: "1.4.1"\n  espressif/esp_video: "2.6.0"\n',
        "main/main.cpp": (HERE / "main.cpp").read_bytes(),
        **{"main/" + p.relative_to(base).as_posix(): p.read_bytes() for p in headers},
    }
    if args.person:
        files["main/person.cpp"] = (HERE / "person.cpp").read_bytes()
        files["main/CMakeLists.txt"] = (
            b'idf_component_register(SRCS "main.cpp" "person.cpp" INCLUDE_DIRS ".")\n'
            b'target_compile_definitions(${COMPONENT_LIB} PRIVATE P4_BENCH_PERSON=1)\n')
        for name, (version, _) in PERSON.items():
            files["main/idf_component.yml"] += f'  {name}: "{version}"\n'.encode()
    for name, data in files.items():
        path = work / name
        path.parent.mkdir(parents=True, exist_ok=True)
        if not path.exists() or path.read_bytes() != data:
            path.write_bytes(data)
    env = _environment(tools, work, "esp32p4")
    env.update(ESP_IDF_VERSION="5.5", IDF_COMPONENT_MANAGER="1", IDF_COMPONENT_CACHE_PATH=str(root / "tmp/p4cache"))

    def run(argv, logfile):
        with (out / logfile).open("wb") as stream:
            subprocess.run(argv, cwd=work, env=env, stdout=stream, stderr=subprocess.STDOUT, check=True)

    # Regenerate the SDK config from the reviewed defaults on each variant change.
    marker = work / "settings.sha256"
    digest = entry.sha(work / "sdkconfig.defaults")
    if not marker.is_file() or marker.read_text() != digest:
        (work / "sdkconfig").unlink(missing_ok=True)
        marker.write_text(digest)
    run([tools["cmake"], "-G", "Ninja", "-B", "build", "-DPYTHON=" + str(tools["python"])], "cmake.log")
    config = (work / "sdkconfig").read_text(encoding="utf-8").splitlines()
    camera_bsp.require_config(config, {**settings, "ESP_VIDEO_ENABLE_ISP_VIDEO_DEVICE": "y",
                                       "IDF_TARGET": '"esp32p4"', "ESP32P4_REV_MIN_FULL": "100",
                                       "ESP32P4_REV_MAX_FULL": "199", "PARTITION_TABLE_OFFSET": "0x8000"})
    if any("AUTO_DETECT_MIPI_INTERFACE_SENSOR=y" in line and "GC2145" not in line for line in config):
        raise ValueError("Unexpected MIPI sensor driver")
    pinned = yaml.safe_load(lock.read_text())["dependencies"]
    deps = yaml.safe_load((work / "dependencies.lock").read_text())["dependencies"]
    if args.person:
        probe_camera.check_model({"dependencies": deps}, config)
        pinned.update({name: dict(version=v, component_hash=h) for name, (v, h) in PERSON.items()})
    for name, values in deps.items():
        if name not in pinned or name in ("espressif/esp_hosted", "espressif/esp_wifi_remote") or any(
                values.get(k) != pinned[name].get(k) for k in ("version", "component_hash")):
            raise ValueError("Unexpected dependency " + name)
    run([tools["ninja"], "-C", "build", f"-j{min(10, job_limit() or 4)}", "app", "partition-table"], "ninja.log")
    flash = entry.read(work / "build/flasher_args.json")
    if (flash["flash_settings"] != {"flash_mode": "dio", "flash_size": "16MB", "flash_freq": "40m"}
            or flash["app"] != {"offset": "0x800000", "file": "p4_capture.bin", "encrypted": "false"}
            or flash["partition-table"]["offset"] != "0x8000"):
        raise ValueError("Unreviewed application settings")
    if inputs != fingerprint() or vendor != camera_bsp.audit(args.bsp)["inputSha256"] or any(
            (work / name).read_bytes() != data for name, data in files.items()):
        raise ValueError("Build inputs changed")
    images = ["build/p4_capture.elf", "build/p4_capture.bin", "build/partition_table/partition-table.bin",
              "sdkconfig", "dependencies.lock", "camera.csv"]
    for name in images:
        shutil.copyfile(work / name, out / Path(name).name)
    app = (out / "p4_capture.bin").read_bytes()
    if args.person:
        models = work / "managed_components/espressif__pedestrian_detect/models/p4"
        model, = [p for p in models.rglob("*.espdl") if p.name.lower().endswith("pico_s8_v1.espdl")]
        if entry.sha(model) != probe_camera.P4_MODEL_SHA256 or model.read_bytes() not in app:
            raise ValueError("PICO_S8_V1 absent or changed")
    elf = entry.sha(out / "p4_capture.elf")
    if compare_images.decode_partitions((out / "partition-table.bin").read_bytes(), 16 << 20) != {
            "factory": dict(type=0, subtype=0, offset=0x800000, size=0x500000),
            "nvs": dict(type=1, subtype=2, offset=0xd00000, size=0x10000),
            "spiffs": dict(type=1, subtype=130, offset=0xd10000, size=0x2f0000)}:
        raise ValueError("Unexpected diagnostic partition table")
    if not (256 < len(app) <= 0x500000 and app[0] == 0xe9 and app[12:14] == b"\x12\x00"
            and app[176:208].hex() == elf and len((out / "partition-table.bin").read_bytes()) == 0xc00):
        raise ValueError("Unexpected application or partition image")
    receipt = {"environment": "esp32p4-F16R32", "application": "diagnostic-only", "written": False,
               "person": args.person,
               "verified": False, "appOffset": 0x800000, "partitionOffset": 0x8000,
               "sha256": {p.name: entry.sha(p) for p in out.iterdir()}}
    (out / "receipt.json").write_text(json.dumps(receipt, indent=2))
    print("P4 capture application built", elf)


if __name__ == "__main__":
    main()
