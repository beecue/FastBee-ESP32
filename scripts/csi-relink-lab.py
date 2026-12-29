"""Relink a trusted, cached S3-F16R8 comparison under a private project lock. No project build or device commands."""
import argparse
import ast
import hashlib
import json
import os
import re
import shlex
import subprocess
import sys
from pathlib import Path


ROOTS = ('fastbee_c0_probe', 'esp_wifi_set_csi_rx_cb', 'esp_wifi_set_csi_config', 'esp_wifi_set_csi')


def sha(path):
    digest = hashlib.sha256()
    with path.open('rb') as f:
        for part in iter(lambda: f.read(1024 * 1024), b''):
            digest.update(part)
    return digest.hexdigest()


def check(condition, reason):
    if not condition:
        raise ValueError(reason)


def arguments(pair, cache, sdk, family):
    if family == 'pio':
        source = (pair / 'pio/build-options.txt').read_text(encoding='utf-8')
        flags = ast.literal_eval(re.search(r"'LINKFLAGS': (\[.*?\]),", source, re.S)[1])
        flags = [f for f in flags if '-Map=' not in f]
        flags.extend('-L' + (sdk / name).as_posix() for name in ('ld', 'lib', 'qio_opi'))
        # Reuse exact archive selection/order through END GROUP. GCC supplies the trailing runtime.
        for line in (pair / 'pio/firmware.map').read_text(errors='replace').splitlines():
            if line == 'END GROUP':
                flags.append('-Wl,--end-group')
                break
            if line == 'START GROUP':
                flags.append('-Wl,--start-group')
            if not line.startswith('LOAD ') or '.ltrans' in line or '.debug.temp.o' in line:
                continue
            file = cache / 'p' / line[5:]
            check(file.suffix in ('.o', '.a') and file.is_file(), str(file))
            flags.append(file.as_posix())
        check(flags[-1] == '-Wl,--end-group', 'PIO library group missing')
        return flags
    build = cache / 'c/b'
    link = (pair / 'idf/build.ninja').read_text(encoding='utf-8').split('build firmware.elf: ', 1)[1].split('\n\n', 1)[0]
    lines = link.splitlines()
    var = dict(l.strip().split(' = ', 1) for l in lines[1:] if ' = ' in l)
    flags = shlex.split(var['FLAGS'] + ' ' + var['LINK_FLAGS'])
    flags = [f for f in flags if '--Map=' not in f]
    inputs = lines[0].split(' | ', 1)[0].split()[1:]
    for item in inputs + shlex.split(var['LINK_PATH'] + ' ' + var['LINK_LIBRARIES']):
        if item.endswith(('.obj', '.a', '.o')):
            item = (build / item).as_posix()
            check(Path(item).is_file(), item)
        flags.append(item)
    return flags


def link_flags(pair, cache, sdk, family, probe):
    flags = arguments(pair, cache, sdk, family)
    check('-flto=2' in flags and '-Wl,--gc-sections' in flags, 'expected link flags')
    # Use only trusted local compiler inputs. Never execute the historical build/post-build rules.
    for flag in flags:
        check(not ('-Map' in flag or flag.startswith(('-o', '-save-temps', '-fplugin', '-specs'))), flag)
    if probe:
        flags += [probe.as_posix(), *('-Wl,-u,' + root for root in ROOTS)]
    return flags + ['-Wl,-Map=probe.map', '-o', 'probe.elf']


def build_probe(cc, sdk, config, headers, output):
    flags = [f'@{sdk}/flags/cpp_flags', f'@{sdk}/flags/defines', '-iprefix', headers.as_posix() + '/',
             f'@{sdk}/flags/includes', f'-I{config}', '-Itest/helpers', '-Os', '-g0', '-fstack-usage',
             '-std=gnu++17', '-x', 'c++', '-c', 'test/helpers/WifiCsiLinkProbe.cpp.in', '-o', str(output)]
    subprocess.run([str(cc), *flags], check=True, timeout=120)


