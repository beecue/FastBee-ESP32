// Simulated data and transport only. The fake endpoint never forwards requests.
import { readFileSync } from 'node:fs';
import assert from 'node:assert/strict';
import { inspectSchemeEvidence } from '../../scripts/device-scheme.mjs';

const candidate = JSON.parse(readFileSync(new URL('../fixtures/mcp/official-schemes-v1.json', import.meta.url), 'utf8')).candidate;

export function source() {
    return { formatVersion: 1,
        board: { profileId: candidate.profileId, revision: candidate.revision,
            bindings: { ...candidate.bindings }, confirmed: true },
        instances: structuredClone(candidate.instances), intents: structuredClone(candidate.intents),
        evidence: { sourceOperationId: 'origin-only', observed: true, physicalConfirmed: true },
        observed: true, physicalConfirmed: true };
}

export function esp(id = 'board-a') {
    const revision = 'local-1';
    const io = [3, 4, 5];
    const drivers = [['sht30-i2c', 38, ['busPeripheralId', 'address']], ['dht11', 44, ['data']],
        ['ssd1306-i2c', 36, ['sda', 'scl']]].map(([driverId, peripheralType, names]) => ({
        driverId, version: 'v1', peripheralType,
        requiredSlots: names.map(slotId => ({ slotId, required: true,
            kind: slotId === 'address' ? 'ADDRESS' : slotId === 'busPeripheralId' ? 'BUS' : 'GPIO' }))
    }));
    return { id, product: 'esp32', revision, online: true,
        mcp: { success: true, revision, schemaVersion: 1, compiled: true, runtimeAvailable: true,
            limits: { maxOperations: 8, maxApplyBodyBytes: 32768, maxSnapshotResultBytes: 65536 },
            sections: Object.fromEntries(['peripherals', 'periphExec'].map(key => [key, { schemaVersion: 1,
                readOnly: false, preflightAdapter: key + '.preflight.v1', readbackAdapter: key + '.readback.v1' }])) },
        connector: { configRevision: revision, peripheralCatalog: {
            hardware: { maxGpio: 21, inputPins: io, outputPins: io, reservedPins: [] },
            data: { sensors: drivers.map(d => ({ value: d.peripheralType, implemented: true, configurable: true })) } } },
        hardware: { drivers, intents: ['sample', 'sample_and_display', 'threshold_alarm'] },
        inventory: { peripherals: [{ id: 'local_bus', type: 2, enabled: true, params: { isMaster: true } }],
            freePins: io, rules: [] },
        binding: { targetId: id, revision, sourceInstanceId: 'climate',
            instances: [{ instanceId: 'climate', driverId: 'sht30-i2c',
                bindings: { busPeripheralId: 'local_bus', address: '69' } }] } };
}

export function history() {
    const target = esp();
    target.hardware.deviceId = target.id;
    target.connector.executionCatalogAvailable = true;
    target.connector.mcpConfigBridge = true;
    const scope = { kind: 'personal', active: true, expiresAt: Date.now() + 60000, deviceId: target.id };
    const doc = source();
    const link = { deviceId: target.id, draftId: 'simulated-draft', draftHash: 'c'.repeat(64),
        operationId: 'cloud-1', deviceOperationId: 'local-1' };
    const validation = { draftId: link.draftId, currentRevision: target.revision, allowed: true, deletionImpacts: [] };
    const input = { id: 'climate', name: 'climate', type: 38, enabled: false, pins: [],
        params: { driver: 'SHT30', mode: 0, frequency: 100000, sensorType: 0, sampleInterval: 10000,
            busPeripheralId: 'local_bus', address: 69 } };
    const rule = { id: 'sample_climate', name: 'sample_climate', enabled: false, protocolType: 0,
        scriptContent: '', reportAfterExec: false, execMode: 0,
        triggers: [{ triggerType: 5, timerMode: 0, intervalSec: 30 }],
        actions: ['temperature', 'humidity'].map((key, index) => ({
            actionType: 19, targetPeriphId: 'climate', execMode: 0, useReceivedValue: false, syncDelayMs: 0,
            actionValue: JSON.stringify({ periphId: 'climate', channelField: key, dataField: 'air_' + key,
                sensorCategory: 'configured', sensorLabel: index ? '相对湿度' : '空气温度',
                unit: index ? '%RH' : '°C', decimalPlaces: 1, min: index ? 0 : -45,
                max: index ? 100 : 130, step: 0.1 })
        })) };
    const preview = { baseRevision: target.revision, draftId: link.draftId, draftHash: link.draftHash,
        deviceId: link.deviceId, deletionImpacts: [], canonicalDiff: [
            { section: 'peripherals', schemaVersion: 1, patch: { peripherals: [input] } },
            { section: 'periphExec', schemaVersion: 1, patch: { rules: [rule] } }
        ] };
    const operation = { kind: 'APPLY', draftId: link.draftId, state: 'SUCCEEDED', operationId: link.operationId,
        deviceOperationId: link.deviceOperationId, readback: true, readbackRequired: false, manualRecoveryRequired: false,
        steps: ['peripherals', 'periphExec'].map(section => ({ section, state: 'SUCCEEDED', accepted: true,
            persisted: true, readback: true, observed: false, physicalConfirmed: false, pendingRestart: true })) };
    const records = { link, validation, preview, operation };
    return { target, scope, doc, records, input, rule,
        inspect: () => inspectSchemeEvidence(doc, target, scope, records) };
}

