'use strict';

// Read-only selection over public examples. The result is a review document, never a device bundle.
const assert = require('node:assert/strict');
const crypto = require('node:crypto');
const fs = require('node:fs');
const path = require('node:path');
const { isDeepStrictEqual } = require('node:util');

const examples = path.join(__dirname, '..', 'docs', 'examples');
const sha = bytes => crypto.createHash('sha256').update(bytes).digest('hex');
const unique = items => [...new Set(items)];
const fields = (item, allowed) => {
    assert(item && typeof item === 'object' && !Array.isArray(item));
    for (const key of Object.keys(item)) assert(allowed.includes(key), 'unknown part field ' + key);
};

function loadParts(id, root = examples) {
    assert(/^[a-z][a-z0-9-]{0,63}$/.test(id), 'invalid board id');
    const pending = path.join(root, 'pending');
    const dir = path.join(pending, id);
    const read = name => {
        const file = path.join(dir, name);
        assert(fs.realpathSync(file) === path.join(fs.realpathSync(root), 'pending', id, name), 'unexpected file link');
        return fs.readFileSync(file);
    };
    const json = name => JSON.parse(read(name));
    const info = json('verification.json');
    const base = json('base.json');
    const extras = json('extensions.json');
    const manifest = json('manifest.json');
    assert(info.kind === 'board' && info.id === id && base.environment === info.environment);
    assert(/^[a-z][a-z0-9-]{0,63}$/.test(base.profileId));
    assert.equal(manifest.deploymentAllowed, false);
    for (const doc of [base, extras]) {
        assert(doc.schemaVersion === 1 && doc.boardId === id && doc.deploymentAllowed === false);
    }
    fields(extras, ['schemaVersion', 'boardId', 'deploymentAllowed', 'extensions']);
    const config = {};
    const names = fs.readdirSync(path.join(dir, 'config')).map(n => 'config/' + n).sort();
    assert.deepEqual(manifest.configuration.files.map(f => f.path).sort(), names, 'manifest file list');
    for (const entry of manifest.configuration.files) {
        const bytes = read(entry.path);
        assert(bytes.length === entry.bytes && sha(bytes) === entry.sha256, id + ' stale ' + entry.path);
        if (['peripherals', 'periph_exec', 'protocol', 'screen_panel'].includes(path.basename(entry.path, '.json'))) {
            config[path.basename(entry.path, '.json')] = JSON.parse(bytes);
        }
    }
    assert(extras.extensions.length > 0 && extras.extensions.length <= 8);
    const ids = extras.extensions.map(o => o.id);
    assert(ids.every(key => typeof key === 'string' && /^[a-z][a-z0-9-]*$/.test(key)) && unique(ids).length === ids.length);
    for (const part of extras.extensions) {
        assert((part.requires || []).every(dep => ids.includes(dep) && dep !== part.id), 'invalid dependency');
    }
    const counts = manifest.configuration.publicCounts;
    assert.equal(config.peripherals.peripherals.length, counts.peripherals);
    assert.equal(config.periph_exec.rules.length, counts.rules ?? counts.executionRules);
    return { id, base, extensions: extras.extensions, config };
}

function pick(rows, ids, key) {
    const list = ids || [];
    assert(Array.isArray(list) && list.length === unique(list).length, 'duplicate selection');
    const selected = rows.filter((row, i) => list.includes(key ? row[key] : i));
    assert.equal(selected.length, list.length, 'missing selection ' + list.join(','));
    return structuredClone(selected);
}

