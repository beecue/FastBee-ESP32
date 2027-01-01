"""Link a temporary FastBee ELF for the JC1060P470C P4+C6. No device or image output.

Run with the repository lock and pinned IDF Python. Revision and SDIO settings
are build hypotheses only. No partition layout is selected for this board.
The combined probe also measures the separate display and base variants
in the same SDK build tree. Pass --single for a targeted recheck.
"""
import argparse
from pathlib import Path
import shutil
import subprocess
import tempfile

import camera_bsp
import entry
import jc_dsi_patch
from p4_driver_proof import witness
import probe_p4_application as app
import probe_p4_arduino as host
import probe_p4_atomic
from build import _environment, job_limit


PROFILE = "jc1060p470c-i-w-y-v3"
ENVIRONMENT = "esp32p4-F16R32"
LOCK = entry.HERE / "p4-application.lock"
ELF = "fastbee_p4_objects.elf"
# Wifi_scan delegates pin selection to Arduino. The local esp32p4 variant
# supplies these candidates. Neither that variant nor the bundled C6 binary
# proves the actual module wiring, reset timing or installed slave version.
SDIO = dict(CMD=19, CLK=18, D0=14, D1=15, D2=16, D3=17)
BOARD = {
    "ARDUINO_VARIANT": '"fastbee_jc1060"', "ARDUINO_SELECTIVE_COMPILATION": "y",
    "AUTOSTART_ARDUINO": "y", "ARDUINO_LOOP_STACK_SIZE": "16384", "FREERTOS_HZ": "1000",
    "ESP_CONSOLE_USB_SERIAL_JTAG": "y",
    "ESPTOOLPY_FLASHMODE_DIO": "y", "ESPTOOLPY_FLASHFREQ_80M": "y", "ESPTOOLPY_FLASHSIZE_16MB": "y",
    "SPIRAM": "y", "SPIRAM_SPEED_200M": "y", "SPIRAM_BOOT_INIT": "y", "SPIRAM_MEMTEST": "y",
    "SPIRAM_USE_MALLOC": "y",
}
RESOLVED = {
    "IDF_TARGET": '"esp32p4"', "SPIRAM_MODE_HEX": "y", "SPIRAM_IGNORE_NOTFOUND": "n",
    "ESP_HOSTED_IDF_SLAVE_TARGET": '"esp32c6"', "ESP_HOSTED_ENABLED": "y",
    "ESP_WIFI_REMOTE_ENABLED": "y", "ESP_WIFI_REMOTE_LIBRARY_HOSTED": "y",
    "ESP_HOSTED_SDIO_SLOT": "1", "ESP_HOSTED_SDIO_BUS_WIDTH": "4",
    "ESP_HOSTED_GPIO_SLAVE_RESET_SLAVE": "54",
    **{"ESP_HOSTED_SDIO_PIN_" + key: str(pin) for key, pin in SDIO.items()},
    **{"ARDUINO_SELECTIVE_" + key: "y" for key in host.LIBRARIES | app.EXTRA},
}
PIN_CHECK = """#include <Arduino.h>
#include "camera/boards/Jc1060P470C.h"
using Board = FastBee::Camera::Boards::Jc1060P470C;
static_assert(BOARD_SDIO_ESP_HOSTED_RESET == Board::c6Reset);
static_assert(BOARD_SDIO_ESP_HOSTED_CMD == Board::cmd && BOARD_SDIO_ESP_HOSTED_CLK == Board::clk);
static_assert(BOARD_SDIO_ESP_HOSTED_D0 == Board::data[0] && BOARD_SDIO_ESP_HOSTED_D1 == Board::data[1]);
static_assert(BOARD_SDIO_ESP_HOSTED_D2 == Board::data[2] && BOARD_SDIO_ESP_HOSTED_D3 == Board::data[3]);
"""


