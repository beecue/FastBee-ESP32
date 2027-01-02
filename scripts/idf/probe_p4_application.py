"""Compile every FastBee application translation unit for the P4C5 host.

The default target is the application archive. --elf links a temporary image
against local pinned sources. Neither mode invokes PlatformIO, selects a board
partition layout, flashes, or publishes.
"""
import argparse
import configparser
import hashlib
import os
from pathlib import Path
import re
import runpy
import shutil
import subprocess
import tempfile

import camera_bsp
import entry
from p4_driver_proof import witness
import probe_camera
import probe_p4_arduino as host
import probe_p4_atomic
from build import _environment, _paths, job_limit


EXTRA = {"Ticker", "Preferences", "Update", "SD", "LittleFS", "Hash", "DNSServer",
         "ESPmDNS", "HTTPClient", "AsyncUDP"}
PATCH = entry.ROOT / "patches/libdeps/onewire-p4-gpio.inc"
ONEWIRE_HASH = "6c7ab6a1a979f651abef5d00d94ed686117d410714593788d579c457d56302fe"
# Arduino 3.3.8 NetworkClientSecure/src/ssl_client.cpp otherwise omits the
# entire implementation, including certificate-authenticated connections.
# Match its packaged P4 sdkconfig. This does not provision any credentials.
ELF_TLS = {"MBEDTLS_PSK_MODES": "y", "MBEDTLS_KEY_EXCHANGE_PSK": "y",
           "MBEDTLS_KEY_EXCHANGE_ECDHE_PSK": "y", "MBEDTLS_KEY_EXCHANGE_RSA_PSK": "y"}


def shared_options(ini):
    # Only common application definitions. No other board's MCU flags,
    # section inheritance, partition scheme or build environment is used.
    config = configparser.ConfigParser(interpolation=None, inline_comment_prefixes=(";",))
    config.read_string(ini)
    flags = {}
    for group in ("esp32_base", "unified_flags", "esp32_runtime_flags"):
        for flag in config[group]["build_flags"].split():
            if flag in ("-flto=2", "-Wl,--wrap=dns_clear_cache", "-Wno-deprecated-declarations"):
                continue
            if not re.fullmatch(r"-[DU]\w+(?:=\d+)?", flag):
                raise ValueError("Review shared build options")
            key = flag[2:].partition("=")[0]
            if flags.setdefault(key, flag) != flag:
                raise ValueError("Ambiguous shared option " + key)
    for name in ("FASTBEE_ENABLE_CAMERA", "FASTBEE_ENABLE_CAMERA_PERSON"):
        if flags.get(name) != "-D" + name + "=0":
            raise ValueError("This is the camera-off baseline")
    return flags


def options(ini):
    flags = shared_options(ini)
    # No display, Ethernet or cellular controller has been identified.
    for feature in ("SCREEN_PANEL", "SCREEN_UI", "ETHERNET", "CELLULAR", "OTA", "OTA_FS"):
        name = "FASTBEE_ENABLE_" + feature
        flags[name] = "-D" + name + "=0"
    return sorted(flags.values()) + ["-DFASTBEE_BOARD_HIWONDER_P4C5_CAM=1",
                                     "-DFASTBEE_USE_PSRAM=1", "-DBOARD_HAS_PSRAM=1"]


def library_headers(directory, common):
    result = []
    for requirement in [*common, "crankyoldgit/IRremoteESP8266@2.9.0",
                        "adafruit/Adafruit GFX Library@1.12.6", "adafruit/Adafruit SSD1306@2.5.17"]:
        name, version = requirement.split("/")[1].split("@")
        folder = directory / name
        props = (folder / "library.properties").read_text(encoding="utf-8-sig")
        declared = re.findall(r"^version=(\S+)\s*$", props, re.M)
        # PubSubClient's upstream metadata spells the 2.8.0 release as 2.8.
        if declared != [version] and not (name == "PubSubClient" and version == "2.8.0" and declared == ["2.8"]):
            raise ValueError("Wrong header release " + name)
        result.append(folder / "src" if (folder / "src").is_dir() else folder)
    return result


def units(directory):
    files = sorted(p for p in directory.rglob("*") if p.suffix.lower() in (".c", ".cc", ".cpp", ".cxx"))
    if directory / "main.cpp" not in files or directory / "core/BoardProfile.cpp" not in files:
        raise ValueError("Incomplete FastBee source tree")
    return files


