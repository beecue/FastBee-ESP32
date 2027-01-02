'use strict';

// Offline review of a single anonymised driver instance. Never opens monitors,
// follows report paths, grants device access or issues an inventory receipt.
const fs = require('node:fs');
const crypto = require('node:crypto');
const ledger = require('../docs/driver-reliability/inventory-evidence.json');
const release = require('./device-stability-thresholds.json').presets.release;

const LIMIT = 32 * 1024 * 1024;
const HOUR = 3600000;
const MAX_SAMPLES = 25000;
const coverageFloor = (durationMs,intervalMs) => Math.ceil(durationMs*0.9/intervalMs);
const ID = ['target','chip','environment','firmwareSha256','webSha256','revision',
    'driver','instance','channel','loadSha256'];
const sha256 = value => crypto.createHash('sha256').update(value).digest('hex');
const hash = value => typeof value === 'string' && /^[0-9a-f]{64}$/.test(value) && !/^0+$/.test(value);
const label = value => typeof value === 'string' && /^[A-Za-z0-9_.-]{1,96}$/.test(value);
const uint = n => Number.isSafeInteger(n) && n >= 0;
const positive = n => uint(n) && n > 0;

class Blocked extends Error {}
function check(ok, code) {
    if (!ok) throw new Blocked(code);
}
function fields(obj, names) {
    check(obj && typeof obj === 'object' && !Array.isArray(obj) && Object.keys(obj).length === names.length &&
        names.every(k => Object.hasOwn(obj, k)), 'SCHEMA');
}

function identityDigest(identity) {
    fields(identity, ID);
    check(ID.every(k => k.endsWith('Sha256') ? hash(identity[k]) : label(identity[k])), 'IDENTITY');
    const { driver, environment, chip, firmwareSha256 } = identity;
    check(environment.split('-')[0] === chip && ledger.filter(b => b.stage === 'compiled' &&
        b.exitCode === 0 && b.target === environment && b.appSha256 === firmwareSha256 &&
        b.drivers.includes(driver)).length === 1, 'TARGET');
    return sha256(JSON.stringify(Object.fromEntries([...ID].sort().map(k => [k,identity[k]]))));
}

// Same percentile index and first/last 20% medians as fleet-stability-monitor.
function percentile(values, p) {
    const sorted = [...values].sort((a,b) => a-b);
    return sorted[Math.floor(sorted.length * p)];
}
function resource(rows, name, floor, limit, trendLimit = limit) {
    const values = rows.map(row => row[name]);
    check(values.every(v => uint(v) && v >= floor), 'RESOURCE');
    const span = Math.max(1, Math.floor(values.length * 0.2));
    const drop = Math.max(0, values[0] - values.at(-1));
    const trendDrop = percentile(values.slice(0, span), 0.5) - percentile(values.slice(-span), 0.5);
    check(drop <= limit && trendDrop <= trendLimit, 'RESOURCE_DROP');
    return { minimum:Math.min(...values), drop, trendDrop };
}

function memoryStats(samples, hasPsram, web) {
    const limits = hasPsram ? release.psramThresholds : release.thresholds;
    check(samples.length > 0 && samples.every(row => row.dram8Largest <= row.dram8Free), 'METRICS');
    const dram = resource(samples, 'dram8Free', limits.minHeapFreeBytes, limits.maxHeapFreeDropBytes,
        web ? 20000 : limits.maxHeapFreeDropBytes);
    const largest = resource(samples, 'dram8Largest', limits.minHeapMaxAllocBytes, limits.maxHeapMaxAllocDropBytes,
        web ? 12000 : limits.maxHeapMaxAllocDropBytes);
    let psram = null;
    if (hasPsram) {
        psram = resource(samples, 'psramFree', limits.minPsramFreeBytes, limits.maxPsramFreeDropBytes);
    } else check(samples.every(row => row.psramFree === null), 'PSRAM');
    return { dram, largest, psram };
}

const binding = ['runId','identitySha256','scopeSha256'];
const clocks = [...binding,'cycle','clockOrigin','sampleMs','sampleWallMs','bootId'];
const groups = [...clocks,'minimumBytes','d6Flags','complete'];
const incidentKeys = ['errors','retries','skipped','resets','watchdog','oom','leak','noMemory',
    'webGuard503','truncated','queueDrops','missingFeedback'];
