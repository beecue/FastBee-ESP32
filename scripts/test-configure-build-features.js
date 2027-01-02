'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const { plan, writeIni } = require('./configure-build-features');
const { validate, preprocess } = require('./validate-feature-budgets');
const { official, development } = require('./lib/firmware-identity');
const { PLATFORMIO_INI, resolveBuildFlagsFromIni, resolveWebBuildContext, shouldIncludeAsset } = require('./web-profile');

const workspaceIni = fs.readFileSync(PLATFORMIO_INI, 'utf8');
// A developer may already be testing a reduced image, even in several targets.
// Reconstruct the fixture in memory without writing any workspace selections.
const ini = [...official, ...development].reduce((text, env) => plan(text, [env, '--reset']).text, workspaceIni);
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

const products = require('./product-profiles');
assert.deepEqual(Object.keys(products.retain).sort(), [...official].sort());
assert.deepEqual(Object.keys(products.developmentRetain), development);
for (const env of development) {
    const reduced = plan(ini, [env, '--product']);
    for (const text of [ini, reduced.text]) {
        const view = context(text, env);
        const flags = view.compiledCapabilities;
        assert(flags.ds18b20 && flags.i2cSensors && flags.auth && flags.webApi && flags.mqtt);
        assert(!flags.ota && !flags.screenPanel && !flags.robotConsole && !flags.microRos);
        assert(!shouldIncludeAsset('pages/robot.html', view));
        assert.equal(validate(preprocess(view.buildFlags)).length, 30);
    }
    assert.equal(plan(reduced.text, [env, '--reset']).text, ini);
    for (const name of ['robotPreview', 'pcnt', 'dcMotor']) {
        assert.throws(() => plan(ini, [env, '--on', name]), /未准入/);
    }
    assert.throws(() => plan(ini, [env, '--robot-dev', '--on', 'microRos,microRosUdp,microRosScalar']));
    assert.throws(() => plan(ini, [env + '-ros']));
}
assert.equal(validate(base).length, 30);
assert.equal(add(entry('slot31')).length, 31);
const blocked = ['MICRO_ROS', 'MICROROS', 'MICRO_ROS_UDP', 'MICRO_ROS_SERIAL', 'MICRO_ROS_SCAN',
    'ROBOT_CONSOLE', 'ROBOT_BATTERY', 'MICRO_ROS_SCALAR', 'MICRO_ROS_MOTION', 'MICRO_ROS_SENSORS', 'MICRO_ROS_ODOMETRY',
    'MICRO_ROS_UNKNOWN_GROUP', 'ROBOT', 'DC_MOTOR', 'PCNT', 'MCPWM', 'PID_CONTROL', 'MOTOR_CLOSED_LOOP',
    'IMU_ICM42670P', 'IMU_QMI8658', 'IMU_FUSION', 'LIDAR_MS200', 'LIDAR_FULL_SCAN', 'CHASSIS', 'ODOMETRY'];
