import { runInNewContext } from 'node:vm';
import { createSchemeSession, supportsSchemeReview } from '../../scripts/device-scheme-session.mjs';
import { test } from 'node:test';
import { esp, source, history, simulatedTransport } from './device_scheme_simulator.mjs';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { espCapabilities, inspectSchemeEvidence, preflightDevices } from '../../scripts/device-scheme.mjs';

const read = path => readFileSync(new URL('../../' + path, import.meta.url), 'utf8');
function edge() {
    const point = { function: 4, byteOrder: 0, scale: 0.1, offset: 0 };
    return { id: 'gateway-a', product: 'edge', revision: 'local-2', online: true,
        edge: { schemaVersion: 1, sectionVersions: { points: 1 }, points: true,
            mode: 'field', protocols: ['modbus-rtu'], limits: { points: 128 } },
        binding: { revision: 'local-2', targetId: 'gateway-a', sourceInstanceId: 'climate', stopped: true,
            protocolType: 'modbus-rtu', deviceId: 'meter_a', slaveAddr: 3, existingPointIds: [],
            mappings: { temperature: { ...point, registerAddr: 10, unit: '°C', dataType: 'int16' },
                humidity: { ...point, registerAddr: 11, unit: '%RH', dataType: 'uint16' } } } };
}

const plan = (target, doc = source()) =>
    preflightDevices(doc, [target], { kind: 'personal', deviceId: target.id })[0];

test('browser-only planner and existing firmware tools stay distinct', () => {
    const { tools } = JSON.parse(read('test/fixtures/mcp/device-ai-tools-v1.json'));
    const bridge = read('src/core/AiMcpToolBridge.cpp');
    const browser = read('web-src/modules/ai/ai-mcp-tools.js');
    const connector = read('web-src/modules/ai/ai-mcp-connector.js');
    for (const key of ['get_device_capabilities', 'validate_configuration_draft',
        'preview_configuration_draft', 'get_configuration_operation']) {
        assert.ok(tools[key] && bridge.includes('"' + key + '"') && browser.includes(key));
    }
    assert.deepEqual(tools.plan_hardware_configuration.required, ['baseRevision', 'board', 'instances', 'intents']);
    assert.match(browser, /plan_hardware_configuration: \['baseRevision', 'board', 'instances', 'intents'\]/);
    for (const name of ['preflight', 'apply', 'operation.read', 'readback']) {
        assert.ok(connector.includes("'device.config." + name + "'"));
    }
    assert.equal(tools.apply_configuration_draft, undefined);
});

test('source bindings and all source evidence stay behind', () => {
    const input = source();
    const result = plan(esp(), input);
    assert.equal(result.status, 'PLANNED');
    assert.equal(result.verified, false);
    assert.equal(result.batchApply, false);
    assert.deepEqual(result.draft.instances[0].bindings, { busPeripheralId: 'local_bus', address: '69' });
    assert.equal(result.draft.instances[0].confirmed, false);
    assert.equal(result.draft.board.confirmed, false);
    assert.equal(result.draft.verificationStatus, 'UNVERIFIED');
    assert.equal(result.draft.observed, false);
    assert.equal(result.draft.physicalConfirmed, false);
    assert.doesNotMatch(JSON.stringify(result), /origin-only|panel_i2c|touch-v4/);
    assert.deepEqual(input, source());
});

test('ESP32 to Edge Modbus and back preserves logical climate pair and interval only', () => {
    const projected = plan(edge()).draft;
    assert.deepEqual(projected.points.map(p => [p.id, p.unit, p.registerAddr, p.pollIntervalMs, p.enabled, p.writable]),
        [['climate_temperature', '°C', 10, 30000, false, false], ['climate_humidity', '%RH', 11, 30000, false, false]]);
    assert.deepEqual(projected.targets, ['edge']);
    const rebound = plan(esp(), projected);
    assert.deepEqual(rebound.draft.intents, source().intents);
    assert.doesNotMatch(JSON.stringify(rebound), /slaveAddr|registerAddr|meter_a|modbus-rtu/);
    const other = edge();
    other.edge.mode = 'fleet';
    other.binding.slaveAddr = 12;
    other.binding.mappings.temperature.registerAddr = 20;
    const point = plan(other, projected).draft.points[0];
    assert.equal(point.slaveAddr, 12);
    assert.equal(point.registerAddr, 20);
});

