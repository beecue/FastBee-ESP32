"""OSPTEK application-only candidate. Called under build-screen-variant.ps1's lock."""
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

from platformio.project.config import ProjectConfig


ENV = 'esp32s3-F16R8-osptek4pro'
ROOT = Path(__file__).resolve().parents[1]
CACHE = ROOT / 'fastbee-screen-build'
ARTIFACTS = ROOT / 'artifacts'
TREES = ('include', 'src', 'scripts', 'partitions', 'patches', 'vendor')


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def digest(root):
    paths = [root / 'platformio.ini']
    for name in TREES:
        paths.extend(p for p in (root / name).rglob('*')
                     if p.is_file() and '__pycache__' not in p.parts and p.suffix != '.pyc')
    return hashlib.sha256(json.dumps({p.relative_to(root).as_posix(): sha(p)
                                      for p in paths}, sort_keys=True).encode()).hexdigest()


def copy_inputs(source, dest):
    dest.mkdir()
    for name in TREES:
        shutil.copytree(source / name, dest / name, ignore=shutil.ignore_patterns('__pycache__', '*.pyc'))
    shutil.copyfile(source / 'platformio.ini', dest / 'platformio.ini')


def main(candidate, report):
    base = json.loads((ARTIFACTS / 'rgb-xip40-v12-revalidated-r14.json').read_text('utf-8-sig'))
    sdk = Path(base['fullSdkconfig'])
    header = Path(base['resolvedSdkconfigSource'])
    patch = base['diagnosticsWrapperCompatibilityPatch']
    sdk_files = {sdk: base['fullSdkconfigSha256'], header: base['resolvedSdkconfigSha256'],
                 Path(patch['archivePath']): patch['archiveSha256']}
    require(base['sourceStable'] and base['exitCode'] == 0 and
            all(sha(p) == h for p, h in sdk_files.items()), 'Frozen SDK mismatch')
    for name in ('SPIRAM_MODE_OCT', 'SPIRAM_XIP_FROM_PSRAM', 'SPIRAM_FETCH_INSTRUCTIONS',
                 'SPIRAM_RODATA', 'LCD_RGB_ISR_IRAM_SAFE', 'ESP32S3_DATA_CACHE_LINE_64B',
                 'ESP_CONSOLE_UART_DEFAULT'):
        require('#define CONFIG_' + name + ' 1' in header.read_text(), 'Missing SDK flag ' + name)
    require('#define CONFIG_LCD_RGB_RESTART_IN_VSYNC 1' not in header.read_text(), 'Wrong RGB SDK')
    report['sdkConfigSha256'] = sha(sdk)
    # Never mutate the Waveshare project, its sdkconfig.defaults or dependency tree.
    project = CACHE / candidate
    inputs = ROOT
    report['sourceDigest'] = digest(ROOT)
    if os.environ.get('FASTBEE_OSPTEK_FREEZE_INPUTS') == '1':
        inputs = CACHE / (candidate + '-input')
        copy_inputs(ROOT, inputs)
        require(digest(ROOT) == digest(inputs) == report['sourceDigest'], 'Snapshot changed while copying')
        report['inputSnapshot'] = inputs.relative_to(ROOT).as_posix()
    copy_inputs(inputs, project)
    require(digest(project) == report['sourceDigest'], 'Inputs changed while copying')
    # Start each candidate with the current canonical dependencies. The older
    # screen variant may carry a different patch history even at the same version.
    canonical = ROOT / '.pio/libdeps/esp32s3-F16R8'
    deps = project / 'libdeps' / ENV
    require((canonical / 'integrity.dat').is_file(), 'Build esp32s3-F16R8 dependencies first')
    shutil.copytree(canonical, deps)
    os.environ['PLATFORMIO_LIBDEPS_DIR'] = str(deps.parent)
    network = ('AsyncTCP/src/AsyncTCP.h', 'AsyncTCP/src/AsyncTCP.cpp',
               'ESPAsyncWebServer/src/ESPAsyncWebServer.h', 'ESPAsyncWebServer/src/WebResponseImpl.h',
               'ESPAsyncWebServer/src/WebResponses.cpp', 'ESPAsyncWebServer/src/WebRequest.cpp')
    report['networkDependencies'] = {rel: sha(canonical / rel) for rel in network}
    original = ProjectConfig(str(CACHE / 'project/platformio-rgb-xip40-v12.ini'))
    custom = original.get('env:esp32s3-F16R8-rgb-xip40-v12', 'custom_sdkconfig')
    # Resolve the canonical flags before overriding board-specific console/network pins.
    base_flags = ProjectConfig(str(project / 'platformio.ini')).get('env:esp32s3-F16R8', 'build_flags')
    overrides = ['ARDUINO_USB_CDC_ON_BOOT', 'ARDUINO_USB_MODE', 'FASTBEE_ENABLE_CELLULAR', 'FASTBEE_ENABLE_ETHERNET',
                 'FASTBEE_RGB_RESTART_ON_DEMAND', 'FASTBEE_ENABLE_AUDIO', 'FASTBEE_ENABLE_VOICE_CHAT']
    flags = [f for f in base_flags if not any(f.startswith('-D' + key + '=') for key in overrides)]
    flags += ['-DARDUINO_USB_MODE=1', '-DARDUINO_USB_CDC_ON_BOOT=0', '-DFASTBEE_ENABLE_ETHERNET=0', '-DFASTBEE_ENABLE_CELLULAR=0',
              '-DFASTBEE_BOARD_OSPTEK_4PRO=1', '-DFASTBEE_ENABLE_AUDIO=1', '-DFASTBEE_ENABLE_VOICE_CHAT=1',
              '-DFASTBEE_RGB_BOUNCE_LINES=16', '-DFASTBEE_RGB_REQUIRE_BOUNCE=1', '-DFASTBEE_RGB_SCAN_TELEMETRY=1']
    if os.environ.get('FASTBEE_OSPTEK_ACCEPTANCE') == '1':
        flags.append('-DFASTBEE_OSPTEK_ACCEPTANCE=1')
    require('-DFASTBEE_ENABLE_AI=1' in flags, 'Missing S3 AI compatibility flag')
    ini = ARTIFACTS / ('platformio-' + candidate + '.ini')
    with ini.open('x', encoding='utf-8') as out:
        out.write('[platformio]\nextra_configs = ' + (project / 'platformio.ini').as_posix() +
                  '\n[env:' + ENV + ']\nextends = env:esp32s3-F16R8\nbuild_flags =\n    ' +
                  '\n    '.join(flags) + '\ncustom_sdkconfig =\n    ' +
                  '\n    '.join(s.strip() for s in custom.strip().splitlines()) + '\n')
    resolved = ProjectConfig(str(ini)).get('env:' + ENV, 'custom_sdkconfig')
    require(resolved == custom, 'SDK settings mismatch')
    marker = '# TASMOTA__' + hashlib.md5((custom.strip() + 'esp32s3').encode()).hexdigest()[:16]
    (project / 'sdkconfig.defaults').write_text(marker + '\n' + sdk.read_text(), encoding='utf-8')
    report['iniSha256'] = sha(ini)
    report['cacheMarker'] = marker
    report['defines'] = [flag for flag in flags if flag.startswith(('-DFASTBEE_', '-DARDUINO_USB_'))]
    report['resolvedSdkconfigSha256'] = sha(header)
    log = ARTIFACTS / (candidate + '-build.log')
    print('Application-only build, log:', log, flush=True)
    with log.open('xb') as stream:
        result = subprocess.run([sys.executable, '-m', 'platformio', 'run', '-d', str(project),
                                 '-c', str(ini), '-e', ENV, '-j', '4'], cwd=project, stdout=stream, stderr=subprocess.STDOUT)
    report['workspaceDigestAfter'] = digest(ROOT)
    report['sourceStable'] = digest(inputs) == digest(project) == report['sourceDigest'] and sha(ini) == report['iniSha256']
    require(result.returncode == 0, 'See ' + str(log))
    require(report['sourceStable'], 'Build inputs changed')
    text = log.read_text('utf-8', errors='replace')
    require('Compile Arduino IDF libs' not in text and 'Reinstall Arduino framework' not in text and
            all(sha(p) == h for p, h in sdk_files.items()), 'Frozen SDK changed')
    for rel, expected in report['networkDependencies'].items():
        require(sha(deps / rel) == sha(canonical / rel) == expected, 'Dependency mismatch: ' + rel)
    build = CACHE / 'build' / ENV
    tool = next(Path(os.environ['PLATFORMIO_PACKAGES_DIR']).glob('toolchain-xtensa*/bin/xtensa-esp32s3-elf-objdump.exe'))
    symbols = subprocess.check_output([str(tool), '-t', str(build / 'firmware.elf')], text=True)
    report['iramEvidence'] = {}
    for sym in ('lcd_rgb_panel_fill_bounce_buffer', 'lcd_rgb_panel_eof_handler', 'rgb_lcd_default_isr_handler'):
        match = re.search(r'^.*\.iram.*\b' + sym + r'(?:\$\S+)?$', symbols, re.M)
        require(match, 'IRAM missing: ' + sym)
        report['iramEvidence'][sym] = match[0]
    require('__wrap_log_printf' in symbols, 'Missing diagnostic wrapper')
    report['appBytes'] = (build / 'firmware.bin').stat().st_size
    report['slotBytesFree'] = 0x700000 - report['appBytes']
    require(report['slotBytesFree'] > 0, 'App exceeds slot')
    output = ARTIFACTS / (candidate + '-release')
    output.mkdir()
    for name in ('firmware.bin', 'firmware.elf', 'firmware.map', 'partitions.bin', 'bootloader.bin'):
        shutil.copyfile(build / name, output / name)
    report['files'] = {p.name: sha(p) for p in output.iterdir()}


if __name__ == '__main__':
    name = sys.argv[1]
    require(re.fullmatch('osptek4pro-r[0-9]+', name) and os.environ.get('FASTBEE_FIRMWARE_LOCK_TOKEN')
            and os.environ.get('PLATFORMIO_OFFLINE') == '1', 'Use build-screen-variant.ps1')
    state = dict(candidateId=name, environment=ENV, sourceStable=False, exitCode=1,
                 physicalDisplayStabilityVerified=False, applicationOnly=True)
    with (ARTIFACTS / (name + '-build.json')).open('x', encoding='utf-8') as handle:
        try:
            main(name, state)
            state['exitCode'] = 0
        except Exception as error:
            state['error'] = str(error)
            raise
        finally:
            json.dump(state, handle, indent=2)