for (const environment of official) {
    const baseline = context(ini, environment);
    const product = plan(ini, [environment, '--product']);
    const candidate = context(product.text, environment);
    const flags = candidate.compiledCapabilities;
    assert.equal(validate(preprocess(candidate.buildFlags)).length, 30);
    assert(!flags.robotPreview && !flags.robotConsole && !shouldIncludeAsset('pages/robot.html', candidate));
    assert(!shouldIncludeAsset('js/modules/robot.js', candidate));
    for (const key of products.keys) {
        assert.equal(flags[key], undefined);
        assert.equal(baseline.compiledCapabilities[key], undefined);
        assert.equal(product.rows.some(row => row.key === key), products.supports(environment, key));
    }
    for (const key of ['auth', 'session', 'webServer', 'webApi', 'webStatic', 'mqtt', 'mdns',
        'periphExec', 'serialProvision', 'configTransfer', 'mcpConfigBridge', 'ota']) {
        assert.equal(flags[key], baseline.compiledCapabilities[key], environment + ' ' + key);
    }
    for (const key of ['lcd', 'lcdGb2312', 'ds18b20', 'i2cSensors', 'ioExpander', 'rfid', 'screenPanel',
        'deviceControl', 'ruleScript', 'logViewer', 'modbus', 'ethernet', 'cellular', 'neopixel']) {
        assert.equal(flags[key], products.retain[environment].includes(key), environment + ' ' + key);
    }
    assert.equal(flags.commandScript, flags.ruleScript);
    assert.equal(flags.fileLogging, flags.logViewer);
    const restored = plan(product.text, [environment, '--reset']);
    assert.equal(restored.text, ini);
    const plus = plan(product.text, [environment, '--on', 'rfid']);
    assert(context(plus.text, environment).compiledCapabilities.rfid);
    assert.equal(plan(plus.text, [environment, '--off', 'rfid']).text, product.text);
    assert.throws(() => plan(plus.text, [environment, '--product']), /已有定制/);
    for (const key of blocked) {
        assert.throws(() => resolveWebBuildContext({ environment,
            buildFlags: [...baseline.buildFlags, '-DFASTBEE_ENABLE_' + key + '=1'] }), /未准入/);
    }
    if (!environment.startsWith('esp32s3-')) {
        assert.throws(() => plan(ini, [environment, '--on', 'robotPreview']), /未准入/);
        assert.throws(() => plan(ini, [environment, '--on', 'dcMotor']), /未准入/);
        assert.throws(() => plan(ini, [environment, '--robot-dev', '--on', 'microRos,microRosUdp,microRosScalar']), /未准入/);
        assert.throws(() => preprocess([...baseline.buildFlags, '-DFASTBEE_ENABLE_MICRO_ROS=1'], environment),
            /not admitted/);
        assert.throws(() => preprocess([...baseline.buildFlags, '-DFASTBEE_CUSTOM_FEATURES=1',
            '-DFASTBEE_ENABLE_ROBOT_PREVIEW=1', '-DFASTBEE_ROBOT_PROFILE=1'], environment),
            /Robot preview requires/);
        continue;
    }
    const preview = plan(product.text, [environment, '--on', 'robotPreview']);
    const selected = context(preview.text, environment);
    assert(selected.compiledCapabilities.robotPreview && shouldIncludeAsset('pages/robot.html', selected));
    assert(!selected.compiledCapabilities.robotConsole && !selected.compiledCapabilities.microRos);
    assert(!shouldIncludeAsset('js/modules/robot.js', selected));
    assert.equal(validate(preprocess(selected.buildFlags, environment)).length, 30);
    assert.equal(plan(preview.text, [environment, '--off', 'robotPreview']).text, product.text);
    assert.equal(plan(preview.text, [environment, '--reset']).text, ini);
    const consoleWithPreview = plan(preview.text, [environment, '--on', 'pcnt']);
    assert.equal(plan(consoleWithPreview.text, [environment, '--off', 'pcnt']).text, preview.text);
    for (const other of [...official, 'esp32p4-F16R32', 'esp32p4-F32R32', 'esp32s3-F4R2', 'unknown']) {
        if (other !== environment) assert.throws(() => resolveWebBuildContext({environment: other, buildFlags: selected.buildFlags}));
    }
    for (const flag of ['-DFASTBEE_BOARD_OSPTEK_4PRO=1', '-DFASTBEE_ENABLE_ROBOT_PREVIEW=0',
        '-DFASTBEE_ENABLE_AUTH=0', '-DFASTBEE_CUSTOM_FEATURES=0', '-DFASTBEE_ENABLE_WEB_API=0']) {
        assert.throws(() => resolveWebBuildContext({environment, buildFlags: [...selected.buildFlags, flag]}));
    }
    for (const key of ['dcMotor', 'pcnt', 'pidControl', 'imuIcm42670p', 'robotBattery', 'lidarMs200']) {
        const local = plan(product.text, [environment, '--on', key]);
        const device = context(local.text, environment);
        const caps = device.compiledCapabilities;
        assert(caps.robotConsole && caps.robotPreview && caps[key]);
        assert(shouldIncludeAsset('js/modules/robot.js', device));
        assert.deepEqual(products.keys.filter(k => caps[k]), [key]);
        assert(!device.buildFlags.some(flag => /MICRO_ROS|ROBOT_DEVELOPMENT/.test(flag)));
        assert.equal(plan(local.text, [environment]).text, local.text);
        assert.equal(plan(local.text, [environment, '--off', key]).text, product.text);
        assert.equal(plan(local.text, [environment, '--reset']).text, ini);
    }
    const fullScan = () => plan(ini, [environment, '--on', 'lidarMs200,lidarFullScan']);
    if (environment.endsWith('R8')) assert(context(fullScan().text, environment).compiledCapabilities.lidarFullScan);
    else assert.throws(fullScan, /未准入/);
    if (environment === 'esp32s3-F8R8')
        assert.throws(() => plan(fullScan().text, [environment, '--on', 'pcnt']), /仅单测/);
    if (environment !== 'esp32s3-F16R8') {
        assert.throws(() => plan(ini, [environment, '--robot-dev', '--on', 'microRos,microRosUdp,microRosScalar']),
            /未准入/);
    }
}

