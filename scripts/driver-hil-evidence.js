'use strict';

// Offline only. A complete packet still requires independent human review.
// This module has no device transport and never edits the evidence ledger.
const crypto = require('node:crypto');
const fs = require('node:fs');
const path = require('node:path');
const { isDeepStrictEqual } = require('node:util');
const cases = require('./driver-hil-cases.json');

const hash = data => crypto.createHash('sha256').update(data).digest('hex');
const canonical = value => JSON.stringify(value, (_, item) => item && typeof item === 'object' && !Array.isArray(item)
    ? Object.fromEntries(Object.keys(item).sort().map(k => [k, item[k]])) : item);
const digest = data => hash(canonical(data));
const sha = x => typeof x === 'string' && /^[0-9a-f]{64}$/.test(x) && !/^0+$/.test(x);
const label = x => typeof x === 'string' && /^[A-Za-z0-9_.-]{1,96}$/.test(x);
const time = x => Number.isSafeInteger(x) && x > 0;
const stages = {physical:3, business:4, longTerm:5};
const outcomes = ['REJECTED','UNAVAILABLE','TIMEOUT','SUPPRESSED','SAFE_STOP','DEGRADED'];
const identityKeys = ['target','chip','environment','firmwareSha256','webSha256','revision',
    'driver','instance','channel','loadSha256'];
function check(ok, reason) {
    if (!ok) throw new Error(reason);
}
function shape(value, keys) {
    return !!value && typeof value === 'object' && !Array.isArray(value) &&
        Object.keys(value).length === keys.length && keys.every(k => Object.hasOwn(value,k));
}

function parsePacket(raw) {
    check(raw.length <= 256 * 1024, 'SIZE');
    return require('./driver-hil-soak').parseSoak(raw);
}

function readPacket(file, expectedHash) {
    check(typeof file === 'string' && !/^(?:[\\/]{2}|[a-z]+:\/\/)/i.test(file), 'LOCAL_FILE');
    const stat = fs.lstatSync(file);
    check(stat.isFile() && stat.size <= 256 * 1024, 'SIZE');
    const fd = fs.openSync(file,'r');
    try {
        const bytes = Buffer.alloc(stat.size+1);
        check(fs.readSync(fd,bytes,0,bytes.length,0)===stat.size,'INPUT_CHANGED');
        const raw = bytes.subarray(0,stat.size);
        if (expectedHash!==undefined)
            check(require('./generate-build-capabilities').hash(raw.toString('utf8'))===expectedHash,'FIELD_HASH');
        return parsePacket(raw);
    } finally {
        fs.closeSync(fd);
    }
}

function steps(id, level) {
    check(Object.hasOwn(cases,id) && [3,4,5].includes(level), 'DRIVER_LEVEL');
    const action = cases[id].modes.includes('D');
    return {
        identity:'B', safety:'B', backup:'C', ...(action ? {protection:'D'} : {}), diff:'C',
        ...(level >= 4 ? {web:'C',accepted:'C',persisted:'C',readback:'B',api:'B'} : {}),
        compiled:'B', enabled:'B', present:'B', initialized:'B',
        ...(action ? {commandAccepted:'D'} : {}),
        observed:'B', physicalConfirmed:action ? 'D' : 'B',
        ...(level >= 4 ? {rule:'B',communication:'B',fault:'E',isolation:'E',cleared:'E',
            recovery:'E',postRecovery:'B'} : {}),
        safeStop:action ? 'D' : 'B', restored:'C'
    };
}

function template(id, level, build) {
    const sequence = steps(id,level);
    const identity = Object.fromEntries(identityKeys.map(k=>[k,'']));
    identity.driver = id;
    identity.environment = build?.target || '';
    identity.chip = identity.environment.split('-')[0];
    return {
        version:2, origin:'NOT_RUN', level, identity, board:build?.board || '',
        boardRevision:'', configSha256:'', caseSha256:digest(cases[id]), session:'',
        baselineSha256:'', restoredSha256:'',
        permissions:Object.fromEntries([...new Set(Object.values(sequence))].map(mode=>
            [mode,{fromMs:null,untilMs:null,authorizationSha256:''}])),
        steps:Object.fromEntries(Object.entries(sequence).map(([name,mode])=>
            [name,{mode,atMs:null,scopeSha256:'',artifactSha256:'',status:'NOT_RUN'}])),
        measurement:{unit:'',criteriaSha256:'',tolerance:null,points:[[null,null],[null,null]]},
        ...(sequence.protection ? {action:{maxCommands:null,commandCount:null,unknownCount:null,
            unauthorizedCount:null,replayCount:null}} : {}),
        ...(level>=4 ? {fault:{expected:'',observed:'',maxRecoveryMs:null,peerFailures:null,
            unexpectedOutputs:null,staleReplays:null,beforeEventMs:null,afterEventMs:null,
            beforeEventSha256:'',afterEventSha256:''}} : {}),
        ...(level===5 ? {soakSha256:'',soakPlan:{protocol:'',maxIdleMs:null,maxAgeMs:null,
            queueTimeoutMs:null,queueLimit:null,maxRecoveryMs:null,intervalSeconds:[null,null,null],
            cycleTimeoutMs:null,expectedMenus:[]}} : {})
    };
}