const reportKeys = web => ['runId','startedAtMs','finishedAtMs','intervalSeconds','durationHoursActual',
    'durationHoursWallClock','cycles','exitCode',...(web ?
        ['ok','finalReport','snapshot','minDurationHours','expectedMenus','cycleTimeoutMs'] :
        ['status','readOnly','durationHoursRequested','durationComplete','coverageComplete','resumeCount'])];
const businessKeys = traffic => ['driverUpdates','rulesExecuted','physicalFeedback',...traffic];
const sampleKeys = (web,traffic) => [...clocks,'uptimeMs','dram8Free','dram8Largest','psramFree',
    'queueDepth','queueIn','queueOut','oldestQueuedAtMs','latencyMs','failures','faultInjected',
    'observedAt',...businessKeys(traffic),
    ...(web ? ['activeFree','activeLargest','beforeComplete','menusPassed','menuLatencyMs'] : [])];
const recoveryKeys = traffic => ['mode',...binding,'sourceSha256','beforeWallMs','faultWallMs',
    'clearedWallMs','recoveredWallMs','maxRecoveryMs','lossObserved','replayed','before','fault','after',...businessKeys(traffic)];
const observationKeys = traffic => [...binding,'sourceSha256','sampleWallMs','valueValid','observedAt',...businessKeys(traffic)];

// Null means unobserved. This form cannot pass preflight without measured data.
function soakTemplate() {
    const blank = names => Object.fromEntries(names.map(k => [k,null]));
    const traffic = ['mqtt','modbus'];
    const recovery = {...blank(recoveryKeys(traffic)), mode:'E'};
    for (const key of ['before','fault','after']) {
        recovery[key] = {...blank(observationKeys(traffic)), observedAt:key === 'fault' ? null : blank(businessKeys(traffic))};
    }
    return {
        identity:blank(ID), scopeSha256:null, protocol:null, maxIdleMs:null, maxAgeMs:null, queueTimeoutMs:null,
        windows:[8,24,72].map(hours => ({
            hours, scopeSha256:null, sourceSha256:null, runId:null, mode:'normal', report:blank(reportKeys(hours === 8)),
            incidents:blank(incidentKeys), queueLimit:null,
            samples:[{...blank(sampleKeys(hours === 8,traffic)), observedAt:blank(businessKeys(traffic))}],
            stack:[blank(groups)]
        })),
        recovery
    };
}

function bound(row, context) {
    return row && binding.every(k => row[k] === context[k]);
}

// A planned window must fit both the minimum sample density and the longest
// permissible business silence. This is a necessary bound, not a PASS.
function feasibleWindow(hours,seconds,maxIdleMs) {
    const web = hours===8;
    return positive(seconds) && seconds >= (web ? 15 : 5) && seconds <= (web ? 855 : 600) &&
        positive(maxIdleMs) && coverageFloor(hours*HOUR,seconds*1000) <= MAX_SAMPLES &&
        Math.ceil(hours*HOUR/maxIdleMs)+1 <= MAX_SAMPLES;
}

function continuous(rows, hours, context, minGap, maxGap) {
    check(Array.isArray(rows) && rows.length >= Math.ceil(hours * HOUR / maxGap) + 1 &&
        rows.length <= MAX_SAMPLES, 'COUNT');
    let previous;
    let maximumGapMs = 0;
    for (let index = 0; index < rows.length; index++) {
        const row = rows[index];
        check(bound(row,context) && row.cycle === index+1 && row.bootId === context.bootId, 'CONTINUITY');
        check(Number.isFinite(row.clockOrigin) && row.clockOrigin > 0 && row.clockOrigin === rows[0].clockOrigin &&
            uint(row.sampleWallMs) && row.sampleWallMs > 0 && row.sampleWallMs <= Date.now() &&
            Number.isFinite(row.sampleMs) && row.sampleMs >= 0, 'CLOCK');
        if (previous) {
            for (const key of ['sampleWallMs','sampleMs']) {
                const gap = row[key] - previous[key];
                check(gap > 0 && gap >= minGap && gap <= maxGap, 'GAP');
                maximumGapMs = Math.max(maximumGapMs, gap);
            }
        }
        // An offset of an entire configured sampling slot can conceal a missing cycle.
        check(Math.abs(row.clockOrigin + row.sampleMs - row.sampleWallMs) < context.intervalMs, 'CLOCK_SKEW');
        previous = row;
    }
    const firstWallMs = rows[0].sampleWallMs;
    const lastWallMs = rows.at(-1).sampleWallMs;
    const monotonicMs = Math.floor(rows.at(-1).sampleMs - rows[0].sampleMs);
    check(Math.min(monotonicMs, lastWallMs - firstWallMs) >= hours * HOUR, 'SHORT_WINDOW');
    return { count:rows.length, firstWallMs, lastWallMs, monotonicMs, maximumGapMs };
}