test('writable, stale, partial and ambiguous Modbus pairs cannot be converted', () => {
    for (const patch of [{ writable: true }, { enabled: true }, { unit: '°F' }, { pollIntervalMs: 5001 },
        { deadband: 1 }, { dataType: 'float' }, { registerAddr: 11 }, { slaveAddr: 100 }, { scale: 0 }]) {
        const doc = plan(edge()).draft;
        Object.assign(doc.points[0], patch);
        assert.throws(() => plan(esp(), doc), /UNSUPPORTED_POINT|POINT_CONFLICT/);
    }
    const target = edge();
    delete target.binding.mappings.humidity;
    assert.equal(plan(target).status, 'BLOCKED');
    const active = edge();
    active.binding.stopped = false;
    assert.equal(plan(active).reason, 'TARGET_CONFLICT');
});

test('threshold stays a display-only intent and GPIOs require separate local bindings', () => {
    const doc = source();
    Object.assign(doc.instances[0], { driverId: 'dht11', bindings: { data: '17' } });
    doc.instances.push({ instanceId: 'screen', driverId: 'ssd1306-i2c', driverVersion: 'v1', bindings: {} });
    Object.assign(doc.intents[0], { kind: 'threshold_alarm', displayInstanceId: 'screen', thresholdC: 25.5 });
    const board = esp();
    board.binding.instances = [{ instanceId: 'climate', driverId: 'dht11', bindings: { data: '3' } },
        { instanceId: 'screen', driverId: 'ssd1306-i2c', bindings: { sda: '4', scl: '5' } }];
    assert.deepEqual(plan(board, doc).draft.intents, doc.intents);
    assert.equal(plan(edge(), doc).reason, 'NO_EQUIVALENT_INTENT');
    board.connector.peripheralCatalog.hardware.reservedPins.push(4);
    assert.equal(plan(board, doc).reason, 'PIN_CONFLICT');
    board.binding.instances[1].bindings.sda = '3';
    assert.equal(plan(board, doc).reason, 'PIN_CONFLICT');
    doc.intents[0].thresholdC = 25.55;
    assert.throws(() => plan(board, doc), /INVALID_CONDITION/);
});

test('legacy, missing evidence and small or disabled firmware never offer batch apply', () => {
    assert.equal(espCapabilities().firmwareContract, null);
    assert.equal(espCapabilities().runtimeAvailable, null);
    const caps = espCapabilities(esp());
    assert.equal(caps.capabilityVersion, 1);
    assert.equal(caps.revision, caps.configRevision);
    assert.deepEqual(caps.capabilities.configBridge, {compiled:true, enabled:null, visible:null,
        authorized:null, driverReady:null, verified:null});
    assert.ok(Object.values(espCapabilities().capabilities).every(flags =>
        Object.values(flags).every(flag => flag === null)));
    assert.equal(caps.capabilities['sht30-i2c'].authorized, null);
    assert.equal(caps.batchApply, false);
    assert.ok(Object.values(caps.evidence).every(value => value === null));
    assert.deepEqual(caps.drivers[0].requiredBindings, ['busPeripheralId', 'address']);
    for (const change of [
        t => delete t.mcp, t => delete t.mcp.sections.periphExec, t => t.mcp.schemaVersion++,
        t => t.mcp.compiled = false, t => t.mcp.runtimeAvailable = false,
        t => t.mcp.limits.maxOperations = 1, t => t.mcp.limits.maxApplyBodyBytes = 10,
        t => t.hardware.drivers[0].version = 'v2', t => t.connector.peripheralCatalog.data.sensors[0].implemented = false,
        t => delete t.inventory, t => delete t.binding, t => t.binding.targetId = 'other',
        t => t.connector.configRevision = 'stale', t => t.binding.revision = 'old',
        t => t.inventory.rules.push('sample_climate'),
        t => t.inventory.peripherals.push({ id: 'existing', params: { busPeripheralId: 'local_bus', address: 69 } })
    ]) {
        const board = esp();
        change(board);
        const result = plan(board);
        assert.equal(result.status, 'BLOCKED', String(change));
        assert.equal(result.draft, undefined);
    }
});

