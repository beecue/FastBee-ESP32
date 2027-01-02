// Host-side adapter. Only an already paired, dedicated FastBeeAiMcpTools session can submit a draft.
import { espCapabilities, preflightDevices } from './device-scheme.mjs';

const inUse = new WeakSet();
const sections = ['peripherals', 'periphExec'];
const id = value => typeof value === 'string' && /^[A-Za-z0-9-]{1,128}$/.test(value);
const empty = items => Array.isArray(items) && !items.length;
const same = (a, b) => a === b || (!!a && !!b && typeof a === 'object' && typeof b === 'object' &&
    Array.isArray(a) === Array.isArray(b) && Object.keys(a).length === Object.keys(b).length &&
    Object.keys(a).every(key => Object.hasOwn(b, key) && same(a[key], b[key])));

function requireFact(ok, reason) {
    if (!ok) throw new Error(reason);
}

function validInventory(inventory) {
    if (!Array.isArray(inventory?.peripherals) || !Array.isArray(inventory.rules) ||
        !Array.isArray(inventory.freePins)) return false;
    const uniqueIds = ids => ids.every(value => typeof value === 'string' && /^[\w-]{1,40}$/.test(value)) &&
        new Set(ids).size === ids.length;
    return uniqueIds(inventory.peripherals.map(row => row?.id)) && uniqueIds(inventory.rules);
}

export function supportsSchemeReview(target) {
    const { mcp, hardware, connector, binding, inventory } = target ?? {};
    if (typeof target?.id !== 'string' || !target.id.trim() || !validInventory(inventory) ||
        !binding || binding.targetId !== target.id || binding.revision !== target.revision ||
        typeof binding.sourceInstanceId !== 'string' || !binding.sourceInstanceId ||
        !Array.isArray(binding.instances) || binding.instances.length !== 1 ||
        binding.instances[0]?.instanceId !== binding.sourceInstanceId) return false;
    const caps = espCapabilities(target ?? {});
    return target?.product === 'esp32' && target.online === true && hardware?.deviceId === target.id &&
        connector?.mcpConfigBridge === true && connector.executionCatalogAvailable === true &&
        typeof target.revision === 'string' && target.revision.trim().length > 0 &&
        connector.configRevision === target.revision && mcp?.revision === target.revision &&
        caps.firmwareContract === 1 && caps.compiled === true && caps.runtimeAvailable === true &&
        mcp.success === true && caps.limits.maxOperations >= 2 &&
        Object.values(caps.limits).every(value => value !== null) &&
        caps.drivers.some(driver => driver.driverId !== 'ssd1306-i2c' && driver.implemented && driver.configurable);
}

