"""Full FastBee for JC1060P470C V3.8 P4 rev 3.2. Local slot artifact only, no port or release."""
import argparse
import json
from pathlib import Path
import re
import shutil
import subprocess

import camera_bsp
import compare
import entry
import lvgl_desktop
import jc1060_host as host
import jc1060_slot as slot
import jc_dsi_patch
import p4_firmware
import p4_hwcdc
import probe_jc1060 as jc
import probe_p4_application as app
import probe_p4_atomic
from build import _environment, job_limit

ROOT = entry.ROOT
MODE = ROOT / "vendor/jc1060-ov02c10"
# Main component only. Host tests and the Web feature profile also call
# options(), so keep architecture-specific switches out of those definitions.
APP_CODEGEN = ("-msave-restore", "-malign-data=natural", "-mstrict-align")
APP_LTO = ("-flto=2", "-fuse-linker-plugin", "-Werror=lto-type-mismatch")
SETTINGS = {
    **jc.settings(302),
    # OEM V3.8 boots with 256 KiB of L2 already occupying low HP SRAM.
    # The app must be executable *before* it can reconfigure its own cache.
    "CACHE_L2_CACHE_256KB": "y", "SPIRAM_XIP_FROM_PSRAM": "y", "SPIRAM_MEMTEST": "y",
    "PARTITION_TABLE_CUSTOM": "y", "PARTITION_TABLE_CUSTOM_FILENAME": '"partitions.csv"',
    "PARTITION_TABLE_OFFSET": "0x10000", "PARTITION_TABLE_MD5": "y",
    "COMPILER_OPTIMIZATION_SIZE": "y", "WIFI_RMT_NVS_ENABLED": "n",
    "ESP_HOSTED_HOST_POWER_SAVE_ENABLED": "n", "ESP_HOSTED_CLI_ENABLED": "n",
    "ESP_HOSTED_WIFI_AUTO_CONNECT_ON_STA_START": "n", "ESP_HOSTED_NETWORK_SPLIT_ENABLED": "n",
}


def options(ini):
    # The generic build and the board probe must remain voice-off. Only the
    # full V3 application has the authenticated pairing UI and physical button.
    flags = jc.options(ini, True, True)
    flags[flags.index("-DFASTBEE_ENABLE_VOICE_CHAT=0")] = "-DFASTBEE_ENABLE_VOICE_CHAT=1"
    flags.append("-DFASTBEE_JC_V3_APP=1")
    flags.append("-DFASTBEE_JC_V3_GB=1")
    return flags


def profile(config):
    features = entry.read(config / "features.json")
    peripherals = entry.read(config / "peripherals.json")
    if peripherals.get("peripherals") != []:
        raise ValueError("Expected empty factory peripherals")
    if features["features"]["voiceChat"].get("enabled") is not False:
        raise ValueError("Voice requires explicit runtime opt-in")
    for name in ("screenPanel", "audio"):
        item = features["features"][name]
        if item.get("enabled") is not False:
            raise ValueError("Review factory defaults")
        item["enabled"] = True
    pins = dict(rst=-1, backlight=23, touchSda=7, touchScl=8, touchRst=-1, touchInt=-1)
    params = dict(backend="dsi", driver="jd9165", touchBackend="gt911", controlBackend="none",
                  width=1024, height=600, rotation=0, colorDepth=16, bufferLines=16, brightness=55,
                  backlightChannel=0, backlightActiveHigh=True, i2cFrequency=100000, pins=pins)
    peripherals["peripherals"].append(dict(id="jc-screen", name="七寸触控屏", type=56, enabled=True,
                                            pins=[], params=params))
    for name, data in (("features", features), ("peripherals", peripherals)):
        (config / (name + ".json")).write_text(json.dumps(data, ensure_ascii=False), encoding="utf8")


def inputs(libraries):
    fixed = [host.ADAPTER, ROOT / "package.json", ROOT / "package-lock.json",
             ROOT / "data/www/assets/logo.png", ROOT / "data/www/assets/favicon.ico"]
    for folder in (ROOT / "web-src", ROOT / "data/config", ROOT / "scripts", ROOT / "patches", MODE):
        fixed.extend(entry.files(folder))
    return {**jc.inputs(ROOT, libraries), **{p.relative_to(ROOT).as_posix(): entry.sha(p) for p in fixed}}


def use_lto(path):
    # Keep the board entry points, media, screen and vendor libraries in
    # separate objects. The final ELF checks rely on their public boundaries.
    return (path.parent in (ROOT / "src/core", ROOT / "src/network", ROOT / "src/network/handlers",
                            ROOT / "src/protocols", ROOT / "src/systems", ROOT / "src/utils")
            and path.suffix == ".cpp" and not path.name.startswith(("Jc", "Voice")))