function schedule(report, hours, runId) {
    const web = hours === 8;
    fields(report, reportKeys(web));
    check(report.runId === runId && positive(report.intervalSeconds) &&
        report.intervalSeconds >= (web ? 15 : 5) && report.intervalSeconds <= (web ? 855 : 600), 'INTERVAL');
    const intervalMs = report.intervalSeconds * 1000;
    let maximum = 600000;
    if (web) {
        const timeout = report.cycleTimeoutMs;
        check(positive(timeout) && timeout >= 30000, 'INTERVAL');
        maximum = Math.min(855000, Math.max(intervalMs,timeout+15000)+timeout);
    }
    // Mirror scripts/lib/soak-evidence.mjs in addition to the monitor's hard gap.
    return {intervalMs, maxGap:Math.min(maximum,Math.max(90000,3*intervalMs))};
}

function monitor(report, hours, span, intervalMs, maxGap) {
    const {startedAtMs,finishedAtMs,durationHoursActual,durationHoursWallClock} = report;
    const actualMs = Math.round(durationHoursActual*HOUR);
    const wallMs = Math.round(durationHoursWallClock*HOUR);
    check(positive(startedAtMs) && positive(finishedAtMs) && finishedAtMs <= Date.now() &&
        startedAtMs <= span.firstWallMs && finishedAtMs >= span.lastWallMs &&
        span.firstWallMs-startedAtMs <= maxGap && finishedAtMs-span.lastWallMs <= maxGap &&
        Number.isFinite(durationHoursActual) && durationHoursActual >= hours &&
        Number.isFinite(durationHoursWallClock) && durationHoursWallClock >= hours &&
        actualMs >= span.monotonicMs && wallMs >= span.lastWallMs-span.firstWallMs &&
        Math.abs(wallMs-(finishedAtMs-startedAtMs)) < intervalMs &&
        Math.abs(wallMs-actualMs) < intervalMs, 'REPORT_DURATION');
    check(report.cycles === span.count && span.count >= coverageFloor(Math.max(wallMs,actualMs),intervalMs),
        'COVERAGE');
    if (hours === 8) {
        const menus = report.expectedMenus;
        check(report.ok === true && report.finalReport === true && report.snapshot === false &&
            report.exitCode === 0 && report.minDurationHours === hours && Array.isArray(menus) &&
            menus.length <= 64 && menus.every(label) && new Set(menus).size === menus.length &&
            menus.includes('dashboard') && menus.includes('device'), 'WEB_VERDICT');
    } else {
        check(report.status === 'completed' && report.readOnly === true && report.durationHoursRequested === hours &&
            report.durationComplete === true && report.coverageComplete === true && report.resumeCount === 0 &&
            report.exitCode === 0, 'MONITOR_VERDICT');
    }
}

function checkBusiness(row, prev, keys, limits, advanced) {
    fields(row.observedAt, keys);
    for (const key of keys) {
        check(uint(row[key]) && (!prev || row[key] >= prev[key]), 'COUNTERS');
        const stamp = row.observedAt[key];
        check(row[key] === 0 ? stamp === null : positive(stamp) && stamp <= row.sampleWallMs &&
            row.sampleWallMs-stamp <= limits.maxIdleMs &&
            (key !== 'driverUpdates' || row.sampleWallMs-stamp < limits.maxAgeMs), 'STALE');
        if (!prev) continue;
        const changed = row[key] > prev[key];
        check(changed ? stamp > prev.sampleWallMs : stamp === prev.observedAt[key], 'COUNTER_TIME');
        check(row.sampleWallMs - advanced[key].sampleWallMs <= limits.maxIdleMs &&
            row.sampleMs - advanced[key].sampleMs <= limits.maxIdleMs, 'NO_BUSINESS');
        if (changed) advanced[key] = row;
    }
}

