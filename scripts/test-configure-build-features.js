'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const { plan, writeIni } = require('./configure-build-features');
const { validate, preprocess } = require('./validate-feature-budgets');
const { official } = require('./lib/firmware-identity');
const { PLATFORMIO_INI, resolveBuildFlagsFromIni, resolveWebBuildContext, shouldIncludeAsset } = require('./web-profile');

const workspaceIni = fs.readFileSync(PLATFORMIO_INI, 'utf8');
// A developer may already be testing a reduced image, even in several targets.
// Reconstruct the fixture in memory without writing any workspace selections.
const ini = official.reduce((text, env) => plan(text, [env, '--reset']).text, workspaceIni);
const target = 'esp32s3-F16R0';

// Run mutations on effective declarations, never on platformio.ini.
const base = preprocess(resolveBuildFlagsFromIni(ini, target).buildFlags);
const entry = (key, parent = 'nullptr') =>
    'registerFeature(FeatureMeta{"' + key + '", nullptr, "test", 0, 0, true, false, nullptr, ' + parent + ', 0});';
const add = text => validate({...base, declarations: base.declarations + text});
assert.equal(add(entry('slot31') + entry('slot32')).length, 32);
assert.throws(() => add(entry('x') + entry('y') + entry('overflow')), /capacity exceeded at overflow/);
assert.throws(() => add(entry('otaFs')), /Duplicate feature otaFs/);
assert.throws(() => add(entry('x', '"missing"')), /Missing parent/);
assert.throws(() => add(entry('x', '"y"') + entry('y', '"x"')), /cycle/);
const budget = base.budgets.match(/\{\s*"screenPanel",\s*20\s*\},/)[0];
assert.throws(() => validate({...base, budgets: budget + base.budgets}), /Duplicate budget screenPanel/);
assert.throws(() => validate({...base, budgets: base.budgets.replace(budget, '')}), /Budget mismatch: screenPanel/);
assert.throws(() => validate({...base, budgets: base.budgets.replace(budget, budget.replace('20', '21'))}),
              /Budget mismatch: screenPanel/);
assert.throws(() => validate({...base, budgets: '{"ghost", 1},' + base.budgets}), /Unregistered.*ghost/);
assert.throws(() => validate({...base, budgets: '{"otaFs", 20},' + base.budgets}), /Budget mismatch: otaFs/);

const custom = plan(ini, [target, '--off', 'modbus,rfid']);
const context = (text, environment) => resolveWebBuildContext({
    environment, buildFlags: resolveBuildFlagsFromIni(text, environment).buildFlags
});