def check_inventory(database, sources):
    expected = {path.resolve() for path in sources}
    compiled = [Path(item["file"]).resolve() for item in database if Path(item["file"]).resolve() in expected]
    if len(compiled) != len(expected) or set(compiled) != expected:
        raise ValueError("Incomplete or duplicate FastBee compile commands")


def fingerprint(paths):
    digest = hashlib.sha256()
    for path in sorted(paths):
        digest.update(path.as_posix().encode())
        digest.update(bytes.fromhex(entry.sha(path)))
    return digest.hexdigest()


def third_party(folders):
    result = []
    for folder in folders:
        # Arduino 1.5 layout compiles src recursively. Older libraries
        # compile the root only, never examples or self-test programs.
        paths = folder.rglob("*") if folder.name == "src" else folder.iterdir()
        result.extend(p for p in paths if p.suffix.lower() in (".cpp", ".c", ".cc", ".cxx"))
    if len(set(result)) != len(result):
        raise ValueError("Duplicate library source")
    return sorted(result)


def verify_patches(work, directory):
    # Reuse the pinned patcher's version, transport and ABI checks. It may
    # write while checking, so only run it against temporary copies.
    patcher = runpy.run_path(str(entry.ROOT / "scripts/apply-libdeps-patches.py"))
    for library, function, metadata in (
        ("ESPAsyncWebServer", "apply_to_library", "library.json"),
        ("AsyncTCP", "apply_to_async_tcp_library", "library.json"),
        ("Adafruit NeoPixel", "apply_to_neopixel_library", "library.properties"),
    ):
        dest = work / "check" / library
        if not (directory / library / metadata).is_file():
            raise ValueError("Missing library metadata: " + library)
        shutil.copytree(directory / library, dest)
        if patcher[function](dest):
            raise ValueError("Library must already have project patches: " + library)


def stage_onewire(work, sources):
    wire = [p for p in sources if p.name == "OneWire.cpp"]
    if len(wire) != 1:
        raise ValueError("OneWire source missing or ambiguous")
    original = wire[0]
    header = original.parent / "util/OneWire_direct_gpio.h"
    if entry.sha(header) != ONEWIRE_HASH:
        raise ValueError("Review OneWire GPIO header before patching")
    folder = work / "wire"
    folder.mkdir()
    (folder / "util").mkdir()
    dest = folder / original.name
    shutil.copyfile(original, dest)
    text = header.read_text(encoding="utf-8")
    start = text.index("static inline __attribute__", text.index("#elif defined(ARDUINO_ARCH_ESP32)"))
    end = text.index("#define DIRECT_READ", start)
    (folder / "util" / header.name).write_text(
        text[:start] + "#if CONFIG_IDF_TARGET_ESP32P4\n" + PATCH.read_text(encoding="utf-8") +
        "\n#else\n" + text[start:end] + "#endif\n" + text[end:], encoding="utf-8")
    return [dest if p == original else p for p in sources]


def component_source():
    # Retain the existing abstract-board probe alongside the real app_main.
    # This anchor is never called and cannot admit a board or start a camera.
    source = probe_camera.probe_source(True)
    if source.count('void app_main()') != 1:
        raise ValueError("Review P4 camera probe entry point")
    return source.replace('void app_main()', 'void fastbee_camera_link_probe()')


def verify_elf(tools, work, env, component_link=False, *, build_dir=None):
    elf = (build_dir or work / "build") / "fastbee_p4_objects.elf"
    suffix = ".exe" if os.name == "nt" else ""
    nm = tools["compiler_bin"] / ("riscv32-esp-elf-nm" + suffix)
    size = tools["compiler_bin"] / ("riscv32-esp-elf-size" + suffix)
    symbols = subprocess.check_output([nm, "--defined-only", elf], env=env, text=True, encoding="utf-8")
    required = ["app_main", "_Z5setupv", "_Z4loopv", "__wrap_dns_clear_cache", "esp_hosted_init"]
    if component_link:
        required.extend(["fastbee_camera_link_probe", "esp_video_init", "esp_h264_enc_hw_new"])
    for name in required:
        if not re.search(r"(?m)^[0-9a-fA-F]+ [Tt] " + name + r"$", symbols):
            raise ValueError("Missing P4 application symbol " + name)
    if component_link:
        for name in ("csiProbe", "endpointProbe"):
            if not re.search(r"(?m)^[0-9a-fA-F]+ [Tt] _ZL\d+" + name, symbols):
                raise ValueError("Missing P4 camera probe " + name)
        print("Camera component references verified: CSI, GB endpoint, esp_video, esp_h264")
    print("FastBee candidate ELF SHA256", entry.sha(elf))
    print("ELF sections (bytes). Total includes debug metadata; no partition or runtime measurement.", flush=True)
    subprocess.run([size, "-A", elf.name], cwd=elf.parent, env=env, check=True)
    return symbols