function checkQueue(row, prev, limit, timeoutMs) {
    check(uint(row.queueDepth) && row.queueDepth <= limit && uint(row.queueIn) &&
        uint(row.queueOut) && row.queueIn-row.queueOut === row.queueDepth &&
        (!prev || (row.queueIn >= prev.queueIn && row.queueOut >= prev.queueOut)), 'QUEUE');
    const oldest = row.oldestQueuedAtMs;
    if (!row.queueDepth) return check(oldest === null, 'QUEUE_TIME');
    check(positive(oldest) && oldest <= row.sampleWallMs && row.sampleWallMs-oldest < timeoutMs, 'QUEUE_TIME');
    if (prev) {
        // Re-polling must not reset the age of pending entries.
        if (!prev.queueDepth) check(oldest > prev.sampleWallMs, 'QUEUE_TIME');
        else check(oldest >= prev.oldestQueuedAtMs &&
            (row.queueOut >= prev.queueIn || oldest <= prev.sampleWallMs) &&
            (row.queueOut > prev.queueOut || oldest === prev.oldestQueuedAtMs), 'QUEUE_TIME');
    }
}

function inspectWindow(window, hours, data, digest, traffic) {
    fields(window, ['hours','scopeSha256','sourceSha256','runId','mode','report','samples','stack','queueLimit','incidents']);
    const { samples, stack, report, queueLimit, incidents } = window;
    check(window.hours === hours && window.mode === 'normal' && hash(window.sourceSha256) &&
        window.scopeSha256 === data.scopeSha256 && label(window.runId) && positive(queueLimit), 'WINDOW');
    const hasPsram = !data.identity.environment.endsWith('R0');
    const web = hours === 8;
    fields(incidents, incidentKeys);
    check(Object.values(incidents).every(n => n === 0), 'INCIDENTS');
    const boot = samples?.[0]?.bootId;
    check(label(boot), 'BOOT');
    const {intervalMs,maxGap} = schedule(report,hours,window.runId);
    const context = { runId:window.runId, scopeSha256:data.scopeSha256, identitySha256:digest, bootId:boot, intervalMs };
    const span = continuous(samples, hours, context, 0, maxGap);
    monitor(report, hours, span, intervalMs, maxGap);
    const task = continuous(stack, hours, context, 300000, 600000);
    check(Math.abs(task.firstWallMs-span.firstWallMs) <= 600000 &&
        Math.abs(task.lastWallMs-span.lastWallMs) <= 600000, 'STACK_ALIGNMENT');
    for (const row of stack) {
        fields(row, groups);
        check(uint(row.minimumBytes) && row.minimumBytes >= 512 &&
            row.d6Flags === 0 && row.complete === true, 'STACK');
    }
    task.minimumBytes = Math.min(...stack.map(row => row.minimumBytes));
    const business = businessKeys(traffic);
    const advanced = Object.fromEntries(business.map(k => [k,samples[0]]));
    const names = sampleKeys(web,traffic);
    const first = samples[0], last = samples.at(-1);
    let prev;
    for (const row of samples) {
        fields(row, names);
        check(row.failures === 0 && row.faultInjected === false, 'NORMAL_LOAD');
        check(positive(row.uptimeMs) && (!prev || row.uptimeMs > prev.uptimeMs), 'RESTART');
        check(Math.abs((row.uptimeMs-first.uptimeMs)-(row.sampleMs-first.sampleMs)) < intervalMs, 'UPTIME_SKEW');
        checkQueue(row,prev,queueLimit,data.queueTimeoutMs);
        check(uint(row.latencyMs), 'METRICS');
        if (web) {
            check(row.beforeComplete === true && row.menusPassed === report.expectedMenus.length &&
                uint(row.menuLatencyMs) && uint(row.activeFree) && row.activeFree >= 20480 &&
                uint(row.activeLargest) && row.activeLargest >= 4096 && row.activeLargest <= row.activeFree, 'WEB');
        }
        checkBusiness(row,prev,business,data,advanced);
        prev = row;
    }
    check(last.queueDepth <= first.queueDepth && last.queueOut >= first.queueIn, 'QUEUE_GROWTH');
    check(business.every(k => last[k] > first[k]), 'NO_BUSINESS');
    const p95Ms = percentile(samples.map(row => row.latencyMs), 0.95);
    const limits = hasPsram ? release.psramThresholds : release.thresholds;
    check(p95Ms <= limits.maxP95LatencyMs && (!web || (p95Ms <= 5000 &&
        percentile(samples.map(row => row.menuLatencyMs), 0.95) <= 7000)), 'P95');
    const memory = memoryStats(samples, hasPsram, web);
    const progress = Object.fromEntries(business.map(k => [k,last[k]-first[k]]));
    return { hours,startedAtMs:report.startedAtMs,finishedAtMs:report.finishedAtMs,...span,task,p95Ms,
        ...memory,progress,peakQueue:Math.max(...samples.map(r=>r.queueDepth)),
        queueIn:last.queueIn-first.queueIn,queueOut:last.queueOut-first.queueOut };
}

