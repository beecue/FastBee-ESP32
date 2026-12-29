'use strict';

// All inputs are synthetic and all files are confined to a fresh repository temp directory.
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const crypto = require('node:crypto');
const { spawnSync } = require('node:child_process');
const { compilePlans, select, writeKit, main } = require('../../scripts/driver-hil-plan');
const { digest, scope, report, parsePacket, validateFieldReceipts } = require('../../scripts/driver-hil-evidence');
const { makeSoak } = require('./test_driver_hil_soak.cjs');
const ledger = require('../../docs/driver-reliability/inventory-evidence.json');
const cases = require('../../scripts/driver-hil-cases.json');
const root = path.resolve(__dirname,'../..');
const { sample, saveSoak, application, start, hour } = require('./driver_hil_fixture.cjs');
const plans = compilePlans();

function temp(t) {
    const base = path.join(root,'tmp');
    fs.mkdirSync(base,{recursive:true});
    const dir = fs.mkdtempSync(path.join(base,'fastbee-hil-'));
    t.after(()=>{
        assert.equal(path.dirname(dir),base);
        assert.match(path.basename(dir),/^fastbee-hil-[a-zA-Z0-9]+$/);
        fs.rmSync(dir,{recursive:true,force:true});
    });
    return dir;
}

test('the offline planner covers every driver and never assumes equipment or authorisation',()=>{
    assert.equal(plans.length,57);
    assert.deepEqual(plans.filter(p=>p.probeOnly).map(p=>p.driver).sort(),['GC2145','JD9165']);
    for (const p of plans) {
        assert.equal(p.physical,'NOT_RUN');
        assert.equal(p.business,'NOT_RUN');
        assert.equal(p.longTerm,'NOT_RUN');
        assert.equal(main([p.driver]).authorized,false);
        for (const level of [3,4,5]) {
            const form = main(['--form',p.driver,String(level)]);
            assert.equal(form.origin,'NOT_RUN');
            assert.equal(form.identity.firmwareSha256,'');
            assert.throws(()=>report(form,ledger),/SOURCE/);
            if (p.applications.length && level<5) {
                const result = report(sample(p.driver,level),ledger);
                assert.equal(result.preflight,'PASS');
                assert.equal(result.physicalConfirmed,'NOT_RUN');
            }
        }
    }
    assert.throws(()=>main(['--readonly','private.json']),/USAGE/);
    assert.throws(()=>select(plans,'__proto__'),/UNKNOWN_DRIVER/);
});

test('catalog drift, duplicate scenarios and removal of output authorisation are rejected',()=>{
    const bad = structuredClone(cases);
    delete bad.SERVO;
    assert.throws(()=>compilePlans(bad),/DRIVER_SET/);
    bad.SERVO = {...cases.SERVO,observe:cases.ADC.observe};
    assert.throws(()=>compilePlans(bad),/SHARED_SCENARIO/);
    for (const key of ['isolation','recovery']) {
        bad.SERVO = {...cases.SERVO,[key]:cases.ADC[key]};
        assert.throws(()=>compilePlans(bad),/SHARED_SCENARIO/);
    }
    bad.SERVO = {...cases.SERVO,modes:['B','C','E']};
    assert.throws(()=>compilePlans(bad),/ACTUATION/);
});

test('kit cannot overwrite a previous run or write outside the selected base',t=>{
    const dir = temp(t);
    for (const name of ['../tmp','','a/b','D:\\other','CON','..','here.','COM3'])
        assert.throws(()=>writeKit(dir,name,plans),/RUN_NAME/);
    assert.equal(writeKit(dir,'kit',plans).count,plans.length);
    assert.throws(()=>writeKit(dir,'kit',plans),{code:'EEXIST'});
    const files = fs.readdirSync(path.join(dir,'kit'));
    assert.equal(files.length,plans.length+4);
    for (const version of [3,4,5]) {
        const folder=version===5?'':'L'+version;
        const form=JSON.parse(fs.readFileSync(path.join(dir,'kit',folder,'ADC.json')));
        assert.deepEqual(form,main(['--form','ADC',String(version)]));
        assert.equal(form.version,2);
        assert.equal(!!form.fault,version>=4);
    }
    assert(files.includes('soak-template.json'));
    const data = JSON.parse(fs.readFileSync(path.join(dir,'kit','plan.json')));
    assert.equal(data.mode,'A');
    assert.equal(data.authorized,false);
    assert.deepEqual(data.plans,plans);
});