def prepare(work, tools, libraries, flags, lvgl=None):
    includes = [ROOT / "include", ROOT / "src", *app.library_headers(
        libraries, entry.read(entry.HERE / "libraries.json")["common"])]
    app.verify_patches(work, libraries)
    check = work / "board_check.cpp"
    check.write_text(jc.PIN_CHECK, encoding="utf8")
    units = [*app.units(ROOT / "src"), *app.stage_onewire(work, app.third_party(includes[2:])), check]
    if lvgl:
        units.extend(lvgl_desktop.stage(lvgl, work / "lvgl"))
        includes.append(work / "lvgl")
    for name in ("t", "tools"):
        (work / name).mkdir()
    shutil.copyfile(tools["constraints"], work / "tools/espidf.constraints.v5.5.txt")
    shutil.copyfile(jc.LOCK, work / "dependencies.lock")
    defaults = "".join(f"CONFIG_{key}={value}\n" for key, value in SETTINGS.items())
    app.prepare_project(work, tools, [*includes, MODE], units, defaults,
                        [*flags, *APP_CODEGEN], jc.BOARD, elf=True)
    p4_hwcdc.stage_cdc(work)
    with (work / "components/framework-arduinoespressif32/CMakeLists.txt").open("a", encoding="utf8") as f:
        f.write("\ntarget_compile_definitions(${COMPONENT_LIB} PUBLIC ARDUINO_USB_MODE=1 ARDUINO_USB_CDC_ON_BOOT=1)\n")
    with (work / "main/CMakeLists.txt").open("a", encoding="utf8") as f:
        f.write('\nidf_build_set_property(COMPILE_OPTIONS "-g0" APPEND)\n')
        for path in units:
            if use_lto(path):
                f.write(f'set_property(SOURCE "{path.as_posix()}" APPEND PROPERTY COMPILE_OPTIONS '
                        + " ".join(APP_LTO) + ")\n")
    with (work / "CMakeLists.txt").open("a", encoding="utf8") as f:
        f.write("\nget_target_property(jc_link fastbee_p4_objects.elf LINK_OPTIONS)\n"
                "list(REMOVE_ITEM jc_link -fno-lto)\n"
                'set_property(TARGET fastbee_p4_objects.elf PROPERTY LINK_OPTIONS "${jc_link}")\n'
                "target_link_options(fastbee_p4_objects.elf PRIVATE -Os --param=lto-partitions=8 "
                + " ".join((*APP_LTO, *APP_CODEGEN)) + ")\n")
    (work / "partitions.csv").write_text(p4_firmware.partition_csv(slot.PARTS), encoding="ascii")
    dsi = jc_dsi_patch.stage(work, tools["idf"])
    expected = {**slot.stage(work, tools["idf"]), **host.stage(work),
                p4_hwcdc.CDC.as_posix(): p4_hwcdc.CDC_PATCHED}
    for name in ("board_check.cpp", "partitions.csv", "sdkconfig.defaults", "CMakeLists.txt",
                 "main/CMakeLists.txt", "components/framework-arduinoespressif32/CMakeLists.txt"):
        expected[name] = entry.sha(work / name)
    if lvgl:
        expected.update({"lvgl/" + name: sha for name, sha in entry.tree(work / "lvgl").items()})
    return dict(units=list(map(str, units)), dsi=dsi, expected=expected)


def verify_cdc(work, database):
    # A staged file alone does not prove that CMake selected this copy.
    units = [row for row in database if Path(row["file"]).name == "HWCDC.cpp"]
    if (len(units) != 1 or Path(units[0]["file"]).resolve() != work / p4_hwcdc.CDC or
            not {"-DARDUINO_USB_MODE=1", "-DARDUINO_USB_CDC_ON_BOOT=1"}.issubset(units[0]["command"].split()) or
            entry.sha(work / p4_hwcdc.CDC) != p4_hwcdc.CDC_PATCHED):
        raise ValueError("Expected the guarded V3 HWCDC component")


def verify_codegen(options):
    compare.check_shared_spills(options)
    compare.check_alignment(options)
    if [x for x in options if x.startswith("-O")] != ["-Os"]:
        raise ValueError("Expected size optimization for JC V3")


def verify_spill_helpers(symbols):
    # An IRAM function can call libgcc while external memory is inaccessible.
    # IDF's noflash mapping must include every save/restore entry point.
    bounds = {key: int(addr, 16) for addr, key in re.findall(
        r"(?m)^([0-9a-fA-F]+) \w _iram_text_(start|end)$", symbols)}
    helpers = re.findall(r"(?m)^([0-9a-fA-F]+) \w __riscv_(save|restore)_\d+$", symbols)
    if (set(bounds) != {"start", "end"} or {kind for _, kind in helpers} != {"save", "restore"} or
            any(not bounds["start"] <= int(addr, 16) < bounds["end"] for addr, _ in helpers)):
        raise ValueError("Expected RISC-V save and restore helpers in IRAM")