def settings(revision):
    # The reviewed V3.8 P4 boot and app headers both declare minFull=301.
    if not 301 <= revision <= 399:
        raise ValueError("Unsupported JC1060 P4 V3.8 revision group")
    values = {
        "ESP32P4_SELECTS_REV_LESS_V3": "n", "ESP32P4_REV_MIN_301": "y",
        "SLAVE_IDF_TARGET_ESP32C6": "y", "ESP_HOSTED_CP_TARGET_ESP32C6": "y",
        "ESP_HOSTED_P4_DEV_BOARD_NONE": "y", "ESP_HOSTED_SDIO_HOST_INTERFACE": "y",
        "ESP_HOSTED_SDIO_SLOT_1": "y", "ESP_HOSTED_SDIO_4_BIT_BUS": "y",
        "ESP_HOSTED_SDIO_CLOCK_FREQ_KHZ": "40000", "ESP_HOSTED_SDIO_GPIO_RESET_SLAVE": "54",
        "ESP_HOSTED_SDIO_RESET_ACTIVE_HIGH": "y", "ESP_HOSTED_SDIO_RESET_DELAY_MS": "1500",
        "ESP_HOSTED_SLAVE_RESET_ONLY_IF_NECESSARY": "y",
        "ESP_HOSTED_HOST_RESTART_NO_COMMUNICATION_WITH_SLAVE": "n",
        "ESP_HOSTED_TRANSPORT_RESTART_ON_FAILURE": "n", "ESP_WIFI_SOFTAP_SUPPORT": "y",
        # Keep the existing component lock but exclude capture and encoder devices.
        "ESP_VIDEO_ENABLE_MIPI_CSI_VIDEO_DEVICE": "n", "ESP_VIDEO_ENABLE_DVP_VIDEO_DEVICE": "n",
        "ESP_VIDEO_ENABLE_HW_H264_VIDEO_DEVICE": "n",
    }
    for name, pin in SDIO.items():
        suffix = "_4BIT_BUS" if name in ("D1", "D2", "D3") else ""
        values[f"ESP_HOSTED_PRIV_SDIO_PIN_{name}{suffix}_SLOT_1"] = str(pin)
    return values


def options(ini, display, audio):
    flags = app.shared_options(ini)
    if any(k.startswith(("FASTBEE_BOARD_", "FASTBEE_PROBE_", "FASTBEE_JC_", "FASTBEE_CAMERA_"))
           for k in flags):
        raise ValueError("Unexpected board selection in shared options")
    for feature in ("AUDIO", "VOICE_CHAT"):
        name = "FASTBEE_ENABLE_" + feature
        if flags.get(name) != "-D" + name + "=0":
            raise ValueError("Expected audio and voice chat off by default")
    for feature, enabled in dict(SCREEN_PANEL=display, SCREEN_UI=display, AUDIO=audio,
                                 ETHERNET=False, CELLULAR=False, OTA=False, OTA_FS=False).items():
        name = "FASTBEE_ENABLE_" + feature
        flags[name] = f"-D{name}={int(enabled)}"
    return sorted(flags.values()) + ["-DFASTBEE_BOARD_JC1060P470C=1", f"-DFASTBEE_JC_P4_DISPLAY={int(display)}",
                                     "-DFASTBEE_USE_PSRAM=1", "-DBOARD_HAS_PSRAM=1"]


def check_settings(lines, revision):
    camera_bsp.require_config(lines, {**BOARD, **settings(revision), **RESOLVED, **app.ELF_TLS})
    if any(line in lines for line in ("CONFIG_SLAVE_IDF_TARGET_ESP32C5=y", "CONFIG_ESP_HOSTED_CP_TARGET_ESP32C5=y",
                                      "CONFIG_PARTITION_TABLE_CUSTOM=y", "CONFIG_ESP_HOSTED_SLAVE_RESET_ON_EVERY_HOST_BOOTUP=y")):
        raise ValueError("Conflicting JC1060 BSP settings")


def check_symbols(symbols, display, audio, native_gb=False):
    checks = {"esp_hosted_get_coprocessor_fwversion": True, "createJcDisplayBackend": display,
              "esp_lcd_new_dsi_bus": display, "Gt911TouchBackend": display,
              "AudioEs8311": audio, "esp_video_init": False, "esp_h264_enc_hw_new": native_gb,
              "hostedBeginUpdate": False, "hostedWriteUpdate": False, "hostedActivateUpdate": False}
    for name, expected in checks.items():
        if (name in symbols) != expected:
            raise ValueError("Unexpected JC1060 ELF symbol selection: " + name)


def inputs(source, libraries):
    root = entry.ROOT
    fixed = [root / "platformio.ini", root / "scripts/apply-libdeps-patches.py", app.PATCH, jc_dsi_patch.PATCH]
    fixed += [p for p in entry.HERE.iterdir() if p.suffix in (".py", ".lock", ".json", ".txt")]
    return {**{p.relative_to(root).as_posix(): entry.sha(p) for p in fixed},
            **{p.relative_to(source).as_posix(): entry.sha(p)
               for folder in ("src", "include") for p in entry.files(source / folder)},
            "libraries": entry.digest(entry.tree(libraries))}