function evaluateSoak(data) {
    fields(data, ['identity','scopeSha256','protocol','maxIdleMs','maxAgeMs','queueTimeoutMs','windows','recovery']);
    const { identity, windows, protocol, recovery, maxIdleMs, scopeSha256 } = data;
    const digest = identityDigest(identity);
    check(hash(scopeSha256), 'SCOPE');
    check(['mqtt','modbus','both'].includes(protocol) &&
        !(identity.driver === 'MODBUS_RTU' && protocol === 'mqtt'), 'PROTOCOL');
    const traffic = protocol === 'both' ? ['mqtt','modbus'] : [protocol];
    check(positive(maxIdleMs) && maxIdleMs <= 8*HOUR && positive(data.maxAgeMs) && positive(data.queueTimeoutMs), 'IDLE_LIMIT');
    check(Array.isArray(windows) && windows.length === 3, 'WINDOWS');
    const result = [8,24,72].map((h,i) => inspectWindow(windows[i], h, data, digest, traffic));
    check(new Set([...windows,recovery].map(w => w?.runId)).size === 4, 'REUSED_RUN');
    check(windows.every(w => w.queueLimit === windows[0].queueLimit), 'QUEUE_LIMIT');
    const starts = result.map(w => Math.min(w.startedAtMs,w.task.firstWallMs));
    const ends = result.map(w => Math.max(w.finishedAtMs,w.task.lastWallMs));
    check(ends[0] < starts[1] && ends[1] < starts[2], 'ORDER');
    checkRecovery(data,digest,traffic,starts,ends);
    return { preflight:'PASS',scopeSha256,windows:result,physicalConfirmed:'NOT_RUN',business:'NOT_RUN',longTerm:'NOT_RUN' };
}

