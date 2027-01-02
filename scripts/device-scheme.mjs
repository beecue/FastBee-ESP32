// Offline only. No device transports, confirmation, write jobs or credential inputs.
const byteLength = text => new TextEncoder().encode(text).byteLength;

const profiles = new Map([
    ['sht30-i2c', { type: 38, slots: ['busPeripheralId', 'address'] }],
    ['dht11', { type: 44, slots: ['data'] }],
    ['ssd1306-i2c', { type: 36, slots: ['sda', 'scl'] }]
]);
const channels = ['temperature', 'humidity'];
const protocols = ['modbus-rtu', 'modbus-tcp', 'modbus-rtu-tcp'];
const inRange = (value, min, max) => Number.isInteger(value) && min <= value && value <= max;
const identifier = value => typeof value === 'string' && /^[\w-]{1,40}$/.test(value);
const edgeId = value => typeof value === 'string' && /^[\w-][\w.-]{0,63}$/.test(value);
const record = value => !!value && typeof value === 'object' && !Array.isArray(value);
const state = value => typeof value === 'boolean' ? value : null;

class SchemeError extends Error {}

function check(ok, code) {
    if (!ok) throw new SchemeError(code);
}

function fields(item, keys) {
    check(record(item) && Object.keys(item).every(key => keys.includes(key)), 'INVALID_FIELDS');
}

function limitsOf(limits) {
    const result = {};
    for (const key of ['maxOperations', 'maxApplyBodyBytes', 'maxSnapshotResultBytes']) {
        result[key] = Number.isSafeInteger(limits?.[key]) && limits[key] > 0 ? limits[key] : null;
    }
    return result;
}

// mcp from /api/mcp/capabilities, connector from the registration summary,
// hardware from list_hardware_profiles. None of these alone grants permission.
export function espCapabilities({ mcp, connector, hardware } = {}) {
    const catalog = connector?.peripheralCatalog?.data;
    const rows = record(catalog) ? Object.values(catalog).filter(Array.isArray).flat() : [];
    const drivers = [];
    for (const [driverId, spec] of profiles) {
        const matches = Array.isArray(hardware?.drivers)
            ? hardware.drivers.filter(d => d?.driverId === driverId && d.version === 'v1') : [];
        const [driver] = matches;
        if (matches.length !== 1 || driver.peripheralType !== spec.type ||
            !Array.isArray(driver.requiredSlots) || driver.requiredSlots.length !== spec.slots.length ||
            !spec.slots.every(key => driver.requiredSlots.some(s => s?.slotId === key &&
                s.kind === (key === 'address' ? 'ADDRESS' : key === 'busPeripheralId' ? 'BUS' : 'GPIO') && s.required === true))) continue;
        const entries = rows.filter(row => row?.value === spec.type);
        const row = entries.length === 1 ? entries[0] : null;
        drivers.push({
            driverId, driverVersion: 'v1', requiredBindings: [...spec.slots],
            implemented: state(row?.implemented), configurable: state(row?.configurable)
        });
    }
    const sections = ['peripherals', 'periphExec'].every(name => {
        const section = mcp?.sections?.[name];
        return section?.schemaVersion === 1 && section.readOnly === false &&
            section.preflightAdapter === name + '.preflight.v1' && section.readbackAdapter === name + '.readback.v1';
    });
    const revision = typeof mcp?.revision === 'string' && mcp.revision.length <= 128 ? mcp.revision : null;
    // The v1 descriptor is descriptive, never a grant. The configuration
    // bridge's availability does not establish driver readiness or wiring.
    const flag = (compiled, enabled = null) => ({
        compiled: state(compiled), enabled: state(enabled), visible: null, authorized: null,
        driverReady: null, verified: null
    });
    const capabilities = {
        configBridge: flag(mcp?.compiled, connector?.mcpConfigBridge),
        peripherals: flag(null), rules: flag(null)
    };
    for (const driver of drivers) capabilities[driver.driverId] = flag(driver.implemented);
    return {
        product: 'esp32', schemaVersion: 1, mode: 'offline', batchApply: false,
        capabilityVersion: 1, revision, capabilities,
        firmwareContract: mcp?.schemaVersion === 1 && sections ? 1 : null,
        compiled: state(mcp?.compiled), runtimeAvailable: state(mcp?.runtimeAvailable),
        configRevision: revision,
        limits: limitsOf(mcp?.limits), drivers,
        rebind: ['board', 'GPIO', 'I2C', 'SPI', 'slotId', 'Modbus'],
        evidence: { accepted: null, persisted: null, readback: null, observed: null, physicalConfirmed: null }
    };
}

