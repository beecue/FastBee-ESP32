'use strict';

// WP-92. Check the declarations *before* registerFeature can discard a key.
// Let the host preprocessor resolve the same flags and #if branches as the target.
// This command never compiles objects, writes an ini or loads a board.
const fs = require('fs');
const path = require('path');
const { spawnSync } = require('child_process');
const { official, development } = require('./lib/firmware-identity');
const { resolveBuildFlagsFromIni } = require('./web-profile');
const { plan } = require('./configure-build-features');

const read = file => fs.readFileSync(path.join(__dirname, '..', file), 'utf8');
const ini = read('platformio.ini');
const manager = read('src/core/RuntimeFeatureManager.cpp');
const framework = read('src/core/FastBeeFramework.cpp');
const capacity = Number(read('include/core/RuntimeFeatureManager.h').match(/kMaxFeatures\s*=\s*(\d+);/)[1]);
const factory = Object.keys(JSON.parse(read('data/config/features.json')).features);
const defaults = read('include/core/FeatureFlags.h').replace('#include <ArduinoJson.h>', '');
const registry = manager.match(/void RuntimeFeatureManager::generateDefaults\(\)\s*\{([\s\S]*?)\n\}/)[1];
const boot = framework.match(/kFeatureBudgets\[\]\s*=\s*\{([\s\S]*?)\n\};/)[1];

function preprocess(flags, environment = '') {
    const args = ['-E', '-P', '-x', 'c++', '-DUNIT_TEST', ...flags.filter(f => /^-[DU](FASTBEE_|CORE_DEBUG_LEVEL)/.test(f)), '-'];
    args.unshift('-I' + path.resolve(__dirname, '../include'));
    if (flags.some(f => /^-DFASTBEE_ENABLE_ROBOT_PREVIEW(?:=1)?$/.test(f))) {
        const chip = /^(esp32(?:s3|c3|c6|p4)?)-/.exec(environment);
        if (!chip) throw new Error('Missing target for robot preflight');
        args.unshift('-DCONFIG_IDF_TARGET_' + chip[1].toUpperCase() + '=1');
    }
    // Derive conditional slots from the final preprocessor state, including
    // explicit zeroes and overrides. No board-only keys in the factory file.
    const input = [defaults, 'BEGIN_REGISTRY', registry, 'BEGIN_BUDGET', boot,
        'BEGIN_OPTIONAL', '#if FASTBEE_ENABLE_CAMERA', 'camera', '#endif',
        '#if FASTBEE_ENABLE_WIFI_CSI', 'wifiCsi', '#endif',
        '#if FASTBEE_ENABLE_ESP_NOW', 'espNow', '#endif',
        '#if FASTBEE_MODBUS_SLAVE_ENABLE', 'modbusSlave', '#endif',
        '#if FASTBEE_ENABLE_UART_FRAMES', 'uartFrames', '#endif',
        '#if FASTBEE_ENABLE_LORA_UART', 'loraUart', '#endif',
        '#if FASTBEE_ENABLE_SD_BACKGROUND', 'sdBackground', '#endif',
        '#if FASTBEE_ENABLE_SD_AUDIO', 'sdAudio', '#endif',
        '#if FASTBEE_ENABLE_ROBOT_CONSOLE', 'robot', '#endif',
        '#if FASTBEE_ENABLE_MICRO_ROS', 'microRos', '#endif'].join('\n');
    let result = spawnSync('g++', args, { input, encoding: 'utf8' });
    if (result.error?.code === 'ENOENT') result = spawnSync('clang++', args, { input, encoding: 'utf8' });
    if (result.error) throw result.error;
    if (result.status !== 0) throw new Error(result.stderr);
    const [, declarations, budgets, optional] = result.stdout.split(/BEGIN_REGISTRY|BEGIN_BUDGET|BEGIN_OPTIONAL/);
    return { declarations, budgets, optional: optional.trim().split(/\s+/).filter(Boolean) };
}

// Accept only the explicit bool forms used in FeatureMeta. Never evaluate C++
// as JavaScript or silently treat an unknown macro as disabled.
function compiled(expression) {
    if (expression === 'true' || expression === 'false') return expression === 'true';
    const parts = expression.replace(/[()\s]/g, '').split('&&');
    if (parts.some(part => !/^[01]!=0$/.test(part))) throw new Error('Unexpected compiled field: ' + expression);
    return parts.every(part => part === '1!=0');
}

