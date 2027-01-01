"""Offline PIO/IDF comparison. Run via the repository's locked IDF entry point."""

import ast
import hashlib
import json
import os
from pathlib import Path
import re
import shlex

if __package__:
    from .build import board_profile, IMAGES
    from .compare_elf import inspect_elf
    from .compare_images import inspect_images, write_candidate
    from .compare_sdk import header, verify_sdk
else:
    from build import board_profile, IMAGES
    from compare_elf import inspect_elf
    from compare_images import inspect_images, write_candidate
    from compare_sdk import header, verify_sdk


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def read_json(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def diff(left, right):
    return {key: [left.get(key), right.get(key)] for key in sorted(left.keys() | right.keys())
            if left.get(key) != right.get(key)}


def sdk_settings(directory, chip):
    settings = header(directory / "sdkconfig.h")
    required = {"CONFIG_IDF_TARGET": f'"{chip}"', "CONFIG_AUTOSTART_ARDUINO": "1",
                "CONFIG_FREERTOS_HZ": "1000", "CONFIG_MBEDTLS_SSL_MAX_CONTENT_LEN": "16384",
                "CONFIG_COMPILER_CXX_EXCEPTIONS": "1", "CONFIG_ESP_TASK_WDT_EN": "1"}
    if any(settings.get(key) != value for key, value in required.items()):
        raise ValueError(f"Unexpected SDK configuration: {directory}")
    if "CONFIG_MBEDTLS_ASYMMETRIC_CONTENT_LEN" in settings:
        raise ValueError("TLS buffers must be symmetric")
    return settings


def project_define(key):
    return (key.startswith(("FASTBEE_", "CONFIG_ASYNC_TCP_", "ARDUINO_USB_", "ARDUINO_LOOP_",
                            "ARDUINO_PARTITION_", "SCRIPT_TASK_", "SIMPLE_TASK_"))
            or key in {"ARDUINO_RUNNING_CORE", "ARDUINO_EVENT_RUNNING_CORE", "CORE_DEBUG_LEVEL",
                       "ESP32_ARDUINO_LIB_BUILDER", "BOARD_HAS_PSRAM", "NDEBUG", "ASYNCWEBSERVER_REGEX"})


def check_cpp(flags, unit):
    std = [option for option in flags if option.startswith("-std=")]
    exceptions = [option for option in flags if option in ("-fexceptions", "-fno-exceptions")]
    if not std or std[-1] not in ("-std=gnu++2a", "-std=gnu++20") or exceptions[-1:] != ["-fexceptions"]:
        raise ValueError(f"Expected GNU C++20 with exceptions for {unit}")


def riscv_options(env):
    return dict(shared_spills=env == "esp32c6-F8R0", riscv_f4=env in ("esp32c3-F4R0", "esp32c6-F4R0"))


def pio_options(archive, *, shared_spills=False, riscv_f4=False):
    text = (archive / "build-options.txt").read_text(encoding="utf-8-sig")

    def items(name):
        match = re.search(rf"""['"]{name}['"]:\s*(?:deque\()?(\[.*?\])\)?,?\s*(?:\n|$)""", text, re.S)
        if not match:
            raise ValueError(f"Missing {name} in PIO options")
        return ast.literal_eval(match[1])

    build = items("BUILD_FLAGS")
    cxx = items("CXXFLAGS")
    check_cpp(cxx, "Arduino baseline")
    defines = {}
    for item in items("CPPDEFINES"):
        key, value = (item, 1) if isinstance(item, str) else item
        if project_define(key):
            defines[key] = str(value)
    if shared_spills or riscv_f4:
        cc, link = items("CCFLAGS"), items("LINKFLAGS")
        # On F4 platformio.ini sets save/restore only for compilation.
        for options in (build, cc, cc + cxx):
            check_shared_spills(options)
        if shared_spills:
            check_shared_spills(link)
        if riscv_f4:
            for options in (build, cc, cc + cxx, link):
                check_alignment(options)
    return build, defines


def check_shared_spills(options):
    flags = [x for x in options if x in ("-msave-restore", "-mno-save-restore")]
    if flags != ["-msave-restore"]:
        raise ValueError("RISC-V LTO save/restore mismatch")


def check_alignment(options):
    data = [x for x in options if x.startswith("-malign-data=")]
    access = [x for x in options if x in ("-mstrict-align", "-mno-strict-align")]
    if data != ["-malign-data=natural"] or access != ["-mstrict-align"]:
        raise ValueError("RISC-V data or access alignment mismatch")


def check_options(command, unit, expected=None, *, single_partition=False, shared_spills=False, riscv_f4=False):
    # GCC applies -D/-U and conflicting LTO switches in command-line order.
    # Only consume options here. Use compile_commands.file for Windows paths.
    options = shlex.split(command)
    if shared_spills or (riscv_f4 and expected is not None):
        check_shared_spills(options)
    if riscv_f4:
        check_alignment(options)
    args = iter(options)
    actual = {}
    lto = plugin = type_check = None
    for arg in args:
        if arg in ("-flto", "-fno-lto") or arg.startswith("-flto="):
            lto = arg
        elif arg in ("-fuse-linker-plugin", "-fno-use-linker-plugin"):
            plugin = arg
        elif arg in ("-Werror=lto-type-mismatch", "-Wno-error=lto-type-mismatch", "-Wno-lto-type-mismatch"):
            type_check = arg
        elif expected is not None and arg.startswith(("-D", "-U")):
            spec = arg[2:] or next(args, "")
            name, equal, value = spec.partition("=")
            if not name:
                raise ValueError(f"Missing macro name for {unit}")
            if project_define(name) or name in expected:
                if arg.startswith("-U"):
                    actual.pop(name, None)
                else:
                    actual[name] = value if equal else "1"
    if lto != "-flto=2":
        raise ValueError(f"IDF LTO mismatch for {unit}")
    if expected is None:
        if plugin != "-fuse-linker-plugin" or type_check != "-Werror=lto-type-mismatch":
            raise ValueError("Missing IDF LTO link options")
        partitions = [arg for arg in options if arg.startswith("-flto-partition=")]
        counts = [arg for arg in options if arg.startswith(("--param=lto-partitions=", "lto-partitions="))]
        if (partitions != (["-flto-partition=one"] if single_partition else [])
                or counts != ([] if single_partition else ["--param=lto-partitions=8"])):
            raise ValueError(f"IDF LTO partition mismatch for {unit}")
    elif actual != expected:
        raise ValueError(f"IDF definitions mismatch for {unit}: {sorted(diff(expected, actual))}")
    elif unit.endswith((".cpp", ".cc", ".cxx")):
        check_cpp(options, unit)


def check_framework_linkage(pio_map, idf_map):
    # entry.check_frameworks verifies project metadata. Confirm that both
    # linkers pulled the expected startup objects from those components.
    if ("/libFrameworkArduino.a(main.cpp.o)" not in pio_map
            or "/libframework-arduinoespressif32.a(main.cpp.obj)" not in idf_map
            or "/libmain.a(main.cpp.obj)" not in idf_map):
        raise ValueError("Arduino baseline or IDF component framework mismatch")


def check_native_usb(label, link_map, members):
    archive = "libFrameworkArduino.a(USBCDC.cpp.o)" if label == "pio" else (
        "libframework-arduinoespressif32.a(USBCDC.cpp.obj)")
    linked = members.get("libarduino_tinyusb.a", [])
    if archive not in link_map or not {"cdc_device.c.obj", "usbd.c.obj"} <= set(linked):
        raise ValueError(f"Missing native USB CDC link evidence for {label}")


def source_stack_sizes(main, async_header, defines):
    # The project's strong override supersedes the Arduino core macro. The
    # pinned AsyncTCP header supplies its own default unless -D overrides it.
    loop = re.search(r"^size_t\s+getArduinoLoopTaskStackSize\(void\)\s*\{\s*"
                     r"return\s+(\d+)\s*\*\s*1024\s*;", main, re.M)
    stack = re.search(r"^#define CONFIG_ASYNC_TCP_STACK_SIZE\s+(\d+)\s*\*\s*(\d+)\s*$", async_header, re.M)
    if not loop or not stack:
        raise ValueError("Cannot verify loop or AsyncTCP source stack size")
    loop_size = int(loop[1]) * 1024
    tcp_size = int(defines.get("CONFIG_ASYNC_TCP_STACK_SIZE", int(stack[1]) * int(stack[2])))
    if loop_size != 24576 or tcp_size != 16384:
        raise ValueError("Unexpected loop or AsyncTCP source stack size")
    return dict(loopBytes=loop_size, asyncTCPBytes=tcp_size)


def source_units(ctx, built, pio_map, idf_map, idf_dir, defines):
    # The PIO map is independent of the staged object tree used to generate
    # CMake. Compare the actual linker inputs with IDF compile_commands.json.
    target = re.escape(ctx["env"])
    business = set(re.findall(rf"^LOAD .*?/{target}/src/([^\n]+)\.o$", pio_map, re.M))
    libraries = set(re.findall(rf"^LOAD .*?/{target}/lib[0-9a-f]{{3}}/([^\n]+)\.o$", pio_map, re.M))
    if "main.cpp" not in business or not libraries or "/libmain.a" not in idf_map:
        raise ValueError("Missing business or library objects in map")
    project = ctx["pio"].resolve()
    deps = project / ".pio/libdeps" / ctx["env"]
    source = project / "src"
    core = ctx["tools"]["arduino"] / "libraries"
    if Path(built["deps"]).resolve() != deps:
        raise ValueError("IDF dependency directory mismatch")
    config = read_json(idf_dir / "c0.lock.json")
    chip = ctx["env"].split("-")[0]
    if (config["env"] != ctx["env"] or config["target"] != chip or config["boardProfile"] != built["boardProfile"]
            or config["idf"] != "5.5.4" or config["arduino"] != "3.3.8"):
        raise ValueError("IDF lock mismatch")
    check_framework_linkage(pio_map, idf_map)
    project_units, third, bundled = set(), set(), set()
    atomic_command = None
    arduino_main = 0
    codegen = riscv_options(ctx["env"])
    for entry in read_json(idf_dir / "compile_commands.json"):
        path = Path(entry["file"])
        command = entry["command"]
        if path.name == "stdatomic_s32c1i.c":
            atomic_command = command
        if path == ctx["tools"]["arduino"] / "cores/esp32/main.cpp":
            arduino_main += 1
            check_options(command, "cores/esp32/main.cpp", defines, **codegen)
        if path.is_relative_to(source):
            unit = path.relative_to(source).as_posix()
            project_units.add(unit)
            check_options(command, unit, defines, **codegen)
        elif path.is_relative_to(deps) or path.is_relative_to(core):
            local = path.is_relative_to(deps)
            relative = path.relative_to(deps if local else core).as_posix()
            check_options(command, relative, defines, **codegen)
            (third if local else bundled).add(relative.replace("/src/", "/", 1))
    if arduino_main != 1:
        raise ValueError("Missing or duplicate Arduino component startup")
    if business != project_units or len(project_units) != built["business"]:
        raise ValueError(f"Business object mismatch: {sorted(business ^ project_units)}")
    expected_third = {name for name in libraries if (deps / name.split("/")[0]).is_dir()}
    expected_core = libraries - expected_third
    if expected_third != third or len(third) != built["third_party"]:
        raise ValueError(f"Third-party object mismatch: {sorted(expected_third ^ third)}")
    if expected_core != bundled:
        raise ValueError(f"Framework object mismatch: {sorted(expected_core ^ bundled)}")
    if set(config["libs"]) != {item.split("/")[0] for item in bundled}:
        raise ValueError("Framework library selection mismatch")
    if chip in {"esp32", "esp32s3"}:
        flags = re.findall(r"-m(?:no-)?disable-hardware-atomics", atomic_command or "")
        if not flags or flags[-1] != "-mno-disable-hardware-atomics":
            raise ValueError("Missing newlib per-file hardware atomic option")
    ninja = (idf_dir / "build.ninja").read_text(encoding="utf-8")
    flags = next((line for line in ninja.splitlines() if "LINK_FLAGS" in line and "--wrap=dns_clear_cache" in line), "")
    check_options(flags, "firmware.elf", single_partition=codegen["riscv_f4"], **codegen)
    stacks = source_stack_sizes((source / "main.cpp").read_text(encoding="utf-8-sig"),
                                (deps / "AsyncTCP/src/AsyncTCP.h").read_text(encoding="utf-8-sig"), defines)
    return {"project": sorted(project_units), "thirdParty": sorted(third), "framework": sorted(bundled),
            "defines": defines, "atomicCommand": atomic_command, "linkFlags": flags, "sourceStacks": stacks}


def markdown(report):
    pio, idf, images = report["pio"], report["idf"], report["images"]
    build, units, link = report["build"], report["units"], report["link"]
    startup = report["startup"]
    profile = startup["board"]
    lines = [
        f"# {report['env']} 同源离线对照", "", f"输入 SHA-256 `{report['source']}`", "",
        "单位为 B。差值为混合候选减 PIO 基线。共享区余量已扣除指令占用和链接对齐。", "",
        "| 指标 | PIO 基线 | 混合候选 | 差值 |", "| --- | ---: | ---: | ---: |",
    ]
    for key, label in (("data", ".data"), ("bss", ".bss"), ("staticDRAM", "静态 DRAM"),
                       ("iram", "IRAM 向量与代码"), ("dramOrSharedFree", "DRAM 或共享区余量"),
                       ("independentIramFree", "独立 IRAM 余量"), ("app", "应用镜像"),
                       ("slotFree", "最小应用槽余量"), ("fs", "LittleFS 分配"), ("fsFree", "LittleFS 余量")):
        if pio[key] is None:
            lines.append(f"| {label} | 共用 | 共用 | — |")
        else:
            lines.append(f"| {label} | {pio[key]} | {idf[key]} | {report['delta'][key]:+d} |")
    lines.extend([
        "", "## 构建与配置", "",
        f"混合候选冷构建耗时 {build['build_seconds']} 秒，"
        f"紧接的无改动构建 {build['incremental_seconds']} 秒。两次核心镜像与 ELF 摘要一致。"
        "计时不含 PIO 基线构建和 Web 打包。",
        "", f"核对业务 {len(units['project'])}、第三方 {len(units['thirdParty'])}、"
        f"Arduino 库 {len(units['framework'])} 个编译单元和 {len(units['defines'])} 项宏。"
        f"已逐文件检查出厂 LittleFS 和 {images['filesystem']['webFiles']} 项 Web 资源。"
        "混合候选复用同源出厂文件系统。", "",
        f"SDK 配置差异 {len(report['sdkDiff'])} 项。两套构建均保留 1000 Hz 调度、"
        "任务看门狗、Arduino 自动启动、C++ 异常和对称 16 KiB TLS。"
        "Arduino 组件按依赖选择库，SDK 菜单和预编译包元数据可能不同。", "",
        f"按实际链接映射，{len(link['archiveDiff'])} 个归档的有效成员集合有差异。"
        "混合候选用 IDF 重新编译 SDK，通过组件归档和 LTO 链接。"
        "静态 DRAM 的变化来自表中 .data 与 .bss 差值，应用槽余量随镜像大小反向变化。"
        "LTO 可合并对象，成员差异不能直接换算成各库节省的字节数。", "",
    ])
    if link["archiveDiff"]:
        lines.extend(["| 归档 | 仅 PIO 成员数 | 仅混合候选成员数 |", "| --- | ---: | ---: |"])
        for archive, (old, new) in link["archiveDiff"].items():
            left, right = set(old or ()), set(new or ())
            lines.append(f"| {archive} | {len(left - right)} | {len(right - left)} |")
    lines.extend([
        "", "## 启动差异与限制", "",
        f"板卡 {profile['board']} 使用 {profile['memoryType']} 配置。"
        f"PIO 预编译 SDK 头标记 {startup['stockFlashMiB']} MiB、{startup['stockFlashMHz']} MHz。"
        f"混合候选的引导和应用 SDK 选择 {profile['flashMiB']} MiB、{profile['flashMHz']} MHz、"
        f"{profile['mode']}，ROM 镜像头使用 DIO。", "",
        f"SDK 默认 CPU {startup['cpuDefaultMHz']} MHz，Arduino 编译目标 {startup['cpuArduinoMHz']} MHz。"
        f"Idle 栈配置从 {startup['baselineIdleBytes']} 到 {profile['idleBytes']} B，"
        f"IPC 栈配置从 {startup['baselineIpcBytes']} 到 {profile['ipcBytes']} B。"
        f"源码中的主循环栈覆盖值为 {units['sourceStacks']['loopBytes']} B，"
        f"AsyncTCP 默认栈为 {units['sourceStacks']['asyncTCPBytes']} B。"
        f"工程 PSRAM 目标 {profile['psramMiB']} MiB，实际初始化、容量和栈水位待测。", "",
        "| 路径 | 引导头 | 引导频率编码 MHz | 应用头 | 应用频率编码 MHz |",
        "| --- | --- | --- | --- | --- |",
    ])
    for key in ("pio", "idf"):
        boot, app = (images[key]["headers"][part] for part in ("boot", "app"))
        lines.append(f"| {key} | {boot['header']} | {boot['frequencyMHz']} | {app['header']} | {app['frequencyMHz']} |")
    lines.extend(["", "下列范围为镜像与 SDK 的交集，编码为主版本 × 100 + 次版本。"
                  "实物尚未核验。写入前须另查现场引导、芯片和 eFuse 块修订号。"])
    for key in ("pio", "idf"):
        gate = images[key]["revisionAdmission"]
        chip, block = gate["requiredChip"], gate["requiredEfuseBlock"]
        block_range = f"{block['minFull']}～{block['maxFull']}" if block else "不适用"
        lines.append(f"- {key} 芯片 {chip['minFull']}～{chip['maxFull']}，eFuse 块 {block_range}。")
    if report["env"].startswith("esp32c6-"):
        lines.extend(["", "C6 的 40 MHz 和 80 MHz 共用编码 0，不能据此推断运行频率。"])
    if profile["chip"] == "esp32":
        lines.extend(["", "ESP32 的 PIO 板卡按 40 MHz 生成引导头和应用头。混合候选同步采用 40 MHz，"
                      "SDK 的 PSRAM 时钟选择随之从 80 降至 40 MHz，移除 80 MHz 专用 HSPI 占用。"
                      "有 PSRAM 的板卡需另测吞吐和资源影响。"])
    if profile["nativeUSB"]:
        lines.extend(["", "已核对原生 USB CDC 和预编译 Arduino TinyUSB 归档的链接成员。USB 枚举待实测。"])
    lines.extend([
        "", f"分区表和偏移一致。OTA 选择区位于 {images['offsets']['boot_app0.bin']:#x}，"
        "Arduino 初始序号为 1，IDF 初始数据全 FF。两者出厂均预期尝试 app0，"
        "IDF 成功加载后才初始化序号。现场活动槽必须单独读回。", "",
        f"离线候选 `{images['idf']['file']}` 的 SHA-256 为 `{images['idf']['mergedSHA256']}`。"
        "禁止将出厂镜像用于保配置升级。回退须依据同机备份，保护 NVS、OTA 和非 Web 文件。"
        + ("单应用槽不支持 A/B 回退。" if profile["flashMiB"] == 4 else "双槽需核实活动槽和旧应用状态。"), "",
        "已核查双方最终 ELF 中原子函数的直接调用，未发现互调用环。"
        "检查不覆盖任意间接调用。", "",
        "| 路径 | 核查原子函数数 | 含 s32c1i 的函数数 |", "| --- | ---: | ---: |",
    ])
    for key in ("pio", "idf"):
        atomics = link[key]["atomics"]
        lines.append(f"| {key} | {len(atomics['directCalls'])} | {len(atomics['s32c1i'])} |")
    lines.extend([
        "", "Xtensa 逐项核验辅助函数的正向派发和硬件指令。RISC-V 不使用 s32c1i。", "",
        "镜像与工具摘要、配置差异、链接成员、反汇编和资源摘要见 [compare.json](compare.json)。"
        "升级 SDK 时需复核组件、编译选项、依赖及启动语义。"
        "默认构建采用 ESP-IDF，Arduino 作为组件。PlatformIO 用于同源对照和显式回退。"
        "本报告只覆盖离线构建，实机启动、运行时堆、连续块和长期稳定性须单独验证。",
    ])
    return "\n".join(lines) + "\n"


def compare(ctx, built):
    """Return an audited report or raise before writing a success report."""
    if not ctx.get("source") or ctx["source"] != built.get("source"):
        raise ValueError("source mismatch")
    env = ctx["env"]
    profile = board_profile(env)
    if (built["target"] != env or built["exit"] or built["changed"] or not built["commands"]
            or not built.get("cold") or built.get("boardProfile") != profile
            or not IMAGES.keys() <= built["build_sha256"].keys()
            or built["build_sha256"] != built["incremental_sha256"]
            or any(command["rc"] != 0 for command in built["commands"])):
        raise ValueError("Unsuccessful or inconsistent IDF build")
    chip = env.split("-")[0]
    pio, idf = ctx["artifacts"], Path(built["directory"])
    core = {"firmware.elf", "firmware.bin", "partitions.bin", "bootloader.bin", "firmware.map", "sdkconfig.h"}
    files = core | {"manifest.json", "littlefs.bin", "boot_app0.bin", "factory-with-fs.bin", "build-options.txt"}
    if (idf.resolve() != (ctx.get("build_run", ctx["run"]) / "idf").resolve()
            or not idf.resolve().is_relative_to(ctx["root"].resolve())):
        raise ValueError("Invalid IDF archive path")
    required = core | {"ota_data_initial.bin", "inputs.json", "build.ninja", "project_description.json",
                       "bootloader-sdkconfig.h", "sdkconfig", "sdkconfig.json",
                       "flasher_args.json", "compile_commands.json", "c0.lock.json", "partitions.csv"}
    if (not required <= built["hashes"].keys()
            or built["hashes"]["inputs.json"] != built["input_sha256"]
            or any(built["hashes"].get(k) != v for k, v in built["build_sha256"].items())):
        raise ValueError("Invalid IDF archive")
    for name, expected in built["hashes"].items():
        if Path(name).name != name or digest(idf / name) != expected:
            raise ValueError(f"IDF artifact checksum mismatch: {name}")
    digests = {"pio": {name: digest(pio / name) for name in sorted(files)}, "idf": built["hashes"]}
    build_flags, defines = pio_options(pio, **riscv_options(env))
    if not defines or {k: v for k, v in built["defines"].items() if project_define(k)} != defines:
        raise ValueError("Build capability definitions differ")
    ota = str(int(profile["flashMiB"] > 4))
    if (defines.get("FASTBEE_ENABLE_OTA") != ota or defines.get("FASTBEE_ENABLE_OTA_FS") != ota
            or defines.get("FASTBEE_USE_PSRAM") != str(int(bool(profile["psramMiB"])))
            or ("BOARD_HAS_PSRAM" in defines) != bool(profile["psramMiB"])):
        raise ValueError("OTA or PSRAM definitions disagree with the board")
    # PIO leaves F_CPU as $BOARD_F_CPU in envdump. Arduino app_main applies
    # this value after the SDK's initial CPU clock setup.
    defines["F_CPU"] = f"{profile['cpuMHz']}000000L"
    stock, generated = sdk_settings(pio, chip), sdk_settings(idf, chip)
    sdk_diff = diff(stock, generated)
    startup = verify_sdk(env, profile, stock, generated, header(idf / "bootloader-sdkconfig.h"), sdk_diff)
    # Some unused component menus include default network or authentication
    # settings. Keep names/counts in the public comparison, never their values.
    for key in sdk_diff:
        if re.search(r"PASSWORD|PASSPHRASE|SECRET|TOKEN|SSID|CREDENTIAL|PRIVATE_KEY", key, re.I):
            sdk_diff[key] = "values omitted"
    ctx["log"](f"{env}: inspecting boot, OTA, partitions, Web and LittleFS")
    images = inspect_images(ctx, idf, build_flags, digests)
    ctx["log"](f"{env}: inspecting linked sections, objects and atomic dispatch")
    prefix = f"xtensa-{chip}" if chip in ("esp32", "esp32s3") else "riscv32-esp"
    tool = ctx["tools"]["compiler_bin"] / (prefix + "-elf-objdump" + (".exe" if os.name == "nt" else ""))
    link = {}
    maps = {}
    report = dict(env=env, source=ctx["source"], digests=digests, images=images, sdkDiff=sdk_diff, link=link,
                  startup=startup,
                  build={k: built[k] for k in ("cold", "commands", "build_seconds", "incremental_seconds",
                                               "input_sha256", "build_sha256", "incremental_sha256")})
    for key, folder in (("pio", pio), ("idf", idf)):
        metrics, maps[key], link[key] = inspect_elf(folder, chip, tool, env)
        if profile["nativeUSB"]:
            check_native_usb(key, maps[key], link[key]["members"])
        if digest(folder / "firmware.elf") != digests[key]["firmware.elf"]:
            raise ValueError(f"{key} ELF changed during comparison")
        metrics.update(app=images[key]["app"], slotFree=images[key]["slotFree"],
                       fs=images["filesystem"]["allocated"], fsFree=images["filesystem"]["free"])
        report[key] = metrics
    report["units"] = source_units(ctx, built, maps["pio"], maps["idf"], idf, defines)
    link["archiveDiff"] = diff(link["pio"]["members"], link["idf"]["members"])
    if link["pio"]["atomics"]["s32c1i"].keys() != link["idf"]["atomics"]["s32c1i"].keys():
        raise ValueError("Atomic hardware helper inventory differs")
    report["delta"] = {key: report["idf"][key] - value if value is not None else None
                       for key, value in report["pio"].items()}
    return report


def write_report(ctx, report):
    write_candidate(ctx, report)
    doc = markdown(report)
    for name, content in [("compare.json", json.dumps(report, ensure_ascii=False, indent=2, sort_keys=True) + "\n"),
                          ("compare.md", doc)]:
        with (ctx["run"] / name).open("x", encoding="utf-8", newline="\n") as file:
            file.write(content)