function discardWiring(bindings) {
    if (bindings === undefined) return;
    fields(bindings, ['i2cSda', 'i2cScl', 'i2cBus', 'touchSda', 'touchScl', 'busPeripheralId', 'address',
        'data', 'sda', 'scl', 'slotId', 'slaveAddress']);
    check(Object.values(bindings).every(v => typeof v === 'string' && v.trim() && v.length <= 64), 'INVALID_BINDING');
}

function fromHardware(doc) {
    fields(doc, ['formatVersion', 'board', 'instances', 'intents', 'verificationStatus', 'evidence',
        'observed', 'physicalConfirmed']);
    check(doc.formatVersion === 1, 'UNSUPPORTED_VERSION');
    fields(doc.board, ['profileId', 'revision', 'bindings', 'confirmed']);
    check([doc.board.profileId, doc.board.revision].every(s => typeof s === 'string' && s.trim() &&
        s.length <= 64), 'INVALID_BOARD');
    for (const flag of [doc.board.confirmed, doc.observed, doc.physicalConfirmed, doc.evidence?.observed,
        doc.evidence?.physicalConfirmed]) check(flag === undefined || typeof flag === 'boolean', 'INVALID_EVIDENCE');
    check(doc.verificationStatus === undefined || doc.verificationStatus === 'UNVERIFIED', 'INVALID_EVIDENCE');
    discardWiring(doc.board.bindings);
    if (doc.evidence !== undefined) {
        fields(doc.evidence, ['sourceOperationId', 'observed', 'physicalConfirmed']);
        check(typeof doc.evidence.sourceOperationId === 'string' && doc.evidence.sourceOperationId.trim() &&
            doc.evidence.sourceOperationId.length <= 128, 'INVALID_EVIDENCE');
    }
    check(Array.isArray(doc.intents) && doc.intents.length === 1 && Array.isArray(doc.instances), 'UNSUPPORTED_INTENT');
    const [intent] = doc.intents;
    fields(intent, ['kind', 'sourceInstanceId', 'displayInstanceId', 'thresholdC', 'periodSeconds']);
    const { kind, sourceInstanceId: id, displayInstanceId: display, thresholdC, periodSeconds } = intent;
    check(['sample', 'sample_and_display', 'threshold_alarm'].includes(kind) && identifier(id) &&
        id.length <= 33 && inRange(periodSeconds, 5, 86400), 'UNSUPPORTED_INTENT');
    check(kind === 'sample' ? display === undefined : identifier(display) && display !== id, 'INVALID_DISPLAY');
    check(kind === 'threshold_alarm' ? typeof thresholdC === 'number' && thresholdC >= 0 && thresholdC <= 50 &&
        Number.isInteger(thresholdC * 10) : thresholdC === undefined, 'INVALID_CONDITION');
    check(doc.instances.length === (display ? 2 : 1), 'INSTANCE_CONFLICT');
    const seen = new Set();
    for (const row of doc.instances) {
        fields(row, ['instanceId', 'driverId', 'driverVersion', 'bindings', 'confirmed', 'overrides']);
        check(!seen.has(row.instanceId), 'INSTANCE_CONFLICT');
        seen.add(row.instanceId);
        check(row.driverVersion === 'v1' && (row.instanceId === id
            ? ['sht30-i2c', 'dht11'].includes(row.driverId)
            : row.instanceId === display && row.driverId === 'ssd1306-i2c'), 'UNSUPPORTED_DRIVER');
        if (row.overrides !== undefined) fields(row.overrides, []);
        check(row.confirmed === undefined || typeof row.confirmed === 'boolean', 'INVALID_EVIDENCE');
        discardWiring(row.bindings);
    }
    return { ...intent, driverId: doc.instances.find(row => row.instanceId === id).driverId };
}

function checkPoint(row, channel) {
    fields(row, ['id', 'name', 'deviceId', 'protocolType', 'dataType', 'slaveAddr', 'function', 'registerAddr',
        'byteOrder', 'scale', 'offset', 'unit', 'pollIntervalMs', 'deadband', 'scaleType', 'enabled', 'writable']);
    check(typeof row.name === 'string' && row.name.trim() && byteLength(row.name) <= 192 &&
        row.enabled === false && row.writable === false && edgeId(row.deviceId) &&
        protocols.includes(row.protocolType) && inRange(row.slaveAddr, 1, 247) &&
        [3, 4].includes(row.function) && inRange(row.registerAddr, 0, 65535) &&
        ['int16', 'uint16'].includes(row.dataType) && row.byteOrder === 0 &&
        Number.isFinite(row.scale) && row.scale !== 0 && Number.isFinite(row.offset) &&
        row.deadband === 0 && (row.scaleType === undefined || row.scaleType === 0) &&
        row.unit === (channel === 'temperature' ? '°C' : '%RH'), 'UNSUPPORTED_POINT');
}