test('unknown fields and versions reject the entire source before planning', () => {
    for (const change of [
        doc => doc.formatVersion++, doc => doc.board.bindings.authorization = 'forbidden',
        doc => doc.evidence.persisted = true, doc => doc.instances[0].driverId = 'modbus-environment',
        doc => doc.instances[0].overrides = { gpio: 1 }, doc => doc.intents[0].periodSeconds = 0,
        doc => doc.intents[0].kind = 'write', doc => doc.instances.push(structuredClone(doc.instances[0]))
    ]) {
        const doc = source();
        change(doc);
        assert.throws(() => plan(esp(), doc));
    }
});

test('personal scope never crosses targets and twenty isolated previews never issue receipts', () => {
    const boards = Array.from({ length: 20 }, (_, i) => esp('sim-' + i));
    const scope = { kind: 'enterprise', connectorEnabled: true, deviceIds: boards.slice(0, 19).map(b => b.id) };
    assert.throws(() => preflightDevices(source(), boards, { kind: 'personal', deviceId: boards[0].id }), /SCOPE_DENIED/);
    assert.throws(() => preflightDevices(source(), boards, { ...scope, connectorEnabled: false }), /SCOPE_DENIED/);
    assert.throws(() => preflightDevices(source(), [boards[0], boards[0]], scope), /INVALID_TARGETS/);
    boards[0].online = false;
    boards[1].mcp.schemaVersion = 0;
    boards[2].inventory.rules.push('sample_climate');
    const results = preflightDevices(source(), boards, scope);
    assert.equal(new Set(results.map(r => r.previewId)).size, 20);
    assert.ok(results.every(r => !r.verified && !r.batchApply && !r.operationId));
    assert.deepEqual(results.filter(r => !r.draft).map(r => r.reason),
        ['OFFLINE', 'UPGRADE_OR_ENABLE_REQUIRED', 'ID_CONFLICT', 'SCOPE_DENIED']);
});

test('comparison is read-only and distinguishes planning, preflight and independent device records', () => {
    const { inspect, target, scope, doc, records } = history();
    const before = structuredClone(records);
    const report = inspect();
    assert.equal(report.status, 'READBACK_CONSISTENT');
    assert.equal(report.batchApply, false);
    assert.equal(report.verified, false);
    assert.equal(report.pendingRestart, true);
    assert.deepEqual(report.reported, { accepted: true, persisted: true, readback: true,
        observed: false, physicalConfirmed: false });
    assert.deepEqual(before, records);
    assert.deepEqual(report, inspect());
    delete records.operation;
    assert.equal(inspect().status, 'UNKNOWN');
    delete records.link.operationId;
    delete records.link.deviceOperationId;
    assert.equal(inspect().status, 'PREFLIGHT_ONLY');
    assert.equal(inspectSchemeEvidence(doc, target, scope).status, 'PLANNED');
});

test('cross-target, inactive and downgraded evidence never becomes a matching receipt', () => {
    for (const change of [
        h => h.scope.active = false, h => h.scope.expiresAt = Date.now() - 1,
        h => h.scope.deviceId = 'other', h => h.target.hardware.deviceId = 'other',
        h => h.target.connector.executionCatalogAvailable = false, h => h.target.connector.mcpConfigBridge = false,
        h => h.records.validation.currentRevision = 'stale', h => h.records.link.draftHash = 'b'.repeat(64),
        h => h.records.validation.allowed = false, h => h.records.preview.deviceId = 'other',
        h => h.records.preview.deletionImpacts.push({ id: 'existing' }),
        h => h.records.preview.canonicalDiff.push({ section: 'protocol' }),
        h => h.input.enabled = true, h => h.input.params.address = 68, h => h.rule.enabled = true,
        h => h.rule.scriptContent = 'unexpected', h => h.rule.triggers[0].intervalSec++,
        h => h.rule.actions[0].actionType = 27, h => h.rule.actions[0].actionValue = 'invalid',
        h => h.rule.actions[1].actionValue = h.rule.actions[0].actionValue
    ]) {
        const h = history();
        change(h);
        assert.deepEqual(h.inspect(), { status: 'BLOCKED', batchApply: false, verified: false }, String(change));
    }
});