// The same device label is insufficient. Include the sample, config, selected
// workload and the exact offline case in every separately captured record.
function scope(packet, builds) {
    const {identity:id,board,boardRevision,caseSha256,configSha256,session,level,origin} = packet;
    check(packet.version===2 && ['SIMULATION','FIELD'].includes(origin) && [3,4,5].includes(level), 'SOURCE');
    check(shape(id,identityKeys) && identityKeys.every(k=>k.endsWith('Sha256') ? sha(id[k]) : label(id[k])) &&
        label(boardRevision) && label(session) && sha(configSha256), 'IDENTITY');
    check(Object.hasOwn(cases,id.driver) && caseSha256===digest(cases[id.driver]), 'CASE_DRIFT');
    check(id.chip===id.environment.split('-')[0], 'CHIP');
    const match = builds.filter(b=>b.stage==='compiled' && b.exitCode===0 && b.target===id.environment &&
        b.board===board && b.appSha256===id.firmwareSha256 && b.drivers.includes(id.driver));
    check(match.length===1, 'APPLICATION_REQUIRED');
    const {measurement:m,permissions,baselineSha256,action,fault,soakPlan} = packet;
    const sequence = steps(id.driver,level);
    const blank = template(id.driver,level,match[0]);
    check(shape(packet,Object.keys(blank)) && sha(baselineSha256), 'SCHEMA');
    check(shape(permissions,[...new Set(Object.values(sequence))]), 'PERMISSIONS');
    const seen = new Set([id.firmwareSha256,id.webSha256,id.loadSha256,caseSha256,configSha256,baselineSha256]);
    function reference(value,reason='MISSING_OR_REUSED_PROOF') {
        check(sha(value) && !seen.has(value), reason);
        seen.add(value);
    }
    for (const p of Object.values(permissions)) {
        check(shape(p,['fromMs','untilMs','authorizationSha256']) &&
            time(p.fromMs) && time(p.untilMs) && p.fromMs<p.untilMs, 'PERMISSION_WINDOW');
        reference(p.authorizationSha256);
    }
    check(shape(m,Object.keys(blank.measurement)) &&
        typeof m.unit==='string' && /^[\p{L}\d%°µΩ²/._-]{1,24}$/u.test(m.unit) &&
        Number.isFinite(m.tolerance) && m.tolerance>=0 &&
        Array.isArray(m.points) && m.points.length>=2 && m.points.length<=128 &&
        m.points.every(p=>Array.isArray(p) && p.length===2 && Number.isFinite(p[0])), 'MEASUREMENT');
    reference(m.criteriaSha256);
    const targets = m.points.map(p=>p[0]);
    check(Math.max(...targets)-Math.min(...targets)>2*m.tolerance,'NO_DISTINCT_STIMULUS');
    if (blank.action)
        check(shape(action,Object.keys(blank.action)) && time(action.maxCommands),'ACTION_LIMIT');
    if (blank.fault)
        check(shape(fault,Object.keys(blank.fault)) && outcomes.includes(fault.expected) &&
            time(fault.maxRecoveryMs),'FAULT_PLAN');
    if (blank.soakPlan) {
        const {feasibleWindow} = require('./driver-hil-soak');
        check(shape(soakPlan,Object.keys(blank.soakPlan)) &&
            ['mqtt','modbus','both'].includes(soakPlan.protocol) &&
            !(id.driver==='MODBUS_RTU' && soakPlan.protocol==='mqtt') &&
            ['maxIdleMs','maxAgeMs','queueTimeoutMs','queueLimit','maxRecoveryMs','cycleTimeoutMs']
                .every(k=>time(soakPlan[k])) && soakPlan.maxIdleMs<=8*3600000 &&
            soakPlan.cycleTimeoutMs>=30000,'SOAK_PLAN');
        const {expectedMenus,intervalSeconds} = soakPlan;
        check(Array.isArray(expectedMenus) && expectedMenus.length<=64 && expectedMenus.every(label) &&
            new Set(expectedMenus).size===expectedMenus.length && expectedMenus.includes('dashboard') &&
            expectedMenus.includes('device') && Array.isArray(intervalSeconds) && intervalSeconds.length===3 &&
            intervalSeconds.every((n,i)=>feasibleWindow([8,24,72][i],n,soakPlan.maxIdleMs)),'SOAK_PLAN');
    }
    // Freeze the acceptance limits before any data is collected. A changed
    // permission, expected state or tolerance invalidates earlier observations.
    const scopeSha256 = digest({version:packet.version,id,board,boardRevision,caseSha256,configSha256,
        baselineSha256,session,origin,level,permissions,unit:m.unit,tolerance:m.tolerance,targets,
        criteriaSha256:m.criteriaSha256,maxCommands:action?.maxCommands,expected:fault?.expected,
        maxRecoveryMs:fault?.maxRecoveryMs,soakPlan});
    seen.add(scopeSha256);
    return {build:match[0],scopeSha256,reference,sequence};
}