function fromEdge(doc) {
    check(!Object.hasOwn(doc, 'review'), 'UPGRADE_REQUIRED');
    fields(doc, ['schemaVersion', 'version', 'schemeId', 'name', 'targets', 'peripherals', 'rules', 'points']);
    check(doc.schemaVersion === 1 && doc.version === 1 && Array.isArray(doc.targets) &&
        doc.targets.length === 1 && doc.targets[0] === 'edge', 'UNSUPPORTED_VERSION');
    check(edgeId(doc.schemeId) && typeof doc.name === 'string' && doc.name.trim() &&
        byteLength(doc.name) <= 192, 'INVALID_SCHEME');
    check([doc.peripherals, doc.rules].every(items => Array.isArray(items) && !items.length) &&
        Array.isArray(doc.points) && doc.points.length === 2, 'UNSUPPORTED_INTENT');
    const [temp, humidity] = channels.map(channel => {
        const row = doc.points.find(p => typeof p?.id === 'string' && p.id.endsWith('_' + channel));
        checkPoint(row, channel);
        return row;
    });
    const id = temp.id.slice(0, -'_temperature'.length);
    check(identifier(id) && id.length <= 33 && humidity.id === id + '_humidity' &&
        ['deviceId', 'protocolType', 'slaveAddr', 'pollIntervalMs'].every(key => humidity[key] === temp[key]) &&
        (temp.function !== humidity.function || temp.registerAddr !== humidity.registerAddr) &&
        inRange(temp.pollIntervalMs, 5000, 3600000) && temp.pollIntervalMs % 1000 === 0, 'POINT_CONFLICT');
    return { kind: 'sample', sourceInstanceId: id, periodSeconds: temp.pollIntervalMs / 1000 };
}

function toEdge(intent, target) {
    check(intent.kind === 'sample' && intent.periodSeconds <= 3600, 'NO_EQUIVALENT_INTENT');
    const { edge, binding } = target;
    check(edge?.schemaVersion === 1 && edge.sectionVersions?.points === 1 && edge.points === true &&
        ['field', 'fleet'].includes(edge.mode) && inRange(edge.limits?.points, 2, 128), 'UNSUPPORTED_CAPABILITY');
    const { sourceInstanceId: id } = intent;
    const { deviceId, protocolType, slaveAddr, mappings } = binding;
    check(binding.stopped === true && Array.isArray(edge.protocols) && edge.protocols.includes(protocolType) &&
        !(edge.mode === 'fleet' && protocolType === 'modbus-rtu-tcp'), 'TARGET_CONFLICT');
    check(Array.isArray(binding.existingPointIds) &&
        !channels.some(key => binding.existingPointIds.includes(id + '_' + key)), 'ID_CONFLICT');
    fields(mappings, channels);
    const points = channels.map(channel => {
        const mapping = mappings[channel];
        fields(mapping, ['registerAddr', 'function', 'unit', 'dataType', 'byteOrder', 'scale', 'offset']);
        const key = id + '_' + channel;
        return { id: key, name: key, protocolType, deviceId, slaveAddr, ...mapping,
            deadband: 0, pollIntervalMs: intent.periodSeconds * 1000, enabled: false, writable: false };
    });
    const doc = { schemaVersion: 1, version: 1, targets: ['edge'], schemeId: id, name: id,
        peripherals: [], rules: [], points };
    fromEdge(doc);
    return doc;
}