test('probe-only and board mismatch never satisfy APPLICATION_REQUIRED',()=>{
    for (const driver of ['GC2145','JD9165','ES8311','PCA9557','FT6336']) {
        const p = sample('ST7796');
        p.identity.driver = driver;
        p.caseSha256 = digest(cases[driver]);
        assert.throws(()=>report(p,ledger),/APPLICATION_REQUIRED/);
    }
    const p = sample();
    p.identity.firmwareSha256 = digest('other-build');
    assert.throws(()=>report(p,ledger),/APPLICATION_REQUIRED/);
});

for (const [name,code,change] of [
    ['case updated','CASE_DRIFT',p=>p.caseSha256=digest('old')],
    ['web changed','STEP_identity',p=>p.identity.webSha256=digest('other-web')],
    ['device changed','STEP_identity',p=>p.identity.target='other-rig'],
    ['sample changed','STEP_identity',p=>p.identity.instance='other-unit'],
    ['config changed','STEP_identity',p=>p.configSha256=digest('wrong')],
    ['chip changed','CHIP',p=>p.identity.chip='esp32c6'],
    ['legacy form','SOURCE',p=>p.version=1],
    ['permission changed after capture','STEP_identity',p=>p.permissions.D.untilMs=p.steps.identity.atMs],
    ['no separate fault permission','PERMISSIONS',p=>delete p.permissions.E],
    ['no action limit proof','STEP_protection',p=>p.steps.protection.status='NOT_RUN'],
    ['no measured output','MISSING_STEP',p=>delete p.steps.physicalConfirmed],
    ['command is not a physical observation','MISSING_OR_REUSED_PROOF',p=>p.steps.physicalConfirmed.artifactSha256=p.steps.commandAccepted.artifactSha256],
    ['scope is not a measurement','MISSING_OR_REUSED_PROOF',p=>p.steps.observed.artifactSha256=p.steps.observed.scopeSha256],
    ['no rule','STEP_rule',p=>p.steps.rule.status='UNKNOWN'],
    ['stale readback','TIMELINE',p=>p.steps.readback.atMs=p.steps.persisted.atMs],
    ['projection missing','STEP_persisted',p=>p.steps.persisted.status='SKIPPED'],
    ['fault poll inserted in read-only scope','STEP_fault',p=>p.steps.fault.mode='B'],
    ['unknown action','ACTION_RESULT',p=>p.action.unknownCount=1],
    ['too many operations','ACTION_RESULT',p=>p.action.commandCount=4],
    ['changed command cap','STEP_identity',p=>p.action.maxCommands=4],
    ['unapproved output','ACTION_RESULT',p=>p.action.unauthorizedCount=1],
    ['output replay','ACTION_RESULT',p=>p.action.replayCount=1],
    ['missing fault isolation','MISSING_STEP',p=>delete p.steps.isolation],
    ['wrong degradation','FAULT_OUTCOME',p=>p.fault.observed='TIMEOUT'],
    ['changed recovery deadline','STEP_identity',p=>p.fault.maxRecoveryMs=9000],
    ['event from before fault clearance','STALE_RECOVERY',p=>p.fault.afterEventMs=p.steps.cleared.atMs],
    ['missing baseline event','STALE_RECOVERY',p=>p.fault.beforeEventMs=p.steps.fault.atMs],
    ['post-fault event reused','MISSING_OR_REUSED_PROOF',p=>p.fault.afterEventSha256=p.fault.beforeEventSha256],
    ['collateral failure','ISOLATION',p=>p.fault.peerFailures=1],
    ['spurious output','ISOLATION',p=>p.fault.unexpectedOutputs=1],
    ['stale business replay','ISOLATION',p=>p.fault.staleReplays=1],
    ['different configuration after restore','RESTORE_MISMATCH',p=>p.restoredSha256=p.configSha256],
    ['unverified restore','STEP_restored',p=>p.steps.restored.status=false],
    ['raw extra field','SCHEMA',p=>p.details='sensitive-field'],
    ['bad reference','OUT_OF_TOLERANCE',p=>p.measurement.points[1][1]=1.2],
    ['missing value','OUT_OF_TOLERANCE',p=>p.measurement.points[1][1]=null],
    ['relaxed tolerance after observation','STEP_identity',p=>p.measurement.tolerance=0.08],
    ['replaced reference','STEP_identity',p=>p.measurement.points[1][0]=0.98],
    ['indistinguishable stimuli','NO_DISTINCT_STIMULUS',p=>p.measurement.tolerance=1],
    ['one repeated state','NO_DISTINCT_STIMULUS',p=>p.measurement.points=[[1,1],[1,1]]]
]) test('reject '+name,()=>{
    const p = sample('SERVO');
    change(p);
    assert.throws(()=>report(p,ledger),new RegExp(code));
});