function panelPreview(panel, ids, peripherals, rules, devices, weather) {
    const result = structuredClone(panel);
    const peripheral = id => peripherals.find(p => p.id === id);
    assert(peripheral(result.displayRef), 'display missing');
    for (const page of result.pages) {
        page.cards = page.cards.filter(card => ids.includes(card.id));
        for (const card of page.cards) {
            if (card.kind === 'control') {
                card.requireConfirmation = true;
                if (card.controlRef.startsWith('motor.')) assert(devices.some(d => d.deviceType === 'motor'));
                else assert(rules.some(r => 'rule.' + r.id === card.controlRef));
            }
            if (card.kind === 'weather') assert(weather.includes(card.sourceRef.slice('weather.'.length)));
            if (card.sourceRef?.startsWith('sht30_')) assert(peripheral('sht30'));
        }
    }
    result.pages = result.pages.filter(page => page.cards.length);
    const found = result.pages.flatMap(p => p.cards.map(c => c.id));
    assert.deepEqual(found.sort(), [...ids].sort(), 'unresolved panel card');
    const settings = result.settings;
    settings.bottomNavPageIds = result.pages.map(p => p.id);
    assert(settings.bottomNavPageIds.includes(settings.homePageId));
    settings.allowSystemRestart = false;
    settings.touchBeepEnabled = false;
    return result;
}

// A subset must address the new task positions, not the old array indexes.
function remapPoll(action, selected) {
    const value = JSON.parse(action.actionValue);
    if (!value.poll) return;
    assert(!value.ctrl?.length && value.poll.every(Number.isInteger));
    value.poll = value.poll.filter(n => selected.includes(n)).map(n => selected.indexOf(n));
    assert(value.poll.length, 'poll without task');
    if (action.targetPeriphId?.startsWith('modbus-task:')) action.targetPeriphId = 'modbus-task:' + value.poll[0];
    action.actionValue = JSON.stringify(value);
}