def syntax_flags(flags):
    # Model the same synthetic costs as the import harness. These flags
    # must never reach a compiler invocation capable of emitting objects.
    if flags.count("-DFASTBEE_ENABLE_CAMERA=0") != 1:
        raise ValueError("Camera syntax check needs the disabled baseline")
    return [flag for flag in flags if flag != "-DFASTBEE_ENABLE_CAMERA=0"] + [
        "-fsyntax-only", "-DFASTBEE_ENABLE_CAMERA=1", "-DFASTBEE_CAMERA_PROFILE_VERIFIED=1",
        "-DFASTBEE_CAMERA_MIN_DRAM_KB=1", "-DFASTBEE_CAMERA_FLASH_KB=1", "-DFASTBEE_CAMERA_RAM_BYTES=1"]


def syntax_targets(database, sources):
    targets = []
    expected = {path.resolve() for path in sources}
    for item in database:
        if Path(item["file"]).resolve() not in expected:
            continue
        output = item["output"].replace("\\", "/")
        if (not output.startswith("esp-idf/main/CMakeFiles/__idf_main.dir/") or
                ".." in output.split("/") or not output.endswith((".obj", ".o")) or
                "-fsyntax-only" not in item["command"].split()):
            raise ValueError("Unexpected syntax-only compile rule")
        targets.append(output)
    if len(targets) != len(expected) or len(set(targets)) != len(expected):
        raise ValueError("Incomplete syntax-only coverage")
    return targets


def check_commands(database, compiled, flags):
    """Verify actual application commands, including the probe, before starting Ninja."""
    expected = {p.resolve() for p in compiled}
    check_inventory(database, compiled)
    for row in database:
        if Path(row["file"]).resolve() not in expected:
            continue
        command = row["command"].split()
        selected = [f for f in command if f.startswith(("-DFASTBEE_BOARD_", "-DFASTBEE_CAMERA_",
                    "-DFASTBEE_ENABLE_CAMERA", "-UFASTBEE_")) or f == "-fsyntax-only"]
        if not set(flags).issubset(command) or any(f not in flags or command.count(f) != 1 for f in selected):
            raise ValueError("Unexpected P4 camera compile options")


def link_proof(work, tools, env, component):
    elf = work / "build/fastbee_p4_objects.elf"
    symbols = verify_elf(tools, work, env, component)
    if elf.with_suffix(".bin").exists() or not re.search(r"(?m)^[0-9a-fA-F]+ [Tt] gc2145_detect$", symbols):
        raise ValueError("Expected a temporary ELF with the GC2145 SDK sensor")
    if not component and re.search(r"fastbee_camera_link_probe|CameraDriverI|CameraPlatformI|csiProbe|endpointProbe", symbols):
        raise ValueError("Unexpected FastBee camera in disabled control")
    return dict(elfSha256=entry.sha(elf), witness=witness(elf),
                cmakeSha256=entry.sha(work / "CMakeLists.txt"), ninjaSha256=entry.sha(work / "build/build.ninja"))


def driver_settings(revision):
    # Use the same silicon group and flash clock as the Hiwonder firmware
    # builder. Never import its deployment layout into a driver experiment.
    import p4_firmware

    values = {k: v for k, v in p4_firmware.settings(revision).items() if not k.startswith("PARTITION_")}
    values.update(ESPTOOLPY_FLASHFREQ_40M="y", ESPTOOLPY_FLASHFREQ_80M="n")
    return values


def prepare(work, tools, root, includes, sources, elf=False, camera_syntax=False, board=None):
    if elf and camera_syntax:
        raise ValueError("Synthetic camera settings are forbidden for ELF builds")
    defaults = camera_bsp.probe_defaults(root)
    flags = options((entry.ROOT / "platformio.ini").read_text(encoding="utf-8-sig"))
    if camera_syntax:
        flags = syntax_flags(flags)
    prepare_project(work, tools, includes, sources, defaults, flags, board or host.ARDUINO, elf)