function evaluatePacket(packet, builds) {
    return evaluateSteps(packet,scope(packet,builds));
}

function evaluateSteps(packet,{scopeSha256,reference,sequence}) {
    const {identity:id,level,measurement:m,permissions,action,fault} = packet;
    check(shape(packet.steps,Object.keys(sequence)), 'MISSING_STEP');
    let previous = 0;
    for (const [name,mode] of Object.entries(sequence)) {
        const row = packet.steps[name], p = permissions[mode];
        check(shape(row,['mode','atMs','scopeSha256','artifactSha256','status']) &&
            row.mode===mode && row.scopeSha256===scopeSha256 && row.status==='PASS', 'STEP_'+name);
        check(time(row.atMs) && row.atMs>=p.fromMs && row.atMs<p.untilMs &&
            row.atMs>previous && row.atMs<=Date.now(), 'TIMELINE_'+name);
        previous = row.atMs;
        reference(row.artifactSha256);
    }
    check(packet.restoredSha256===packet.baselineSha256,'RESTORE_MISMATCH');
    if (action) {
        check(time(action.commandCount) && action.commandCount<=action.maxCommands &&
            action.unknownCount===0 && action.unauthorizedCount===0 && action.replayCount===0,'ACTION_RESULT');
    }
    let recoveryMs;
    if (fault) {
        const s = packet.steps;
        check(fault.observed===fault.expected,'FAULT_OUTCOME');
        check(fault.peerFailures===0 && fault.unexpectedOutputs===0 && fault.staleReplays===0,'ISOLATION');
        check(time(fault.beforeEventMs) && fault.beforeEventMs>=s.physicalConfirmed.atMs &&
            fault.beforeEventMs<s.fault.atMs && time(fault.afterEventMs) &&
            fault.afterEventMs>s.cleared.atMs && fault.afterEventMs<=s.postRecovery.atMs,'STALE_RECOVERY');
        recoveryMs = Math.max(fault.afterEventMs,s.recovery.atMs)-s.cleared.atMs;
        check(recoveryMs<=fault.maxRecoveryMs,'RECOVERY_BUDGET');
        reference(fault.beforeEventSha256);
        reference(fault.afterEventSha256);
    }
    for (const pair of m.points) {
        check(Number.isFinite(pair[1]) &&
            Math.abs(pair[0]-pair[1])<=m.tolerance, 'OUT_OF_TOLERANCE');
    }
    if (level===5) reference(packet.soakSha256);
    return {preflight:'PASS',origin:packet.origin,driver:id.driver,requestedLevel:level,
        scopeSha256,packetSha256:digest(packet),stepCount:Object.keys(sequence).length,
        ...(fault ? {recoveryMs} : {}),
        physicalConfirmed:'NOT_RUN',business:'NOT_RUN',longTerm:'NOT_RUN'};
}

function soakBounds(packet, soak) {
    const {postRecovery,safeStop} = packet.steps;
    const {B,C,E} = packet.permissions;
    check(soak?.preflight==='PASS' && Array.isArray(soak.windows) &&
        isDeepStrictEqual(soak.windows.map(w=>w.hours),[8,24,72]),'SOAK_FAILED');
    const first = w=>Math.min(w.startedAtMs,w.firstWallMs,w.task.firstWallMs);
    const last = w=>Math.max(w.finishedAtMs,w.lastWallMs,w.task.lastWallMs);
    let previous = postRecovery.atMs;
    for (const w of soak.windows) {
        const start = first(w), end = last(w);
        check(time(start) && time(end) && start>previous && start>=B.fromMs && end<B.untilMs &&
            end-start>=w.hours*3600000 && end<safeStop.atMs, 'SOAK_TIMELINE');
        // The Web cycle includes explicit session login/logout, outside mode B.
        if (w.hours===8) check(start>=C.fromMs && end<C.untilMs,'WEB_PERMISSION');
        previous = end;
    }
    const {beforeWallMs,faultWallMs,recoveredWallMs} = soak.recovery;
    check([beforeWallMs,faultWallMs,recoveredWallMs].every(time) &&
        beforeWallMs>postRecovery.atMs && beforeWallMs<faultWallMs && faultWallMs<recoveredWallMs &&
        beforeWallMs>=E.fromMs && recoveredWallMs<E.untilMs && recoveredWallMs<safeStop.atMs &&
        soak.windows.every(w=>beforeWallMs>last(w) || recoveredWallMs<first(w)), 'RECOVERY_TIMELINE');
}

