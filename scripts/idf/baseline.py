"""Build an isolated, same-source Arduino reference with the normal firmware entry."""
import configparser
import os
import re
import shutil
import subprocess
import time
from pathlib import Path

from build import _micro_ros, _settings, _snapshot, board_profile, job_limit
from entry import DEVELOPMENT_TARGETS, HERE, inputs, local, read, save, sha, stamp, tree, validate_inputs


def _library_pins(target):
    registry = read(HERE / "libraries.json")
    extra = read(HERE / "development.json") if target in DEVELOPMENT_TARGETS else registry
    return registry["common"] + extra[target]


def _libraries(folder, expected):
    found = []
    for lib in folder.iterdir():
        if lib.is_dir():
            meta = read(lib / ".piopm")
            found.append(f"{meta['spec']['owner']}/{meta['name']}@{meta['version']}")
    if sorted(found) != sorted(expected):
        raise ValueError("PlatformIO library mismatch: " + str(sorted(set(found) ^ set(expected))))
    # PlatformIO rewrites integrity.dat in the parent on each invocation.
    return {f"{lib.name}/{name}": value for lib in folder.iterdir() if lib.is_dir()
            for name, value in tree(lib).items()}


def _check_board(project, target, board):
    """Check the board properties consumed by pioarduino's builder/main.py."""
    profile = board_profile(target)
    config = configparser.ConfigParser(interpolation=None, inline_comment_prefixes=(";",))
    config.read_string((project / "platformio.ini").read_text(encoding="utf-8-sig"))
    section = config["env:" + target]
    build = board["build"]
    mode = section.get("board_build.flash_mode", build["flash_mode"])
    ram = section.get("board_build.psram_type", build.get("psram_type", "qspi"))
    fallback = build.get("arduino", {}).get("memory_type", mode + "_" + ram)
    arduino_memory = section.get("board_build.arduino.memory_type", fallback)
    memory = section.get("board_build.memory_type", build.get("memory_type", arduino_memory))
    if (build["mcu"] != profile["chip"] or build["variant"] != profile["chip"]
            or section.get("board_build.variant", build["variant"]) != profile["chip"]
            or mode.upper() != profile["mode"] or memory != profile["memoryType"]
            or mode + "_" + ram != memory):
        raise ValueError("PlatformIO MCU or memory bus mismatch")
    # C6 N4 overrides the 8 MB board's upload.flash_size only.
    upload = section.get("board_upload.flash_size", board["upload"]["flash_size"])
    if upload != f"{profile['flashMiB']}MB" or section.get("board_build.flash_size", upload) != upload:
        raise ValueError("PlatformIO flash size mismatch")
    flash = section.get("board_build.f_flash", build["f_flash"])
    for key in ("f_flash", "f_boot", "f_image", "f_cpu"):
        value = section.get("board_build." + key, build.get(key, flash))
        expected = profile["cpuMHz" if key == "f_cpu" else "flashMHz"]
        if str(value).rstrip("L") != str(expected * 1_000_000):
            raise ValueError("PlatformIO frequency mismatch: " + key)


def _sdk(ctx):
    tools = ctx["tools"]
    chip = ctx["env"].split("-")[0]
    stock = tools["libs"] / chip
    platform = tools["core"] / "platforms/espressif32"
    profile = board_profile(ctx["env"])
    board = platform / "boards" / (profile["board"] + ".json")
    _check_board(ctx["pio"], ctx["env"], read(board))
    if read(platform / "platform.json")["version"] != "55.03.38":
        raise ValueError("PlatformIO board or platform version mismatch")
    prefix = "xtensa-" + chip if chip in ("esp32", "esp32s3") else "riscv32-esp"
    exe = ".exe" if os.name == "nt" else ""
    paths = [tools["pio_python"], tools["compiler_bin"] / (prefix + "-elf-g++" + exe),
             platform / "platform.json", board, stock / "sdkconfig",
             tools["arduino"] / "package.json", tools["compiler_bin"].parent / "package.json",
             tools["libs"] / "package.json", stock / "versions.txt", stock / "dependencies.lock"]
    paths.extend(tools["libs"].parent / package / "package.json" for package in ("tool-esptoolpy", "tool-scons"))
    for pattern in ("*/include/sdkconfig.h", "**/*.a", "**/*.ld"):
        matches = list(stock.glob(pattern))
        if not matches:
            raise ValueError("incomplete SDK: " + pattern)
        paths.extend(matches)
    arduino = tools["arduino"]
    folders = [arduino / "cores", arduino / "libraries", arduino / "variants" / chip,
               platform / "builder", stock / "flags"]
    if profile["nativeUSB"]:
        folders.append(stock / "include/arduino_tinyusb")
    return _snapshot(paths, folders)