export function simulatedTransport() {
    const h = history();
    const { target, doc, scope, records } = h;
    const { link, operation } = records;
    Object.assign(scope, { context: {}, canConfigure: true });
    const { busPeripheralId, ...base } = h.input.params;
    const profile = target.hardware.drivers[0];
    profile.channels = ['air_temperature', 'air_humidity'];
    profile.defaults = { ...base, address: 68, readings: h.rule.actions.map(action => {
        const { periphId, ...reading } = JSON.parse(action.actionValue);
        return reading;
    }) };
    const stored = { peripherals: { peripherals: structuredClone(target.inventory.peripherals) }, periphExec: { rules: [] } };
    const draft = { draftId: link.draftId, deviceId: target.id, baseRevision: target.revision,
        version: 0, operations: [], expiresAt: Date.now() + 60000, draftHash: link.draftHash };
    const mock = { ...h, stored, draft, calls: [], saves: 0, reviews: 0, challenges: 0, reads: 0 };
    const reply = (id, value) => Response.json({ jsonrpc: '2.0', id, result: { structuredContent: value } });
    let applyRpc;
    const window = {
        addEventListener() {}, dispatchEvent() {},
        async fetch(url, options) {
            assert.equal(url, 'https://scheme.invalid/mcp');
            const { id, method, params, result } = JSON.parse(options.body);
            if (method === 'initialize') return Response.json({ id, result: {} },
                { headers: { 'Mcp-Session-Id': 'simulated-only' } });
            if (method === 'notifications/initialized') return new Response(null, { status: 202 });
            if (result?.action === 'accept') {
                assert.equal(id, 'confirm-once');
                assert.equal(result.content.confirmationText, '确认应用');
                assert.equal(mock.saves, 0);
                mock.saves++;
                for (const entry of draft.operations) stored[entry.section] = structuredClone(entry.patch);
                if (mock.lost) throw new TypeError('simulated disconnection');
                return reply(applyRpc, { operationId: operation.operationId,
                    deviceOperationId: operation.deviceOperationId, state: 'ACCEPTED' });
            }
            const { name, arguments: args } = params;
            mock.calls.push(name);
            switch (name) {
            case 'get_device_config_section':
                assert.equal(args.deviceId, target.id);
                return reply(id, { section: args.section, deviceId: target.id, globalRevision: target.revision,
                    schemaVersion: '1', readOnly: false, revision: target.revision,
                    value: stored[args.section] });
            case 'create_config_draft':
                assert.deepEqual(args, { deviceId: target.id, baseRevision: target.revision });
                return reply(id, draft);
            case 'upsert_peripheral':
            case 'upsert_execution_rule': {
                assert.equal(args.expectedVersion, draft.version);
                assert.equal(args.draftId, draft.draftId);
                const section = args.rule ? 'periphExec' : 'peripherals';
                const key = args.rule ? 'rules' : 'peripherals';
                const item = args.rule ?? args.peripheral;
                assert.equal(item.enabled, false);
                const rows = [...stored[section][key], item].sort((a, b) => a.id < b.id ? -1 : 1);
                draft.operations.push({ section, schemaVersion: 1, patch: { [key]: rows } });
                draft.version++;
                if (mock.removeExisting) draft.operations[0].patch.peripherals.pop();
                return reply(id, draft);
            }
            case 'validate_configuration_draft':
                return reply(id, records.validation);
            case 'preview_configuration_draft': {
                const diff = structuredClone(draft.operations);
                diff[0].patch.peripherals = diff[0].patch.peripherals.filter(row => row.id === 'climate');
                if (mock.changed) diff[1].patch.rules[0].enabled = true;
                return reply(id, { ...records.preview, canonicalDiff: diff });
            }
            case 'apply_configuration_draft':
                assert.deepEqual(args, { draftId: draft.draftId });
                applyRpc = id;
                return Response.json({ id: 'confirm-once', method: 'elicitation/create', params: {
                    message: '模拟确认', requestedSchema: { properties: { confirmationText: { const: '确认应用' } } }
                } });
            case 'get_configuration_operation':
            case 'recover_configuration_operation':
                mock.reads++;
                assert.deepEqual(args, { operationId: link.operationId });
                return reply(id, { ...operation, draftId: mock.foreign ? 'foreign' : operation.draftId });
            default:
                throw new Error('Unexpected transport request');
            }
        }
    };

    return { mock, window };
}
