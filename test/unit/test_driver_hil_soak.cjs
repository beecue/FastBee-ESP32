'use strict';

const assert = require('node:assert/strict');
const crypto = require('node:crypto');
const fs = require('node:fs');
const path = require('node:path');
const { spawnSync } = require('node:child_process');
const { test } = require('node:test');
const { evaluateSoak, identityDigest, memoryStats, readSoak, parseSoak, soakTemplate } = require('../../scripts/driver-hil-soak');
const ledger = require('../../docs/driver-reliability/inventory-evidence.json');

const HOUR = 3600000;
const fixture = {
    target:'bench-01', chip:'esp32', environment:'esp32-F8R8', revision:'r1',
    driver:'ADC', instance:'pin1', channel:'value',
    firmwareSha256:ledger.find(b => b.stage==='compiled' && b.target==='esp32-F8R8' && b.drivers.includes('ADC')).appSha256,
    webSha256:'2'.repeat(64), loadSha256:'3'.repeat(64)
};

// Synthetic, never exported to the production scripts, inventory or receipt logs.
function makeSoak(identity = {...fixture}, firstWallMs = Date.UTC(2024,0,1), scopeSha256 = 'd'.repeat(64)) {
    const identitySha256 = identityDigest(identity);
    const psramFree = identity.environment.endsWith('R0') ? null : 2000000;
    const business = n => ({mqtt:n,modbus:n,physicalFeedback:n,driverUpdates:n,rulesExecuted:n});
    let start = firstWallMs;
    const windows = [8,24,72].map((hours,index) => {
        const runId = 'fixture-'+hours;
        const rows = (seconds, group) => Array.from({length:hours*3600/seconds+1}, (_,i) => {
            const sampleMs = i*seconds*1000;
            const common = { identitySha256, scopeSha256, runId, bootId:runId, clockOrigin:start, cycle:i+1,
                sampleWallMs:start+sampleMs, sampleMs };
            if (group) return { ...common, complete:true, minimumBytes:768, d6Flags:0 };
            return { ...common, uptimeMs:sampleMs+2000, dram8Free:100000, dram8Largest:50000,
                psramFree, queueDepth:i%2, latencyMs:40, failures:0, faultInjected:false,
                queueIn:Math.ceil(i/2), queueOut:Math.floor(i/2),
                oldestQueuedAtMs:i%2 ? common.sampleWallMs-100 : null,
                ...business(i), observedAt:business(i ? common.sampleWallMs : null),
                ...(hours === 8 ? {beforeComplete:true,activeFree:30000,activeLargest:9000,
                    menusPassed:2,menuLatencyMs:50} : {}) };
        });
        const samples = rows(hours === 8 ? 180 : 60, false);
        const stack = rows(360,true);
        const report = hours === 8 ?
            { ok:true, finalReport:true, snapshot:false, minDurationHours:8, exitCode:0, cycleTimeoutMs:420000,
                expectedMenus:['dashboard','device'] } :
            { status:'completed', readOnly:true, durationHoursRequested:hours, durationComplete:true,
                coverageComplete:true, resumeCount:0, exitCode:0 };
        Object.assign(report,{runId,cycles:samples.length,intervalSeconds:hours === 8 ? 180 : 60,
            startedAtMs:start,finishedAtMs:start+hours*HOUR,durationHoursActual:hours,durationHoursWallClock:hours});
        start += (hours+1)*HOUR;
        const incidents = {errors:0,retries:0,skipped:0,resets:0,watchdog:0,oom:0,leak:0,
            noMemory:0,webGuard503:0,truncated:0,queueDrops:0,missingFeedback:0};
        return { hours, scopeSha256, sourceSha256:String(index+4).repeat(64), runId, mode:'normal', incidents,
            report, samples, stack, queueLimit:32 };
    });
    const context = {runId:'fixture-recovery',identitySha256,scopeSha256};
    const point = (sampleWallMs,source,n,valueValid) => ({...context,sampleWallMs,sourceSha256:source.repeat(64),
        valueValid, ...business(n), observedAt:valueValid ? business(sampleWallMs) : null});
    const recovery = {...context,mode:'E',sourceSha256:'7'.repeat(64),beforeWallMs:start,faultWallMs:start+60000,
        clearedWallMs:start+90000,recoveredWallMs:start+120000,maxRecoveryMs:60000,
        lossObserved:true,replayed:false,...business(1),
        before:point(start,'8',2,true),fault:point(start+60000,'9',2,false),after:point(start+120000,'a',3,true)};
    return { identity, scopeSha256, protocol:'both', maxIdleMs:600000, maxAgeMs:300000,
        queueTimeoutMs:180000, windows, recovery };
}
module.exports = { makeSoak };