for (const env of official) {
    const before = context(ini, env);
    const after = context(custom.text, env);
    assert.equal(before.compiledCapabilities.wifiCsi, false);
    assert.equal(before.compiledCapabilities.espNow, false);
    const standard = env === 'esp32s3-F16R8';
    const browserTools = ['wifiMap', 'sensorTrends', 'engineeringPreview'];
    const allTools = browserTools.join(',');
    assert.equal(before.definitions.FASTBEE_CUSTOM_FEATURES, undefined);
    for (const key of browserTools) {
        assert.equal(before.compiledCapabilities[key], standard, env + ': ' + key);
        const changed = plan(ini, [env, standard ? '--off' : '--on', key]);
        const state = changed.rows.find(row => row.key === key);
        assert.deepEqual(state, { key, recommended: standard, current: standard, planned: !standard });
        assert.equal(context(changed.text, env).definitions.FASTBEE_CUSTOM_FEATURES, '1');
        assert.equal(plan(changed.text, [env, standard ? '--on' : '--off', key]).text, ini);
    }
    const without = plan(ini, [env, '--off', allTools]).text;
    const bare = context(without, env);
    assert.equal(plan(without, [env, '--reset']).text, ini);
    for (const key of browserTools) assert.equal(bare.compiledCapabilities[key], false);
    const preview = plan(without, [env, '--on', 'engineeringPreview']);
    const previewContext = context(preview.text, env);
    assert.deepEqual(previewContext.compiledCapabilities, { ...bare.compiledCapabilities, engineeringPreview: true });
    assert.equal(plan(preview.text, [env, '--off', 'engineeringPreview']).text, without);
    assert.equal(plan(preview.text, [env, '--reset']).text, ini);
    for (const key of ['PERIPH_EXEC', 'SENSOR_DRIVER']) {
        assert.throws(() => resolveWebBuildContext({ environment: env,
            buildFlags: [...previewContext.buildFlags, '-DFASTBEE_ENABLE_' + key + '=0'] }), /engineeringPreview/);
    }
    if (env !== 'esp32s3-F16R8') {
        assert.throws(() => plan(ini, [env, '--on', 'espNow']), /espNow/);
        assert.ok(!plan(ini, [env]).rows.some(row => row.key === 'espNow'));
        assert.throws(() => plan(ini, [env, '--on', 'wifiCsi']), /wifiCsi/);
        assert.ok(!plan(ini, [env]).rows.some(row => row.key === 'wifiCsi'));
    } else {
        const csi = plan(ini, [env, '--on', 'wifiCsi']);
        const collector = plan(ini, [env, '--on', 'espNow']);
        const nowContext = context(collector.text, env);
        assert.deepEqual(nowContext.compiledCapabilities, { ...before.compiledCapabilities, espNow: true });
        assert.equal(plan(collector.text, [env, '--off', 'espNow']).text, ini);
        assert.equal(plan(collector.text, [env, '--reset']).text, ini);
        assert.equal(plan(collector.text, [env, '--off', 'espNow', '--on', 'wifiCsi']).text, csi.text);
        assert.throws(() => plan(csi.text, [env, '--on', 'espNow']), /espNow/);
        assert.throws(() => plan(collector.text, [env, '--on', 'wifiCsi']), /espNow/);
        for (const flag of ['ENABLE_SERIAL_PROVISION=0', 'ENABLE_SESSION=0', 'USE_PSRAM=0', 'ENABLE_CAMERA=1',
            'ENABLE_AUDIO=1', 'BOARD_OSPTEK_4PRO=1', 'ENABLE_LORA_UART=1', 'ESPNOW_S3_F16R8=0']) {
            assert.throws(() => resolveWebBuildContext({ environment: env,
                buildFlags: [...nowContext.buildFlags, '-DFASTBEE_' + flag] }), /espNow/);
        }
        assert.throws(() => resolveWebBuildContext({ environment: 'esp32s3-F8R8',
            buildFlags: nowContext.buildFlags }), /espNow/);
        const active = context(csi.text, env);
        assert.deepEqual(active.compiledCapabilities, { ...before.compiledCapabilities, wifiCsi: true });
        assert.equal(plan(csi.text, [env, '--off', 'wifiCsi']).text, ini);
        assert.equal(plan(csi.text, [env, '--reset']).text, ini);
        assert.equal(plan(plan(csi.text, [env, '--off', 'wifiMap']).text, [env, '--on', 'wifiMap']).text, csi.text);
        assert.equal(plan(ini, [env, '--on', allTools]).text, ini);
        assert.equal(plan(without, [env, '--on', allTools]).text, ini);
        for (const key of ['wifiCsi', 'espNow']) {
            const radioOnly = plan(without, [env, '--on', key]);
            assert.deepEqual(context(radioOnly.text, env).compiledCapabilities, { ...bare.compiledCapabilities, [key]: true });
            assert.equal(plan(radioOnly.text, [env, '--off', key]).text, without);
            assert.equal(plan(radioOnly.text, [env, '--reset']).text, ini);
        }
        for (const dep of ['modbus', 'deviceControl']) {
            const noSource = plan(ini, [env, '--off', dep]);
            assert.ok(noSource.disabled.includes('sensorTrends'));
            assert.equal(context(noSource.text, env).compiledCapabilities.sensorTrends, false);
            assert.equal(plan(noSource.text, [env, '--on', dep]).text, ini);
            assert.throws(() => plan(noSource.text, [env, '--on', 'sensorTrends']), /sensorTrends/);
            const explicit = plan(noSource.text, [env, '--off', 'sensorTrends']);
            assert.equal(plan(explicit.text, [env, '--on', dep]).text, plan(ini, [env, '--off', 'sensorTrends']).text);
        }
        for (const flags of [before.buildFlags.filter(flag => !flag.includes('WIFI_MAP')),
            [...before.buildFlags, '-DFASTBEE_BOARD_OSPTEK_4PRO=1']]) {
            assert.throws(() => resolveWebBuildContext({ environment: env, buildFlags: flags }), /定制/);
        }
        assert.throws(() => resolveWebBuildContext({ environment: 'esp32s3-F16R0', buildFlags: before.buildFlags }), /定制/);
        for (const flag of ['ENABLE_AUTH=0', 'ENABLE_SESSION=0', 'USE_PSRAM=0', 'ENABLE_CAMERA=1',
            'ENABLE_AUDIO=1', 'BOARD_OSPTEK_4PRO=1', 'ENABLE_LORA_UART=1', 'CSI_S3_F16R8=0']) {
            assert.throws(() => resolveWebBuildContext({ environment: env,
                buildFlags: [...active.buildFlags, '-DFASTBEE_' + flag] }), /wifiCsi/);
        }
        assert.throws(() => resolveWebBuildContext({ environment: 'esp32s3-F8R8',
            buildFlags: active.buildFlags }), /wifiCsi/);
        const wrongBoard = ini.replaceAll('esp32-s3-devkitc1-n16r8', 'esp32-s3-devkitc1-n8r8');
        assert.throws(() => plan(wrongBoard, [env, '--on', 'wifiCsi']), /wifiCsi/);
        assert.throws(() => plan(wrongBoard, [env, '--on', 'espNow']), /espNow/);
    }
    const tools = plan(without, [env, '--on', 'wifiMap,sensorTrends']);
    assert.equal(plan(plan(tools.text, [env, '--on', 'engineeringPreview']).text,
        [env, '--off', 'engineeringPreview']).text, tools.text);
    assert.deepEqual(context(tools.text, env).compiledCapabilities,
        { ...bare.compiledCapabilities, wifiMap: true, sensorTrends: true });
    assert.equal(context(tools.text, env).definitions.FASTBEE_CUSTOM_FEATURES, '1');
    assert.equal(plan(tools.text, [env, '--off', 'wifiMap']).text,
        plan(without, [env, '--on', 'sensorTrends']).text);
    assert.equal(plan(tools.text, [env, '--reset']).text, ini);
    for (const dep of ['deviceControl', 'modbus']) {
        assert.throws(() => plan(tools.text, [env, '--off', dep, '--on', 'sensorTrends']), /sensorTrends/);
        if (!standard) assert.throws(() => plan(tools.text, [env, '--off', dep]), /sensorTrends/);
    }
    const mixed = plan(tools.text, [env, '--off', 'rfid']);
    assert.equal(plan(mixed.text, [env, '--on', 'rfid']).text, tools.text);
    assert.equal(plan(mixed.text, [env, '--off', 'wifiMap,sensorTrends']).text,
        plan(without, [env, '--off', 'rfid']).text);
    if (env !== target) {
        assert.deepEqual(before, after);
    } else {
        assert.notEqual(before.capabilityFingerprint, after.capabilityFingerprint);
        assert.deepEqual(after.compiledCapabilities, { ...before.compiledCapabilities, modbus: false, rfid: false });
        assert.equal(shouldIncludeAsset('js/modules/protocol-modbus-rtu.js', after), false);
        assert.equal(shouldIncludeAsset('js/modules/protocol.js', after), true);
        assert.equal(after.definitions.FASTBEE_CUSTOM_FEATURES, '1');
    }
    // Exercise both forms of build_unflags, including environments with no prior exclusions.
    const selection = plan(ini, [env]).rows.filter(row => row.recommended).map(row => row.key);
    const trimmed = plan(ini, [env, '--off', selection.join(',')]);
    assert.ok(trimmed.rows.every(row => !row.planned));
    const resolved = context(trimmed.text, env);
    for (const key of selection) assert.equal(resolved.compiledCapabilities[key], false, key);
    assert.equal(resolved.definitions.FASTBEE_ENABLE_SCREEN_UI, '0');
    assert.equal(resolved.compiledCapabilities.commandScript, false);
    assert.equal(resolved.compiledCapabilities.fileLogging, false);
    assert.equal(plan(trimmed.text, [env, '--reset']).text, ini);
}