function toEsp(intent, target) {
    const { mcp, connector, hardware, binding, inventory } = target;
    const cap = espCapabilities(target);
    check(cap.firmwareContract === 1 && cap.compiled === true && cap.runtimeAvailable === true &&
        connector?.mcpConfigBridge !== false && mcp.success === true, 'UPGRADE_OR_ENABLE_REQUIRED');
    check(mcp.revision === target.revision && connector.configRevision === target.revision, 'REVISION_CONFLICT');
    check(hardware?.deviceId === undefined || hardware.deviceId === target.id, 'TARGET_CONFLICT');
    const { sourceInstanceId: id, displayInstanceId: display, driverId: sourceDriver, ...rest } = intent;
    check(Array.isArray(hardware?.intents) && hardware.intents.includes(intent.kind), 'UNSUPPORTED_INTENT');
    check(cap.limits.maxOperations >= (intent.kind === 'threshold_alarm' ? 5 : display ? 3 : 2) &&
        cap.limits.maxApplyBodyBytes !== null && cap.limits.maxSnapshotResultBytes !== null, 'RESOURCE_LIMIT');
    check(Array.isArray(inventory?.peripherals) && Array.isArray(inventory?.rules) &&
        Array.isArray(inventory?.freePins), 'INVENTORY_REQUIRED');
    const ids = [id, ...(display ? [display] : [])];
    const rules = ['sample_' + id];
    if (intent.kind === 'threshold_alarm') rules.push('high_' + id, 'normal_' + id);
    check(!inventory.peripherals.some(row => ids.includes(row.id)) &&
        !rules.some(rule => inventory.rules.includes(rule)), 'ID_CONFLICT');
    check(Array.isArray(binding.instances), 'BINDING_REQUIRED');
    for (const item of binding.instances) fields(item, ['instanceId', 'driverId', 'bindings']);
    check(inventory.peripherals.every(row => identifier(row?.id)) && inventory.rules.every(identifier) &&
        new Set(inventory.peripherals.map(row => row.id)).size === inventory.peripherals.length &&
        new Set(inventory.rules).size === inventory.rules.length, 'INVENTORY_REQUIRED');
    const pins = new Set();
    const instances = ids.map(instanceId => {
        const row = binding.instances?.find(item => item?.instanceId === instanceId);
        check(row && binding.instances.length === ids.length, 'BINDING_REQUIRED');
        const { driverId, bindings } = row;
        check(instanceId === id ? ['dht11', 'sht30-i2c'].includes(driverId) &&
            (!sourceDriver || sourceDriver === driverId) : driverId === 'ssd1306-i2c', 'DRIVER_MISMATCH');
        const driver = cap.drivers.find(entry => entry.driverId === driverId);
        check(driver?.implemented === true && driver.configurable === true, 'UNSUPPORTED_DRIVER');
        fields(bindings, driver.requiredBindings);
        if (driverId === 'sht30-i2c') {
            const { busPeripheralId: bus, address } = bindings;
            check(identifier(bus) && ['68', '69'].includes(address) &&
                inventory.peripherals.some(p => p.id === bus && p.type === 2 && p.enabled === true &&
                    p.params?.isMaster === true), 'BINDING_REQUIRED');
            check(!inventory.peripherals.some(p => p.params?.busPeripheralId === bus &&
                Number(p.params?.address) === Number(address)), 'ADDRESS_CONFLICT');
        } else {
            for (const slot of driver.requiredBindings) {
                const pin = Number(bindings[slot]);
                const io = connector.peripheralCatalog.hardware;
                check(inRange(pin, 0, 54) && bindings[slot] === String(pin) && !pins.has(pin) &&
                    inventory.freePins.includes(pin) && inRange(io?.maxGpio, pin, 54) &&
                    Array.isArray(io.reservedPins) && !io.reservedPins.includes(pin) &&
                    Array.isArray(io.inputPins) && io.inputPins.includes(pin) &&
                    Array.isArray(io.outputPins) && io.outputPins.includes(pin), 'PIN_CONFLICT');
                pins.add(pin);
            }
        }
        return { instanceId, driverId, driverVersion: 'v1', bindings: { ...bindings }, confirmed: false };
    });
    const draft = { formatVersion: 1, verificationStatus: 'UNVERIFIED',
        board: { profileId: 'custom', revision: 'user-confirmed', bindings: {}, confirmed: false },
        instances, intents: [{ ...rest, sourceInstanceId: id, ...(display ? { displayInstanceId: display } : {}) }],
        observed: false, physicalConfirmed: false };
    check(byteLength(JSON.stringify(draft)) <= cap.limits.maxApplyBodyBytes, 'RESOURCE_LIMIT');
    return draft;
}

export function readSchemeIntent(document) {
    check(record(document) && byteLength(JSON.stringify(document)) <= 262144, 'INVALID_SCHEME');
    return Object.hasOwn(document, 'formatVersion') ? fromHardware(document) : fromEdge(document);
}