test('partial, missing, foreign and late replies stay unknown, without inferred observations', () => {
    for (const change of [
        op => op.operationId = 'other', op => op.deviceOperationId = 'other', op => op.draftId = 'other',
        op => op.kind = 'ROLLBACK', op => op.state = 'UNKNOWN', op => op.state = 'PARTIAL',
        op => op.readbackRequired = true, op => op.manualRecoveryRequired = true, op => op.steps.pop(),
        op => op.steps[1].section = 'peripherals', op => op.steps[1].state = 'FAILED',
        op => delete op.steps[0].accepted, op => op.steps[1].persisted = false, op => op.steps[0].readback = false
    ]) {
        const h = history();
        change(h.records.operation);
        assert.equal(h.inspect().status, 'UNKNOWN', String(change));
    }
    const h = history();
    delete h.records.operation.steps[1].observed;
    assert.equal(h.inspect().reported.observed, null);
    assert.equal(h.inspect().reported.physicalConfirmed, false);
});

test('ambiguous inventory and extra binding fields fail before planning', () => {
    const target = esp();
    target.inventory.peripherals.push({ id: 'local_bus', type: 1 });
    assert.equal(plan(target).reason, 'INVENTORY_REQUIRED');
    const injected = esp();
    injected.binding.instances[0].confirmed = true;
    assert.equal(plan(injected).reason, 'INVALID_FIELDS');
});

test('small, S3 and P4 snapshots honor reported resource limits, independent of model names', () => {
    const targets = ['ESP32', 'ESP32-S3', 'ESP32-P4'].map(chip => {
        const board = esp(chip);
        board.connector.peripheralCatalog.hardware.chip = chip;
        return board;
    });
    targets[0].mcp.limits.maxApplyBodyBytes = 64;
    targets[2].connector.peripheralCatalog.data.sensors[0].configurable = false;
    assert.deepEqual(targets.map(target => plan(target).status), ['BLOCKED', 'PLANNED', 'BLOCKED']);
    for (const board of targets) {
        board.mcp.limits.maxApplyBodyBytes = 32768;
        board.connector.peripheralCatalog.data.sensors[0].configurable = true;
        assert.equal(plan(board).status, 'PLANNED');
    }
});

// Run the real browser RPC/elicitation implementation against an in-memory transport.
// The VM has no network API except this exact, non-forwarding fixture.
function simulatedSession() {
    const { mock, window } = simulatedTransport();
    const { target, doc, scope, records: { link } } = mock;
    runInNewContext(read('web-src/modules/ai/ai-mcp-tools.js'), { window, TextEncoder, TextDecoder,
        AbortController, setTimeout, clearTimeout, CustomEvent, URL });
    const tools = window.FastBeeAiMcpTools;
    const session = createSchemeSession({
        bind(handler) {
            tools.configure({ cloudBase: 'https://scheme.invalid', oauthToken: globalThis.crypto.randomUUID(),
                getBaseRevision: () => target.revision, deviceId: target.id, confirm: handler });
            return tools;
        },
        access: () => scope,
        review(view) {
            mock.reviews++;
            assert.equal(view.targetId, target.id);
            return !mock.decline;
        },
        confirm(view) {
            mock.challenges++;
            assert.equal(view.draftHash, link.draftHash);
            if (mock.revoked) scope.active = false;
            if (mock.lateChange) mock.changed = true;
            return !mock.reject;
        }
    });
    return Object.assign(mock, { session, prepare: () => session.preview(doc, target) });
}

