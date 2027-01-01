"""Build an isolated ESP-IDF application from the current PIO baseline.

The caller owns the repository lock, versioned source snapshot, PIO build and
artifact comparison. Do not run idf.py in the source or PlatformIO directory.
"""

import ast
import configparser
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import re
import runpy
import shutil
import subprocess
import time

HERE = Path(__file__).resolve().parent


def job_limit():
    """Share the host's explicit PlatformIO limit with the isolated Ninja build."""
    value = os.environ.get('PLATFORMIO_RUN_JOBS')
    if value is None:
        return None
    if not re.fullmatch(r'[1-9][0-9]{0,8}', value):
        raise ValueError('PLATFORMIO_RUN_JOBS must be a positive decimal job count')
    return int(value)


def _sha(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def _read(path):
    return path.read_text(encoding='utf-8-sig')


def _check_ninja_pool(build_dir, jobs):
    """Audit CMake's application graph, including SDK objects and static libraries."""
    rules = _read(build_dir / 'CMakeFiles/rules.ninja')
    graph = _read(build_dir / 'build.ninja')
    depths = re.findall(r'^pool fastbee_build\n +depth = (\d+)$', rules, re.M)
    if depths != ([] if jobs is None else [str(jobs)]) or 'include CMakeFiles/rules.ninja' not in graph.splitlines():
        raise ValueError('Ninja pool definition differs from job limit')
    counts = {'COMPILER': 0, 'LINKER': 0}
    for edge in re.finditer(r'^build .+?: \w+_(COMPILER|LINKER)__.*(?:\n +.*)*', graph, re.M):
        pools = re.findall(r'^ +pool = (.+)$', edge[0], re.M)
        if pools != ([] if jobs is None else ['fastbee_build']):
            raise ValueError('Ninja pool assignment differs from job limit: ' + edge[0][:100])
        counts[edge[1]] += 1
    if not all(counts.values()):
        raise ValueError('Missing Ninja compile or link rules')
    return dict(depth=jobs, compileEdges=counts['COMPILER'], linkEdges=counts['LINKER'])


def board_profile(target):
    """Expected board wiring and SDK choices, independently checked against PIO.

    The generic S3-F8R8 recipe currently selects QSPI. Capacity in an environment
    name is not a bus probe. The N16R8 board explicitly selects octal RAM and
    uses native USB CDC instead of the built-in serial/JTAG peripheral.
    """
    if target == 'common' or (target not in json.loads(_read(HERE / 'libraries.json'))
                              and target not in json.loads(_read(HERE / 'development.json'))):
        raise ValueError(f'unsupported IDF environment: {target}')
    chip, memory = target.split('-F')
    flash, psram = map(int, memory.split('R'))
    native_usb = target == 'esp32s3-F16R8'
    board = {'esp32': 'esp32dev', 'esp32c3': 'esp32-c3-devkitm-1',
             'esp32c6': 'esp32-c6-devkitc-1',
             'esp32s3': 'esp32-s3-devkitc1-n16r8' if native_usb else 'esp32-s3-devkitc-1'}[chip]
    dual = chip in ('esp32', 'esp32s3')
    mode = 'DIO' if chip == 'esp32' else 'QIO'
    # IDF configMINIMAL_STACK_SIZE adds the port overhead to idleBytes.
    # Creation handles confirmed low watermarks on both dual-core chips.
    # Single-core RISC-V targets keep the SDK defaults and have no IPC tasks.
    return dict(board=board, chip=chip, mode=mode, flashMHz=40 if chip == 'esp32' else 80,
                memoryType=mode.lower() + ('_opi' if native_usb else '_qspi'),
                flashMiB=flash, psramMiB=psram, nativeUSB=native_usb,
                cpuMHz=240 if dual else 160, cores=2 if dual else 1,
                idleBytes=1536 if dual else 2304, ipcBytes=1536 if dual else 1024)


def _write(path, data):
    """Keep mtimes stable on retries so Ninja can reuse existing objects."""
    if not isinstance(data, bytes):
        if not isinstance(data, str):
            data = json.dumps(data, ensure_ascii=False, sort_keys=True, indent=2) + '\n'
        data = data.encode('utf-8')
    if not path.exists() or path.read_bytes() != data:
        path.write_bytes(data)


def verify_components(components, stock=None):
    """Pin the actual directory contents, including the build recipes.

    The component manager adds two metadata files to bare registry archives.
    Neither is a trust anchor. Hash every other file by sorted relative POSIX
    path so missing, changed and extra inputs all fail before CMake runs.
    """
    pins = json.loads(_read(HERE / 'components.json'))
    for name, pin in pins.items():
        folder = Path(components) / name
        if not (folder / 'CMakeLists.txt').is_file():
            raise FileNotFoundError(f"missing component {name} {pin['version']}: {folder}")
        if stock:
            versions = _read(Path(stock) / 'versions.txt').splitlines()
            lock = _read(Path(stock) / 'dependencies.lock')
            if f"{name}: {pin['version']}" not in versions or pin['hash'] not in lock:
                raise ValueError(f'component not pinned by the selected Arduino SDK: {name}')
        marker = folder / '.component_hash'
        if marker.exists() and _read(marker).strip() != pin['hash']:
            raise ValueError(f'component registry hash mismatch: {name}')
        tree = hashlib.sha256()
        for path in sorted(folder.rglob('*'), key=lambda p: p.relative_to(folder).as_posix()):
            if path.is_symlink():
                raise ValueError(f'unexpected component symlink: {path}')
            if path.is_file():
                relative = path.relative_to(folder).as_posix()
                if relative not in ('.component_hash', 'CHECKSUMS.json'):
                    tree.update(f'{_sha(path)}  {relative}\n'.encode())
        if tree.hexdigest() != pin['tree']:
            raise ValueError(f'component source checksum mismatch: {name} ({tree.hexdigest()})')
    return pins


def validate_s3_n4_flags(flags):
    """The N4 development target has no RAM expansion, second slot or robot stack."""
    if any(re.match(r'^-[DU]BOARD_HAS_PSRAM(?:=|$)', f) for f in flags):
        raise ValueError('S3 N4 has no PSRAM')
    for name in ('FASTBEE_USE_PSRAM', 'FASTBEE_ENABLE_OTA', 'FASTBEE_ENABLE_OTA_FS'):
        if [f for f in flags if re.match(r'^-[DU]' + name + r'(?:=|$)', f)] != ['-D' + name + '=0']:
            raise ValueError('S3 N4 requires ' + name + '=0')
    if any(re.match(r'^-DFASTBEE_(?:ROBOT_|ENABLE_(?:ROBOT_|MICRO_ROS))', f)
           and not f.endswith('=0') for f in flags):
        raise ValueError('Generic S3 N4 cannot use robot or micro-ROS firmware')


def _settings(project, target):
    profile = board_profile(target)
    config = configparser.ConfigParser(interpolation=None, inline_comment_prefixes=(';',))
    config.read_string(_read(project / 'platformio.ini'))
    section = config['env:' + target]

    def expand(key):
        value = section.get(key, '')
        for _ in range(8):
            if '$' not in value:
                return value
            value = re.sub(r'\$\{(\w+)\.(\w+(?:\.\w+)*)\}', lambda m: config[m[1]][m[2]], value)
        raise ValueError(f'unresolved PlatformIO setting: {key}')

    excluded = set(expand('build_unflags').split())
    flags = [f for f in expand('build_flags').split() if f not in excluded]
    if any(re.search(r'FASTBEE_(?:ROBOT|ENABLE_(?:ROBOT|MICRO_?ROS|DC_MOTOR|PCNT|MCPWM|PID_CONTROL|MOTOR_CLOSED_LOOP|IMU_|LIDAR|CHASSIS|ODOMETRY))', f) for f in flags):
        subprocess.run(['node', str(project / 'scripts/product-profiles.js'), target],
                       input=json.dumps(flags), text=True, check=True)
    # Keep the historical IDF option normalization, but do not hide duplicate
    # robot selections from the common capability validator.
    flags = list(dict.fromkeys(flags))
    if (expand('board') != profile['board'] or expand('framework') != 'arduino'
            or expand('board_build.filesystem') != 'littlefs'
            or expand('board_build.mcu') not in ('', profile['chip'])):
        raise ValueError(f'unexpected board, framework or filesystem for {target}')
    ram = bool(profile['psramMiB'])
    if target == 'esp32s3-F4R0':
        if (expand('board_build.flash_size') != '4MB' or expand('board_upload.flash_size') != '4MB'
                or expand('board_upload.maximum_size') != '4194304'):
            raise ValueError('S3 N4 requires explicit 4MB build and upload settings')
        validate_s3_n4_flags(flags)
    if (expand('board_build.psram') != ('enabled' if ram else '')
            or ('-DBOARD_HAS_PSRAM' in flags) != ram
            or [f for f in flags if f.startswith('-DFASTBEE_USE_PSRAM')] != [f'-DFASTBEE_USE_PSRAM={int(ram)}']):
        raise ValueError(f'PSRAM settings disagree for {target}')
    if '-flto=2' not in flags or '-Wl,--wrap=dns_clear_cache' not in flags:
        raise ValueError('expected project LTO and DNS wrapper settings')
    flags.remove('-Wl,--wrap=dns_clear_cache')
    partition = expand('board_build.partitions')
    if partition != f"partitions/{profile['flashMiB']}MB.csv":
        raise ValueError(f'unexpected partition setting: {partition}')
    return flags, project / partition


def _micro_ros(target, defines, reference):
    if defines.get('FASTBEE_ENABLE_MICRO_ROS') != '1':
        return None
    integration = HERE.parent / 'robot-ros' / 'integration.py'
    ros = runpy.run_path(str(integration))['configure_idf'](target, defines)
    manifest = json.loads(_read(reference / 'manifest.json'))
    if (manifest.get('customFeatures') is not True or not re.fullmatch(r'[0-9a-f]{64}', ros['sha256'] or '')
            or manifest.get('microRosSha256') != ros['sha256']):
        raise ValueError('PlatformIO and IDF micro-ROS packages differ')
    return ros


def _flags(project_flags, options, profile, size):
    # Parse only known literals. The rest of SCons envdump may
    # contain Python expressions and other data that do not belong in CMake.
    text = _read(options)
    for key, expected in {'BOARD': profile['board'], 'BOARD_MCU': profile['chip'],
                          'PIOFRAMEWORK': ['arduino'], 'PIOPLATFORM': 'espressif32'}.items():
        values = re.findall(rf"""^[ {{]*['"]{key}['"]:\s*(.+?),?\s*$""", text, re.M)
        if len(values) != 1 or ast.literal_eval(values[0]) != expected:
            raise ValueError(f'unexpected PlatformIO {key}')
    match = re.search(r"""['"]CPPDEFINES['"]:\s*(?:deque\()?(\[.*?\])\)?,?\s*(?:\n|$)""", text, re.S)
    if not match:
        raise ValueError('PlatformIO build-options.txt is missing CPPDEFINES')
    actual = {}
    for item in ast.literal_eval(match[1]):
        name, value = (item, '1') if isinstance(item, str) else item
        if name in actual and actual[name] != str(value):
            raise ValueError(f'conflicting PlatformIO definitions: {name}')
        actual[name] = str(value)

    flags = list(project_flags)
    for key in ('ARDUINO_USB_MODE', 'ARDUINO_RUNNING_CORE', 'ARDUINO_EVENT_RUNNING_CORE'):
        if key in actual and not any(f.startswith('-D' + key + '=') for f in flags):
            flags.append(f'-D{key}={actual[key]}')
    ram = bool(profile['psramMiB'])
    if ('BOARD_HAS_PSRAM' in actual) != ram or actual.get('FASTBEE_USE_PSRAM') != str(int(ram)):
        raise ValueError('PlatformIO PSRAM flags disagree with the board profile')
    chip = profile['chip']
    if chip != 'esp32':
        if (actual.get('ARDUINO_USB_MODE', '0') != ('0' if profile['nativeUSB'] else '1')
                or actual.get('ARDUINO_USB_CDC_ON_BOOT') != ('0' if chip == 'esp32c6' else '1')):
            raise ValueError('unexpected PlatformIO USB mode or CDC configuration')
    flags.extend(['-DESP32_ARDUINO_LIB_BUILDER', '-DARDUINO_PARTITION_' + size, '-Werror=return-type'])
    defines = {}
    for flag in flags:
        if not re.fullmatch(r'-[\w=.-]+', flag):
            raise ValueError(f'unsupported CMake option: {flag}')
        if flag.startswith('-D'):
            key, _, value = flag[2:].partition('=')
            if actual.get(key) != (value or '1'):
                raise ValueError(f'project flags differ from actual PIO build: {key}')
            defines[key] = value or '1'
    if any(k.startswith('FASTBEE_') and k not in defines for k in actual):
        raise ValueError('unaccounted PlatformIO capability flag')
    # The framework stores this as an unresolved $BOARD_F_CPU in envdump.
    defines['F_CPU'] = f"{profile['cpuMHz']}000000L"
    flags.append('-DF_CPU=' + defines['F_CPU'])
    return flags, defines


def _sources(project, pio_build, deps, arduino):
    """Use SCons' effective source filter, library resolution and patched sources."""
    business = [project / p.relative_to(pio_build).with_suffix('')
                for p in sorted((pio_build / 'src').rglob('*.o'))]
    includes = [project / 'include', project / 'src', deps / 'ArduinoJson/src']
    if (deps / 'TinyGSM/src').is_dir():
        includes.append(deps / 'TinyGSM/src')
    third, framework = [], set()
    for group in sorted(pio_build.glob('lib[0-9a-f][0-9a-f][0-9a-f]')):
        for obj in sorted(group.rglob('*.o')):
            lib, *parts = obj.relative_to(group).with_suffix('').parts
            base = deps / lib
            if not base.is_dir():
                base = arduino / 'libraries' / lib / 'src'
                if not base.joinpath(*parts).is_file():
                    raise FileNotFoundError(f'unknown PlatformIO library object: {obj}')
                framework.add(lib)
                continue
            if (base / 'src').is_dir():
                base = base / 'src'
            if base not in includes:
                includes.append(base)
            third.append(base.joinpath(*parts))
    for path in business + third + includes:
        if not path.exists():
            raise FileNotFoundError(f'missing PIO source or include directory: {path}')
    if project / 'src/main.cpp' not in business or not third:
        raise ValueError('missing PIO project or library object list')
    if len(set(third)) != len(third):
        raise ValueError('duplicate or stale PlatformIO library objects')
    if not {'WiFi', 'FS', 'ESPmDNS', 'LittleFS', 'NetworkClientSecure', 'Wire'} <= framework:
        raise ValueError('incomplete Arduino framework library selection')
    return business, third, includes, sorted(framework)


def _defaults(stock, arduino, profile, libraries):
    text = _read(stock / 'sdkconfig')
    chip = profile['chip']
    if f'CONFIG_IDF_TARGET="{chip}"' not in text:
        raise ValueError(f'wrong SDK target for {chip}')
    # Replace entire Kconfig choices and their old aliases. The package-wide
    # sdkconfig is QIO 80 MHz even for the classic ESP32 DIO 40 MHz board.
    remove = [r'ARDUINO_SELECTIVE_\w+', r'LIB_BUILDER_\w+', r'ESPTOOLPY_FLASH(?:SIZE|FREQ|MODE)\w*',
              r'FLASHMODE_\w+', r'PARTITION_TABLE_(?:SINGLE_APP|CUSTOM|TWO_OTA|FILENAME)\w*',
              r'FREERTOS_IDLE_TASK_STACKSIZE', r'(?:ESP_)?IPC_TASK_STACK_SIZE']
    settings = [
        f"ESPTOOLPY_FLASHMODE_{profile['mode']}=y", f"ESPTOOLPY_FLASHFREQ_{profile['flashMHz']}M=y",
        f"ESPTOOLPY_FLASHSIZE_{profile['flashMiB']}MB=y",
        'PARTITION_TABLE_CUSTOM=y', 'PARTITION_TABLE_CUSTOM_FILENAME="partitions.csv"',
        f"FREERTOS_IDLE_TASK_STACKSIZE={profile['idleBytes']}",
        f"ESP_IPC_TASK_STACK_SIZE={profile['ipcBytes']}", 'ARDUINO_SELECTIVE_COMPILATION=y',
    ]
    if chip == 'esp32':
        # IDF does not permit 80 MHz PSRAM with 40 MHz flash. The SPI host
        # reservation exists only for the 80 MHz choice. Keep bank switching.
        remove += [r'SPIRAM_SPEED\w*', r'SPIRAM_OCCUPY_\w+']
        settings.append('SPIRAM_SPEED_40M=y')
    if profile['memoryType'] == 'qio_opi':
        # The shared S3 defaults describe qio_qspi. Match the actual qio_opi
        # sdkconfig.h, including its different WiFi and lwIP buffer policy.
        remove += [r'SPIRAM_MODE_\w+', r'SPIRAM_BOOT_\w+', r'SPIRAM_PRE_CONFIGURE_MEMORY_PROTECTION',
                   r'SPIRAM_IGNORE_NOTFOUND', r'SPIRAM_MEMTEST',
                   r'ESP(?:32)?_WIFI_(?:(?:STATIC_|DYNAMIC_|CACHE_)?TX_BUFFER\w*|RX_BA_WIN)',
                   r'LWIP_TCP_OOSEQ_MAX_PBUFS']
        settings += ['SPIRAM_MODE_OCT=y', 'SPIRAM_BOOT_HW_INIT=y', 'SPIRAM_BOOT_INIT=y',
                     'SPIRAM_PRE_CONFIGURE_MEMORY_PROTECTION=y', 'SPIRAM_IGNORE_NOTFOUND=y',
                     'SPIRAM_MEMTEST=n', 'ESP_WIFI_DYNAMIC_TX_BUFFER=y',
                     'ESP_WIFI_DYNAMIC_TX_BUFFER_NUM=32', 'ESP_WIFI_RX_BA_WIN=6',
                     'LWIP_TCP_OOSEQ_MAX_PBUFS=4']
    text = re.sub(r'^(?:# )?CONFIG_(?:' + '|'.join(remove) + r')\b.*$', '', text, flags=re.M)
    text += '\n' + ''.join(f'CONFIG_{setting}\n' for setting in settings)
    choices = re.findall(r'^config ARDUINO_SELECTIVE_(\w+)', _read(arduino / 'Kconfig.projbuild'), re.M)
    missing = set(libraries) - set(choices)
    if missing:
        raise ValueError(f'unsupported Arduino library selection: {sorted(missing)}')
    for key in choices:
        if key != 'COMPILATION':
            text += f'CONFIG_ARDUINO_SELECTIVE_{key}=' + ('y' if key in libraries else 'n') + '\n'
    return text


def _tinyusb(stock):
    """Use the pinned Arduino CDC driver only for the native-USB S3.

    The Arduino component references arduino_tinyusb but the package does
    not ship its C sources. Bind the matching SDK archive, header paths and
    fixed build-time Kconfig values without including the rest of that SDK.
    """
    include = stock / 'include/arduino_tinyusb'
    archive = stock / 'lib/libarduino_tinyusb.a'
    if ('tinyusb: master eae25b531' not in _read(stock / 'versions.txt').splitlines()
            or _sha(archive) != 'afe9a1545350848486edd59b5a798c80c6fd462ffa1d2d71ec1f80a24f53848f'
            or _sha(include / 'include/tusb_config.h') != '219b9441ab312d181f361bb065ff4e64b531e7429fd1a47aa00e1d21cfba7bcf'):
        raise ValueError('Arduino TinyUSB package mismatch')
    fixed = []
    for key, value in re.findall(r'^CONFIG_(TINYUSB_\w+)=(.*)$', _read(stock / 'sdkconfig'), re.M):
        if not re.fullmatch(r'y|\d+|"[\w ]+"', value):
            raise ValueError(f'unsupported TinyUSB setting: {key}')
        kind = 'bool' if value == 'y' else 'int' if value.isdecimal() else 'string'
        fixed.append(f'config {key}\n    {kind}\n    default {value}\n')
    if not fixed:
        raise ValueError('missing TinyUSB settings')
    return archive, include, '\n'.join(fixed)


def _paths(paths):
    lines = []
    for path in paths:
        if re.search(r'[";$\r\n]', path.as_posix()):
            raise ValueError(f'unsupported CMake path: {path}')
        lines.append(f'    "{path.as_posix()}"')
    return '\n'.join(lines)


def _build_args(tools, build_dir, *, windows, micro_ros):
    args = [tools['python'], tools['idf'] / 'tools/idf.py', '-B', build_dir, '-G', 'Ninja']
    # Generated ROS include paths can push a single Xtensa compile beyond
    # CreateProcess's command-line limit. Preserve all flags via Ninja's .rsp.
    if windows and micro_ros:
        args.extend(['-D', 'CMAKE_NINJA_FORCE_RESPONSE_FILE=ON'])
    return [*args, 'build']


def _environment(tools, project, chip):
    # The audited CMake file already contains the selected SDK paths. No
    # downstream tools need package overrides, including on ordinary builds.
    env = {key: value for key, value in os.environ.items() if not key.upper().startswith('FASTBEE_MICRO_ROS_')}
    for key in ('ARDUINO_SKIP_IDF_VERSION_CHECK', 'ARDUINO_SKIP_TICK_CHECK',
                'IDF_EXTRA_ACTIONS_PATH', 'SDKCONFIG', 'SDKCONFIG_DEFAULTS', 'PYTHONPATH',
                'PYTHONHOME', 'CFLAGS', 'CXXFLAGS', 'LDFLAGS', 'CC', 'CXX'):
        env.pop(key, None)
    python = tools['python']
    paths = [python.parent, tools['compiler_bin'], tools['cmake'].parent, tools['ninja'].parent]
    env.update(IDF_PATH=str(tools['idf']), IDF_TARGET=chip, IDF_TOOLS_PATH=str(project / 'tools'),
               IDF_PYTHON_ENV_PATH=str(python.parent.parent), IDF_PYTHON_CHECK_CONSTRAINTS='1',
               ESP_ROM_ELF_DIR=str(tools['rom']), IDF_CCACHE_ENABLE='0', PYTHON=str(python),
               IDF_COMPONENT_MANAGER='0', IDF_COMPONENT_CACHE_PATH=str(project / 'cache'),
               PYTHONDONTWRITEBYTECODE='1', PATH=os.pathsep.join([*map(str, paths), env['PATH']]))
    for key in ('TMP', 'TEMP', 'TMPDIR'):
        env[key] = str(project / 't')
    return env


def _snapshot(paths, folders):
    def fail(error):
        raise error

    files = set(paths)
    for base in folders:
        for directory, dirs, names in os.walk(base, onerror=fail):
            dirs[:] = [d for d in dirs if d not in ('.git', '__pycache__')]
            files.update(Path(directory) / n for n in names if not n.endswith('.pyc'))
    with ThreadPoolExecutor(max_workers=6) as pool:
        ordered = sorted(files)
        return {p.as_posix(): digest for p, digest in zip(ordered, pool.map(_sha, ordered))}


def _command(result, project, env, log, args):
    argv = [str(arg) for arg in args]
    output = Path(result['directory'])
    start = time.monotonic()
    record = {'argv': argv, 'log': log, 'start': time.time(), 'rc': None}
    result['commands'].append(record)
    try:
        with (output / log).open('xb') as stream:
            record['rc'] = subprocess.call(argv, cwd=project, env=env, stdin=subprocess.DEVNULL,
                                           stdout=stream, stderr=subprocess.STDOUT)
    finally:
        record['seconds'] = round(time.monotonic() - start, 3)
        _write(output / 'commands.json', result['commands'])
    if record['rc']:
        raise RuntimeError(f"IDF command failed ({record['rc']}): {output / log}")
    return record['seconds']


IMAGES = {
    'firmware.elf': 'firmware.elf',
    'firmware.bin': 'firmware.bin',
    'partitions.bin': 'partition_table/partition-table.bin',
    'bootloader.bin': 'bootloader/bootloader.bin',
    'ota_data_initial.bin': 'ota_data_initial.bin',
    # Both builds must use identical generated SDK choices, even for fields
    # whose code could have been discarded by LTO.
    'bootloader-sdkconfig.h': 'bootloader/config/sdkconfig.h',
    'sdkconfig.h': 'config/sdkconfig.h',
    'sdkconfig.json': 'config/sdkconfig.json',
}


def _archive(project, output):
    build_dir = project / 'b'
    files = {
        **IMAGES,
        'rules.ninja': 'CMakeFiles/rules.ninja',
        'libnewlib.a': 'esp-idf/newlib/libnewlib.a',
        'libnvs_flash.a': 'esp-idf/nvs_flash/libnvs_flash.a',
        'libcxx.a': 'esp-idf/cxx/libcxx.a',
    }
    for name in ('firmware.map', 'project_description.json', 'compile_commands.json',
                 'build.ninja', 'flasher_args.json', 'CMakeCache.txt'):
        files[name] = name
    sources = {name: build_dir / relative for name, relative in files.items()}
    for path in (build_dir / 'toolchain').glob('*'):
        if path.is_file():
            sources['toolchain-' + path.name] = path
    sources['sdkconfig'] = project / 'sdkconfig'
    for name, path in sources.items():
        if not path.is_file() or not path.stat().st_size:
            raise FileNotFoundError(f'empty or missing IDF artifact: {path}')
        shutil.copyfile(path, output / name)
        if _sha(output / name) != _sha(path):
            raise RuntimeError(f'archive copy mismatch: {name}')
    return {p.name: _sha(p) for p in output.iterdir() if p.is_file() and p.name != 'result.json'}


def _check_sdk(header, mode, size):
    defines = set(_read(header).splitlines())
    for setting in ('AUTOSTART_ARDUINO 1', 'FREERTOS_HZ 1000', 'MBEDTLS_SSL_MAX_CONTENT_LEN 16384',
                    'COMPILER_CXX_EXCEPTIONS 1', 'ESP_TASK_WDT_EN 1',
                    f'ESPTOOLPY_FLASHMODE_{mode} 1', f'ESPTOOLPY_FLASHSIZE_{size} 1'):
        if '#define CONFIG_' + setting not in defines:
            raise ValueError(f'generated SDK does not match required setting: {setting}')
    if any(line.startswith('#define CONFIG_MBEDTLS_ASYMMETRIC_CONTENT_LEN ') for line in defines):
        raise ValueError('asymmetric TLS buffers are not supported')


def _check_board_sdk(header, profile, boot=False):
    """Check Kconfig's generated values, not just requested defaults."""
    values = dict(re.findall(r'^#define CONFIG_(\w+)[ \t]+(.+)$', _read(header), re.M))
    mhz, size = profile['flashMHz'], profile['flashMiB']
    required = {
        'IDF_TARGET': f'"{profile["chip"]}"',
        f'ESPTOOLPY_FLASHMODE_{profile["mode"]}': '1', 'ESPTOOLPY_FLASHMODE': '"dio"',
        f'ESPTOOLPY_FLASHFREQ_{mhz}M': '1', 'ESPTOOLPY_FLASHFREQ': f'"{mhz}m"',
        f'ESPTOOLPY_FLASHSIZE_{size}MB': '1', 'ESPTOOLPY_FLASHSIZE': f'"{size}MB"',
    }
    if not boot:
        dual = profile['cores'] == 2
        required.update(FREERTOS_USE_TRACE_FACILITY='1', FREERTOS_NUMBER_OF_CORES=str(profile['cores']),
                        FREERTOS_IDLE_TASK_STACKSIZE=str(profile['idleBytes']),
                        ESP_IPC_TASK_STACK_SIZE=str(profile['ipcBytes']), ESP_IPC_ENABLE='1' if dual else None,
                        ARDUINO_SELECTIVE_COMPILATION='1', SPIRAM='1' if dual else None)
        if dual:
            # R0 retains SDK support but esp32-hal-psram.h disables Arduino
            # initialization without BOARD_HAS_PSRAM. Never enable boot init there.
            octal = profile['memoryType'] == 'qio_opi'
            init = '1' if octal else None
            required.update(SPIRAM_MODE_QUAD=None if octal else '1', SPIRAM_MODE_OCT=init,
                            SPIRAM_TYPE_AUTO='1', SPIRAM_SPEED=str(mhz), SPIRAM_BOOT_HW_INIT=init,
                            SPIRAM_BOOT_INIT=init, SPIRAM_IGNORE_NOTFOUND=init,
                            SPIRAM_USE_MALLOC='1', SPIRAM_MALLOC_ALWAYSINTERNAL='4096')
        if profile['nativeUSB']:
            required.update(TINYUSB_ENABLED='1', TINYUSB_CDC_ENABLED='1')
    for key, value in required.items():
        if values.get(key) != value:
            raise ValueError(f'{header}: unexpected SDK setting CONFIG_{key}')


def build(ctx):
    """Run IDF and an immediate no-change rebuild. Preserve each attempt separately."""
    root = Path(ctx['root']).resolve()
    if not os.environ.get('FASTBEE_FIRMWARE_LOCK_TOKEN') or not os.environ.get('FASTBEE_FIRMWARE_LOCK_ROOT'):
        raise RuntimeError('repository firmware lock required')
    if Path(os.environ['FASTBEE_FIRMWARE_LOCK_ROOT']).resolve() != root:
        raise RuntimeError('wrong firmware lock root')
    target = ctx['env']
    profile = board_profile(target)
    pio, reference, work, run = (Path(ctx[k]).resolve() for k in ('pio', 'artifacts', 'work', 'run'))
    project, output = work / 'c', run / 'idf'
    if any(not path.resolve().is_relative_to(root) or path.resolve() != path
           for path in (pio, reference, project, output)):
        raise ValueError('IDF comparison paths must be isolated within the repository')
    if pio == root or work == root or run == root:
        raise ValueError('refusing to use repository root for experiment outputs')
    output.mkdir(parents=True, exist_ok=False)
    result = {'target': target, 'source': ctx['source'], 'directory': str(output),
              'project': str(project), 'commands': [], 'exit': 1}
    try:
        _build(ctx, result, project, output, pio, reference, profile)
        result['exit'] = 0
        return result
    finally:
        _write(output / 'result.json', result)


def _build(ctx, result, project, output, pio, reference, profile):
    chip, size = profile['chip'], f"{profile['flashMiB']}MB"
    tools, log, target = ctx['tools'], ctx['log'], ctx['env']
    idf, arduino, stock = tools['idf'], tools['arduino'], tools['libs'] / chip
    if _read(idf / 'version.txt').strip() != '5.5.4':
        raise ValueError('ESP-IDF 5.5.4 required')
    if json.loads(_read(arduino / 'package.json'))['version'] != '3.3.8':
        raise ValueError('Arduino ESP32 3.3.8 required')
    if arduino.name != 'framework-arduinoespressif32':
        raise ValueError('Arduino directory must be named framework-arduinoespressif32')
    pins = verify_components(tools['components'], stock)
    components = [tools['components'] / name for name in pins]
    deps = pio / '.pio/libdeps' / target
    pio_build = pio / '.pio/build' / target
    flags, partition = _settings(pio, target)
    if partition.stem != size:
        raise ValueError('selected partition table differs from target flash size')
    flags, defines = _flags(flags, reference / 'build-options.txt', profile, size)
    business, third, includes, libs = _sources(pio, pio_build, deps, arduino)
    modes = re.findall(r'^#define CONFIG_ESPTOOLPY_FLASHMODE_(QIO|DIO|DOUT|QOUT) 1$',
                       _read(reference / 'sdkconfig.h'), re.M)
    if modes != [profile['mode']]:
        raise ValueError('unexpected or ambiguous PIO flash mode')
    mode = modes[0]
    defaults = _defaults(stock, arduino, profile, libs)
    cmake = _read(HERE / 'CMakeLists.txt.in').replace('@COMPONENTS@', _paths([arduino, *components]))
    jobs = job_limit()
    result['jobLimit'] = jobs
    cmake = cmake.replace('@JOB_LIMIT@', str(jobs or 0))
    cmake = cmake.replace('@FLAGS@', ' '.join(flags))
    usb_files, usb_headers, usb_config = [], [], {}
    usb_product = ''
    if profile['nativeUSB']:
        archive, header, kconfig = _tinyusb(stock)
        usb_files.append(archive)
        usb_headers.extend([header / 'tinyusb/src', header / 'include'])
        usb_config['main/Kconfig.projbuild'] = kconfig
        board_file = tools['core'] / 'platforms/espressif32/boards' / (profile['board'] + '.json')
        usb_product = json.loads(_read(board_file))['name']
        if not re.fullmatch(r'[A-Za-z0-9 _,.()/-]{1,125}', usb_product):
            raise ValueError('unsupported Arduino USB product name')
    cmake = cmake.replace('@TINYUSB_ARCHIVE@', _paths(usb_files).strip())
    cmake = cmake.replace('@TINYUSB_INCLUDES@', _paths(usb_headers))
    cmake = cmake.replace('@USB_PRODUCT@', usb_product)
    main = ('idf_component_register(\n  WHOLE_ARCHIVE\n  SRCS\n' + _paths(business + third)
            + '\n  INCLUDE_DIRS\n' + _paths(includes) + '\n)\n')
    lock = {'env': target, 'target': chip, 'idf': '5.5.4', 'arduino': '3.3.8',
            'libs': libs, 'flags': flags, 'boardProfile': profile, **pins}
    xtensa = chip in ('esp32', 'esp32s3')
    prefix = str(tools['compiler_bin'] / (f'xtensa-{chip}-elf-' if xtensa else 'riscv32-esp-elf-'))
    suffix = '.exe' if os.name == 'nt' else ''
    gcc, gxx = (Path(prefix + tool + suffix) for tool in ('gcc', 'g++'))
    build_dir = project / 'b'
    result.update(packages=str(tools['libs'].parent), deps=str(deps), compiler_prefix=prefix,
                  business=len(business), third_party=len(third), flags=flags, defines=defines,
                  cold=not build_dir.exists(), mode=mode, boardProfile=profile)
    origin = {'env': target, 'pio': str(pio), 'sdk': str(idf), 'compiler': prefix,
              'arduino': str(arduino), 'python': str(tools['python']), 'jobLimit': jobs,
              'defaults': hashlib.sha256(defaults.encode()).hexdigest()}
    ros = _micro_ros(target, defines, reference)
    if ros:
        cmake += '\n' + ros['cmake']
        origin['microRos'] = lock['microRos'] = result['microRosSha256'] = ros['sha256']
    if project.exists() and any(project.iterdir()):
        if not (project / 'origin.json').exists() or json.loads(_read(project / 'origin.json')) != origin:
            raise ValueError('IDF build directory belongs to a different target or SDK configuration')
    # Kconfig gives an existing sdkconfig precedence over sdkconfig.defaults.
    # Do not silently pick up a manual edit from an earlier successful build.
    sdk_stamp = project / 'sdkconfig.sha256'
    if sdk_stamp.exists() and _read(sdk_stamp) != _sha(project / 'sdkconfig'):
        raise ValueError('cached sdkconfig changed; use a new isolated build directory')
    for sub in ('main', 't', 'cache', 'tools'):
        (project / sub).mkdir(parents=True, exist_ok=True)
    generated = {
        'origin.json': origin, 'c0.lock.json': lock,
        'partitions.csv': partition.read_bytes(), 'sdkconfig.defaults': defaults,
        'CMakeLists.txt': cmake, 'main/CMakeLists.txt': main,
        'tools/espidf.constraints.v5.5.txt': tools['constraints'].read_bytes(),
        **usb_config,
    }
    for relative, content in generated.items():
        _write(project / relative, content)
        shutil.copyfile(project / relative, output / relative.replace('/', '-'))

    folders = [pio / 'src', pio / 'include', deps, *components, *usb_headers, arduino / 'cores',
               arduino / 'libraries', arduino / 'variants' / chip, idf / 'tools', idf / 'components']
    folders.extend(pio / name for name in ('patches', 'vendor') if (pio / name).is_dir())
    if ros:
        folders.extend(ros['folders'])
    paths = [Path(__file__), HERE / 'components.json', HERE / 'libraries.json', HERE / 'CMakeLists.txt.in',
             *usb_files,
             pio / 'platformio.ini', partition, reference / 'build-options.txt',
             reference / 'sdkconfig.h', reference / 'partitions.bin',
             arduino / 'package.json', arduino / 'CMakeLists.txt', arduino / 'Kconfig.projbuild',
             arduino / 'idf_component.yml', idf / 'Kconfig', idf / 'CMakeLists.txt', idf / 'version.txt',
             stock / 'versions.txt', stock / 'dependencies.lock', stock / 'sdkconfig',
             gcc, gxx, tools['cmake'], tools['ninja'], tools['python'], tools['constraints'],
             *(project / path for path in generated)]
    if target in json.loads(_read(HERE / 'development.json')):
        paths.append(HERE / 'development.json')
    log(f'{target}: IDF input audit ({len(business)} project, {len(third)} third-party units)')
    before = _snapshot(paths, folders)
    _write(output / 'inputs.json', before)
    result.update(input_sha256=_sha(output / 'inputs.json'), input_count=len(before))
    env = _environment(tools, project, chip)
    args = _build_args(tools, build_dir, windows=os.name == 'nt', micro_ros=bool(ros))
    try:
        _command(result, project, env, 'gcc.log', [gcc, '--version'])
        log(f"{target}: idf.py build (cold={result['cold']}), {output / 'build.log'}")
        result['build_seconds'] = _command(result, project, env, 'build.log', args)
        result['ninjaPool'] = _check_ninja_pool(build_dir, jobs)
        _check_sdk(build_dir / 'config/sdkconfig.h', mode, size)
        _check_board_sdk(build_dir / 'config/sdkconfig.h', profile)
        _check_board_sdk(build_dir / 'bootloader/config/sdkconfig.h', profile, boot=True)
        first = {k: _sha(build_dir / v) for k, v in IMAGES.items()}
        result['build_sha256'] = first
        if first['partitions.bin'] != _sha(reference / 'partitions.bin'):
            raise ValueError('PIO and IDF partition tables differ')
        sdk = _sha(project / 'sdkconfig')
        _write(sdk_stamp, sdk)
        log(f'{target}: idf.py incremental build')
        result['incremental_seconds'] = _command(result, project, env, 'incremental.log', args)
        if _check_ninja_pool(build_dir, jobs) != result['ninjaPool']:
            raise RuntimeError('Ninja pool changed on no-op rebuild')
        second = {k: _sha(build_dir / v) for k, v in IMAGES.items()}
        result['incremental_sha256'] = second
        if first != second or _sha(project / 'sdkconfig') != sdk:
            raise RuntimeError('IDF outputs or sdkconfig changed on no-op rebuild')
    finally:
        after = _snapshot(paths, folders)
        changed = sorted(p for p in before.keys() | after.keys() if before.get(p) != after.get(p))
        result['changed'] = changed
        if changed:
            _write(output / 'after.json', after)
    if changed:
        raise RuntimeError(f'IDF inputs changed during build: {changed[:3]}')
    result['hashes'] = _archive(project, output)
    if any(result['hashes'][name] != digest for name, digest in first.items()):
        raise RuntimeError('IDF artifacts changed before archival')
    _write(output / 'outputs.json', result['hashes'])