def _sdk_header(ctx, build):
    # Resolve the header actually used by SCons, including the flash bus variant.
    profile = board_profile(ctx["env"])
    expected = ctx["tools"]["libs"] / profile["chip"] / profile["memoryType"] / "include/sdkconfig.h"
    main = build / "FrameworkArduino/main.cpp.d"
    found, dependencies = set(), {}
    for dep in [main, *(build / "src").rglob("*.d")]:
        text = dep.read_text(encoding="utf-8").replace("\\:", ":").replace("\\ ", " ").replace("\\", "/")
        paths = {Path(s.strip().rstrip("/").strip()).resolve() for s in text.splitlines()
                 if s.strip().rstrip("/").strip().endswith("/sdkconfig.h")}
        if paths:
            if paths != {expected.resolve()}:
                raise ValueError("unexpected SDK header: " + str(dep))
            found.update(paths)
            dependencies[dep.relative_to(build).as_posix()] = sha(dep)
    if len(found) != 1 or len(dependencies) < 2 or main.relative_to(build).as_posix() not in dependencies:
        raise ValueError("inconsistent SDK headers")
    return found.pop(), dependencies


def _flags(text):
    # Never persist the process environment from SCons envdump.
    keep = False
    options = []
    for line in text.splitlines():
        key = re.match(r"^[ {]{0,4}'(\w+)':", line)
        if key:
            keep = key[1] in ("BUILD_FLAGS", "CPPDEFINES", "LINKFLAGS", "BOARD", "BOARD_MCU",
                              "CXXFLAGS", "CCFLAGS", "PIOFRAMEWORK", "PIOPLATFORM")
        if keep and (key or line.startswith("     ")):
            options.append(line)
    return "\n".join(options) + "\n"


def _command(ctx, env, records, args, name):
    record = dict(argv=list(map(str, args)), start=stamp(), rc=None)
    start = time.monotonic()
    records.append(record)
    ctx["log"](ctx["env"] + ": " + name)
    try:
        capture = name.startswith("envdump")
        with (ctx["run"] / (name + ".log")).open("xb") as log:
            proc = subprocess.run(record["argv"], cwd=ctx["pio"], env=env, stdin=subprocess.DEVNULL,
                                  stdout=subprocess.PIPE if capture else log,
                                  stderr=subprocess.PIPE if capture else subprocess.STDOUT)
            record["rc"] = proc.returncode
            if capture:
                options = _flags(proc.stdout.decode("utf-8", errors="replace"))
                log.write(options.encode())
            if proc.returncode:
                raise RuntimeError(f"PIO {name} failed ({proc.returncode}), see {ctx['run']}")
            if capture:
                return options
    finally:
        record["seconds"] = round(time.monotonic() - start, 3)
        save(ctx["run"] / (name + ".json"), record)


def _archive(ctx):
    target, project, dest = ctx["env"], ctx["pio"], ctx["artifacts"]
    build = project / ".pio/build" / target
    dist = project / "dist/firmware" / target
    sdk, units = _sdk_header(ctx, build)
    dest.mkdir()
    required = {name: build / name for name in ("firmware.elf", "firmware.map")}
    required.update({name: dist / name for name in ("manifest.json", "factory-with-fs.bin", "boot_app0.bin")})
    required["sdkconfig.h"] = sdk
    for name in ("firmware.bin", "bootloader.bin", "littlefs.bin", "partitions.bin"):
        if sha(build / name) != sha(dist / name):
            raise ValueError("Arduino image mismatch: " + name)
        required[name] = dist / name
    for name, path in required.items():
        shutil.copyfile(local(path) if path != sdk else path, dest / name)
        if not path.stat().st_size or sha(path) != sha(dest / name):
            raise ValueError("Arduino archive mismatch: " + name)
    original = tree(dist / "www")
    shutil.copytree(dist / "www", dest / "www")
    validate_inputs(original, tree(dest / "www"))
    save(dest / "sdk-dependencies.json", units)
    return str(sdk)


def verify_baseline(ctx, data):
    if (data["env"] != ctx["env"] or data["source"] != ctx["source"] or not data["commands"]
            or any(cmd["rc"] != 0 for cmd in data["commands"])):
        raise ValueError("inconsistent Arduino baseline")
    validate_inputs(data["sdk"], _sdk(ctx))
    deps = ctx["pio"] / ".pio/libdeps" / ctx["env"]
    validate_inputs(data["libraries"], _libraries(deps, data["pins"]))
    if "microRosSha256" in data:
        # The external SDK is not part of the repository copy. Revalidate its
        # contents and the PIO manifest on both build and later compare.
        flags, _ = _settings(ctx["pio"], ctx["env"])
        defines = dict(f[2:].split("=", 1) for f in flags if f.startswith("-DFASTBEE_") and "=" in f)
        ros = _micro_ros(ctx["env"], defines, ctx["artifacts"])
        if not ros or ros["sha256"] != data["microRosSha256"]:
            raise ValueError("micro-ROS package changed after baseline")