test('review requires a bound target, current inventory and matching section capabilities', () => {
    for (const change of [
        t => delete t.inventory, t => delete t.inventory.rules, t => delete t.inventory.freePins,
        t => t.inventory.peripherals.push({ id: 'local_bus' }), t => t.inventory.rules.push('a', 'a'),
        t => delete t.binding, t => t.binding.revision = 'old', t => t.binding.targetId = 'other',
        t => { t.id = t.hardware.deviceId = t.binding.targetId = ''; },
        t => t.binding.instances = [], t => t.binding.instances[0].instanceId = 'another',
        t => t.mcp.sections.periphExec.readOnly = true
    ]) {
        const { target } = simulatedSession();
        assert.equal(supportsSchemeReview(target), true);
        change(target);
        assert.equal(supportsSchemeReview(target), false, String(change));
    }
});

test('a partial inventory or an oversized section blocks before creating a draft', async () => {
    for (const change of [
        h => h.stored.peripherals.peripherals.push({ id: 'unlisted', type: 2 }),
        h => h.stored.periphExec.rules.push({ id: 'unlisted' }),
        h => {
            h.target.inventory.rules.push('a', 'b');
            h.stored.periphExec.rules.push({ id: 'a' }, { id: 'a' });
        },
        h => h.target.inventory.rules.push('disappeared'),
        h => h.target.inventory.peripherals.push({ id: 'disappeared', type: 2 }),
        h => h.target.mcp.limits.maxSnapshotResultBytes = 8
    ]) {
        const h = simulatedSession();
        change(h);
        const before = structuredClone(h.stored);
        await assert.rejects(h.prepare(), /BASELINE_CONFLICT|RESOURCE_LIMIT/);
        assert.equal(h.calls.includes('create_config_draft'), false);
        assert.deepEqual([h.saves, h.challenges], [0, 0]);
        assert.deepEqual(h.stored, before);
    }
});

test('single paired device uses the existing browser confirmation chain exactly once and reads both sections', async () => {
    const h = simulatedSession();
    const before = structuredClone(h.stored);
    const review = await h.prepare();
    assert.equal(review.status, 'READY');
    assert.equal(review.verified, false);
    assert.deepEqual(h.stored, before);
    review.changes[0].patch.peripherals[0].enabled = true;
    await assert.rejects(h.session.submit('unrelated'), /PREVIEW_REQUIRED/);
    const first = h.session.submit(review.previewId);
    await assert.rejects(h.session.submit(review.previewId), /PREVIEW_REQUIRED/);
    const result = await first;
    assert.equal(result.status, 'VERIFIED');
    assert.equal(result.operationId, 'cloud-1');
    assert.equal(result.deviceOperationId, 'local-1');
    assert.equal(result.observed, false);
    assert.equal(result.physicalConfirmed, false);
    assert.equal(result.pendingRestart, true);
    assert.deepEqual([h.reviews, h.challenges, h.saves, h.reads], [1, 1, 1, 1]);
    assert.deepEqual(h.stored.peripherals.peripherals[0], h.input);
    assert.deepEqual(h.stored.peripherals.peripherals[1], before.peripherals.peripherals[0]);
    const [rule] = h.stored.periphExec.rules;
    assert.equal(rule.enabled, false);
    assert.equal(rule.reportAfterExec, false);
    assert.equal(rule.triggers[0].intervalSec, 30);
    assert.deepEqual(rule.actions.map(action => action.actionType), [19, 19]);
    await assert.rejects(h.session.submit(review.previewId), /PREVIEW_REQUIRED/);
});

test('old, enterprise, unpaired, invalid or conflicting snapshots cannot reach confirmation', async () => {
    for (const change of [
        h => h.target.mcp.schemaVersion++, h => h.target.connector.executionCatalogAvailable = false,
        h => h.scope.kind = 'enterprise', h => h.scope.deviceId = 'other', h => h.scope.canConfigure = false,
        h => h.target.hardware.drivers[0].defaults.readings[0].unit = '°F',
        h => h.records.validation.allowed = false, h => h.draft.expiresAt = 1, h => h.removeExisting = true,
        h => h.stored.peripherals.peripherals.push(structuredClone(h.input)),
        h => h.stored.peripherals.peripherals[0].enabled = false,
        h => h.stored.periphExec.rules.push({ id: 'sample_climate', enabled: true })
    ]) {
        const h = simulatedSession();
        change(h);
        const before = structuredClone(h.stored);
        await assert.rejects(h.prepare(), /SCOPE_DENIED|UPGRADE_OR_ENABLE_REQUIRED|PREVIEW_ONLY|DRIVER_SCHEMA_MISMATCH|PREFLIGHT_FAILED|DRAFT_CONFLICT|BASELINE_CONFLICT|BINDING_CONFLICT/);
        assert.deepEqual(h.stored, before);
        assert.deepEqual([h.reviews, h.challenges, h.saves, h.reads], [0, 0, 0, 0]);
    }
});