// Neither selecting multiple drivers nor selecting message types consumes
// additional runtime slots. Local modules use slot 31 and ROS uses slot 32.
const robotTarget = 'esp32s3-F16R8';
const drive = 'dcMotor,pcnt,pidControl,motorClosedLoop,chassis,odometry';
const localDrive = plan(ini, [robotTarget, '--on', drive]);
const driveContext = context(localDrive.text, robotTarget);
assert(driveContext.compiledCapabilities.chassis && !driveContext.compiledCapabilities.microRos);
assert.equal(validate(preprocess(driveContext.buildFlags, robotTarget)).length, 31);
assert.equal(plan(localDrive.text, [robotTarget, '--off', drive]).text, ini);
assert.throws(() => plan(localDrive.text, [robotTarget, '--off', 'robotPreview']), /依赖 robotPreview/);
assert.throws(() => plan(localDrive.text, [robotTarget, '--off', 'pcnt']), /依赖 pcnt/);
for (const key of ['wifiCsi', 'espNow', 'uartFrames', 'sdBackground', 'ble'])
    assert.throws(() => plan(localDrive.text, [robotTarget, '--on', key]));
for (const group of ['motorClosedLoop', 'dcMotor,pcnt,motorClosedLoop', 'chassis', 'pcnt,odometry',
    'dcMotor,chassis,odometry', 'lidarFullScan'])
    assert.throws(() => plan(ini, [robotTarget, '--on', group]), /依赖/);

const udpNode = 'microRos,microRosUdp,microRosScalar';
const rosPlan = keys => plan(ini, [robotTarget, '--robot-dev', '--on', keys]);
assert.throws(() => plan(ini, [robotTarget, '--on', udpNode]), /--robot-dev/);
assert.throws(() => plan(ini, [robotTarget, '--robot-dev', '--on', 'dcMotor']), /--robot-dev/);
assert.throws(() => rosPlan('microRos,microRosScalar'), /传输/);
assert.throws(() => rosPlan(udpNode + ',microRosSerial'), /传输/);
assert.throws(() => rosPlan('microRos,microRosUdp'), /消息组/);
for (const key of ['microRosUdp', 'microRosSerial', 'microRosScalar', 'microRosScan'])
    assert.throws(() => rosPlan(key), /依赖 microRos/);
for (const key of ['microRosMotion', 'microRosSensors', 'microRosOdometry', 'microRosScan'])
    assert.throws(() => rosPlan(udpNode + ',' + key), /依赖/);
