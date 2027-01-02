'use strict';

// Generate a single, build-only project. Never write platformio.ini or add a
// candidate to the ordinary selector, firmware matrix or FIM.
const fs = require('node:fs');
const path = require('node:path');
const { PLATFORMIO_INI, parseIni, capabilitiesFromBuildFlags } = require('../web-profile');
const { controlProfiles, controlSelection, macros, profileMacro, previewMacro, consoleMacro,
    developmentMacro, reserved } = require('../product-profiles');

const source = 'esp32s3-F4R0';
const omit = [
    'MCP_CONFIG', 'MDNS', 'COMMAND_SCRIPT', 'RULE_SCRIPT', 'MODBUS', 'DS18B20', 'LCD',
    'NEOPIXEL', 'SEVEN_SEGMENT', 'RFID', 'IO_EXPANDER', 'DS1302', 'LCD1602',
    'DEVICE_CONTROL', 'LOG_VIEWER', 'FILE_LOGGING', 'SERIAL_PROVISION'
].map(key => 'FASTBEE_ENABLE_' + key);

// The S3 baseline has one compiler argument per line, with references to
// shared sections. A comma in -Wl,--wrap=... belongs to the same argument.
function compilerFlags(sections, base) {
    const expand = (lines, stack = []) => lines.flatMap(line => {
        const ref = line.match(/^\$\{([^.}]+)\.(build_flags|build_unflags)\}$/);
        if (ref) {
            const flags = sections.get(ref[1])?.get(ref[2]);
            if (!flags || stack.includes(line)) throw new Error('无法展开 F4 编译参数 ' + line);
            return expand(flags, [...stack, line]);
        }
        if (!/^-\S+$/.test(line) || line.includes('${')) throw new Error('请复核 F4 编译参数 ' + line);
        return [line];
    });
    const excluded = new Set(expand(base.get('build_unflags') || []));
    return expand(base.get('build_flags')).filter(flag => !excluded.has(flag));
}

function render(text, target, mode = 'compact') {
    const number = controlProfiles.get(target);
    if (!number) throw new Error('请选择独立 F4 ROS 控制目标');
    const ram = number === '6';
    const controlModules = controlSelection(target, mode);
    const sections = parseIni(text);
    const base = sections.get('env:' + source);
    if (!base || sections.has('env:' + target) || base.get('board')?.join() !== 'esp32-s3-devkitc-1' ||
        base.get('board_build.partitions')?.join() !== 'partitions/4MB.csv')
        throw new Error('请复核 S3 F4 基线和板卡');
    const buildFlags = compilerFlags(sections, base);
    const switches = new Map(omit.map(key => [key, 0]));
    switches.set('FASTBEE_USE_PSRAM', Number(ram));
    const flags = [];
    for (const flag of new Set(buildFlags)) {
        const key = flag.replace(/^-[DU]/, '').split('=')[0];
        if (reserved.test(key) || /^FASTBEE_(CUSTOM_FEATURES|BOARD_|EXT_PROFILE)/.test(key) ||
            key === 'BOARD_HAS_PSRAM')
            throw new Error('F4 基线已定制，须从未定制的通用目标派生');
        if (!switches.has(key)) flags.push(flag);
    }
    if (ram) flags.push('-DBOARD_HAS_PSRAM');
    switches.set('FASTBEE_CUSTOM_FEATURES', 1);
    switches.set(profileMacro, number);
    for (const key of [previewMacro, consoleMacro, developmentMacro, ...controlModules.map(k => macros[k])])
        switches.set(key, 1);
    for (const [key, value] of switches) flags.push('-D' + key + '=' + value);
    capabilitiesFromBuildFlags(flags, target);

    const lines = ['[platformio]', 'default_envs = ' + target];
    function section(name, entries) {
        lines.push('', '[' + name + ']');
        for (const [key, values] of entries) {
            if (values.length === 1) lines.push(key + ' = ' + values[0]);
            else lines.push(key + ' =', ...values.map(v => '    ' + v));
        }
    }
    // Retain the pinned SDK, dependencies and artifact hooks. Flatten the
    // resolved flags so PIO, C++ and the Web packer receive the same values.
    for (const key of ['esp32_base', 'wifi_only_src_filter']) section(key, sections.get(key));
    const selected = new Map();
    for (const key of ['platform', 'framework', 'board', 'build_type', 'board_build.filesystem',
        'board_build.partitions', 'board_build.flash_size', 'board_upload.flash_size',
        'board_upload.maximum_size', 'extra_scripts', 'lib_deps', 'lib_ignore'])
        selected.set(key, base.get(key));
    selected.set('board_build.memory_type', ['qio_qspi']);
    if (ram) selected.set('board_build.psram', ['enabled']);
    selected.set('build_flags', flags);
    selected.set('build_src_filter', ['${wifi_only_src_filter.build_src_filter}', '-<core/PointHistory.cpp>']);
    section('env:' + target, selected);
    return lines.join('\n') + '\n';
}

module.exports = { render };
if (require.main === module) {
    const option = process.argv[3];
    const choices = ['--vehicle', '--vehicle-no-scan', '--vehicle-serial'];
    if (process.argv.length !== 3 && !(process.argv.length === 4 && choices.includes(option)))
        throw new Error('node scripts/robot-ros/control.js <esp32s3-F4R0-ros|esp32s3-F4R2-ros> [' + choices.join('|') + ']');
    const target = process.argv[2];
    const config = render(fs.readFileSync(PLATFORMIO_INI, 'utf8'), target, option?.slice(2));
    const dir = path.resolve(__dirname, '../../tmp/fastbee-ros-control');
    fs.mkdirSync(dir, { recursive: true });
    const output = path.join(dir, target + (option ? '-' + option.slice(2) : '') + '.ini');
    fs.writeFileSync(output, config, 'utf8');
    console.log(output);
}