function preview(parts, requested = []) {
    const { id, base, extensions, config } = parts;
    const chosen = pick(extensions, requested, 'id');
    const groups = [base, ...chosen];
    const select = field => groups.flatMap(g => g.select[field] || []);
    const additional = field => groups.flatMap(g => structuredClone(g.supplement?.[field] || []));
    for (const [i, g] of groups.entries()) {
        fields(g, ['title', 'features', 'select', 'supplement', 'evidence', 'limits', 'requires',
            ...(i ? ['id'] : ['schemaVersion', 'boardId', 'deploymentAllowed', 'profileId', 'environment'])]);
        fields(g.select, ['peripherals', 'rules', 'tasks', 'devices', 'cards', 'weather']);
        if (g.supplement) fields(g.supplement, ['peripherals', 'rules']);
        assert(g.title && g.limits && Array.isArray(g.features));
        for (const evidence of g.evidence || []) {
            fields(evidence, ['date', 'scope', 'reportSha256']);
            assert(evidence.scope && /^\d{4}-\d{2}-\d{2}$/.test(evidence.date));
            assert(/^[a-f0-9]{64}$/.test(evidence.reportSha256));
        }
        for (const dep of g.requires || []) assert(requested.includes(dep), 'requires ' + dep);
    }
    const peripherals = pick(config.peripherals.peripherals, select('peripherals'), 'id').concat(additional('peripherals'));
    const rules = pick(config.periph_exec.rules, select('rules'), 'id').concat(additional('rules'));
    const ids = peripherals.map(p => p.id);
    assert.equal(unique(ids).length, ids.length, 'duplicate peripheral');
    assert.equal(unique(rules.map(r => r.id)).length, rules.length, 'duplicate rule');
    const pins = peripherals.flatMap(p => p.pins);
    assert.equal(unique(pins).length, pins.length, 'pin collision');
    for (const item of peripherals) {
        if (item.params.busPeripheralId) {
            const bus = peripherals.find(p => p.type === 2 && p.id === item.params.busPeripheralId);
            assert(bus, 'missing I2C bus');
            const panel = peripherals.find(p => p.type === 56);
            if (panel) assert.deepEqual(bus.pins, [panel.params.pins.touchSda, panel.params.pins.touchScl]);
        }
    }
    const master = config.protocol.modbusRtu?.master;
    const taskIndexes = select('tasks').sort((a, b) => a - b);
    const tasks = pick(master?.tasks || [], taskIndexes);
    const devices = pick(master?.devices || [], select('devices'), 'sensorId');
    for (const device of devices) {
        delete device.motorCurrentPosition;
        delete device.motorLastPulse;
    }
    if (tasks.length || devices.length) assert(ids.includes(config.protocol.modbusRtu.peripheralId), 'missing RS485');
    assert(tasks.every(t => [3, 4].includes(t.functionCode)), 'non-read task');
    for (const rule of rules) {
        assert(!rule.scriptContent && rule.triggers.length && rule.actions.length);
        for (const t of rule.triggers) {
            if (t.triggerPeriphId && t.triggerType !== 0) assert(ids.includes(t.triggerPeriphId));
        }
        for (const a of rule.actions) {
            if (a.actionType === 18) {
                const value = JSON.parse(a.actionValue);
                if (value.ctrl?.length) assert(value.ctrl.every(c => devices[c.d]), 'missing control target');
                remapPoll(a, taskIndexes);
            }
            if (a.targetPeriphId?.startsWith('modbus:')) assert(devices[Number(a.targetPeriphId.slice(7))]);
            else if (a.targetPeriphId && !a.targetPeriphId.startsWith('modbus-task:')) assert(ids.includes(a.targetPeriphId));
            if (a.actionType === 19) assert.equal(JSON.parse(a.actionValue).periphId, a.targetPeriphId);
            if (a.actionType === 27) for (const m of a.actionValue.matchAll(/\$\{([^.}]+)\./g)) assert(ids.includes(m[1]));
        }
    }
    const weather = select('weather');
    pick(config.protocol.weatherSources || [], weather, 'id');
    const cards = select('cards');
    const panel = cards.length ? panelPreview(config.screen_panel.config, cards, peripherals, rules, devices, weather) : undefined;
    // Keep historic enabled flags in config/ only. This preview cannot arm any rule or output.
    for (const row of [...peripherals, ...rules, ...tasks, ...devices]) row.enabled = false;
    const result = {
        boardId: id, profileId: base.profileId, environment: base.environment, deploymentAllowed: false,
        selected: chosen.map(g => g.id), features: unique(groups.flatMap(g => g.features)),
        limits: groups.map(g => g.limits), peripherals, rules, tasks, devices, panel, weather
    };
    assert(!/"(?:[^"]*(?:password|secret|token|cookie|api[_-]?key|pairing|ssid|credential)|authCode|username|deviceId|userId|url)"\s*:/i.test(JSON.stringify(result)), 'private field');
    return result;
}

// Compare a preview with a local snapshot. Never guess whether a pin-sharing device can be replaced.
function compareExisting(plan, existing) {
    const reuse = [], review = [], missing = [];
    for (const kind of ['peripherals', 'rules']) {
        for (const item of plan[kind]) {
            const candidates = existing[kind].filter(old => old.id === item.id ||
                (kind === 'peripherals' && item.pins.some(pin => old.pins.includes(pin))));
            if (!candidates.length) missing.push(item.id);
            else if (candidates.length === 1 && isDeepStrictEqual(
                { ...candidates[0], enabled: false }, item)) reuse.push(item.id);
            else review.push(item.id);
        }
    }
    return { reuse, review, missing };
}

if (require.main === module) {
    const args = process.argv.slice(2);
    const compare = args[0] === '--compare';
    if (compare) args.shift();
    const [board, ...selected] = args;
    assert(board, 'node scripts/device-config-parts.js [--compare] <board> [extension ...]');
    const parts = loadParts(board);
    const plan = preview(parts, selected);
    const result = compare ? compareExisting(plan, {
        peripherals: parts.config.peripherals.peripherals, rules: parts.config.periph_exec.rules
    }) : plan;
    console.log(JSON.stringify(result, null, 2));
}

module.exports = { loadParts, preview, compareExisting };