if (require.main === module) {
    test('offline template covers every required key and supplies no observations', () => {
        const command = require.resolve('../../scripts/driver-hil-soak');
        const run = spawnSync(process.execPath,[command,'--template'],
            {encoding:'utf8', windowsHide:true, timeout:20000});
        assert.equal(run.status,0);
        const blank = parseSoak(Buffer.from(run.stdout));
        assert.deepEqual(blank,soakTemplate());
        const example = makeSoak();
        const keys = object => Object.keys(object).sort();
        assert.deepEqual(keys(blank), keys(example));
        for (const key of ['identity','recovery']) assert.deepEqual(keys(blank[key]),keys(example[key]));
        for (const phase of ['before','fault','after']) {
            assert.deepEqual(keys(blank.recovery[phase]),keys(example.recovery[phase]));
        }
        for (const [i,w] of blank.windows.entries()) {
            assert.deepEqual(keys(w),keys(example.windows[i]));
            for (const key of ['report','incidents']) assert.deepEqual(keys(w[key]),keys(example.windows[i][key]));
            for (const key of ['samples','stack']) {
                assert.deepEqual(keys(w[key][0]),keys(example.windows[i][key][0]));
                for (const [k,v] of Object.entries(w[key][0])) {
                    if (k === 'observedAt') assert(Object.values(v).every(x => x === null));
                    else assert.equal(v,null);
                }
            }
        }
        assert.throws(() => evaluateSoak(blank), /IDENTITY/);
    });

    test('full simulated windows report margins but cannot award an acceptance level', () => {
        const data = makeSoak();
        const r = evaluateSoak(data);
        assert.deepEqual(r.windows.map(w => w.hours),[8,24,72]);
        assert.deepEqual(r.windows.map(w => w.count),[161,1441,4321]);
        assert.equal(r.windows[2].task.minimumBytes,768);
        assert.equal(r.windows[1].progress.modbus,1440);
        assert.equal(r.windows[1].queueIn,720);
        assert.equal(r.windows[1].queueOut,720);
        assert.equal(r.scopeSha256,data.scopeSha256);
        assert.equal(r.windows[0].psram.minimum,2000000);
        assert.equal(r.preflight,'PASS');
        for (const stage of ['physicalConfirmed','business','longTerm']) assert.equal(r[stage],'NOT_RUN');
        assert(!JSON.stringify(r).includes(data.identity.target));
    });

    test('R0 resource-only checks need no fabricated application or PSRAM samples', () => {
        const rows = [{dram8Free:25600,dram8Largest:10000,psramFree:null}];
        assert.equal(memoryStats(rows,false,false).psram,null);
        assert.throws(() => memoryStats(rows,true,false), /RESOURCE/);
        assert.throws(() => memoryStats([{...rows[0],psramFree:0}],false,false), /PSRAM/);
    });
    test('MQTT-only workload does not require fabricated Modbus counts', () => {
        const data = makeSoak();
        data.protocol = 'mqtt';
        delete data.recovery.modbus;
        for (const point of [data.recovery.before,data.recovery.fault,data.recovery.after]) {
            delete point.modbus;
            if (point.observedAt) delete point.observedAt.modbus;
        }
        for (const window of data.windows) {
            for (const row of window.samples) {
                row.dram8Free = 25600;
                row.dram8Largest = 12000;
                delete row.modbus;
                delete row.observedAt.modbus;
            }
        }
        assert.equal(evaluateSoak(data).windows[0].progress.modbus,undefined);
    });

    test('independent recovery before Web or between windows needs no fabricated intermediate load', () => {
        const data = makeSoak();
        const start = data.windows[0].report.startedAtMs;
        for (const at of [start-HOUR,start+8*HOUR+60000]) {
            // Recovery in makeSoak begins after 8+24+72 hours and three one-hour gaps.
            data.recovery = makeSoak(data.identity,at-107*HOUR,data.scopeSha256).recovery;
            data.recovery.maxRecoveryMs = data.recovery.recoveredWallMs-data.recovery.clearedWallMs;
            assert.equal(evaluateSoak(data).preflight,'PASS');
        }
    });

    for (const [name,reason,change] of [
        ['zero scope','SCOPE',d => d.scopeSha256='0'.repeat(64)],
        ['wrong window scope','WINDOW',(d,w) => w.scopeSha256='e'.repeat(64)],
        ['row from a different approval','CONTINUITY',(d,w,s) => s.scopeSha256='e'.repeat(64)],
        ['row from another run','CONTINUITY',(d,w,s) => s.runId=d.windows[0].runId],
        ['stack from another run','CONTINUITY',(d,w) => w.stack[1].runId=d.windows[0].runId],
        ['reused recovery run','REUSED_RUN',(d,w) => d.recovery.runId=w.runId],
        ['identity drift','CONTINUITY',(d,w,s) => s.identitySha256='0'.repeat(64)],
        ['loaded version changed','CONTINUITY',d => d.identity.revision='r2'],
        ['zero hash','IDENTITY',d => d.identity.webSha256='0'.repeat(64)],
        ['different firmware','TARGET',d => d.identity.firmwareSha256='f'.repeat(64)],
        ['probe is not an app','TARGET',d => Object.assign(d.identity,{
            chip:'esp32p4',environment:'esp32p4-F16R32',driver:'GC2145',
            firmwareSha256:ledger.find(b => b.stage==='probe' && b.drivers.includes('GC2145')).elfSha256})],
        ['chip mismatch','TARGET',d => d.identity.chip='esp32c3'],
        ['missing stage','WINDOWS',d => d.windows.pop()],
        ['24/72 out of order','WINDOW',d => d.windows.reverse()],
        ['Web overlaps daily run','ORDER',(d,w) => {
            d.windows[1] = makeSoak(d.identity,w.samples[0].sampleWallMs-11*HOUR,d.scopeSha256).windows[1];
        }],
        ['same source reused','REUSED_SOURCE',(d,w) => d.recovery.sourceSha256=w.sourceSha256],
        ['snapshot','WEB_VERDICT',d => d.windows[0].report.snapshot=true],
        ['Web coverage incomplete','WEB',d => d.windows[0].samples[3].menusPassed=1],
        ['Web active peak unavailable','SCHEMA',d => delete d.windows[0].samples[1].activeFree],
        ['Web menu slower than limit','P95',d => d.windows[0].samples.forEach(r => r.menuLatencyMs=7001)],
        ['Web cold trend','RESOURCE_DROP',d => d.windows[0].samples.slice(-33).forEach(r => r.dram8Free=78000)],
        ['nonzero exit','MONITOR_VERDICT',(d,w) => w.report.exitCode=1],
        ['resumed capture','MONITOR_VERDICT',(d,w) => w.report.resumeCount=1],
        ['counter-only coverage','MONITOR_VERDICT',(d,w) => w.report.coverageComplete=false],
        ['report from another run','INTERVAL',(d,w) => w.report.runId='other'],
        ['reported runtime too short','REPORT_DURATION',(d,w) => w.report.durationHoursActual=23],
        ['fictitious elapsed wall time','REPORT_DURATION',(d,w) => w.report.durationHoursWallClock=25],
        ['sample after monitor stopped','REPORT_DURATION',(d,w) => w.report.finishedAtMs--],
        ['unobserved first cycle','REPORT_DURATION',(d,w) => w.report.startedAtMs-=HOUR],
        ['Web attempt count mismatch','COVERAGE',d => d.windows[0].report.cycles--],
        ['sparse daily samples renumbered to hide omissions','COVERAGE',(d,w) => {
            w.samples = w.samples.filter((_,i) => i%2===0);
            w.samples.forEach((r,i) => r.cycle=i+1);
            w.report.cycles=w.samples.length;
        }],
        ['gap inside absolute cap exceeds planned cadence','GAP',(d,w) => {
            w.samples.splice(2,3);
            w.samples.forEach((r,i) => r.cycle=i+1);
            w.report.cycles=w.samples.length;
        }],
        ['host clock origin changed','CLOCK',(d,w,s) => s.clockOrigin++],
        ['wall and monotonic origins unrelated','CLOCK_SKEW',(d,w) => w.samples.forEach(s => s.clockOrigin+=HOUR)],
        ['per-cycle drift accumulates across two clocks','CLOCK_SKEW',(d,w) => w.samples.forEach((s,i) => s.sampleMs+=i*1000)],
        ['uptime barely advances over a long trace','UPTIME_SKEW',(d,w) => w.samples.forEach((s,i) => s.uptimeMs=1000+i)],
        ['cycle skipped','CONTINUITY',(d,w,s) => s.cycle++],
        ['clock gap','GAP',(d,w,s) => s.sampleWallMs += HOUR],
        ['clock rolled back','GAP',(d,w,s) => s.sampleMs=0],
        ['sufficient count but wall short','SHORT_WINDOW',(d,w) => w.samples.at(-1).sampleWallMs--],
        ['sufficient count but monotonic short','SHORT_WINDOW',(d,w) => w.samples.at(-1).sampleMs--],
        ['reboot identity','CONTINUITY',(d,w,s) => s.bootId='restart'],
        ['uptime reset','RESTART',(d,w,s) => s.uptimeMs=3],
        ['single HTTP, watchdog or resource failure','NORMAL_LOAD',(d,w,s) => s.failures=1],
        ['WebGuard 503','INCIDENTS',(d,w) => w.incidents.webGuard503=1],
        ['no-memory','INCIDENTS',(d,w) => w.incidents.noMemory=1],
        ['fault during normal window','NORMAL_LOAD',(d,w,s) => s.faultInjected=true],
        ['low internal RAM despite PSRAM','RESOURCE',(d,w,s) => s.dram8Free=s.dram8Largest=25599],
        ['PSRAM-specific block minimum','RESOURCE',(d,w,s) => s.dram8Largest=11999],
        ['abnormal largest block','METRICS',(d,w,s) => s.dram8Largest=s.dram8Free+1],
        ['missing PSRAM evidence','RESOURCE',(d,w,s) => s.psramFree=null],
        ['PSRAM loss','RESOURCE_DROP',(d,w) => w.samples.at(-1).psramFree-=524289],
        ['excess latency','P95',(d,w) => w.samples.forEach(s => s.latencyMs=7001)],
        ['stack minimum','STACK',(d,w) => w.stack[4].minimumBytes=511],
        ['D6 error bit','STACK',(d,w) => w.stack[4].d6Flags=1],
        ['missing stack groups','COUNT',(d,w) => w.stack=[]],
        ['different stack period','STACK_ALIGNMENT',(d,w) => w.stack.forEach(s => {
            s.sampleWallMs+=HOUR;
            s.clockOrigin+=HOUR;
        })],
        ['queue overload','QUEUE',(d,w,s) => s.queueDepth=33],
        ['queue limit changes after Web','QUEUE_LIMIT',(d,w) => w.queueLimit++],
        ['dequeue balance cannot cover missing entry','QUEUE',(d,w,s) => s.queueOut++],
        ['queue counters roll back together','QUEUE',(d,w,s) => {s.queueIn=1; s.queueOut=0;}],
        ['oldest entry timed out','QUEUE_TIME',(d,w,s) => s.oldestQueuedAtMs=s.sampleWallMs-d.queueTimeoutMs],
        ['partial dequeue hides a surviving old entry','QUEUE_TIME',(d,w,s) => {
            s.queueIn++;
            s.queueDepth++;
            const next = w.samples[6];
            next.queueIn++;
            next.queueDepth++;
            next.oldestQueuedAtMs=next.sampleWallMs;
        }],
        ['queue age reset without completion','QUEUE_TIME',(d,w) => {
            const next=w.samples[6];
            next.queueOut--;
            next.queueDepth=1;
            next.oldestQueuedAtMs=next.sampleWallMs;
        }],
        ['undrained queue','QUEUE_GROWTH',(d,w) => {
            const last = w.samples.at(-1);
            last.queueDepth = 1;
            last.queueOut--;
            last.oldestQueuedAtMs = w.samples.at(-2).oldestQueuedAtMs;
        }],
        ['MQTT never delivered','NO_BUSINESS',(d,w) => w.samples.forEach(s => {
            s.mqtt=0;
            s.observedAt.mqtt=null;
        })],
        ['Modbus stops after startup','STALE',(d,w) => w.samples.slice(2).forEach(s => {
            s.modbus=1;
            s.observedAt.modbus=w.samples[1].observedAt.modbus;
        })],
        ['rule counter rolled back','COUNTERS',(d,w,s) => s.rulesExecuted=0],
        ['counts without new feedback time','COUNTER_TIME',(d,w,s) => s.observedAt.physicalFeedback=w.samples[4].sampleWallMs],
        ['new timestamp hides frozen MQTT count','COUNTER_TIME',(d,w,s) => s.mqtt--],
        ['future observations','STALE',(d,w,s) => s.observedAt.modbus++],
        ['expired driver observation','STALE',(d,w,s) => s.observedAt.driverUpdates-=d.maxAgeMs],
        ['physical confirmation missing','SCHEMA',(d,w,s) => delete s.physicalFeedback],
        ['fault overlaps a normal window','OVERLAP',(d,w) => Object.assign(d.recovery,{
            beforeWallMs:w.samples[0].sampleWallMs, faultWallMs:w.samples[1].sampleWallMs,
            clearedWallMs:w.samples[1].sampleWallMs+30000,recoveredWallMs:w.samples[2].sampleWallMs})],
        ['missing clearance time','SCHEMA',d => delete d.recovery.clearedWallMs],
        ['clearance at fault onset','RECOVERY',d => d.recovery.clearedWallMs=d.recovery.faultWallMs],
        ['clearance coincides with recovery','RECOVERY',d => d.recovery.clearedWallMs=d.recovery.recoveredWallMs],
        ['noninteger clearance','RECOVERY',d => d.recovery.clearedWallMs+=0.5],
        ['zero recovery budget','RECOVERY',d => d.recovery.maxRecoveryMs=0],
        ['recovery one millisecond too late','RECOVERY_TIMEOUT',d => d.recovery.maxRecoveryMs=29999],
        ['MQTT delivery before clearance','RECOVERY_DELTA',d =>
            d.recovery.after.observedAt.mqtt=d.recovery.clearedWallMs-1],
        ['driver update at clearance','RECOVERY_DELTA',d =>
            d.recovery.after.observedAt.driverUpdates=d.recovery.clearedWallMs],
        ['missing recovery feedback','RECOVERY',d => d.recovery.physicalFeedback=0],
        ['recovery belongs to a different session','RECOVERY',d => d.recovery.scopeSha256='c'.repeat(64)],
        ['baseline missing','SCHEMA',d => delete d.recovery.before],
        ['before reused as after','REUSED_SOURCE',d => d.recovery.after.sourceSha256=d.recovery.before.sourceSha256],
        ['baseline predates permitted freshness','STALE',d => d.recovery.before.observedAt.driverUpdates-=d.maxAgeMs],
        ['sample already expired at fault onset','STALE_BASELINE',d =>
            d.recovery.before.observedAt.driverUpdates=d.recovery.faultWallMs-d.maxAgeMs],
        ['missing declared fault','RECOVERY_RECORD',d => d.recovery.fault.valueValid=true],
        ['failure counted as valid measurement','FALSE_SUCCESS',d => d.recovery.fault.driverUpdates++],
        ['fault record from another rig','RECOVERY_RECORD',d => d.recovery.fault.identitySha256='f'.repeat(64)],
        ['after point outside declared recovery','RECOVERY_RECORD',d => d.recovery.after.sampleWallMs++],
        ['old end-device feedback reused after recovery','RECOVERY_DELTA',d =>
            d.recovery.after.observedAt.physicalFeedback=d.recovery.faultWallMs],
        ['communication not re-established','RECOVERY_DELTA',d => d.recovery.after.mqtt=d.recovery.fault.mqtt],
        ['recovered increment disagrees with raw observations','RECOVERY_DELTA',d => d.recovery.rulesExecuted++],
        ['unsafe replay','RECOVERY',d => d.recovery.replayed=true]
    ]) {
        test('reject '+name, () => {
            const data = makeSoak(), daily = data.windows[1];
            change(data,daily,daily.samples[5]);
            assert.throws(() => evaluateSoak(data), new RegExp(reason));
        });
    }

    test('bounded strict input and anonymised CLI', () => {
        assert.throws(() => parseSoak(Buffer.from('{"id":1,"\\u0069d":2}')), /DUPLICATE/);
        assert.throws(() => parseSoak(Buffer.from([255])), /INVALID_JSON/);
        assert.throws(() => parseSoak(Buffer.from('['.repeat(17)+']'.repeat(17))), /DEPTH/);
        assert.throws(() => readSoak('//example.invalid/report.json'), /LOCAL_JSON/);
        const root = path.resolve(__dirname,'../..');
        fs.mkdirSync(path.join(root,'tmp'),{recursive:true});
        const run = fs.mkdtempSync(path.join(root,'tmp','fastbee-hil-soak-'));
        const file = path.join(run,'private-marker.json');
        try {
            const raw = Buffer.from(JSON.stringify(makeSoak()));
            const digest = crypto.createHash('sha256').update(raw).digest('hex');
            fs.writeFileSync(file,raw);
            assert.throws(() => readSoak(file,'0'.repeat(64)),/INPUT_HASH/);
            const invoke = () => spawnSync(process.execPath,[path.join(root,'scripts/driver-hil-soak.js'),file,digest],
                { encoding:'utf8', windowsHide:true, timeout:20000 });
            const valid = invoke();
            assert.equal(valid.status,0);
            assert.equal(JSON.parse(valid.stdout).preflight,'PASS');
            fs.appendFileSync(file,' ');
            const invalid = invoke();
            assert.equal(invalid.status,1);
            assert.deepEqual(JSON.parse(invalid.stderr),{preflight:'BLOCKED',reason:'INPUT_HASH'});
            assert(!invalid.stderr.includes('private-marker'));
        } finally {
            fs.rmSync(file,{force:true});
            fs.rmdirSync(run);
        }
    });
}