def link(work, tools, source, libraries, args, flags):
    includes = [source / "include", source / "src", *app.library_headers(
        libraries, entry.read(entry.HERE / "libraries.json")["common"])]
    app.verify_patches(work, libraries)
    check = work / "board_check.cpp"
    check.write_text(PIN_CHECK, encoding="utf-8")
    units = app.units(source / "src")
    compiled = [*units, *app.stage_onewire(work, app.third_party(includes[2:])), check]
    for folder in ("t", "tools"):
        (work / folder).mkdir()
    shutil.copyfile(tools["constraints"], work / "tools/espidf.constraints.v5.5.txt")
    defaults = "".join(f"CONFIG_{k}={v}\n" for k, v in settings(args.revision).items())
    app.prepare_project(work, tools, includes, compiled, defaults, flags, BOARD, elf=True)
    arduino = work / "components/framework-arduinoespressif32/CMakeLists.txt"
    with arduino.open("a", encoding="utf-8") as stream:
        stream.write("\ntarget_compile_definitions(${COMPONENT_LIB} PUBLIC ARDUINO_USB_MODE=1 ARDUINO_USB_CDC_ON_BOOT=1)\n")
    dsi = jc_dsi_patch.stage(work, tools["idf"]) if args.display else {}
    shutil.copyfile(LOCK, work / "dependencies.lock")
    env = _environment(tools, work, "esp32p4")
    env.update(ESP_IDF_VERSION="5.5", IDF_COMPONENT_MANAGER="1", IDF_COMPONENT_CHECK_NEW_VERSION="0",
               IDF_COMPONENT_CACHE_PATH=str(entry.ROOT / "tmp/p4cache"))
    result = build(work, tools, env, compiled, args.revision, args.display, args.audio, flags, dsi,
                   objects_only=args.objects_only)
    result["applicationUnits"] = len(units)
    if args.compare:
        # Reuse only SDK objects in the same temporary directory. CMake regenerates
        # the main component commands for each experiment, checked before Ninja.
        result["comparisons"] = {}
        cmake = work / "main/CMakeLists.txt"
        original = cmake.read_text(encoding="utf-8")
        if original.count(" ".join(flags)) != 1:
            raise ValueError("Ambiguous application flags")
        ini = (entry.ROOT / "platformio.ini").read_text(encoding="utf-8-sig")
        for name, display in (("screen", True), ("base", False)):
            alternate = options(ini, display, False)
            cmake.write_text(original.replace(" ".join(flags), " ".join(alternate)), encoding="utf-8")
            other = build(work, tools, env, compiled, args.revision, display, False, alternate, dsi)
            if other["effective"]["sdkconfig"] != result["effective"]["sdkconfig"]:
                raise ValueError("SDK configuration changed between builds")
            result["comparisons"][name] = dict(buildFlags=alternate, **other)
    return result


