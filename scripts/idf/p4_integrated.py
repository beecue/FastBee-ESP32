"""Build one GC2145 + Hosted + pedestrian FastBee trial. Neither deployment nor publication."""
import argparse
from pathlib import Path
import hashlib
import json
import shutil
import subprocess

import camera_bsp
import entry
import p4_firmware as base
import probe_p4_application as app
import probe_p4_arduino as host
import probe_camera
from build import _environment, job_limit
from p4_capture.firmware import PERSON

# Preserve the complete low 8 MiB except for the partition table. The
# deployment tool must migrate the old NVS and private LittleFS before switching.
PARTS = {
    "factory": dict(type=0, subtype=0, offset=0x800000, size=0x680000),
    "nvs": dict(type=1, subtype=2, offset=0xe80000, size=0x10000),
    "spiffs": dict(type=1, subtype=130, offset=0xe90000, size=0x170000),
}
OFFSETS = {**base.OFFSETS, "littlefs.bin": PARTS["spiffs"]["offset"]}


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def bench(root, spec):
    # Read only numeric measurements and offline hashes. Never package site files.
    results = {}
    for name in ("capture", "person", "base"):
        kind = name if name == "base" else "diagnostic"
        build = entry.local(root / spec[name]["build"])
        deployed = entry.local(root / spec[name]["deployment"])
        image = "firmware" if kind == "base" else "p4_capture"
        receipt = entry.read(build / "receipt.json")
        hashes = receipt.get("hashes", receipt.get("sha256"))
        flash = entry.read(deployed / "receipt.json")
        elf = entry.sha(build / (image + ".elf"))
        payload = (build / (image + ".bin")).read_bytes()
        require(flash["written"] and flash["verified"] and flash["expected"] == entry.sha(deployed / "post.bin"),
                "Unverified deployment")
        with (deployed / "post.bin").open("rb") as stream:
            stream.seek(PARTS["factory"]["offset"])
            require(stream.read(len(payload)) == payload, "Wrong installed application")
        require(receipt["environment"] == base.ENV and hashes[image + ".elf"] == elf and
                hashlib.sha256(payload).hexdigest() == hashes[image + ".bin"] and payload[176:208].hex() == elf,
                "Application mismatch")
        if kind == "base":
            data = entry.read(deployed / "restart.json")
            require(not receipt["camera"] and data[1][0] < data[0][0] and not data[1][-1] and
                    data[1][1] >= 256 * 1024 and data[1][2] >= 96 * 1024, "Base recovery or RAM")
            results[name] = dict(size=len(payload), elf=elf)
            continue
        logs = entry.local(root / spec[name]["run"])
        report = entry.read(logs / "result.json")
        require(report["application"] == elf and receipt.get("person", False) == (name == "person"),
                "Wrong measurement image")
        if name == "capture":
            require(report["decoded"] and report["sampleFrames"] >= 90 and report["encodedFrames"] >= 18000,
                    "No sustained capture")
        else:
            require(report["samples"] >= 120 and 0 < report["maxUs"] < 500000, "No inference measurements")
        rows = [json.loads(line) for line in (logs / ("metrics.jsonl" if name == "capture" else "inference.jsonl")).read_text().splitlines()]
        stages = {r["stage"]: r for r in rows if "stage" in r}
        start, end = stages[0], stages[6]
        require(all(row["revision"] == 103 and row["psramSize"] == 32 << 20 and
                    (k == 0 or row["pid"] == 0x2145) for k, row in stages.items()), "Wrong hardware")
        require(end["psram"] == start["psram"] and end["dram"] >= start["dram"] - 1024 and
                end["largest"] >= 96 * 1024 and end["stack"] >= 4096, "Incomplete release")
        results[name] = dict(size=len(payload), elf=elf, pid=end["pid"], internal=start["dram"] - end["dramMin"],
                             psram=start["psram"] - end["psramMin"])
    return results


CDC = Path("components/framework-arduinoespressif32/cores/esp32/HWCDC.cpp")
CDC_SOURCE = "b1f7e7a8718a8f31ab61d0a0f9226abfc879d90dff3d46c8c7cce1013b0eaee4"
CDC_PATCH = Path(__file__).resolve().parents[2] / "patches/hiwonder-p4c5-hwcdc.patch"
CDC_PATCHED = "07c8e99af66f3b817b91673aeb4ff87bd163d485e92291a639c769d3e6b7126b"