def build(work, tools, plan, flags):
    build_dir = Path(plan["build_dir"])
    if build_dir.resolve() != build_dir or build_dir.name != work.name + "-build":
        raise ValueError("Invalid private build directory")
    env = _environment(tools, work, "esp32p4")
    env.update(ESP_IDF_VERSION="5.5", IDF_COMPONENT_MANAGER="1", IDF_COMPONENT_CHECK_NEW_VERSION="0",
               IDF_COMPONENT_CACHE_PATH=str(ROOT / "tmp/p4cache"))
    entry.verify_files(work, plan["expected"])
    subprocess.run([tools["cmake"], "-G", "Ninja", "-B", str(build_dir), "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
                    "-DPYTHON=" + str(tools["python"])], cwd=work, env=env, check=True)
    if (work / "dependencies.lock").read_text(encoding="utf8") != jc.LOCK.read_text(encoding="utf8"):
        raise ValueError("Dependency drift")
    settings = (work / "sdkconfig").read_text(encoding="utf8").splitlines()
    camera_bsp.require_config(settings, {
        **jc.BOARD, **SETTINGS, **jc.RESOLVED, **app.ELF_TLS, "MBEDTLS_CERTIFICATE_BUNDLE": "y",
        "COMPILER_CXX_EXCEPTIONS": "y", "COMPILER_CXX_RTTI": "y",
        "CACHE_L2_CACHE_SIZE": "0x40000", "MMU_PAGE_SIZE": "0x10000",
        "SPIRAM_FETCH_INSTRUCTIONS": "y", "SPIRAM_RODATA": "y", "SPIRAM_FLASH_LOAD_TO_PSRAM": "y",
    })
    # esp_wifi_remote v5.5 defines this alias only if WIFI_RMT_NVS_ENABLED is on.
    if any(line.startswith("CONFIG_ESP_WIFI_NVS_ENABLED=") and line != "CONFIG_ESP_WIFI_NVS_ENABLED=n"
           for line in settings):
        raise ValueError("Unexpected WiFi NVS alias")
    database = entry.read(build_dir / "compile_commands.json")
    units = {Path(p).resolve() for p in plan["units"]}
    app.check_inventory(database, units)
    jc_dsi_patch.verify(work, tools["idf"], plan["dsi"], build_dir=build_dir)
    host.verify(work, database)
    verify_cdc(work, database)
    early = {"JcStill.cpp", "JcDisplayBackend.cpp", "Gt911TouchBackend.cpp", "AudioEs8311.cpp",
             "ScreenRuntime.cpp", "ScreenPanelManager.cpp", "main.cpp", "RuntimeFeatureManager.cpp",
             "PeripheralManagerPersistence.cpp", "PeripheralManagerValidation.cpp", "PeripheralResourcePlanner.cpp",
             "JcGbService.cpp", "FeatureRouteHandler.cpp", "PeripheralManager.cpp", "AudioService.cpp", "VoiceDeviceClient.cpp", "board_check.cpp"}
    targets = {}
    required = {*flags, "-DARDUINO_USB_MODE=1", "-DARDUINO_USB_CDC_ON_BOOT=1"}
    for row in database:
        path = Path(row["file"]).resolve()
        if path in units:
            args = row["command"].split()
            verify_codegen(args)
            if use_lto(path) != set(APP_LTO).issubset(args) or (use_lto(path) and "-fno-lto" in args):
                raise ValueError("Unexpected JC V3 LTO selection for " + path.name)
            if not required.issubset(args):
                raise ValueError("Incorrect options for " + path.name)
            if path.name in early:
                targets[path.name] = Path(row["output"]).as_posix()
        elif path == work / "components/esp_partition/partition.c":
            targets["partition.c"] = Path(row["output"]).as_posix()
    if set(targets) != early | {"partition.c"}:
        raise ValueError("Incomplete JC component inventory")
    probe_flags = work / "atomic.rsp"
    probe_flags.write_bytes((build_dir / "toolchain/cxxflags").read_bytes() + b"\n" +
                            " ".join(APP_CODEGEN).encode("ascii") + b"\n")
    probe_p4_atomic.verify(tools, probe_flags, env, "-Os")
    effective = {**plan["expected"], **plan["dsi"], **{name: entry.sha(work / name) for name in
                 ("sdkconfig", "dependencies.lock")}}
    generated = {name: entry.sha(build_dir / name) for name in ("build.ninja", "compile_commands.json")}
    ninja = [tools["ninja"], "-C", str(build_dir), f"-j{min(8, job_limit() or 4)}"]
    subprocess.run([*ninja, "-k", "0", *targets.values()], cwd=work, env=env, check=True)
    subprocess.run([*ninja, "app"], cwd=work, env=env, check=True)
    entry.verify_files(work, effective)
    entry.verify_files(build_dir, generated)
    effective.update({"build/" + name: value for name, value in generated.items()})
    jc_dsi_patch.verify(work, tools["idf"], plan["dsi"], build_dir=build_dir)
    symbols = app.verify_elf(tools, work, env, build_dir=build_dir)
    verify_spill_helpers(symbols)
    jc.check_symbols(symbols, True, True, native_gb=True)
    for name in ("esp_cam_new_csi_ctlr", "esp_isp_new_processor", "JcStill",
                 "VoiceDeviceClient", "VoiceHttpsChannel", "_binary_x509_crt_bundle_start"):
        if name not in symbols:
            raise ValueError("Missing " + name)
    if "esp_hosted_slave_ota_" in symbols:
        raise ValueError("Unexpected slave update endpoint")
    elf = build_dir / jc.ELF
    return elf.with_suffix(".bin").read_bytes(), entry.sha(elf), effective


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--libraries", type=Path, required=True)
    parser.add_argument("--resume", type=Path, help="Same prepared work directory after an interrupted build")
    parser.add_argument("--cache-dir", type=Path, help="Dedicated empty parent for build objects")
    parser.add_argument("--lvgl", type=Path, help="Opt in with the pinned LVGL 9.2.2 ZIP")
    args = parser.parse_args()
    entry.require_lock()
    entry.check_python()
    tools = entry.find_tools("esp32p4")
    libraries = entry.local(args.libraries.resolve())
    flags = options((ROOT / "platformio.ini").read_text(encoding="utf-8-sig"))
    if args.lvgl:
        flags.extend(lvgl_desktop.FLAGS)
    before = inputs(libraries)
    out = entry.local(ROOT / "artifacts/jc1060" / entry.stamp())
    out.mkdir(parents=True)
    entry.save(out / "inputs.json", before)
    entry.save(out / "flags.json", dict(environment=jc.ENVIRONMENT, buildFlags=flags,
                                        appCodegen=APP_CODEGEN, appLto=APP_LTO))
    if args.resume:
        work = entry.local(args.resume.resolve())
        if work.parent != ROOT / "tmp" or not work.name.startswith("fastbee-jv3-"):
            raise ValueError("Expected a private JC V3 build directory")
        plan = entry.read(work / "jc-plan.json")
        entry.validate_inputs(plan["inputs"], before)
        if plan.get("flags") != flags:
            raise ValueError("Cannot switch renderers during resume")
    else:
        work = entry.local(ROOT / "tmp" / ("fastbee-jv3-" + out.name))
        work.mkdir()
        print("Work directory", work, "Output directory", out, flush=True)
        cache_dir = (args.cache_dir or work).absolute()
        if not cache_dir.is_dir() or cache_dir.resolve() != cache_dir:
            raise ValueError("Build parent must be a real directory")
        build_dir = cache_dir / (work.name + "-build")
        build_dir.mkdir()
        plan = dict(inputs=before, flags=flags, build_dir=str(build_dir),
                    **prepare(work, tools, libraries, flags, args.lvgl))
        entry.save(work / "jc-plan.json", plan)
    # Build and check the filesystem before the expensive full application link.
    cache = work / "jc-fs.bin"
    receipt = work / "jc-fs.json"
    if args.resume and cache.exists() and receipt.exists():
        fs = cache.read_bytes()
        web = entry.read(receipt)
        if slot.digest(fs) != web["sha256"]:
            raise ValueError("Filesystem changed")
    else:
        site = work / ("site-" + out.name)
        site.mkdir()
        fs, web = p4_firmware.web_image(site, flags, ROOT, slot.PARTS, private_profile=profile)
        web = {**web, "sha256": slot.digest(fs)}
        if web["free"] < 128 * 1024:
            raise ValueError("Insufficient private filesystem reserve")
        cache.write_bytes(fs)
        entry.save(receipt, web)
    binary, elf_hash, effective = build(work, tools, plan, flags)
    payload, report = slot.pack(binary, fs, elf_hash)
    entry.validate_inputs(before, inputs(libraries))
    entry.require_lock()
    entry.save(out / "effective.json", effective)
    output = out / "jc-v3.factory-slot"
    with output.open("xb") as stream:
        stream.write(payload)
    if entry.sha(output) != report["slotSha"]:
        raise ValueError("Output slot digest mismatch")
    entry.save(out / "slot.json", dict(environment=jc.ENVIRONMENT, board=jc.PROFILE, rev=302,
               inputs=entry.digest(before), web=web, written=False, verified=False, hardware="NOT_RUN", **report))
    print("JC V3 isolated slot", out, "bytes", len(binary), "free", web["free"])


if __name__ == "__main__":
    main()