def build(work, tools, env, compiled, revision, display, audio, flags, dsi, objects_only=False):
    from elftools.elf.elffile import ELFFile

    print("JC1060 display =", display, "local audio =", audio, "objects only =", objects_only, flush=True)
    subprocess.run([tools["cmake"], "-G", "Ninja", "-B", "build", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
                    "-DPYTHON=" + str(tools["python"])], cwd=work, env=env, check=True)
    if (work / "dependencies.lock").read_text(encoding="utf-8") != LOCK.read_text(encoding="utf-8"):
        raise ValueError("Resolved JC1060 dependencies changed")
    check_settings((work / "sdkconfig").read_text(encoding="utf-8").splitlines(), revision)
    database = entry.read(work / "build/compile_commands.json")
    app.check_inventory(database, compiled)
    units = {p.resolve() for p in compiled}
    early = {}
    first = {"board_check.cpp", "JcDisplayBackend.cpp", "AudioEs8311.cpp", "ScreenRuntime.cpp",
             "BoardProfile.cpp", "PeripheralCatalogRoutes.cpp", "Gt911TouchBackend.cpp",
             "PeripheralManagerPersistence.cpp", "RuntimeFeatureManager.cpp"}
    if display:
        first.update(Path(f).name for f in (jc_dsi_patch.BUS, jc_dsi_patch.DBI, jc_dsi_patch.DPI))
    required = {*flags, "-DARDUINO_USB_MODE=1", "-DARDUINO_USB_CDC_ON_BOOT=1"}
    for row in database:
        path = Path(row["file"]).resolve()
        if path in units and not required.issubset(row["command"].split()):
            raise ValueError("Missing JC1060 compile options for " + path.name)
        if path.name in first and (path in units or (work / jc_dsi_patch.COMPONENT) in path.parents):
            if path.name in early:
                raise ValueError("Duplicate JC1060 compile target " + path.name)
            early[path.name] = Path(row["output"]).as_posix()
    if set(early) != first:
        raise ValueError("Missing JC1060 targets: " + ", ".join(sorted(first - early.keys())))
    effective = {name: entry.sha(work / name) for name in (
        "sdkconfig", "sdkconfig.defaults", "dependencies.lock", "build/compile_commands.json",
        "build/build.ninja", "main/CMakeLists.txt", "components/framework-arduinoespressif32/CMakeLists.txt",
        "board_check.cpp")}
    if dsi:
        jc_dsi_patch.verify(work, tools["idf"], dsi)
        effective.update(dsi)
    probe_p4_atomic.verify(tools, work / "build/toolchain/cxxflags", env)
    ninja = [tools["ninja"], "-C", "build", f"-j{min(10, job_limit() or 4)}", "-k", "0"]
    subprocess.run([*ninja, *early.values()], cwd=work, env=env, check=True)
    if not objects_only:
        subprocess.run([*ninja, ELF], cwd=work, env=env, check=True)
    entry.verify_files(work, effective)
    if dsi:
        jc_dsi_patch.verify(work, tools["idf"], dsi)
    elf = work / "build" / ELF
    if elf.with_suffix(".bin").exists():
        raise ValueError("Unexpected JC1060 application image")
    if objects_only:
        return dict(objects={key: entry.sha(work / "build" / value) for key, value in early.items()},
                    effective=effective)
    check_symbols(app.verify_elf(tools, work, env), display, audio)
    with elf.open("rb") as stream:
        image = ELFFile(stream)
        sections = {s.name: s["sh_size"] for s in image.iter_sections() if s["sh_flags"] & 2}
        payload = sum(s["p_filesz"] for s in image.iter_segments() if s["p_type"] == "PT_LOAD")
    return dict(effective=effective, elfSha256=entry.sha(elf), sections=sections, loadSegmentBytes=payload,
                objects={key: entry.sha(work / "build" / value) for key, value in early.items()},
                witness=witness(elf))


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--libraries", type=Path, required=True)
    parser.add_argument("--revision", type=int, required=True, help="Offline P4 chip major * 100 + minor")
    parser.add_argument("--display", action="store_true", help="Link the JC JD9165 and GT911 paths")
    parser.add_argument("--audio", action="store_true", help="Link local ES8311 audio, no online voice")
    parser.add_argument("--single", action="store_true", help="Skip comparisons for the combined probe")
    parser.add_argument("--objects-only", action="store_true", help="Check selected board units without linking")
    parser.add_argument("--snapshot", type=Path, help="Frozen src and include under tmp/fastbee-*")
    args = parser.parse_args()
    args.compare = args.display and args.audio and not (args.single or args.objects_only)
    settings(args.revision)
    entry.require_lock()
    entry.check_python()
    tools = entry.find_tools("esp32p4")
    root = entry.ROOT
    source = root if not args.snapshot else entry.local(args.snapshot.resolve())
    if args.snapshot and (source.parent != root / "tmp" or not source.name.startswith("fastbee-")):
        raise ValueError("Unexpected frozen source directory")
    libraries = entry.local(args.libraries.resolve())
    before = inputs(source, libraries)
    flags = options((root / "platformio.ini").read_text(encoding="utf-8-sig"), args.display, args.audio)
    output = entry.local(root / "artifacts/jc1060" / entry.stamp())
    output.mkdir(parents=True)
    entry.save(output / "inputs.json", before)
    entry.save(output / "flags.json", dict(environment=ENVIRONMENT, buildFlags=flags))
    print("JC1060 offline only", output, entry.digest(before), flush=True)
    (root / "tmp").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=root / "tmp", prefix="fastbee-j") as folder:
        report = link(Path(folder), tools, source, libraries, args, flags)
    entry.validate_inputs(before, inputs(source, libraries))
    entry.require_lock()
    if args.objects_only:
        entry.save(output / "objects.json", dict(linked=False, written=False, hardware="NOT_RUN",
                   inputs=entry.digest(before), **report))
        print("JC1060 objects checked", output / "objects.json", flush=True)
        return
    entry.save(output / "receipt.json", dict(
        environment=ENVIRONMENT, profile=PROFILE, profileStatus="UNVERIFIED", inputs=entry.digest(before),
        revisionAssumption=args.revision, coprocessor="esp32c6", sdioVerified=False, display=args.display,
        audio=args.audio, camera=False, voiceChat=False, buildFlags=flags, temporaryElfOnly=True,
        written=False, verified=False, releaseApproved=False, hardware="NOT_RUN", **report))
    print("JC1060 ELF checked", output / "receipt.json", flush=True)


if __name__ == "__main__":
    main()
