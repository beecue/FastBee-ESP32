'use strict';

const assert = require('node:assert/strict');
const crypto = require('node:crypto');
const fs = require('node:fs');
const path = require('node:path');
const { loadParts, preview, compareExisting } = require('./device-config-parts');

const ids = rows => rows.map(r => r.id);
const cases = {
    'esp32c3-oled'(p, base) {
        const snapshot = p.base.supplement;
        assert.equal(crypto.createHash('sha256').update(JSON.stringify(snapshot)).digest('hex'),
            'd4d45a208f7dde6ccaf9dcc25da8a8ed55188e76aeb382f4c3d547c5d1fc942a');
        assert.deepEqual(ids(base.peripherals), ['dht11_1', 'oled']);
        assert.equal(base.peripherals[0].type, 44);
        assert.equal(base.rules[0].triggers[0].intervalSec, 10);
        assert.deepEqual(base.rules[0].actions.map(a => a.actionType), [19, 19, 27]);
        const old = { ...p.config.peripherals, ...p.config.periph_exec };
        assert.equal(old.rules[0].triggers[0].intervalSec, 60);
        assert.equal(old.peripherals[0].type, 38);
        assert(compareExisting(base, old).review.includes('dht11_1'));
        assert.deepEqual(compareExisting(base, snapshot).reuse, ['dht11_1', 'oled', 'sample_dht11_1']);
        assert.equal(preview(p, ['led']).rules.length, 3);
        const broken = structuredClone(p);
        broken.base.supplement.rules[0].actions[2].actionValue = '${dht11.temperature}';
        assert.throws(() => preview(broken));
        const collision = structuredClone(p);
        collision.base.supplement.peripherals[1].pins = [10, 6];
        assert.throws(() => preview(collision), /pin collision/);
        const privateInput = structuredClone(p);
        privateInput.base.supplement.peripherals[0].params.apiKey = 'test-only';
        assert.throws(() => preview(privateInput), /private field/);
    },
    'waveshare-s3-touch'(p, base) {
        assert.deepEqual(ids(base.peripherals), ['panel_display', 'panel_i2c', 'sht30']);
        const [screen, bus, sensor] = base.peripherals;
        assert.deepEqual([screen.params.touchBackend, screen.params.controlBackend, screen.params.bufferLines],
            ['gt911', 'ch32v003', 16]);
        assert.deepEqual(bus.pins, [15, 7]);
        assert.equal(sensor.params.address, 68);
        assert.equal(sensor.params.sampleInterval, 10000);
        assert.equal(base.rules[0].triggers[0].intervalSec, 8);
        assert.deepEqual(base.panel.settings.bottomNavPageIds, ['environment', 'trends']);
        assert.equal(base.panel.pages.flatMap(page => page.cards).length, 5);
        const motor = preview(p, ['bus', 'motor']);
        assert.deepEqual(motor.tasks.map(t => t.startAddress), [5, 7, 4, 10]);
        const actions = motor.rules.find(r => r.id === 'collect_motor').actions;
        assert.deepEqual(actions.map(a => JSON.parse(a.actionValue).poll[0]), [0, 1, 2, 3]);
        assert(!preview(p, ['bus', 'pm']).devices.length);
        const mismatch = structuredClone(p);
        mismatch.config.peripherals.peripherals.find(x => x.id === 'panel_i2c').pins = [5, 4];
        assert.throws(() => preview(mismatch));
    },
    'osptek-4-pro'(p, base) {
        assert.deepEqual(ids(base.peripherals), ['osptek_panel']);
        const panel = base.peripherals[0].params;
        assert.deepEqual([panel.rgbInitProfile, panel.touchBackend, panel.controlBackend],
            ['osptek_395_st7701s', 'ft6336u', 'pca9557']);
        assert.deepEqual(base.panel.settings.bottomNavPageIds, ['overview']);
        assert.equal(base.panel.settings.brightnessPercent, 34);
        assert.equal(base.panel.pages[0].cards.length, 3);
        const room = preview(p, ['room-sht30']);
        const [, bus, sensor] = room.peripherals;
        assert.deepEqual(bus.pins, [panel.pins.touchSda, panel.pins.touchScl]);
        assert.equal(sensor.params.address, 68);
        assert.equal(room.rules[0].triggers[0].intervalSec, 10);
        assert.deepEqual(room.rules[0].actions.map(a => JSON.parse(a.actionValue).dataField),
            ['room_sht_temperature', 'room_sht_humidity']);
        assert(!room.rules[0].reportAfterExec);
        assert(!room.features.includes('voiceChat'));
        assert.equal(preview(p, ['audio', 'voice']).devices.length, 0);
        assert.deepEqual(preview(p, ['motor']).peripherals[1].pins, [45, 13]);
        assert.deepEqual(preview(p, ids(p.extensions)).panel.settings.bottomNavPageIds, ['overview', 'voice', 'motor', 'home']);
    },
    'ecm50-a'(p, base) {
        assert.deepEqual(ids(base.peripherals), ['rs485']);
        assert.deepEqual(base.tasks.map(t => [t.slaveAddress, t.functionCode, t.startAddress, t.quantity]), [[5, 4, 0, 2]]);
        const poll = (result, index) => JSON.parse(result.rules[index].actions[0].actionValue).poll;
        assert.deepEqual(poll(base, 0), [0]);
        assert.equal(base.rules[0].actions[0].targetPeriphId, 'modbus-task:0');
        const leak = preview(p, ['leak']);
        assert.deepEqual(leak.tasks.map(t => t.slaveAddress), [1, 5]);
        assert.deepEqual(poll(leak, 0), [1]);
        assert.deepEqual(poll(leak, 1), [0]);
        const all = preview(p, ids(p.extensions));
        assert.equal(all.rules.length, 10);
        assert.deepEqual(poll(all, 1), [1, 2, 3, 4]);
        assert.equal(all.devices[0].ncMode, true);
        assert.equal(all.peripherals.find(v => v.id === 'do1').params.initialState, 0);
        assert.deepEqual(all.rules.find(r => r.id === 's3_photoelectric_relay_toggle').actions.map(a => a.targetPeriphId), ['do1']);
        assert.equal(all.rules.find(r => r.id === 's3_modbus_relay_nc_keep_off').triggers[0].intervalSec, 60);
        const missing = structuredClone(p);
        missing.base.select.tasks = [];
        assert.throws(() => preview(missing), /poll without task/);
    },
    'puzhong-esp32'(p, base) {
        assert.deepEqual(base.peripherals.map(x => x.pins[0]), [34, 14, 27, 26, 25]);
        assert.deepEqual(base.peripherals.map(x => x.type), [26, 13, 13, 13, 13]);
        assert.deepEqual(base.rules, []);
        for (const [group, key, count] of [['relay', 'key1', 1], ['buzzer', 'key2', 1], ['led', 'key4', 4]]) {
            const part = preview(p, [group, 'platform-' + group]);
            assert.equal(part.rules[0].triggers[0].triggerPeriphId, key);
            assert.equal(part.rules[1].triggers[0].triggerType, 0);
            assert.equal(part.peripherals.length, 5 + count);
        }
        const all = preview(p, ids(p.extensions));
        assert.equal(all.peripherals.length, 11);
        assert.equal(all.rules.length, 6);
    },
    'esp32c6-rgb'(p, base) {
        assert.equal(base.environment, 'esp32c6-F4R0');
        const lamp = base.peripherals[0];
        assert.equal(lamp.type, 45);
        assert.deepEqual(lamp.pins, [8]);
        assert.deepEqual(lamp.params, { count: 1, brightness: 128 });
        assert.deepEqual(ids(base.rules), ['exec_001']);
        assert.equal(base.rules[0].triggers[0].intervalSec, 5);
        assert.equal(base.rules[0].actions[0].actionValue, 'rainbow');
        assert.equal(preview(p, ['platform']).rules[1].triggers[0].triggerType, 0);
        assert.equal(p.config.protocol.mqtt.enabled, false);
        assert.equal(p.config.protocol.modbusRtu.enabled, false);
    },
    'waveshare-s3-relay-6ch'(p, base) {
        assert.equal(base.environment, 'esp32s3-F8R0');
        assert.deepEqual(ids(base.peripherals), ['rs485']);
        assert.deepEqual(base.peripherals[0].pins, [18, 17]);
        assert(!base.tasks.length && !base.rules.length);
        const sensor = preview(p, ['sensor']);
        assert.equal(sensor.devices.length, 0);
        assert.equal(sensor.tasks.length, 1);
        assert.equal(sensor.tasks[0].functionCode, 3);
        assert.deepEqual(sensor.tasks[0].mappings.map(m => m.scaleFactor), [0.1, 0.1]);
        [1, 2, 41, 42, 45, 46].forEach((gpio, i) => {
            const one = preview(p, ['ch' + (i + 1)]);
            const channel = one.peripherals.find(x => x.type === 12);
            assert.equal(one.peripherals.length, 2);
            assert.deepEqual(channel.pins, [gpio]);
            assert.equal(one.rules.length, 1);
            assert.equal(one.rules[0].actions[0].targetPeriphId, channel.id);
            assert.equal(one.rules[0].triggers[0].triggerPeriphId, channel.id);
        });
        const rgb = preview(p, ['rgb']).peripherals.find(v => v.type === 45);
        assert.deepEqual(rgb.pins, [38]);
        assert.equal(rgb.params.brightness, 64);
    }
};