def prepare_project(work, tools, includes, sources, defaults, flags, board, elf):
    """Stage the shared toolchain and application without selecting a BSP or partition table."""
    component = work / "components/framework-arduinoespressif32"
    host.stage_arduino(tools["arduino"], component, board["ARDUINO_VARIANT"].strip('"'))
    settings = host.arduino_settings((component / "Kconfig.projbuild").read_text(encoding="utf-8"), board)
    if elf:
        settings = settings.replace("CONFIG_AUTOSTART_ARDUINO=n", "CONFIG_AUTOSTART_ARDUINO=y")
        settings += "".join(f"CONFIG_{key}={value}\n" for key, value in ELF_TLS.items())
    for lib in sorted(EXTRA):
        key = "CONFIG_ARDUINO_SELECTIVE_" + lib
        if key + "=n\n" not in settings:
            raise ValueError("Review selective Arduino library " + lib)
        settings = settings.replace(key + "=n\n", key + "=y\n")
        folder = "libraries/" + lib + "/src"
        shutil.copytree(tools["arduino"] / folder, component / folder)
    pins = entry.read(entry.HERE / "components.json")
    with (component / "idf_component.yml").open("a", encoding="utf-8") as deps:
        for name in ("espressif__mdns", "joltwallet__littlefs"):
            deps.write(f'  {name.replace("__", "/")}:\n    version: "{pins[name]["version"]}"\n    require: public\n')
    (work / "sdkconfig.defaults").write_text(defaults + settings +
        "CONFIG_COMPILER_CXX_EXCEPTIONS=y\nCONFIG_COMPILER_CXX_RTTI=y\n", encoding="utf-8")
    (work / "CMakeLists.txt").write_text("""cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(fastbee_p4_objects)
""", encoding="utf-8")
    if elf:
        with (work / "CMakeLists.txt").open("a", encoding="utf-8") as cmake:
            cmake.write("""target_link_options(fastbee_p4_objects.elf PRIVATE
    -Wl,--wrap=dns_clear_cache -Wl,-u,__wrap_dns_clear_cache)
""")
    main = work / "main"
    main.mkdir()
    (main / "idf_component.yml").write_text("""dependencies:
  espressif/esp_h264: "1.4.1"
  espressif/esp_video: "2.6.0"
""", encoding="utf-8")
    # No compilation of the candidate is permitted until verify() succeeds.
    flags = [*flags, "-DFASTBEE_P4_ATOMIC_CODEGEN_CHECKED=1"]
    (main / "CMakeLists.txt").write_text(
        "idf_component_register(\n  SRCS\n" + _paths(sources) +
        "\n  INCLUDE_DIRS\n" + _paths(includes) + "\n)\n"
        "target_compile_options(${COMPONENT_LIB} PRIVATE " + " ".join(flags) + ")\n", encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    parser.add_argument("--libraries", type=Path, required=True)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--elf", action="store_true", help="Also compile third-party sources and link temporary ELF")
    mode.add_argument("--component-link", action="store_true",
                      help="Link the camera-off application with dormant camera component references")
    mode.add_argument("--camera-syntax", action="store_true", help="Only check syntax with synthetic camera costs")
    parser.add_argument("--driver-evidence", action="store_true",
                        help="Save P4 driver receipts, also relink without the component anchor for comparison")
    parser.add_argument("--revision", type=int, help="Offline Hiwonder P4 assumption, major * 100 + minor")
    args = parser.parse_args()
    if args.driver_evidence and not (args.camera_syntax or args.component_link):
        parser.error("--driver-evidence needs --camera-syntax or --component-link")
    if args.driver_evidence != (args.revision is not None):
        parser.error("Specify --revision and --driver-evidence together")
    board = dict(host.ARDUINO)
    if args.driver_evidence:
        board.update(driver_settings(args.revision))
    args.elf = args.elf or args.component_link
    entry.require_lock()
    entry.check_python()
    tools = entry.find_tools("esp32p4")
    includes = [entry.ROOT / "include", entry.ROOT / "src", *library_headers(
        args.libraries.resolve(), entry.read(entry.HERE / "libraries.json")["common"])]
    sources = units(entry.ROOT / "src")
    libraries = third_party(includes[2:]) if args.elf else []
    inputs = [entry.ROOT / "platformio.ini", *sources, *[p for folder in includes
              for p in folder.rglob("*") if p.suffix.lower() in (".h", ".hpp", ".inc", ".inl")]]
    if args.elf:
        inputs.extend([*libraries, PATCH, entry.ROOT / "scripts/apply-libdeps-patches.py"])
    if args.elf or args.driver_evidence:
        inputs.extend(entry.HERE / name for name in (
            "probe_p4_application.py", "probe_p4_arduino.py", "probe_p4_atomic.py", "probe_camera.py",
            "camera_bsp.py", "entry.py", "build.py", "libraries.json", "components.json",
            "p4_driver_proof.py", "p4-application.lock"))
    if args.driver_evidence:
        inputs.append(entry.HERE / "p4_firmware.py")
        bsp = camera_bsp.audit(args.root)
        files = {p.relative_to(entry.ROOT).as_posix(): entry.sha(p) for p in inputs}
        flags = options((entry.ROOT / "platformio.ini").read_text(encoding="utf-8-sig"))
        if args.camera_syntax:
            flags = syntax_flags(flags)
        report = dict(environment="esp32p4-F16R32", profile="hiwonder-p4c5-cam", coprocessor="esp32c5",
                      revisionAssumption=args.revision,
                      profileStatus="UNVERIFIED", inputs=entry.digest(files), bsp=entry.digest(bsp),
                      applicationUnits=len(sources), buildFlags=flags, camera=False, hardware="NOT_RUN",
                      written=False, verified=False, releaseApproved=False, temporaryElfOnly=args.component_link,
                      mode="component" if args.component_link else "syntax", synthetic=args.camera_syntax)
    before = fingerprint(inputs)
    print("P4 candidate source count", len(sources), "input SHA256", before, flush=True)
    with tempfile.TemporaryDirectory(dir=entry.ROOT / "tmp", prefix="fastbee-b-") as dirname:
        work = Path(dirname)
        (work / "tools").mkdir()
        (work / "t").mkdir()
        shutil.copyfile(tools["constraints"], work / "tools/espidf.constraints.v5.5.txt")
        if args.elf:
            verify_patches(work, args.libraries.resolve())
        compiled = sources + (stage_onewire(work, libraries) if args.elf else [])
        if args.component_link:
            anchor = work / "camera_anchor.cpp"
            anchor.write_text(component_source(), encoding="utf-8")
            compiled.append(anchor)
        if args.camera_syntax:
            # Check the independently trimmed detector adapter as well as
            # the normal video-only instantiation. Neither emits an object.
            detector = work / "main_person.cpp"
            detector.write_text('#undef FASTBEE_ENABLE_CAMERA_PERSON\n'
                                '#define FASTBEE_ENABLE_CAMERA_PERSON 1\n'
                                '#include "core/BoardProfile.cpp"\n', encoding="utf-8")
            compiled = [*compiled, detector]
        prepare(work, tools, args.root, includes, compiled, args.elf, args.camera_syntax, board)
        if args.driver_evidence:
            with (work / "components/framework-arduinoespressif32/CMakeLists.txt").open("a", encoding="utf-8") as arduino:
                arduino.write("\ntarget_compile_definitions(${COMPONENT_LIB} PUBLIC ARDUINO_USB_MODE=1 ARDUINO_USB_CDC_ON_BOOT=1)\n")
        if args.component_link:
            original = (work / "CMakeLists.txt").read_bytes()
            with (work / "CMakeLists.txt").open("a", encoding="utf-8") as cmake:
                cmake.write("target_link_options(fastbee_p4_objects.elf PRIVATE -Wl,-u,fastbee_camera_link_probe)\n")
        lock = entry.HERE / "p4-application.lock"
        shutil.copyfile(lock, work / "dependencies.lock")
        env = _environment(tools, work, "esp32p4")
        env["IDF_COMPONENT_CHECK_NEW_VERSION"] = "0"
        env.update(ESP_IDF_VERSION="5.5", IDF_COMPONENT_MANAGER="1",
                   IDF_COMPONENT_CACHE_PATH=str(entry.ROOT / "tmp/p4cache"))
        subprocess.run([tools["cmake"], "-G", "Ninja", "-B", "build", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
                        "-DPYTHON=" + str(tools["python"])], cwd=work, env=env, check=True)
        lines = (work / "sdkconfig").read_text(encoding="utf-8").splitlines()
        if (work / "dependencies.lock").read_text(encoding="utf-8") != lock.read_text(encoding="utf-8"):
            raise ValueError("Resolved P4 dependencies changed")
        camera_bsp.validate_probe(lines)
        if args.elf:
            camera_bsp.require_config(lines, ELF_TLS)
            print("ELF input units: application", len(sources), "third-party", len(libraries))
            for filename in ("sdkconfig", "main/CMakeLists.txt", "build/build.ninja", "build/compile_commands.json"):
                print("ELF input", filename, "SHA256", entry.sha(work / filename), flush=True)
        camera_bsp.require_config(lines, {**board, "ESP_WIFI_REMOTE_ENABLED": "y",
                                         "AUTOSTART_ARDUINO": "y" if args.elf else "n",
                                         **{"ARDUINO_SELECTIVE_" + k: "y" for k in EXTRA | host.LIBRARIES}})
        database = entry.read(work / "build/compile_commands.json")
        check_inventory(database, compiled)
        if args.driver_evidence:
            check_commands(database, compiled, [*flags, "-DARDUINO_USB_MODE=1", "-DARDUINO_USB_CDC_ON_BOOT=1"])
            minimum = 100 if args.revision < 300 else min(args.revision, 301)
            camera_bsp.require_config(lines, {"ESP32P4_REV_MIN_FULL": str(minimum),
                                             "ESPTOOLPY_FLASHFREQ": '"40m"', "SPIRAM_MODE_HEX": "y",
                                             "SPIRAM_IGNORE_NOTFOUND": "n"})
            report.update(minimumRevision=minimum, flashMHz=40)
            effective = {name: entry.sha(work / name) for name in (
                "sdkconfig", "sdkconfig.defaults", "dependencies.lock", "main/CMakeLists.txt",
                "build/compile_commands.json", "camera_anchor.cpp" if args.component_link else "main_person.cpp")}
            report.update(effective=effective, compiledUnits=len(compiled))
        print("Dependency lock SHA256", entry.sha(work / "dependencies.lock"), flush=True)
        probe_p4_atomic.verify(tools, work / "build/toolchain/cxxflags", env)
        archive = "esp-idf/main/libmain.a"
        ninja = [tools["ninja"], "-C", "build", f"-j{min(10, job_limit() or 4)}", "-k", "0"]
        if args.camera_syntax:
            # Target individual compile rules. Never ask Ninja to link a
            # synthetic configuration, even into a static archive.
            print("SIMULATED board approval and costs; syntax only", flush=True)
            targets = syntax_targets(database, compiled)
            for index in range(0, len(targets), 50):
                subprocess.run(ninja + targets[index:index + 50], cwd=work, env=env, check=True)
            if any((work / "build" / item).exists() for item in [*targets, archive, "fastbee_p4_objects.elf"]):
                raise ValueError("Unexpected object from syntax-only probe")
        else:
            subprocess.run(ninja + ["fastbee_p4_objects.elf" if args.elf else archive],
                           cwd=work, env=env, check=True)
        if args.driver_evidence:
            entry.verify_files(work, effective)
            if args.component_link:
                report.update(link_proof(work, tools, env, True))
                anchor_obj = next(row["output"] for row in database if Path(row["file"]).resolve() == anchor)
                report.update(anchorSha256=entry.sha(work / "build" / anchor_obj),
                              archiveSha256=entry.sha(work / "build" / archive))
                # Keep the exact same objects and SDK. Remove only the forced reference.
                (work / "CMakeLists.txt").write_bytes(original)
                subprocess.run(ninja + ["fastbee_p4_objects.elf"], cwd=work, env=env, check=True)
                report["disabled"] = link_proof(work, tools, env, False)
                entry.verify_files(work, effective)
                if entry.sha(work / "build" / archive) != report["archiveSha256"]:
                    raise ValueError("Application archive changed during negative control")
            else:
                report.update(applicationObjects=0, linked=False)
            if bsp != camera_bsp.audit(args.root):
                raise ValueError("BSP inputs changed")
        if before != fingerprint(inputs) or sources != units(entry.ROOT / "src"):
            raise ValueError("Build inputs changed")
        if args.driver_evidence:
            entry.require_lock()
            output = entry.local(entry.ROOT / "artifacts/driver-probes" / entry.stamp())
            output.mkdir(parents=True)
            entry.save(output / "inputs.json", files)
            entry.save(output / "receipt.json", report)
            print("P4 driver evidence checked", output, flush=True)
            return
        if args.camera_syntax:
            print("Camera application syntax OK", len(compiled), "units; no application objects generated")
            return
        print("FastBee application archive SHA256", entry.sha(work / "build" / archive))
        if args.elf:
            verify_elf(tools, work, env, args.component_link)
            print("Camera off; partitions, deployment, hardware NOT_RUN")
        else:
            print("Camera off; firmware link, partitions, deployment, hardware NOT_RUN")


if __name__ == "__main__":
    main()