def stage_cdc(work):
    # Operate on a private staged component only. No installed SDK edits.
    root = entry.ROOT.resolve()
    directory = (work / "components/framework-arduinoespressif32").resolve()
    target = (work / CDC).resolve(strict=True)
    require(directory.is_relative_to(root / "tmp") and target == directory / "cores/esp32/HWCDC.cpp"
            and target.stat().st_nlink == 1 and entry.sha(target) == CDC_SOURCE, "Unexpected HWCDC source")
    patch = CDC_PATCH.read_bytes().replace(b"\r\n", b"\n")
    require(hashlib.sha256(patch).hexdigest() ==
            "cbfc0180de6aa374699cb6d6cde97acba27b6a4e86ce82cd90de0a170f027c5c", "Unreviewed HWCDC patch")
    checkout = Path(subprocess.check_output(["git", "rev-parse", "--show-toplevel"],
                                            cwd=root, text=True).strip()).resolve()
    prefix = directory.relative_to(checkout).as_posix()
    subprocess.run(["git", "-c", "core.autocrlf=false", "apply", "--whitespace=nowarn",
                    "--directory=" + prefix, "-"], cwd=checkout, input=patch, check=True)
    require(entry.sha(target) == CDC_PATCHED, "HWCDC patch mismatch: " + entry.sha(target))