test('recovery and permission limits apply even if they were fixed before the first step',()=>{
    for (const [change,reason] of [
        [p=>p.fault.maxRecoveryMs=1899,/RECOVERY_BUDGET/],
        [p=>p.permissions.B.fromMs=p.steps.identity.atMs+1,/TIMELINE_identity/],
        [p=>p.permissions.C.untilMs=p.steps.restored.atMs,/TIMELINE_restored/],
        [p=>p.permissions.D.untilMs=p.steps.identity.atMs,/TIMELINE_protection/]
    ]) {
        const p=sample('SERVO');
        change(p);
        const {scopeSha256}=scope(p,ledger);
        for (const row of Object.values(p.steps)) row.scopeSha256=scopeSha256;
        assert.throws(()=>report(p,ledger),reason);
    }
    assert.equal(report(sample(),ledger).recoveryMs,1900);
});

test('scope is identical before and after filling in outcomes and measurements',()=>{
    const p = sample('SERVO',5);
    const pristine = main(['--form','SERVO','5']);
    const expected = p.steps.identity.scopeSha256;
    p.steps = pristine.steps;
    p.measurement.points.forEach(pair=>pair[1]=null);
    p.action = {...pristine.action,maxCommands:p.action.maxCommands};
    p.fault = {...pristine.fault,expected:p.fault.expected,maxRecoveryMs:p.fault.maxRecoveryMs};
    p.restoredSha256 = '';
    assert.equal(scope(p,ledger).scopeSha256,expected);
    assert.throws(()=>report(p,ledger),/STEP_identity/);
    for (const change of [{expectedMenus:['device']},{queueLimit:0},{intervalSeconds:[180,60]},
        {intervalSeconds:[180,60,5]},{maxIdleMs:10000}])
        assert.throws(()=>scope({...p,soakPlan:{...p.soakPlan,...change}},ledger),/SOAK_PLAN/);
});

test('malformed and duplicate keys are rejected without echoing input through CLI',t=>{
    const dir=temp(t);
    assert.throws(()=>parsePacket(Buffer.from('{"x":0,"\\u0078":1}')),/DUPLICATE/);
    assert.throws(()=>parsePacket(Buffer.alloc(256*1024+1)),/SIZE/);
    const file=path.join(dir,'input.json');
    fs.writeFileSync(file,'{"private-marker":"do-not-echo",');
    const r=spawnSync(process.execPath,['scripts/driver-hil-plan.js','--report',file],{cwd:root,encoding:'utf8'});
    assert.equal(r.status,1);
    assert.equal(JSON.parse(r.stderr).preflight,'BLOCKED');
    assert.doesNotMatch(r.stdout+r.stderr,/private-marker|do-not-echo|input\.json/);
});

test('L5 preflight binds soak bytes, identity and fault windows without awarding a level',t=>{
    const p = sample('ADC',5), file = path.join(temp(t),'soak.json');
    const data = makeSoak(p.identity,start,p.steps.identity.scopeSha256);
    saveSoak(p,file,data);
    const result = report(p,ledger,file);
    assert.equal(result.soak.windows.length,3);
    assert.equal(result.soak.recovery.recoveryMs,30000);
    assert.equal(result.soak.longTerm,'NOT_RUN');
    assert.doesNotMatch(JSON.stringify(result),/rig07|sample2/);
    assert.throws(()=>report(p,ledger),/SOAK_SCOPE/);
    assert.throws(()=>report(sample(),ledger,file),/SOAK_SCOPE/);
    const q = structuredClone(p);
    q.steps.safeStop.atMs = start+80*hour;
    assert.throws(()=>report(q,ledger,file),/SOAK_TIMELINE/);
    fs.appendFileSync(file,' ');
    assert.throws(()=>report(p,ledger,file),/INPUT_HASH/);
    saveSoak(p,file,{...data,identity:{...data.identity,revision:'r99'}});
    assert.throws(()=>report(p,ledger,file),/SOAK_IDENTITY/);
    saveSoak(p,file,{...data,scopeSha256:digest('another session')});
    assert.throws(()=>report(p,ledger,file),/SOAK_SESSION/);
    saveSoak(p,file,{...data,recovery:{...data.recovery,sourceSha256:p.fault.beforeEventSha256}});
    assert.throws(()=>report(p,ledger,file),/MISSING_OR_REUSED_PROOF/);
    saveSoak(p,file,{...data,maxAgeMs:data.maxAgeMs+1});
    assert.throws(()=>report(p,ledger,file),/SOAK_PLAN_DRIFT/);
    saveSoak(p,file,{...data,recovery:{...data.recovery,maxRecoveryMs:61000}});
    assert.throws(()=>report(p,ledger,file),/SOAK_PLAN_DRIFT/);
    const changed = structuredClone(p);
    changed.soakPlan.maxRecoveryMs=61000;
    assert.throws(()=>report(changed,ledger,file),/STEP_identity/);
    p.permissions.E.untilMs = start;
    const {scopeSha256}=scope(p,ledger);
    for (const row of Object.values(p.steps)) row.scopeSha256=scopeSha256;
    saveSoak(p,file,makeSoak(p.identity,start,scopeSha256));
    assert.throws(()=>report(p,ledger,file),/RECOVERY_TIMELINE/);
});