function validate({ declarations, budgets }) {
    const features = new Map();
    const thresholds = new Map();
    const add = (table, key, value) => {
        if (table.has(key)) throw new Error('Duplicate ' + (table === features ? 'feature ' : 'budget ') + key);
        if (table === features && table.size >= capacity) throw new Error('Feature capacity exceeded at ' + key);
        table.set(key, value);
    };
    const declaration = /registerFeature\(\s*(?:FeatureMeta\s*)?\{([^{}]*)\}\s*\);/g;
    for (const [, body] of declarations.matchAll(declaration)) {
        // A comma in a quoted hardware description is not a field separator.
        const fields = body.match(/(?:"(?:\\.|[^"\\])*"|[^,"])+/g).map(field => field.trim());
        const key = JSON.parse(fields[0]);
        if (fields.length < 10 || fields.length > 12 || !/^\d+$/.test(fields[9]) ||
            fields.slice(10).some(flag => !/^(true|false)$/.test(flag))) {
            throw new Error('Unexpected runtime feature declaration: ' + key);
        }
        add(features, key, {
            parent: fields[8] === 'nullptr' ? null : JSON.parse(fields[8]),
            threshold: compiled(fields[5]) ? Number(fields[9]) : 0
        });
    }
    if (features.size !== (declarations.match(/\bregisterFeature\b/g) || []).length || !features.size) {
        throw new Error('Unparsed feature registration');
    }
    const entry = /\{\s*"(\w+)",\s*(\d+)\s*\}\s*,/g;
    for (const [, key, value] of budgets.matchAll(entry)) add(thresholds, key, Number(value));
    if (!/^\s*\{\s*nullptr,\s*0\s*\}\s*$/.test(budgets.replace(entry, ''))) {
        throw new Error('Unparsed boot budget or invalid sentinel');
    }
    for (const [key, feature] of features) {
        const seen = new Set([key]);
        for (let parent = feature.parent; parent; parent = features.get(parent).parent) {
            if (!features.has(parent)) throw new Error('Missing parent ' + parent + ' for ' + key);
            if (seen.has(parent)) throw new Error('Dependency cycle at ' + parent);
            seen.add(parent);
        }
        if ((feature.threshold || undefined) !== thresholds.get(key)) throw new Error('Budget mismatch: ' + key);
    }
    for (const key of thresholds.keys()) {
        if (!features.has(key)) throw new Error('Unregistered boot budget: ' + key);
    }
    return [...features.keys()];
}

function check(name, flags) {
    try {
        const effective = preprocess(flags, name);
        const keys = validate(effective);
        // JSON member order is irrelevant. Snapshot bit order is checked by the host harness.
        const expected = [...factory, ...effective.optional];
        if (keys.length !== expected.length || expected.some(key => !keys.includes(key))) {
            throw new Error('Registry keys differ from factory: ' + keys);
        }
        console.log(name + ': ' + keys.length + '/' + capacity + ' feature slots, boot budgets aligned');
        return keys;
    } catch (error) {
        throw new Error(name + ': ' + error.message);
    }
}

if (require.main === module) {
    for (const env of [...official, ...development]) check(env, resolveBuildFlagsFromIni(ini, env).buildFlags);
    const env = 'esp32s3-F16R0';
    const trimmed = plan(ini, [env, '--off', 'modbus,rfid,ruleScript,logViewer,screenPanel']);
    check(env + ' (trimmed)', resolveBuildFlagsFromIni(trimmed.text, env).buildFlags);
    const radioEnv = 'esp32s3-F16R8';
    const base = plan(ini, [radioEnv, '--reset']).text;
    for (const key of ['wifiCsi', 'espNow']) {
        const radio = plan(base, [radioEnv, '--on', key]);
        const keys = check(radioEnv + ' (' + key + ')', resolveBuildFlagsFromIni(radio.text, radioEnv).buildFlags);
        if (!keys.includes(key) || keys.length !== factory.length + 1)
            throw new Error('Expected one custom radio feature slot: ' + key);
    }
    for (const [name, args, expected] of [
        ['preview', ['--on', 'robotPreview'], []],
        ['motion', ['--on', 'dcMotor,pcnt,pidControl,motorClosedLoop,chassis,odometry'], ['robot']],
        ['UDP', ['--robot-dev', '--on', 'microRos,microRosUdp,microRosScalar'], ['robot', 'microRos']],
        ['serial', ['--robot-dev', '--on', 'microRos,microRosSerial,microRosScalar'], ['robot', 'microRos']]
    ]) {
        const robot = plan(base, [radioEnv, ...args]);
        const keys = check(radioEnv + ' (' + name + ')', resolveBuildFlagsFromIni(robot.text, radioEnv).buildFlags);
        if (keys.slice(factory.length).join() !== expected.join())
            throw new Error('Unexpected robot slots for ' + name + ': ' + keys);
    }
}

module.exports = { check, validate, preprocess };