// Caller supplies *local* target snapshots separately from the untrusted exchange document.
// IDs identify these previews only. They cannot be used as device operation receipts.
export function preflightDevices(document, targets, scope) {
    check(Array.isArray(targets) && inRange(targets.length, 1, 100), 'INVALID_TARGETS');
    check(scope?.kind === 'personal' ? targets.length === 1 && scope.deviceId === targets[0]?.id :
        scope?.kind === 'enterprise' && scope.connectorEnabled === true && Array.isArray(scope.deviceIds),
        'SCOPE_DENIED');
    const seen = new Set();
    for (const target of targets) {
        check(edgeId(target?.id) && !seen.has(target.id), 'INVALID_TARGETS');
        seen.add(target.id);
    }
    const intent = readSchemeIntent(document);
    return targets.map(target => {
        const base = { targetId: target.id, previewId: globalThis.crypto.randomUUID(), batchApply: false, verified: false };
        try {
            check(scope.kind === 'personal' || scope.deviceIds.includes(target.id), 'SCOPE_DENIED');
            check(target.online === true, 'OFFLINE');
            check(typeof target.revision === 'string' && target.revision.trim() &&
                target.revision.length <= 128, 'REVISION_REQUIRED');
            check(target.product === 'edge' || target.product === 'esp32', 'UNSUPPORTED_TARGET');
            const { binding } = target;
            check(binding && binding.targetId === target.id && binding.revision === target.revision &&
                binding.sourceInstanceId === intent.sourceInstanceId, 'BINDING_REQUIRED');
            const draft = target.product === 'edge' ? toEdge(intent, target) : toEsp(intent, target);
            return { ...base, status: 'PLANNED', draft };
        } catch (error) {
            return { ...base, status: 'BLOCKED', reason: error instanceof SchemeError ? error.message : 'INVALID_SNAPSHOT' };
        }
    });
}

// Pure consistency check for existing, redacted MCP records. No RPC, writes or credentials.
// The exchange document never supplies an operation ID, permission, or target observation.
const operationKey = value => typeof value === 'string' && /^[A-Za-z0-9-]{1,128}$/.test(value);
const evidenceFlags = ['accepted', 'persisted', 'readback', 'observed', 'physicalConfirmed'];
const expectedSections = ['peripherals', 'periphExec'];

function sampleDiffMatches(local, diff) {
    const [sensor] = local.instances;
    const [intent] = local.intents;
    if (intent.kind !== 'sample' || local.instances.length !== 1 || !Array.isArray(diff) || diff.length !== 2) return false;
    const rows = expectedSections.map((section, index) => {
        const op = diff.find(row => row?.section === section);
        fields(op, ['section', 'schemaVersion', 'patch']);
        const key = index === 0 ? 'peripherals' : 'rules';
        fields(op.patch, [key]);
        const items = op.patch[key];
        check(op.schemaVersion === 1 && Array.isArray(items) && items.length === 1 &&
            items[0]?.enabled === false, 'UNEXPECTED_DIFF');
        return items[0];
    });
    const [input, rule] = rows;
    const id = sensor.instanceId;
    const sht = sensor.driverId === 'sht30-i2c';
    fields(input, ['id', 'name', 'type', 'pins', 'params', 'enabled']);
    fields(input.params, sht ? ['driver', 'busPeripheralId', 'address', 'sensorType', 'sampleInterval',
        'mode', 'frequency'] : []);
    if (input.id !== id || input.name !== id || input.type !== profiles.get(sensor.driverId).type ||
        !Array.isArray(input.pins)) return false;
    if (sht ? input.pins.length !== 0 || input.params.driver !== 'SHT30' ||
        input.params.busPeripheralId !== sensor.bindings.busPeripheralId ||
        input.params.address !== Number(sensor.bindings.address) || input.params.sensorType !== 0 ||
        input.params.mode !== 0 || input.params.frequency !== 100000 || input.params.sampleInterval !== 10000 :
        input.pins.length !== 1 || input.pins[0] !== Number(sensor.bindings.data)) return false;
    fields(rule, ['id', 'name', 'enabled', 'triggers', 'actions', 'execMode', 'protocolType', 'scriptContent',
        'reportAfterExec']);
    if (rule.id !== 'sample_' + id || rule.name !== rule.id || rule.execMode !== 0 || rule.protocolType !== 0 ||
        rule.scriptContent !== '' || rule.reportAfterExec !== false ||
        !Array.isArray(rule.triggers) || rule.triggers.length !== 1 ||
        !Array.isArray(rule.actions) || rule.actions.length !== 2) return false;
    const [trigger] = rule.triggers;
    fields(trigger, ['triggerType', 'intervalSec', 'timerMode', 'triggerPeriphId', 'operatorType', 'compareValue',
        'timePoint', 'eventId', 'pollResponseTimeout', 'pollMaxRetries', 'pollInterPollDelay']);
    if (trigger.triggerType !== 5 || trigger.timerMode !== 0 || trigger.intervalSec !== intent.periodSeconds ||
        trigger.triggerPeriphId || trigger.operatorType || trigger.compareValue || trigger.timePoint || trigger.eventId) return false;
    return rule.actions.every((action, index) => {
        fields(action, ['actionType', 'actionValue', 'targetPeriphId', 'execMode', 'syncDelayMs', 'useReceivedValue']);
        check(action.actionType === 19 && action.targetPeriphId === id && action.execMode === 0 &&
            action.syncDelayMs === 0 && action.useReceivedValue === false && typeof action.actionValue === 'string' &&
            action.actionValue.length < 1024, 'UNEXPECTED_ACTION');
        const reading = JSON.parse(action.actionValue);
        fields(reading, ['channelField', 'sensorCategory', 'sensorLabel', 'unit', 'dataField', 'decimalPlaces',
            'min', 'max', 'step', 'periphId']);
        return reading.periphId === id && reading.channelField === channels[index] &&
            reading.dataField === (sht ? 'air_' : '') + channels[index] &&
            reading.sensorCategory === (sht ? 'configured' : 'dht11') &&
            reading.decimalPlaces === 1 && reading.unit === (index ? '%RH' : '°C') &&
            (sht ? reading.min === (index ? 0 : -45) && reading.max === (index ? 100 : 130) &&
                reading.step === 0.1 : reading.min === undefined && reading.max === undefined && reading.step === undefined);
    });
}