class Trial:
    parts = PARTS

    def __init__(self, measurements, ini):
        self.stats = measurements
        self.flags = [f.replace("=0", "=1") if f in ("-DFASTBEE_ENABLE_CAMERA=0",
                      "-DFASTBEE_ENABLE_CAMERA_PERSON=0") else f for f in app.options(ini)]
        self.flags.append("-DFASTBEE_HIWONDER_CAMERA_TRIAL=1")
        peaks = [measurements[k]["internal"] for k in ("person", "capture")]
        require(all(0 < p <= 96 * 1024 for p in peaks), "Invalid measured stage peak")
        # Sum both standalone peaks, two 32 KiB workers, a 32 KiB session
        # and 4 KiB task metadata. Combined runtime measurements are separate.
        peak = sum(peaks)
        budget_kib = ((peak + 4095) // 4096) * 4 + 100
        flash = sum(measurements[k]["size"] for k in ("person", "capture"))
        self.header = f"""#pragma once
#if !FASTBEE_BOARD_HIWONDER_P4C5_CAM || !FASTBEE_HIWONDER_CAMERA_TRIAL || !defined(ESP_PLATFORM)
#error Wrong board for local GC2145 trial
#endif
#define FASTBEE_CAMERA_RAM_BYTES {budget_kib * 1024}
#define FASTBEE_CAMERA_MIN_DRAM_KB {budget_kib + 96}
#define FASTBEE_CAMERA_FLASH_KB {(flash + 1023) // 1024}
#define FASTBEE_CAMERA_PROFILE_VERIFIED ({measurements['capture']['pid']} == 0x2145 && {measurements['person']['pid']} == 0x2145 && {peak} + 102400 <= FASTBEE_CAMERA_RAM_BYTES)
"""

    def prepare(self, work, tools, args, includes, compiled, required):
        app.prepare_project(work, tools, includes, compiled, camera_bsp.probe_defaults(args.root),
                            self.flags, host.ARDUINO, True)
        stage_cdc(work)
        (work / "main/bench.h").write_text(self.header, encoding="ascii")
        with (work / "main/CMakeLists.txt").open("a") as file:
            file.write('\ntarget_compile_options($' + '{COMPONENT_LIB} PRIVATE -include "$' +
                       '{CMAKE_CURRENT_LIST_DIR}/bench.h")\n')
        with (work / "main/idf_component.yml").open("a") as file:
            for name, (version, _) in PERSON.items():
                file.write(f'  {name}: "{version}"\n')
        required.update({key: "y" for key in probe_camera.MODEL_SETTINGS})
        required.update(COMPILER_OPTIMIZATION_SIZE="y", ESP_VIDEO_ENABLE_ISP_VIDEO_DEVICE="y",
                        ESP_SYSTEM_PANIC_PRINT_REBOOT="y", ESP_SYSTEM_PANIC_REBOOT_DELAY_SECONDS="3")

    def check_components(self, work, lock):
        import yaml
        pins = yaml.safe_load(lock.read_text())["dependencies"]
        pins.update({name: dict(version=v, component_hash=h) for name, (v, h) in PERSON.items()})
        active = yaml.safe_load((work / "dependencies.lock").read_text())["dependencies"]
        require(set(active) == set(pins), "Dependency inventory changed")
        for key, pin in pins.items():
            require(all(active[key].get(f) == pin.get(f) for f in ("component_hash", "version")),
                    "Unapproved component " + key)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    parser.add_argument("--evidence", type=Path, required=True)
    parser.add_argument("--libraries", type=Path, required=True)
    args = parser.parse_args()
    args.revision = 103
    entry.require_lock()
    entry.check_python()
    tools = entry.find_tools(base.CHIP)
    root = entry.ROOT
    source = Path(__file__).resolve().parents[2]
    libs = entry.local(args.libraries.resolve())
    proof = bench(root, entry.read(entry.local(args.evidence.resolve())))
    trial = Trial(proof, (source / "platformio.ini").read_text(encoding="utf-8-sig"))
    output = entry.local(root / "artifacts/p4-camera" / entry.stamp() / base.ENV)
    output.mkdir(parents=True)
    print("P4 output", output, flush=True)
    work = entry.local(root / "tmp/fastbee-usb28")
    work.mkdir(exist_ok=True)
    env = _environment(tools, work, base.CHIP)
    env.update(ESP_IDF_VERSION="5.5", IDF_COMPONENT_MANAGER="1", IDF_COMPONENT_CHECK_NEW_VERSION="0",
               IDF_COMPONENT_CACHE_PATH=str(root / "tmp/p4cache"))
    includes = [source / "include", source / "src", *app.library_headers(libs, entry.read(entry.HERE / "libraries.json")["common"])]
    sources = app.units(source / "src")
    def snapshot():
        files = [source / f for f in ("package.json", "package-lock.json", "platformio.ini")]
        for folder in ("include", "src", "web-src", "scripts"):
            files.extend(entry.files(source / folder))
        return {**{p.relative_to(source).as_posix(): entry.sha(p) for p in files},
                "config": entry.digest(entry.tree(root / "data/config")), "libraries": entry.digest(entry.tree(libs)),
                "patches": entry.digest(entry.tree(root / "patches")), "bsp": entry.digest(camera_bsp.audit(args.root)),
                "patches/hiwonder-p4c5-hwcdc.patch": entry.sha(CDC_PATCH),
                "measurements": entry.digest(proof)}
    before = snapshot()
    entry.save(output / "inputs.json", before)
    inventory = dict(sources=[str(path) for path in sources], flags=trial.flags, root=str(source),
                     config={k:v for k,v in before.items() if k.startswith("scripts/idf/") or k in
                             ("patches", "bsp", "libraries", "platformio.ini", "measurements")})
    stamp = work / "configured.json"
    if not stamp.exists():
        app.verify_patches(work, libs)
        compiled = sources + app.stage_onewire(work, app.third_party(includes[2:]))
        base.configure(work, tools, args, env, includes, compiled, trial)
        entry.save(stamp, inventory)
    else:
        require(entry.read(stamp) == inventory and (work / "main/bench.h").read_text() == trial.header,
                "Build options changed, use a fresh build directory")
        trial.check_components(work, entry.HERE / "p4-application.lock")
    require(entry.sha(work / CDC) == CDC_PATCHED, "Staged HWCDC source changed")
    files = (CDC.as_posix(), "sdkconfig", "dependencies.lock", "build/compile_commands.json", "build/build.ninja",
             "main/CMakeLists.txt", "main/bench.h", "partitions.csv")
    effective = {name: entry.sha(work / name) for name in files}
    entry.save(output / "effective.json", effective)
    fs, web = base.web_image(output, trial.flags, source, PARTS, True)
    entry.save(output / "filesystem.json", web)
    subprocess.run([tools["ninja"], "-C", "build", f"-j{min(10, job_limit() or 4)}", "all"],
                   cwd=work, env=env, check=True)
    symbols = app.verify_elf(tools, work, env)
    for name in ("esp_video_init", "esp_h264_enc_hw_new", "CameraDriver", "CameraPlatform", "PedestrianDetect"):
        require(name in symbols, "Missing camera symbol " + name)
    firmware = (work / "build/fastbee_p4_objects.bin").read_bytes()
    model, = (work / "managed_components/espressif__pedestrian_detect/models/p4").rglob("*pico_s8_v1.espdl")
    require(entry.sha(model) == probe_camera.P4_MODEL_SHA256 and model.read_bytes() in firmware, "Missing PICO model")
    entry.verify_files(work, effective)
    result = base.package(work, output, 103, fs, PARTS, OFFSETS)
    entry.validate_inputs(before, snapshot())
    entry.require_lock()
    entry.save(output / "receipt.json", dict(environment=base.ENV, profile="hiwonder-p4c5-cam",
        inputs=entry.digest(before), revision=103, hashes=entry.tree(output), camera=True, person=True,
        model=entry.sha(model), concurrent=True, concurrentVerified=False, measurements=proof, mergedOfflineOnly=True,
        releaseApproved=False, written=False, verified=False, hardware="NOT_RUN", **result))
    print("P4 build verified", output / "receipt.json", flush=True)


if __name__ == "__main__":
    main()
