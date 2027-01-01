'use strict';

// The selected environment remains the only build input. PIO, ESP-IDF and
// Web already resolve build_flags minus build_unflags from platformio.ini.
const fs = require('node:fs');
const path = require('node:path');
const { CAPABILITY_MACROS: standardMacros, PLATFORMIO_INI, capabilitiesFromBuildFlags, parseDefines, resolveBuildFlagsFromIni } = require('./web-profile');
const extra = require('./optional-device-features');
const products = require('./product-profiles');
const CAPABILITY_MACROS = { ...standardMacros, ...extra.macros, robotPreview: products.previewMacro, ...products.macros };
const { official, development } = require('./lib/firmware-identity');
const { runNodeScriptUnderFirmwareLock } = require('./firmware-build-lock-runner');

// Only independent optional modules and their inseparable companions.
// Board, security, partition, adapter and recovery settings are not editable here.
// The three browser tools are recommended only on the general S3-F16R8.
const tools = ['wifiMap', 'sensorTrends', 'engineeringPreview'];
const additions = ['wifiMap', 'sensorTrends', 'wifiCsi', 'engineeringPreview', 'espNow'];
const radioTarget = 'esp32s3-F16R8';
const profiles = { wifiCsi: 'FASTBEE_CSI_S3_F16R8', espNow: 'FASTBEE_ESPNOW_S3_F16R8' };
const selectable = [
    'mdns', 'modbus', 'rfid', 'neopixel', 'sevenSegment', 'ds18b20', 'i2cSensors',
    'ioExpander', 'ds1302', 'lcd1602', 'lcd', 'lcdGb2312', 'irRemote', 'rfLearn',
    'deviceControl', 'screenPanel', 'remoteResources', 'ruleScript', 'logViewer', 'ethernet', 'cellular',
    ...additions, ...extra.keys, 'robotPreview', ...products.keys
];
const companions = new Map([
    ['screenPanel', 'FASTBEE_ENABLE_SCREEN_UI'],
    ['ruleScript', CAPABILITY_MACROS.commandScript],
    ['logViewer', CAPABILITY_MACROS.fileLogging]
]);
const marker = ' ; fastbee-feature-override';
const custom = 'FASTBEE_CUSTOM_FEATURES';
const generatedUnflags = 'build_unflags =' + marker;

function parseArgs([environment, ...args]) {
    if (!official.includes(environment) && !development.includes(environment))
        throw new Error('请选择常规容量环境 ' + official.join(', ') + ' 或独立开发目标 ' + development.join(', '));
    const changes = new Map();
    const seen = new Set();
    let kit;
    while (args.length) {
        const arg = args.shift();
        if (seen.has(arg) || !['--write', '--reset', '--on', '--off', '--product', '--robot-dev', '--robot-kit'].includes(arg)) {
            throw new Error('未知或重复参数 ' + arg);
        }
        seen.add(arg);
        if (arg === '--robot-kit') {
            kit = args.shift();
            if (environment !== 'esp32s3-F16R8' || !['udp', 'serial'].includes(kit))
                throw new Error('--robot-kit 仅限 esp32s3-F16R8，传输须为 udp 或 serial');
        }
        if (arg === '--on' || arg === '--off') {
            for (const key of (args.shift() || '').split(',')) {
                if (!selectable.includes(key) || changes.has(key)) {
                    throw new Error('功能不可选或重复 ' + key);
                }
                changes.set(key, arg === '--on');
            }
        }
    }
    const reset = seen.has('--reset');
    const write = seen.has('--write');
    if (reset && changes.size) throw new Error('--reset 不能与 --on 或 --off 组合');
    const product = seen.has('--product');
    if (product && (reset || changes.size)) throw new Error('--product 请单独使用，随后可按需调整');
    if (kit) {
        if (product || reset || changes.size) throw new Error('--robot-kit 不与其他裁剪参数组合');
        const features = ['dcMotor', 'pcnt', 'pidControl', 'motorClosedLoop', 'chassis', 'odometry',
            'imuIcm42670p', 'robotBattery', 'lidarMs200', 'microRos', 'microRosScalar', 'microRosMotion',
            'microRosSensors', 'microRosOdometry'];
        features.push(...(kit === 'udp' ? ['microRosUdp', 'lidarFullScan', 'microRosScan'] : ['microRosSerial']));
        for (const key of features) changes.set(key, true);
    }
    if (write && !reset && !product && !changes.size) throw new Error('请指定要修改的功能');
    if (seen.has('--robot-dev') !== [...changes].some(([key, on]) => on && key.startsWith('microRos')))
        throw new Error('--robot-dev 仅与显式启用 microRos、传输或消息组一起使用，限开发验证');
    return { environment, changes, reset, write, kit, product: product || !!kit };
}