export function inspectSchemeEvidence(document, target, scope, records = {}) {
    const base = { status: 'UNKNOWN', verified: false, batchApply: false };
    const blocked = { ...base, status: 'BLOCKED' };
    try {
        const [plan] = preflightDevices(document, [target], scope);
        if (plan.status !== 'PLANNED' || target.product !== 'esp32' || scope.active !== true ||
            !Number.isSafeInteger(scope.expiresAt) || scope.expiresAt <= Date.now()) return blocked;
        const { validation, preview, operation, link } = records;
        if (!validation && !preview && !operation && !link) return { ...base, status: 'PLANNED' };
        if (target.hardware.deviceId !== target.id || target.connector.executionCatalogAvailable !== true ||
            target.connector.mcpConfigBridge !== true || link?.deviceId !== target.id ||
            !operationKey(link.draftId) || typeof link.draftHash !== 'string' || !/^[a-f0-9]{64}$/.test(link.draftHash) ||
            preview?.deviceId !== target.id || preview.draftId !== link.draftId || preview.draftHash !== link.draftHash ||
            validation?.draftId !== link.draftId || validation.allowed !== true ||
            validation.currentRevision !== target.revision || preview.baseRevision !== target.revision ||
            ![validation, preview].every(item => Array.isArray(item.deletionImpacts) && !item.deletionImpacts.length) ||
            !sampleDiffMatches(plan.draft, preview.canonicalDiff)) return blocked;
        if (!operation) return link.operationId == null ? { ...base, status: 'PREFLIGHT_ONLY' } : base;
        if (operation.kind !== 'APPLY' || operation.draftId !== link.draftId ||
            !operationKey(link.operationId) || operation.operationId !== link.operationId ||
            !operationKey(link.deviceOperationId) || operation.deviceOperationId !== link.deviceOperationId ||
            !Array.isArray(operation.steps) || operation.steps.length !== expectedSections.length ||
            !expectedSections.every(name => operation.steps.filter(s => s?.section === name).length === 1)) return base;
        const flags = Object.fromEntries(evidenceFlags.map(key => [key,
            operation.steps.every(step => typeof step[key] === 'boolean')
                ? operation.steps.every(step => step[key]) : null]));
        const consistent = operation.state === 'SUCCEEDED' && operation.steps.every(step => step.state === 'SUCCEEDED') &&
            operation.readback === true && operation.readbackRequired === false && operation.manualRecoveryRequired === false &&
            flags.accepted && flags.persisted && flags.readback;
        return { ...base, status: consistent ? 'READBACK_CONSISTENT' : 'UNKNOWN',
            operationId: link.operationId, deviceOperationId: link.deviceOperationId, reported: flags,
            pendingRestart: operation.steps.some(step => step.pendingRestart === true) };
    } catch {
        return blocked;
    }
}