function testBoard(id) {
    const p = loadParts(id);
    const base = preview(p);
    assert.equal(base.deploymentAllowed, false);
    assert(!base.devices.length && !base.weather.length);
    assert(!base.rules.some(r => r.triggers.some(t => t.triggerType === 0)));
    assert(!base.peripherals.some(x => [12, 17, 42].includes(x.type)));
    assert(!base.panel?.pages.some(page => page.cards.some(c => ['control', 'system'].includes(c.kind))));
    assert.throws(() => preview(p, ['unknown']));
    assert.throws(() => preview(p, [p.extensions[0].id, p.extensions[0].id]));
    const before = structuredClone(p);
    let ok = 0, refused = 0;
    for (let mask = 0; mask < 2 ** p.extensions.length; mask++) {
        const subset = p.extensions.filter((_, index) => mask & (1 << index));
        const keys = ids(subset);
        if (subset.some(e => e.requires?.some(dep => !keys.includes(dep)))) {
            assert.throws(() => preview(p, keys), /requires/);
            refused++;
            continue;
        }
        const result = preview(p, keys);
        assert.deepEqual(result, preview(p, keys.reverse()));
        for (const list of [result.peripherals, result.rules, result.devices, result.tasks]) {
            assert(list.every(r => r.enabled === false));
        }
        assert.equal(result.deploymentAllowed, false);
        assert(result.devices.every(d => !('motorCurrentPosition' in d) && !('motorLastPulse' in d)));
        if (result.panel) {
            assert.equal(result.panel.settings.allowSystemRestart, false);
            assert(result.panel.pages.flatMap(page => page.cards).every(c => c.kind !== 'control' || c.requireConfirmation));
        }
        ok++;
    }
    cases[id](p, base);
    assert.deepEqual(p, before);
    console.log(id + ' previews=' + ok + ' refusedMissingDependencies=' + refused);
}

assert.throws(() => loadParts('../pending'));
const pending = path.join(__dirname, '..', 'docs', 'examples', 'pending');
if (process.argv.length <= 2) {
    const boards = fs.readdirSync(pending).filter(id =>
        JSON.parse(fs.readFileSync(path.join(pending, id, 'verification.json'), 'utf8')).kind === 'board');
    assert.deepEqual(boards.sort(), Object.keys(cases).sort());
}
for (const id of process.argv.length > 2 ? process.argv.slice(2) : Object.keys(cases)) testBoard(id);