// Hiding the recommended graph with its data source must not record an
// explicit user opt-out. Restoring the source restores only inherited graphs.
function omitTrends(recommendedTools, disabled) {
    return recommendedTools && !disabled.includes('sensorTrends') &&
        (disabled.includes('deviceControl') || disabled.includes('modbus'));
}

function render(original, disabled, enabled, recommendedTools, environment) {
    if (!disabled.length && !enabled.length) return original;
    const lines = [...original];
    const macros = disabled.flatMap(key => [CAPABILITY_MACROS[key], companions.get(key)].filter(Boolean));
    function append(name, flags) {
        const settings = lines.filter(line => new RegExp('^' + name + '\\s*=').test(line));
        if (settings.length !== 1) throw new Error('配置项缺失或重复 ' + name);
        let index = lines.indexOf(settings[0]) + 1;
        while (index < lines.length && /^[ \t]+\S/.test(lines[index])) ++index;
        lines.splice(index, 0, ...flags.map(flag => '\t-D' + flag + marker));
    }
    const unflags = [...macros.map(name => name + '=1'),
        ...enabled.filter(key => profiles[key] || extra.defaultOff.includes(key)).map(key => CAPABILITY_MACROS[key] + '=0')];
    if (omitTrends(recommendedTools, disabled)) unflags.push(CAPABILITY_MACROS.sensorTrends + '=1');
    if (unflags.length && !lines.some(line => /^build_unflags\s*=/.test(line))) {
        // The largest S3 target currently has no exclusions.
        lines.splice(1, 0, generatedUnflags);
    }
    if (unflags.length) append('build_unflags', unflags);
    const ext = enabled.some(k => extra.keys.includes(k)) ? [extra.targetFlag + '=' + extra.targets[environment]] : [];
    // An explicit preview survives removal of the last console module. Keep
    // the auto-selected dependency distinct in the same managed INI block.
    for (const [key, value] of Object.entries(products.derivedFlags(enabled, environment)))
        ext.push(key + '=' + value + (key === products.previewMacro ? ' ; robot-console' : ''));
    append('build_flags', [custom + '=1', ...ext, ...macros.map(name => name + '=0'),
        ...enabled.map(key => CAPABILITY_MACROS[key] + '=1'),
        ...enabled.filter(key => profiles[key]).map(key => profiles[key] + '=1')]);
    return lines;
}