// Only known, disabled sampling. No script, output, publishing or enable operation.
function changes(draft, target) {
    const [sensor] = draft.instances;
    const [intent] = draft.intents;
    requireFact(intent.kind === 'sample' && draft.instances.length === 1, 'PREVIEW_ONLY');
    const { instanceId: name, driverId, bindings } = sensor;
    const sht = driverId === 'sht30-i2c';
    const profile = target.hardware.drivers.find(d => d.driverId === driverId && d.version === 'v1');
    const { readings, ...defaults } = profile.defaults ?? {};
    const fields = sht ? ['air_temperature', 'air_humidity'] : ['temperature', 'humidity'];
    requireFact(same(profile.channels, fields) && Array.isArray(readings) && readings.length === 2 &&
        same(defaults, sht ? { driver: 'SHT30', sensorType: 0, sampleInterval: 10000,
            address: 68, mode: 0, frequency: 100000 } : {}), 'DRIVER_SCHEMA_MISMATCH');
    const actions = readings.map((reading, index) => {
        const channel = index ? 'humidity' : 'temperature';
        const expected = { channelField: channel, sensorCategory: sht ? 'configured' : 'dht11',
            sensorLabel: sht ? (index ? '相对湿度' : '空气温度') : channel,
            unit: index ? '%RH' : '°C', dataField: fields[index], decimalPlaces: 1 };
        if (sht) Object.assign(expected, { min: index ? 0 : -45, max: index ? 100 : 130, step: 0.1 });
        requireFact(same(reading, expected), 'DRIVER_SCHEMA_MISMATCH');
        return { targetPeriphId: name, actionType: 19,
            actionValue: JSON.stringify({ ...expected, periphId: name }),
            useReceivedValue: false, syncDelayMs: 0, execMode: 0 };
    });
    const peripheral = { id: name, name, type: profile.peripheralType, enabled: false,
        pins: sht ? [] : [Number(bindings.data)],
        params: sht ? { ...defaults, address: Number(bindings.address), busPeripheralId: bindings.busPeripheralId } : {} };
    const ruleId = 'sample_' + name;
    const rule = { id: ruleId, name: ruleId, enabled: false, execMode: 0, protocolType: 0, scriptContent: '', reportAfterExec: false,
        triggers: [{ triggerType: 5, triggerPeriphId: '', operatorType: 0, compareValue: '', timerMode: 0,
            intervalSec: intent.periodSeconds, timePoint: '', eventId: '', pollResponseTimeout: 1000,
            pollMaxRetries: 2, pollInterPollDelay: 100 }], actions };
    return [{ section: 'peripherals', schemaVersion: 1, patch: { peripherals: [peripheral] } },
        { section: 'periphExec', schemaVersion: 1, patch: { rules: [rule] } }];
}

function evidence(view, draftId, operationId, deviceOperationId) {
    if (view?.draftId !== draftId || view.operationId !== operationId || view.kind !== 'APPLY' ||
        !id(view.deviceOperationId) || (deviceOperationId && deviceOperationId !== view.deviceOperationId) ||
        !Array.isArray(view.steps) || view.steps.length !== sections.length ||
        !sections.every(name => view.steps.filter(step => step?.section === name).length === 1)) return null;
    const all = key => view.steps.every(step => step[key] === true);
    const verified = view.state === 'SUCCEEDED' && view.readbackRequired === false && view.readback === true &&
        view.manualRecoveryRequired === false && view.steps.every(step => step.state === 'SUCCEEDED') &&
        all('accepted') && all('persisted') && all('readback');
    return { verified, deviceOperationId: view.deviceOperationId,
        accepted: all('accepted'), persisted: all('persisted'), readback: all('readback'),
        observed: all('observed'), physicalConfirmed: all('physicalConfirmed'),
        pendingRestart: view.steps.some(step => step.pendingRestart === true) };
}