def _environment(ctx, flags=()):
    tools, project = ctx["tools"], ctx["pio"]
    python = tools["pio_python"]
    env = {key: value for key, value in os.environ.items()
           if not key.upper().startswith(("PLATFORMIO_", "IDF_"))
           and (not key.upper().startswith("FASTBEE_") or key.upper().startswith("FASTBEE_FIRMWARE_LOCK_"))
           and key.upper() not in ("PYTHONPATH", "PYTHONHOME", "VIRTUAL_ENV", "CFLAGS", "CXXFLAGS", "LDFLAGS")}
    jobs = job_limit()
    if jobs is not None:
        env["PLATFORMIO_RUN_JOBS"] = str(jobs)
    env.update(PATH=str(python.parent) + os.pathsep + os.environ["PATH"], PYTHONDONTWRITEBYTECODE="1",
               FASTBEE_DATA_SOURCE_DIR=str(project / "data"), FASTBEE_PYTHON=str(python),
               FASTBEE_TEST_ARTIFACT_ROOT=str(ctx["run"] / "checks"),
               PLATFORMIO_HOME_DIR=str(tools["core"]), PLATFORMIO_CORE_DIR=str(tools["core"]),
               PLATFORMIO_SETTING_ENABLE_TELEMETRY="no")
    if "-DFASTBEE_ENABLE_MICRO_ROS=1" in flags:
        # Only forward the two package inputs, and anchor a relative path
        # before changing cwd to the isolated PIO source tree.
        folder = os.environ.get("FASTBEE_MICRO_ROS_DIR")
        pin = os.environ.get("FASTBEE_MICRO_ROS_SHA256", "").lower()
        if not folder or not re.fullmatch(r"[0-9a-f]{64}", pin):
            raise ValueError("set FASTBEE_MICRO_ROS_DIR and FASTBEE_MICRO_ROS_SHA256")
        root = (ctx["root"] / folder).resolve(strict=True)
        manifest = root / "manifest.json"
        if manifest.is_symlink() or not manifest.is_file() or sha(manifest) != pin:
            raise ValueError("untrusted micro-ROS package manifest")
        env.update(FASTBEE_MICRO_ROS_DIR=str(root), FASTBEE_MICRO_ROS_SHA256=pin)
    return env


def arduino(ctx, manifest):
    tools, target, project = ctx["tools"], ctx["env"], ctx["pio"]
    project.mkdir()
    for relative in manifest:
        dst = project / relative
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(local(ctx["root"] / relative), dst)
    validate_inputs(manifest, inputs(project))
    flags, _ = _settings(project, target)
    python = tools["pio_python"]
    env = _environment(ctx, flags)
    cmd = [python, "-B", "-m", "platformio"]
    pins = _library_pins(target)
    deps = project / ".pio/libdeps" / target
    records = []
    cache = os.environ.get("FASTBEE_IDF_LIBDEPS")
    if cache:
        libdir = local(Path(cache).absolute() / target)
        before = _libraries(libdir, pins)
        shutil.copytree(libdir, deps)
        validate_inputs(before, _libraries(deps, pins))
        env["PLATFORMIO_OFFLINE"] = "1"
    else:
        install = [*cmd, "pkg", "install", "-e", target, "--no-save", "--skip-dependencies"]
        for spec in pins:
            install.extend(["--library", spec])
        _command(ctx, env, records, install, "install")
    _libraries(deps, pins)
    # Run the official compatibility hooks before freezing the patched sources.
    dump = [*cmd, "run", "-e", target, "-t", "envdump"]
    options = _command(ctx, env, records, dump, "envdump-before")
    data = dict(env=target, source=ctx["source"], sdk=_sdk(ctx), pins=pins,
                libraries=_libraries(deps, pins), commands=records, cached=bool(cache), jobLimit=job_limit())
    if "FASTBEE_MICRO_ROS_SHA256" in env:
        data["microRosSha256"] = env["FASTBEE_MICRO_ROS_SHA256"]
    save(ctx["run"] / "pio-inputs.json", data)
    _command(ctx, env, records, ["node", "scripts/run-firmware-tests.js", "--framework=pio", target], "firmware")
    data["header"] = _archive(ctx)
    if options != _command(ctx, env, records, dump, "envdump-after"):
        raise ValueError("PlatformIO options changed during build")
    (ctx["artifacts"] / "build-options.txt").write_text(options, encoding="utf-8")
    verify_baseline(ctx, data)
    save(ctx["run"] / "baseline.json", data)