function report(packet, builds, soakFile) {
    return evaluateReport(packet,scope(packet,builds),soakFile);
}

function evaluateReport(packet, context, soakFile) {
    const result = evaluateSteps(packet,context);
    check((packet.level===5) === !!soakFile, 'SOAK_SCOPE');
    if (soakFile) {
        const {readSoak,evaluateSoak} = require('./driver-hil-soak');
        const data = readSoak(soakFile,packet.soakSha256);
        check(isDeepStrictEqual(data.identity,packet.identity),'SOAK_IDENTITY');
        check(data.scopeSha256===result.scopeSha256,'SOAK_SESSION');
        result.soak = evaluateSoak(data);
        const plan = packet.soakPlan;
        check(['protocol','maxIdleMs','maxAgeMs','queueTimeoutMs'].every(k=>data[k]===plan[k]) &&
            data.windows.every((w,i)=>w.queueLimit===plan.queueLimit &&
                w.report.intervalSeconds===plan.intervalSeconds[i]) &&
            data.windows[0].report.cycleTimeoutMs===plan.cycleTimeoutMs &&
            isDeepStrictEqual(data.windows[0].report.expectedMenus,plan.expectedMenus) &&
            data.recovery.maxRecoveryMs===plan.maxRecoveryMs,'SOAK_PLAN_DRIFT');
        const {beforeWallMs,faultWallMs,clearedWallMs,recoveredWallMs,before,fault,after} = data.recovery;
        for (const log of [...data.windows,data.recovery,before,fault,after]) context.reference(log.sourceSha256);
        result.soak.recovery = {beforeWallMs,faultWallMs,clearedWallMs,recoveredWallMs,
            recoveryMs:recoveredWallMs-clearedWallMs};
        soakBounds(packet,result.soak);
    }
    return result;
}

// An offline preflight must never mint a field receipt. Only a separately
// reviewed, sanitised packet can be submitted to the inventory by a reviewer.
function validateFieldReceipts(receipts, root) {
    const grouped = new Map();
    for (const r of receipts.filter(r=>Object.hasOwn(stages,r.stage))) {
        check(r.drivers.length===1 && /^docs\/driver-reliability\/field\/[\w-]+\.json$/.test(r.log),
            'FIELD_LOG_REQUIRED');
        const key = r.drivers[0];
        if (!grouped.has(key)) grouped.set(key,[]);
        grouped.get(key).push(r);
    }
    for (const [driver,rows] of grouped) {
        check(receipts.some(r=>r.stage==='simulation' && r.drivers.includes(driver)),'L2_REQUIRED');
        const file = path.join(root,rows[0].log);
        check(sha(rows[0].logSha256),'FIELD_HASH');
        const bundle = readPacket(file,rows[0].logSha256);
        const {packet,reviewSha256,preflight} = bundle;
        check(shape(bundle,['packet','reviewSha256','preflight']) && packet?.origin==='FIELD' &&
            packet.identity?.driver===driver && sha(reviewSha256), 'FIELD_REVIEW');
        const context = scope(packet,receipts);
        const {build,reference} = context;
        // L5 uses the anonymised numeric sidecar. A copied PASS summary is insufficient.
        const summary = evaluateReport(packet,context,packet.level===5 ? file.replace(/\.json$/,'.soak.json') : undefined);
        check(isDeepStrictEqual(preflight,summary),'FIELD_PREFLIGHT');
        // Reuse the original set of proofs, including the seven L5 sources.
        reference(summary.packetSha256);
        reference(digest(preflight));
        reference(reviewSha256,'FIELD_REVIEW');
        check(rows.length===packet.level-2 && rows.every((r,i)=>stages[r.stage]===i+3), 'FIELD_SEQUENCE');
        for (const r of rows) {
            check(stages[r.stage]<=packet.level && r.log===rows[0].log && r.logSha256===rows[0].logSha256 &&
                r.target===build.target && r.board===build.board && r.configuration===build.configuration &&
                r.inputSha256===build.inputSha256 && isDeepStrictEqual(r.inputs,build.inputs) &&
                r.scopeSha256===summary.scopeSha256, 'FIELD_MISMATCH');
        }
    }
}

module.exports = { template, scope, steps, evaluatePacket, report, validateFieldReceipts, readPacket, parsePacket, digest };