assert.equal(plan(custom.text, [target, '--off', 'rfid,modbus']).text, custom.text);
assert.equal(plan(custom.text, [target, '--on', 'modbus']).text, plan(ini, [target, '--off', 'rfid']).text);
assert.equal(plan(custom.text, [target, '--on', 'rfid,modbus']).text, ini);
const other = 'esp32s3-F16R8';
const both = plan(custom.text, [other, '--off', 'lcd,lcdGb2312']);
assert.equal(plan(both.text, [other, '--reset']).text, custom.text);
assert.throws(() => plan(both.text, [other, '--on', 'lcdGb2312']), /依赖/);
assert.throws(() => plan(ini, [other, '--off', 'lcd']), /依赖/);
const crlf = ini.replace(/\r?\n/g, '\r\n');
assert.equal(plan(plan(crlf, [other, '--off', 'modbus']).text, [other, '--reset']).text, crlf);
const generated = 'build_unflags = ; fastbee-feature-override';
const ownFlag = '\t-DFASTBEE_RGB_RESTART_ON_DEMAND=1';
const edited = plan(crlf, [other, '--off', 'modbus']).text.replace(generated, generated + '\r\n' + ownFlag);
const expected = crlf.replace('[env:' + other + ']', '[env:' + other + ']\r\nbuild_unflags =\r\n' + ownFlag);
assert.equal(plan(edited, [other]).text, edited);
for (const args of [['--reset'], ['--on', 'modbus']]) {
    const restored = plan(edited, [other, ...args]).text;
    assert.equal(restored, expected);
    assert.equal(context(restored, other).definitions.FASTBEE_RGB_RESTART_ON_DEMAND, undefined);
}
const inheritedCustom = ini.replace('-DFASTBEE_ENABLE_MDNS=1', '-DFASTBEE_CUSTOM_FEATURES=1');
assert.throws(() => plan(inheritedCustom, [target, '--reset']), /定制固件标记/);
const slave = ini.replace('-DFASTBEE_MODBUS_SLAVE_ENABLE=0', '-DFASTBEE_MODBUS_SLAVE_ENABLE=1');
assert.throws(() => plan(slave, [target, '--off', 'modbus']), /依赖 modbus/);
const noSensors = ini.replace('-DFASTBEE_ENABLE_SENSOR_DRIVER=1', '-DFASTBEE_ENABLE_SENSOR_DRIVER=0');
assert.throws(() => plan(noSensors, [target, '--on', 'ds18b20']), /依赖 sensorDriver/);
assert.equal(context(plan(noSensors, [target, '--off', 'ds18b20']).text, target).compiledCapabilities.ds18b20, false);
const noLcd = ini.replace('-DFASTBEE_ENABLE_LCD=1', '-DFASTBEE_ENABLE_LCD=0');
assert.throws(() => plan(noLcd, [other, '--on', 'lcdGb2312']), /依赖 lcd/);
const noLog = ini.replace('-DFASTBEE_ENABLE_LOG_VIEWER=1', '-DFASTBEE_ENABLE_LOG_VIEWER=0');
assert.throws(() => plan(noLog, [target]), /依赖 logViewer/);
assert.throws(() => plan(custom.text.replace('FASTBEE_CUSTOM_FEATURES=1', 'FASTBEE_CUSTOM_FEATURES=0'),
    [target, '--reset']), /覆盖记录/);