function plan(ini, args) {
    const { environment, changes, reset, product, kit } = parseArgs(args);
    const eol = ini.includes('\r\n') ? '\r\n' : '\n';
    const lines = ini.split(eol);
    if (lines.some(line => /[\r\n]/.test(line))) throw new Error('请先统一 platformio.ini 换行符');
    const header = '[env:' + environment + ']';
    const start = lines.indexOf(header);
    if (start < 0 || lines.filter(line => line.trim() === header).length !== 1) {
        throw new Error('缺失或重复的环境 ' + environment);
    }
    let end = start + 1;
    while (end < lines.length && !/^\s*\[/.test(lines[end])) ++end;
    const block = lines.slice(start, end);
    const original = block.filter(line => !line.endsWith(marker));
    // Read the unmodified environment first. An override's =1 under
    // build_unflags removes a default and is not an explicit opt-in.
    const recommendedTools = environment === radioTarget && tools.every(key =>
        original.some(line => line.trim() === '-D' + CAPABILITY_MACROS[key] + '=1'));
    const optIns = [...(recommendedTools ? Object.keys(profiles) : additions), ...extra.keys, 'robotPreview', ...products.keys];
    const current = selectable.filter(key => !optIns.includes(key) &&
        block.includes('\t-D' + CAPABILITY_MACROS[key] + '=0' + marker));
    const active = optIns.filter(key => block.includes('\t-D' + CAPABILITY_MACROS[key] + '=1' + marker));
    if (render(original, current, active, recommendedTools, environment).join(eol) !== block.join(eol) ||
        original.some(line => line.includes(custom) || line.includes(marker.trim()))) {
        throw new Error('功能覆盖记录不完整或已被手动修改，请先检查 platformio.ini');
    }
    const replace = rows => [...lines.slice(0, start), ...rows, ...lines.slice(end)].join(eol);
    const resolve = text => resolveBuildFlagsFromIni(text, environment).buildFlags;
    // If a developer added their own exclusions under our generated key,
    // removing the key would orphan those continuations on reset / last --on.
    const restored = [...original];
    if (block[1] === generatedUnflags) {
        const first = original.slice(1).find(line => !/^\s*(?:[;#]|$)/.test(line));
        if (/^[ \t]/.test(first || '')) restored.splice(1, 0, 'build_unflags =');
    }
    const baseline = resolve(replace(restored));
    const defaults = parseDefines(baseline);
    if (Object.hasOwn(defaults, custom)) throw new Error('公共配置中存在定制固件标记，请先检查 platformio.ini');
    if (Object.keys(defaults).some(name => name.startsWith('FASTBEE_BOARD_') && defaults[name] !== '0')) {
        throw new Error('硬件档案已有专属配置，禁止在此叠加通用裁剪');
    }
    const disabled = new Set(reset ? [] : current);
    if (product) {
        if (current.length || active.length) throw new Error('检测到已有定制，请先预览并显式 --reset 恢复推荐配置');
        const keep = kit ? ['i2cSensors', 'modbus', 'ruleScript', 'deviceControl']
            : products.retain[environment] || products.developmentRetain[environment];
        for (const key of keep) {
            if (defaults[CAPABILITY_MACROS[key]] !== '1') throw new Error('缺少产品所需能力 ' + key);
        }
        for (const key of selectable) {
            if (key !== 'mdns' && !optIns.includes(key) && !keep.includes(key) &&
                defaults[CAPABILITY_MACROS[key]] === '1') changes.set(key, false);
        }
    }
    for (const [key, enabled] of changes) {
        if (optIns.includes(key)) continue;
        if (enabled) disabled.delete(key);
        else disabled.add(key);
    }
    for (const key of new Set([...changes.keys(), ...disabled])) {
        if (optIns.includes(key)) continue;
        if (defaults[CAPABILITY_MACROS[key]] === '0' && changes.get(key) === false) {
            disabled.delete(key);
            continue;
        }
        for (const macro of [CAPABILITY_MACROS[key], companions.get(key)].filter(Boolean)) {
            if (defaults[macro] !== '1' || !baseline.includes('-D' + macro + '=1') ||
                baseline.some(flag => flag.startsWith('-D' + macro + '=') && flag !== '-D' + macro + '=1')) {
                throw new Error(environment + ' 未提供此编译能力 ' + key);
            }
        }
    }
    const next = selectable.filter(key => disabled.has(key));
    const enabled = optIns.filter(key => !reset && (changes.get(key) ?? active.includes(key)));
    const hasRobot = enabled.some(key => products.keys.includes(key));
    if (hasRobot && changes.get('robotPreview') === false)
        throw new Error('机器人模块依赖 robotPreview，请先关闭所选模块');
    if (next.includes('modbus') && (defaults.FASTBEE_MODBUS_SLAVE_ENABLE === '1' || enabled.includes('modbusSlave')))
        throw new Error('FASTBEE_MODBUS_SLAVE_ENABLE 依赖 modbus');
    if (Object.hasOwn(defaults, extra.targetFlag)) throw new Error('请移除手工扩展标记');
    for (const key of extra.keys) {
        if (enabled.includes(key) && !extra.supports(environment, key)) throw new Error(environment + ' 未准入 ' + key);
        const baselineValue = defaults[CAPABILITY_MACROS[key]];
        if (extra.defaultOff.includes(key) ? baselineValue !== '0' : baselineValue !== undefined)
            throw new Error(key + ' 请使用统一的默认关闭配置');
    }
    for (const marker of Object.values(profiles)) {
        if (Object.hasOwn(defaults, marker)) throw new Error('请移除手工定义的 ' + marker);
    }
    const radio = enabled.find(key => profiles[key]);
    if (Object.keys(defaults).some(key => products.reserved.test(key)))
        throw new Error('请移除手工机器人开关');
    if (hasRobot || enabled.includes('robotPreview')) {
        if (!products.targets.includes(environment)) throw new Error(environment + ' 未准入机器人功能');
        const flash = environment.includes('-F16') ? '16MB' : '8MB';
        const board = environment === radioTarget ? 'esp32-s3-devkitc1-n16r8' : 'esp32-s3-devkitc-1';
        for (const [key, value] of Object.entries({board, 'board_build.partitions': 'partitions/' + flash + '.csv',
            'board_build.mcu': null, 'board_build.variant': null, 'board_build.psram_type': null,
            'board_build.flash_mode': null, 'board_build.memory_type': null, 'board_build.arduino.memory_type': null,
            'board_upload.flash_size': environment === 'esp32s3-F16R0' ? flash : null,
            'board_build.flash_size': flash, 'board_build.psram': environment.endsWith('R8') ? 'enabled' : null})) {
            const rows = original.map(line => line.split('=').map(s => s.trim())).filter(row => row[0] === key);
            if (value === null ? rows.length : rows.length !== 1 || rows[0].length !== 2 || rows[0][1] !== value)
                throw new Error('机器人功能要求原板卡、容量及分区 ' + key);
        }
    }
    if (enabled.some(key => extra.keys.includes(key))) {
        const id = extra.targets[environment];
        const board = [null, 'esp32dev', 'esp32-s3-devkitc-1','esp32-s3-devkitc1-n16r8'][id];
        const flash = id === 3 ? '16MB' : '8MB';
        const expected = {board, 'board_build.partitions': 'partitions/' + flash + '.csv',
            'board_build.flash_size': flash, 'board_build.psram': id === 1 ? null : 'enabled',
            'board_upload.flash_size': id === 1 ? flash : null};
        for (const [key,value] of Object.entries(expected)) {
            const rows = original.map(line => line.split('=').map(field => field.trim()))
                .filter(([name]) => name === key);
            if (value === null ? rows.length : rows.length !== 1 || rows[0].length !== 2 || rows[0][1] !== value)
                throw new Error('可选设备扩展要求原板卡、容量及分区 ' + key);
        }
    }
    if (radio) {
        const profile = { board: 'esp32-s3-devkitc1-n16r8', 'board_build.partitions': 'partitions/16MB.csv',
            'board_build.flash_size': '16MB', 'board_build.psram': 'enabled' };
        if (environment !== radioTarget || Object.entries(profile).some(([name, value]) => {
            const fields = original.map(line => line.split('=').map(field => field.trim())).filter(([key]) => key === name);
            return fields.length !== 1 || fields[0][1] !== value;
        })) throw new Error(radio + ' 仅支持通用 esp32s3-F16R8 原板卡与分区');
    }
    for (const key of additions) {
        const macro = CAPABILITY_MACROS[key];
        if (profiles[key]) {
            const flags = baseline.filter(flag => flag === '-D' + macro || flag.startsWith('-D' + macro + '='));
            if (flags.length !== 1 || flags[0] !== '-D' + macro + '=0')
                throw new Error(key + ' 必须显式默认关闭，请核实 ' + macro);
        } else if (recommendedTools) {
            const flags = baseline.filter(flag => flag === '-D' + macro || flag.startsWith('-D' + macro + '='));
            if (flags.length !== 1 || flags[0] !== '-D' + macro + '=1')
                throw new Error(key + ' 推荐宏必须唯一，请核实 ' + macro);
        } else if (Object.hasOwn(defaults, macro)) {
            throw new Error('存在手工定义，请先核实 ' + macro);
        }
    }
    const hidden = omitTrends(recommendedTools, next);
    if (hidden && changes.get('sensorTrends'))
        throw new Error('sensorTrends 依赖 deviceControl 和 modbus');
    const text = replace(render(next.length || radio || enabled.some(k => extra.defaultOff.includes(k)) ?
        original : restored, next, enabled, recommendedTools, environment));
    const flags = resolve(text);
    const actual = parseDefines(flags);
    const expected = { ...defaults, ...products.derivedFlags(enabled, environment) };
    if (next.length || enabled.length) expected[custom] = '1';
    if (radio) expected[profiles[radio]] = '1';
    if (enabled.some(k => extra.keys.includes(k))) expected[extra.targetFlag] = String(extra.targets[environment]);
    for (const key of enabled) expected[CAPABILITY_MACROS[key]] = '1';
    for (const key of next) {
        expected[CAPABILITY_MACROS[key]] = '0';
        if (companions.has(key)) expected[companions.get(key)] = '0';
    }
    if (hidden) expected[CAPABILITY_MACROS.sensorTrends] = undefined;
    if (Object.keys(expected).some(key => actual[key] !== expected[key])) {
        throw new Error('编译开关解析结果与请求不一致');
    }
    capabilitiesFromBuildFlags(flags, environment);
    if (actual[CAPABILITY_MACROS.lcdGb2312] === '1' && actual[CAPABILITY_MACROS.lcd] !== '1') {
        throw new Error('lcdGb2312 依赖 lcd，请同时关闭 lcd,lcdGb2312');
    }
    if (actual[CAPABILITY_MACROS.ds18b20] === '1' && actual[CAPABILITY_MACROS.sensorDriver] !== '1') {
        throw new Error('ds18b20 依赖 sensorDriver');
    }
    if (actual.FASTBEE_MODBUS_SLAVE_ENABLE === '1' && actual[CAPABILITY_MACROS.modbus] !== '1') {
        throw new Error('FASTBEE_MODBUS_SLAVE_ENABLE 依赖 modbus');
    }
    for (const [key, macro] of companions) {
        if (actual[macro] === '1' && actual[CAPABILITY_MACROS[key]] !== '1') {
            throw new Error(macro + ' 依赖 ' + key);
        }
    }
    const currentFlags = parseDefines(resolve(ini));
    const rows = selectable.filter(key => (key === 'robotPreview' || products.keys.includes(key))
        ? products.supports(environment, key)
        : extra.keys.includes(key) ? extra.supports(environment, key)
        : !profiles[key] || environment === radioTarget).map(key => ({
        key, recommended: defaults[CAPABILITY_MACROS[key]] === '1',
        current: currentFlags[CAPABILITY_MACROS[key]] === '1',
        planned: actual[CAPABILITY_MACROS[key]] === '1'
    }));
    return { text, rows, disabled: hidden ? [...next, 'sensorTrends'] : next, enabled };
}

function writeIni(file, original, text) {
    if (text === original) return;
    if (!fs.lstatSync(file).isFile()) throw new Error('拒绝替换非普通配置文件');
    const tmp = path.join(path.dirname(file), 'tmp');
    fs.mkdirSync(tmp, { recursive: true });
    const dir = fs.mkdtempSync(path.join(tmp, 'fastbee-features-'));
    const staged = path.join(dir, 'platformio.ini');
    try {
        fs.writeFileSync(staged, text, { flag: 'wx', mode: fs.statSync(file).mode });
        if (!fs.readFileSync(file).equals(Buffer.from(original))) throw new Error('配置已变化，请重新预览');
        fs.renameSync(staged, file);
    } finally {
        if (fs.existsSync(staged)) fs.unlinkSync(staged);
        fs.rmdirSync(dir);
    }
}

function main(args) {
    const { environment, write } = parseArgs(args);
    if (write) {
        const code = runNodeScriptUnderFirmwareLock({ label: 'configure-build-features', environment });
        if (code !== null) return code;
    }
    const ini = fs.readFileSync(PLATFORMIO_INI, 'utf8');
    const result = plan(ini, args);
    console.log(environment, '功能\t推荐\t当前\t目标');
    if (development.includes(environment)) console.log('单槽开发目标，仅限本地验证，不进入常规发布和在线烧录。');
    for (const row of result.rows) {
        console.log(row.key.padEnd(16), ...[row.recommended, row.current, row.planned].map(on => on ? '开启' : '关闭'));
    }
    if (result.disabled.length) console.log('定制固件，仅供本地开发。裁剪项', result.disabled.join(', '));
    if (result.enabled.length) console.log('定制固件，仅供本地开发。新增项', result.enabled.join(', '));
    if (products.targets.includes(environment))
        console.log('机器人模块仅限通用 S3 开发验证，自动编入控制台。单选 robotPreview 只读。硬件未验收，禁止发布。');
    if (result.rows.some(row => row.key === 'microRos')) {
        console.log('micro-ROS 开发示例 --robot-dev --on microRos,microRosUdp,microRosScalar');
        console.log('整车开发组合 --robot-dev --robot-kit udp 或 serial，串口组合不含整帧扫描');
    }
    if (result.disabled.length) console.log('升级前请核对原设备外设、规则和协议依赖。使用 --reset 恢复推荐编译配置。');
    if (write) writeIni(PLATFORMIO_INI, ini, result.text);
    console.log(result.text === ini ? '配置无变化' : write ? '已写入 platformio.ini，请重新构建固件与 Web' : '预览，未写入。追加 --write 应用');
    return 0;
}

if (require.main === module) {
    try {
        process.exitCode = main(process.argv.slice(2));
    } catch (error) {
        console.error(error.message);
        process.exitCode = 1;
    }
}

module.exports = { plan, writeIni };