const node = rosPlan(udpNode);
const nodeContext = context(node.text, robotTarget);
assert(nodeContext.compiledCapabilities.robotConsole && nodeContext.compiledCapabilities.microRos);
assert(!nodeContext.compiledCapabilities.dcMotor && !nodeContext.compiledCapabilities.chassis);
assert(shouldIncludeAsset('pages/robot.html', nodeContext) && shouldIncludeAsset('js/modules/robot.js', nodeContext));
assert.equal(nodeContext.definitions.FASTBEE_ROBOT_DEVELOPMENT, '1');
assert.equal(plan(node.text, [robotTarget]).text, node.text);
assert.equal(plan(node.text, [robotTarget, '--off', udpNode]).text, ini);
const serial = plan(node.text, [robotTarget, '--robot-dev', '--on', 'microRosSerial', '--off', 'microRosUdp']);
const serialCaps = context(serial.text, robotTarget).compiledCapabilities;
assert(serialCaps.microRosSerial && !serialCaps.microRosUdp);
const complete = rosPlan(products.keys.filter(key => key !== 'microRosSerial').join(','));
const integrated = context(complete.text, robotTarget);
for (const transport of ['udp', 'serial']) {
    const args = [robotTarget, '--robot-dev', '--robot-kit', transport];
    const preset = plan(ini, args);
    const caps = context(preset.text, robotTarget).compiledCapabilities;
    assert(!caps.screenPanel && !caps.lcd && !caps.lcdGb2312);
    for (const feature of ['robotConsole', 'microRos', 'microRosMotion', 'microRosSensors', 'microRosScalar',
        'microRosOdometry', 'chassis', 'motorClosedLoop', 'robotBattery', 'lidarMs200'])
        assert(caps[feature], feature);
    assert.equal(!!caps.microRosSerial, transport === 'serial');
    for (const feature of ['microRosUdp', 'microRosScan', 'lidarFullScan'])
        assert.equal(!!caps[feature], transport === 'udp');
    assert.equal(plan(preset.text, [robotTarget, '--reset']).text, ini);
    assert.throws(() => plan(preset.text, args));
    assert.throws(() => plan(ini, [...args, '--on', 'rfid']));
}
assert.throws(() => plan(ini, [robotTarget, '--robot-kit', 'udp']), /--robot-dev/);
assert.throws(() => plan(ini, [robotTarget, '--robot-dev', '--robot-kit', 'tcp']));
assert.throws(() => plan(ini, ['esp32s3-F8R8', '--robot-dev', '--robot-kit', 'udp']));
assert.equal(validate(preprocess(integrated.buildFlags, robotTarget)).length, 32);
assert.equal(plan(complete.text, [robotTarget, '--reset']).text, ini);

// Direct flags must satisfy the same constraints even without going through plan().
const direct = buildFlags => resolveWebBuildContext({environment: robotTarget, buildFlags});
for (const extra of ['-DFASTBEE_ENABLE_ROBOT_CONSOLE=1', '-DFASTBEE_ENABLE_MICRO_ROS_SCAN=2',
    '-UFASTBEE_ENABLE_ROBOT_PREVIEW', '-DFASTBEE_ENABLE_MICRO_ROS_UNKNOWN=1', '-DFASTBEE_ROBOT_PROFILE=4',
    '-Wp,-DFASTBEE_ENABLE_MICRO_ROS_SERIAL=1', '-DCONFIG_IDF_TARGET_ESP32C6=1', '-UBOARD_HAS_PSRAM',
    '-D FASTBEE_ENABLE_MICRO_ROS_SERIAL=1', '-DFASTBEE_ROBOT_DEVELOPMENT=0', '-DFASTBEE_ENABLE_IMU_QMI8658=1'])
    assert.throws(() => direct([...nodeContext.buildFlags, extra]));
for (const name of [products.consoleMacro, products.previewMacro, products.developmentMacro, products.profileMacro,
    products.macros.microRos, products.macros.microRosUdp, products.macros.microRosScalar]) {
    const broken = nodeContext.buildFlags.filter(flag => !flag.startsWith('-D' + name + '='));
    assert.throws(() => direct(broken));
    assert.throws(() => preprocess(broken, robotTarget));
}
const injected = ini.replace('-DFASTBEE_ENABLE_MDNS=1', '-DFASTBEE_ENABLE_PCNT=1');
assert.throws(() => plan(injected, [robotTarget, '--on', 'dcMotor']), /手工机器人开关/);
for (const setting of ['board_build.mcu = esp32c3', 'board_build.variant = esp32p4', 'board_upload.flash_size = 4MB',
    'board_build.psram_type = qspi', 'board_build.partitions = partitions/4MB.csv']) {
    const wrong = ini.replace('[env:' + robotTarget + ']', '$&' + (ini.includes('\r\n') ? '\r\n' : '\n') + setting);
    assert.throws(() => plan(wrong, [robotTarget, '--on', 'dcMotor']), /板卡、容量及分区/);
}
assert.throws(() => plan(ini, [target, '--product', '--on', 'rfid']));
assert.throws(() => plan(ini, [target, '--product', '--reset']));
assert.throws(() => plan(ini, ['esp32p4-F16R32', '--product']));
assert.throws(() => plan(ini, ['esp32s3-F4R2', '--product']));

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