assert.throws(() => plan(ini, ['esp32-F4R0', '--on', 'screenPanel']), /未提供/);
const boardIni = ini.replace('-DFASTBEE_RGB_RESTART_ON_DEMAND=1', '-DFASTBEE_BOARD_OSPTEK_4PRO=1');
assert.throws(() => plan(boardIni, [other, '--off', 'screenPanel']), /硬件档案/);
assert.equal(plan(ini, ['esp32-F4R0', '--off', 'screenPanel']).text, ini);
for (const args of [
    ['native'], ['esp32p4-F16R32'], ['esp32s3-F16R8-osptek4pro'], [target, '--write'], [target, '--on'],
    [target, '--off', 'modbus,,rfid'], [target, '--reset', '--off', 'modbus'], [target, '--on', 'camera'],
    [target, '--off', 'auth'], [target, '--off', 'ota'], [target, '--off', 'rfid', '--on', 'rfid'],
    [target, '--off', 'modbus,modbus'], [target, '--off', 'constructor'], [target, '--write', '--write']
]) assert.throws(() => plan(ini, args), args.join(' '));

const tmp = path.join(path.dirname(PLATFORMIO_INI), 'tmp');
fs.mkdirSync(tmp, { recursive: true });
const workspace = fs.mkdtempSync(path.join(tmp, 'fastbee-feature-test-'));
const file = path.join(workspace, 'platformio.ini');
try {
    fs.writeFileSync(file, ini);
    writeIni(file, ini, custom.text);
    assert.equal(fs.readFileSync(file, 'utf8'), custom.text);
    assert.throws(() => writeIni(file, ini, both.text), /变化/);
    assert.equal(fs.readFileSync(file, 'utf8'), custom.text);
    writeIni(file, custom.text, ini);
    assert.equal(fs.readFileSync(file, 'utf8'), ini);
} finally {
    fs.rmSync(workspace, { recursive: true, force: true });
}
assert.equal(fs.readFileSync(PLATFORMIO_INI, 'utf8'), workspaceIni);
console.log('Build feature selection OK: defaults, dependencies, Web, isolated writes and restoration');