// The caller supplies a fresh authorization view, never credentials. Its context is an opaque
// in-memory object unique to this user/tenant/pairing. Replace it on logout, lock or re-pair.
export function createSchemeSession({ bind, access, review, confirm }) {
    requireFact(typeof bind === 'function', 'UNSUPPORTED_SESSION');
    let phase = 'NEW';
    const tools = bind(confirmElicitation);
    requireFact(typeof tools?.callTrustedTool === 'function' && typeof tools.applyDraft === 'function' &&
        typeof tools.providerCatalog === 'function' && [access, review, confirm].every(fn => typeof fn === 'function'),
        'UNSUPPORTED_SESSION');
    let owner, targetId, revision, draftId, draftHash, expiresAt, delta, previewId;
    let operationId, deviceOperationId, challengeAccepted = false;

    function authorize() {
        const scope = access();
        requireFact(scope?.context && typeof scope.context === 'object' && owner === scope.context &&
            scope.active === true && scope.canConfigure === true && Number.isSafeInteger(scope.expiresAt) &&
            scope.expiresAt > Date.now() && tools.providerCatalog()?.deviceId === targetId &&
            scope.kind === 'personal' && scope.deviceId === targetId, 'SCOPE_DENIED');
        if (expiresAt && phase !== 'READING') requireFact(Date.now() < expiresAt, 'DRAFT_EXPIRED');
        return scope;
    }

    async function call(name, args) {
        authorize();
        const value = await tools.callTrustedTool(name, args);
        authorize();
        return value;
    }

    function matchingDraft(value) {
        return value?.deviceId === targetId && value.draftId === draftId && value.baseRevision === revision;
    }

    async function checkPreview() {
        const result = await call('preview_configuration_draft', { draftId });
        requireFact(matchingDraft(result) && result.draftHash === draftHash &&
            empty(result.deletionImpacts) && same(result.canonicalDiff, delta), 'DRAFT_CONFLICT');
        return result;
    }

    function summary() {
        return { targetId, draftId, previewId, draftHash, baseRevision: revision, expiresAt,
            changes: structuredClone(delta) };
    }

    async function preview(document, snapshot) {
        requireFact(phase === 'NEW' && !inUse.has(tools), 'SESSION_BUSY');
        inUse.add(tools);
        phase = 'PREPARING';
        try {
            const target = structuredClone(snapshot);
            targetId = target.id;
            owner = access()?.context;
            const [local] = preflightDevices(document, [target], authorize());
            requireFact(local.status === 'PLANNED', local.reason);
            requireFact(supportsSchemeReview(target), 'PREVIEW_ONLY');
            revision = target.revision;
            previewId = local.previewId;
            delta = changes(local.draft, target);
            // Compare with current device snapshots too. An incomplete local inventory must never turn
            // an insert into an update or remove another entry in a full-array replacement.
            const operations = structuredClone(delta);
            for (const op of operations) {
                const section = op.section;
                const key = section === 'peripherals' ? 'peripherals' : 'rules';
                const live = await call('get_device_config_section', { section });
                const rows = live?.value?.[key];
                // An incomplete host snapshot must not silently expand the set of rows to be saved.
                const known = new Set(key === 'peripherals'
                    ? target.inventory.peripherals.map(row => row.id) : target.inventory.rules);
                requireFact(live?.deviceId === targetId && live.section === section &&
                    live.globalRevision === revision && Array.isArray(rows) && Object.keys(live.value).length === 1 &&
                    rows.length === known.size && rows.every(row => known.has(row?.id) &&
                        row.id !== op.patch[key][0].id) && new Set(rows.map(row => row.id)).size === known.size,
                    'BASELINE_CONFLICT');
                requireFact(new TextEncoder().encode(JSON.stringify(live.value)).length <=
                    target.mcp.limits.maxSnapshotResultBytes, 'RESOURCE_LIMIT');
                if (target.connector.schemeReview) {
                    requireFact(live.schemaVersion === '1' && live.readOnly === false &&
                        same(rows, target.inventory.snapshot[section]), 'BASELINE_CONFLICT');
                }
                if (key === 'peripherals') {
                    const { busPeripheralId, address } = op.patch[key][0].params;
                    if (busPeripheralId) requireFact(rows.some(row => row.id === busPeripheralId &&
                        row.type === 2 && row.enabled === true && row.params?.isMaster === true) &&
                        !rows.some(row => row.params?.busPeripheralId === busPeripheralId &&
                            Number(row.params.address) === address), 'BINDING_CONFLICT');
                }
                op.patch[key] = [...rows, ...op.patch[key]].sort((a, b) => a.id < b.id ? -1 : a.id > b.id ? 1 : 0);
            }
            requireFact(new TextEncoder().encode(JSON.stringify(operations)).length <= target.mcp.limits.maxApplyBodyBytes,
                'RESOURCE_LIMIT');
            let draft = await call('create_config_draft', {});
            draftId = draft?.draftId;
            expiresAt = draft?.expiresAt;
            requireFact(id(draftId) && matchingDraft(draft) && draft.version === 0 && empty(draft.operations) &&
                Number.isSafeInteger(expiresAt) && expiresAt > Date.now(), 'DRAFT_CONFLICT');
            for (let i = 0; i < delta.length; ++i) {
                const args = { draftId, expectedVersion: draft.version };
                draft = i === 0
                    ? await call('upsert_peripheral', { ...args, peripheral: delta[0].patch.peripherals[0] })
                    : await call('upsert_execution_rule', { ...args, rule: delta[1].patch.rules[0] });
                requireFact(matchingDraft(draft) && draft.version === i + 1 &&
                    same(draft.operations, operations.slice(0, i + 1)), 'DRAFT_CONFLICT');
            }
            draftHash = draft.draftHash;
            requireFact(typeof draftHash === 'string' && /^[a-f0-9]{64}$/.test(draftHash), 'DRAFT_CONFLICT');
            const validation = await call('validate_configuration_draft', { draftId });
            requireFact(validation?.draftId === draftId && validation.currentRevision === revision &&
                validation.allowed === true && empty(validation.deletionImpacts), 'PREFLIGHT_FAILED');
            const checked = await checkPreview();
            phase = 'READY';
            return { ...summary(), status: phase, verified: false, pendingRestart: checked.pendingRestart === true };
        } catch (error) {
            phase = 'BLOCKED';
            inUse.delete(tools);
            throw error;
        }
    }

    // Bind this as the existing tools.configure({ confirm }) handler for this dedicated session.
    async function confirmElicitation(challenge) {
        if (phase !== 'SUBMITTING') return false;
        phase = 'CHALLENGE';
        authorize();
        if (await confirm({ ...summary(), message: challenge?.message, risk: challenge?.risk }) !== true) return false;
        authorize();
        if (phase !== 'CHALLENGE') return false;
        // The user may have kept the prompt open while another tab edited the draft.
        await checkPreview();
        authorize();
        if (phase !== 'CHALLENGE') return false;
        challengeAccepted = true;
        return true;
    }

    async function readResult(recover = false) {
        requireFact(phase === 'UNKNOWN' && id(operationId), 'NO_OPERATION');
        phase = 'READING';
        try {
            const name = recover ? 'recover_configuration_operation' : 'get_configuration_operation';
            const view = await call(name, { operationId });
            const proof = evidence(view, draftId, operationId, deviceOperationId);
            if (proof) deviceOperationId = proof.deviceOperationId;
            if (proof?.verified) inUse.delete(tools);
            phase = proof?.verified ? 'VERIFIED' : 'UNKNOWN';
            return { targetId, draftId, operationId, status: phase, verified: false, ...proof };
        } catch {
            phase = 'UNKNOWN';
            return { targetId, draftId, operationId, status: phase, verified: false };
        }
    }

    async function submit(key) {
        requireFact(phase === 'READY' && previewId === key, 'PREVIEW_REQUIRED');
        phase = 'REVIEW';
        try {
            authorize();
            if (await review(summary()) !== true) throw new Error('REVIEW_DECLINED');
            await checkPreview();
            authorize();
            phase = 'SUBMITTING';
            const result = await tools.applyDraft(draftId, { humanConfirmed: true });
            phase = 'UNKNOWN';
            if (!challengeAccepted || !id(result?.operationId) || (result.draftId && result.draftId !== draftId) ||
                (result.deviceOperationId != null && !id(result.deviceOperationId))) {
                return { targetId, draftId, status: phase, verified: false };
            }
            operationId = result.operationId;
            deviceOperationId = result.deviceOperationId;
            return await readResult();
        } catch (error) {
            if (challengeAccepted) {
                phase = 'UNKNOWN';
                return { targetId, draftId, status: phase, verified: false };
            }
            phase = 'BLOCKED';
            throw error;
        } finally {
            if (phase === 'BLOCKED') inUse.delete(tools);
        }
    }

    function cancel() {
        requireFact(phase === 'READY', 'PREVIEW_REQUIRED');
        phase = 'CANCELLED';
        inUse.delete(tools);
    }

    return Object.freeze({ preview, submit, cancel, confirmElicitation, readResult, status: () => phase });
}