test('field ledger rejects synthetic claims, mixed scopes and missing earlier stages',t=>{
    const base=temp(t), file='docs/driver-reliability/field/fixture.json';
    fs.mkdirSync(path.dirname(path.join(base,file)),{recursive:true});
    const build=application('ADC');
    const rows=['physical','business'].map(stage=>({...build,drivers:['ADC'],stage,log:file}));
    function save(p,reviewSha256=digest('review-note'),overrides={}) {
        const preflight=report(p,ledger);
        const bytes=JSON.stringify({packet:p,reviewSha256,preflight:{...preflight,...overrides}});
        fs.writeFileSync(path.join(base,file),bytes);
        for (const r of rows) {
            r.scopeSha256=preflight.scopeSha256;
            r.logSha256=crypto.createHash('sha256').update(bytes).digest('hex');
        }
    }
    const check=(rs=rows)=>validateFieldReceipts([...ledger,...rs],base);
    assert.throws(()=>validateFieldReceipts([build,...rows],base),/L2_REQUIRED/);
    assert.throws(()=>check([{...rows[0],log:'artifacts/missing.log'}]),/FIELD_LOG_REQUIRED/);
    save(sample());
    assert.throws(()=>check(),/FIELD_REVIEW/);
    // No receipt is added to the project. A synthetic directory is used to exercise the reviewer gate.
    const p = sample('ADC',4,'FIELD');
    for (const proof of [p.baselineSha256,p.fault.afterEventSha256,p.steps.restored.artifactSha256,
        p.permissions.C.authorizationSha256,p.measurement.criteriaSha256,digest(p)]) {
        save(p,proof);
        assert.throws(()=>check(),/FIELD_REVIEW/);
    }
    save(p,undefined,{recoveryMs:0});
    assert.throws(()=>check(),/FIELD_PREFLIGHT/);
    save(p);
    check();
    fs.appendFileSync(path.join(base,file),' ');
    assert.throws(()=>check(),/FIELD_HASH/);
    save(p);
    assert.throws(()=>check(rows.slice(1)),/FIELD_SEQUENCE/);
    assert.throws(()=>check([rows[0],rows[0]]),/FIELD_SEQUENCE/);
    assert.throws(()=>check([...rows].reverse()),/FIELD_SEQUENCE/);
    for (const change of [{log:'docs/driver-reliability/field/other.json'}, {inputs:[]},
        {logSha256:digest('different file')}])
        assert.throws(()=>check([rows[0],{...rows[1],...change}]),/FIELD_MISMATCH/);
    rows[1].scopeSha256=digest('other-run');
    assert.throws(()=>check(),/FIELD_MISMATCH/);
});

test('field L5 review must re-evaluate the numeric sidecar',t=>{
    const base=temp(t), log='docs/driver-reliability/field/soak-review.json';
    fs.mkdirSync(path.dirname(path.join(base,log)),{recursive:true});
    const build=application('ADC'), p=sample('ADC',5,'FIELD');
    const soakFile=path.join(base,log.replace(/\.json$/,'.soak.json'));
    saveSoak(p,soakFile,makeSoak(p.identity,start,p.steps.identity.scopeSha256));
    const preflight=report(p,ledger,soakFile);
    const bytes=JSON.stringify({packet:p,reviewSha256:digest('approval'),preflight});
    fs.writeFileSync(path.join(base,log),bytes);
    const rows=['physical','business','longTerm'].map(stage=>({...build,drivers:['ADC'],stage,log,
        logSha256:crypto.createHash('sha256').update(bytes).digest('hex'),scopeSha256:preflight.scopeSha256}));
    validateFieldReceipts([...ledger,...rows],base);
    fs.writeFileSync(soakFile,'{}');
    assert.throws(()=>validateFieldReceipts([...ledger,...rows],base),/INPUT_HASH/);
});