def profile(directory, stem):
    from elftools.elf.elffile import ELFFile
    from compare_elf import memory_layout

    link_map = (directory / (stem + '.map')).read_text(encoding='utf-8', errors='replace')
    with (directory / (stem + '.elf')).open('rb') as stream:
        elf = ELFFile(stream)
        layout, sections = memory_layout(elf, link_map, 'esp32s3')
        symbols = elf.get_section_by_name('.symtab')
        names = [name for name in ROOTS if any(sym['st_shndx'] != 'SHN_UNDEF'
                 for sym in symbols.get_symbol_by_name(name) or [])]
    # Alignment padding can absorb additional code. Report it separately from app image length.
    return dict(appBytes=(directory / (stem + '.bin')).stat().st_size, **layout, symbols=names,
                flashText=sections['.flash.text'][1], flashRodata=sections['.flash.rodata'][1])


def measure(directory, family):
    rev = ['--max-rev-full', '99'] if family == 'idf' else []
    subprocess.run([sys.executable, '-B', '-m', 'esptool', '--chip', 'esp32s3', 'elf2image',
                    '--flash-mode', 'dio', '--flash-freq', '80m', '--flash-size', '16MB',
                    '--elf-sha256-offset', '0xb0', '--min-rev-full', '0', *rev,
                    '-o', 'probe.bin', 'probe.elf'], cwd=directory, check=True, timeout=120)
    return profile(directory, 'probe')


def compare(base, candidate, reference):
    check(base == reference, 'baseline image length, RAM or symbols differ from reference')
    check(not base['symbols'] and candidate['symbols'] == list(ROOTS), 'unexpected linked roots')
    fields = ('appBytes', 'flashText', 'flashRodata', 'staticDRAM', 'iram', 'dramOrSharedFree')
    return {k: candidate[k] - base[k] for k in fields}


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--pair', required=True, type=Path, help='validated same-batch receipt directory')
    parser.add_argument('--cache', required=True, type=Path, help='its retained p/ and c/ build tree')
    parser.add_argument('--packages', required=True, type=Path)
    parser.add_argument('--family', choices=['pio', 'idf'], required=True)
    args = parser.parse_args()
    root = Path.cwd()
    check(root.name.startswith('fastbee-') and os.environ.get('FASTBEE_FIRMWARE_LOCK_TOKEN') and
          Path(os.environ.get('FASTBEE_FIRMWARE_LOCK_ROOT', '')).resolve() == root, 'use a locked isolated snapshot')
    pair, cache, pkg = (p.resolve() for p in [args.pair, args.cache, args.packages])
    family = args.family
    ref = json.loads((pair / 'receipt.json').read_text())
    check(ref['env'] == 'esp32s3-F16R8', 'S3-F16R8 only')
    for name in ('firmware.elf', 'firmware.bin', 'firmware.map', 'sdkconfig.h'):
        check(sha(pair / family / name) == ref[family][name], name)
    options = 'build.ninja' if family == 'idf' else 'build-options.txt'
    check(sha(pair / family / options) == ref[family][options], options)
    sdk = pkg / 'framework-arduinoespressif32-libs/esp32s3'
    cc = pkg / 'toolchain-xtensa-esp-elf/bin/xtensa-esp32s3-elf-g++.exe'
    headers = sdk / 'include' if family == 'pio' else pkg / 'framework-espidf/components'
    out = root / 'tmp' / ('csi-' + family)
    out.mkdir(parents=True, exist_ok=False)
    os.environ['TEMP'] = os.environ['TMP'] = str(out)
    sys.path.insert(0, str(root / 'scripts/idf'))
    report = dict(family=family, receipt=sha(pair / 'receipt.json'), compiler=sha(cc),
                  reference=profile(pair / family, 'firmware'))
    for label in ('base', 'candidate'):
        work = out / label
        work.mkdir()
        probe = None
        if label == 'candidate':
            probe = out / 'c0.o'
            build_probe(cc, sdk, pair / family, headers, probe)
            report['probe'] = sha(probe)
        flags = link_flags(pair, cache, sdk, family, probe)
        (work / 'link.rsp').write_text('\n'.join('"' + f + '"' for f in flags))
        with (work / 'link.log').open('wb') as log:
            subprocess.run([str(cc), '@link.rsp'], cwd=work, stdout=log, stderr=subprocess.STDOUT,
                           check=True, timeout=600)
        report[label] = measure(work, family)
    report['delta'] = compare(report['base'], report['candidate'], report['reference'])
    text = json.dumps(report, indent=2)
    (out / 'report.json').write_text(text)
    print(text)


if __name__ == '__main__':
    run()