function checkRecovery(data, digest, traffic, starts, ends) {
    const { recovery, windows } = data;
    fields(recovery, recoveryKeys(traffic));
    const { beforeWallMs, faultWallMs, clearedWallMs, recoveredWallMs, maxRecoveryMs, before, fault, after } = recovery;
    const keys = businessKeys(traffic);
    check(recovery.mode === 'E' && label(recovery.runId) && hash(recovery.sourceSha256) &&
        recovery.identitySha256 === digest && recovery.scopeSha256 === data.scopeSha256 &&
        [beforeWallMs,faultWallMs,clearedWallMs,recoveredWallMs,maxRecoveryMs].every(positive) &&
        beforeWallMs < faultWallMs && faultWallMs < clearedWallMs && clearedWallMs < recoveredWallMs &&
        recoveredWallMs <= Date.now() &&
        recovery.lossObserved === true && recovery.replayed === false &&
        keys.every(k => positive(recovery[k])), 'RECOVERY');
    check(recoveredWallMs-clearedWallMs <= maxRecoveryMs, 'RECOVERY_TIMEOUT');
    check(starts.every((start,i) => recoveredWallMs < start || beforeWallMs > ends[i]), 'OVERLAP');
    for (const [row,at] of [[before,beforeWallMs],[fault,faultWallMs],[after,recoveredWallMs]]) {
        fields(row,observationKeys(traffic));
        check(bound(row,recovery) && hash(row.sourceSha256) && row.sampleWallMs === at &&
            row.valueValid === (row !== fault), 'RECOVERY_RECORD');
        if (row === fault) {
            check(row.observedAt === null && keys.every(k => row[k] === before[k]), 'FALSE_SUCCESS');
        } else {
            checkBusiness(row,null,keys,data);
            check(keys.every(k => positive(row[k])), 'BASELINE');
        }
    }
    check(faultWallMs-before.observedAt.driverUpdates < data.maxAgeMs &&
        keys.every(k => faultWallMs-before.observedAt[k] <= data.maxIdleMs), 'STALE_BASELINE');
    check(keys.every(k => after[k]-fault[k] === recovery[k] &&
        after.observedAt[k] > clearedWallMs), 'RECOVERY_DELTA');
    const sources = [...windows,recovery,before,fault,after];
    check(new Set(sources.map(w=>w.sourceSha256)).size === sources.length, 'REUSED_SOURCE');
}

function parseSoak(bytes) {
    check(Buffer.isBuffer(bytes) && bytes.length <= LIMIT, 'INPUT_LIMIT');
    try {
        const source = new TextDecoder('utf-8', {fatal:true}).decode(bytes);
        const value = JSON.parse(source);
        // JSON.parse alone silently replaces a duplicate, including escaped keys.
        const stack = [];
        for (const match of source.matchAll(/"(?:[^"\\]|\\.)*"(\s*:)?|[{}\[\]]/g)) {
            if (match[1]) {
                const key = JSON.parse(match[0].slice(0,-1));
                check(!stack.at(-1).has(key), 'DUPLICATE');
                stack.at(-1).add(key);
            } else if ('{['.includes(match[0])) {
                check(stack.length < 16, 'DEPTH');
                stack.push(new Set());
            } else if ('}]'.includes(match[0])) stack.pop();
        }
        return value;
    } catch (e) {
        if (e instanceof Blocked) throw e;
        throw new Blocked('INVALID_JSON');
    }
}

function readSoak(file, expectedSha256) {
    check(typeof file === 'string' && !/^(?:[\\/]{2}|[a-z]+:\/\/)/i.test(file) && /\.json$/i.test(file), 'LOCAL_JSON');
    let fd;
    try {
        const stat = fs.lstatSync(file);
        check(stat.isFile() && stat.size <= LIMIT, 'INPUT_LIMIT');
        fd = fs.openSync(file, 'r');
        const bytes = Buffer.alloc(stat.size + 1);
        check(fs.readSync(fd, bytes, 0, bytes.length, 0) === stat.size, 'INPUT_CHANGED');
        const raw = bytes.subarray(0,stat.size);
        if (expectedSha256 !== undefined) check(hash(expectedSha256) && sha256(raw) === expectedSha256, 'INPUT_HASH');
        return parseSoak(raw);
    } catch (e) {
        if (e instanceof Blocked) throw e;
        throw new Blocked('READ_FAILED');
    } finally {
        if (fd !== undefined) fs.closeSync(fd);
    }
}

module.exports = { evaluateSoak, identityDigest, memoryStats, readSoak, parseSoak, soakTemplate, feasibleWindow };
if (require.main === module) {
    try {
        check(process.argv.length === 3 || process.argv.length === 4, 'USAGE');
        if (process.argv.length === 3 && process.argv[2] === '--template') {
            console.log(JSON.stringify(soakTemplate(),null,2));
        } else {
            console.log(JSON.stringify(evaluateSoak(readSoak(process.argv[2],process.argv[3]))));
        }
    } catch (e) {
        console.error(JSON.stringify({preflight:'BLOCKED',reason:e instanceof Blocked ? e.message : 'INVALID_INPUT'}));
        process.exitCode = 1;
    }
}