test('review rejection, challenge rejection, cancellation, expiry, session rotation and drift leave storage unchanged', async () => {
    for (const change of [h => h.reject = true, h => h.decline = true, h => h.changed = true, h => h.lateChange = true,
        h => h.scope.expiresAt = 1, h => h.scope.context = {}, h => h.revoked = true, h => h.session.cancel()]) {
        const h = simulatedSession();
        const { previewId } = await h.prepare();
        const before = structuredClone(h.stored);
        change(h);
        await assert.rejects(h.session.submit(previewId), /CONFIRMATION_REJECTED|REVIEW_DECLINED|SCOPE_DENIED|PREVIEW_REQUIRED|DRAFT_CONFLICT/);
        assert.deepEqual(h.stored, before);
        assert.equal(h.saves, 0);
    }
});

test('missing reply after confirmation has no operation ID and never repeats the request', async () => {
    const h = simulatedSession();
    h.lost = true;
    const { previewId } = await h.prepare();
    assert.equal((await h.session.submit(previewId)).status, 'UNKNOWN');
    await assert.rejects(h.session.submit(previewId), /PREVIEW_REQUIRED/);
    await assert.rejects(h.session.readResult(), /NO_OPERATION/);
    assert.deepEqual([h.saves, h.reads], [1, 0]);
});

test('partial or unrelated receipts permit only read-only recovery on the original operation', async () => {
    const h = simulatedSession();
    h.foreign = true;
    const { previewId } = await h.prepare();
    assert.equal((await h.session.submit(previewId)).status, 'UNKNOWN');
    h.foreign = false;
    h.records.operation.steps[1].readback = false;
    assert.equal((await h.session.readResult()).status, 'UNKNOWN');
    h.records.operation.steps[1].readback = true;
    assert.equal((await h.session.readResult(true)).status, 'VERIFIED');
    assert.equal(h.calls.at(-1), 'recover_configuration_operation');
    assert.deepEqual([h.saves, h.reads], [1, 3]);
});

test('DHT11 sampling uses a newly selected GPIO and does not retain the former I2C address', async () => {
    const h = simulatedSession();
    Object.assign(h.doc.instances[0], { driverId: 'dht11', bindings: { data: '17' } });
    h.target.binding.instances = [{ instanceId: 'climate', driverId: 'dht11', bindings: { data: '4' } }];
    const profile = h.target.hardware.drivers[1];
    profile.channels = ['temperature', 'humidity'];
    profile.defaults = { readings: profile.channels.map((key, index) => ({
        channelField: key, sensorCategory: 'dht11', sensorLabel: key,
        unit: index ? '%RH' : '°C', dataField: key, decimalPlaces: 1
    })) };
    const { previewId } = await h.prepare();
    const result = await h.session.submit(previewId);
    assert.equal(result.verified, true);
    assert.deepEqual(h.stored.peripherals.peripherals[0], {
        name: 'climate', id: 'climate', type: 44, pins: [4], params: {}, enabled: false
    });
    assert.equal(h.saves, 1);
});

test('an unresolved operation stays local when authorization expires before the next read', async () => {
    const h = simulatedSession();
    h.records.operation.readbackRequired = true;
    const { previewId } = await h.prepare();
    assert.equal((await h.session.submit(previewId)).status, 'UNKNOWN');
    h.scope.active = false;
    assert.equal((await h.session.readResult(true)).status, 'UNKNOWN');
    assert.deepEqual([h.saves, h.reads], [1, 1]);
});
