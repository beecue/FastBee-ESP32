'use strict';

// Offline example only. All measurements, approvals and time windows are invented test inputs.
const fs = require('node:fs');
const path = require('node:path');
const crypto = require('node:crypto');
const { template, scope, digest, report } = require('../../scripts/driver-hil-evidence');
const { compilePlans, select, writeKit } = require('../../scripts/driver-hil-plan');
const { makeSoak } = require('./test_driver_hil_soak.cjs');
const ledger = require('../../docs/driver-reliability/inventory-evidence.json');
const start = Date.UTC(2024,0,1);
const hour = 3600000;
const application = id=>ledger.find(r=>r.stage==='compiled' && r.drivers.includes(id));

function sample(id='ADC',level=4,origin='SIMULATION') {
    const build = application(id);
    const p = template(id,level,build);
    Object.assign(p,{origin,session:'case-A',boardRevision:'revision-B',configSha256:digest('settings')});
    p.baselineSha256 = digest('original');
    p.restoredSha256 = p.baselineSha256;
    Object.assign(p.identity,{target:'rig07',instance:'sample2',channel:'signal',revision:'r42',
        firmwareSha256:build.appSha256,webSha256:digest('web'),loadSha256:digest('workload')});
    for (const [k,v] of Object.entries(p.permissions))
        Object.assign(v,{fromMs:start-hour,untilMs:start+110*hour,authorizationSha256:digest('permission-'+k)});
    if (p.action) Object.assign(p.action,{maxCommands:3,commandCount:3,
        unknownCount:0,unauthorizedCount:0,replayCount:0});
    if (p.fault) Object.assign(p.fault,{expected:'REJECTED',observed:'REJECTED',maxRecoveryMs:2500,
        peerFailures:0,unexpectedOutputs:0,staleReplays:0,beforeEventSha256:digest('before'),
        afterEventSha256:digest('after')});
    if (p.soakPlan) Object.assign(p.soakPlan,{protocol:'both',maxIdleMs:600000,maxAgeMs:300000,
        queueTimeoutMs:180000,queueLimit:32,maxRecoveryMs:60000,intervalSeconds:[180,60,60],
        cycleTimeoutMs:420000,expectedMenus:['dashboard','device']});
    p.measurement = {unit:'V',criteriaSha256:digest('criteria'),tolerance:0.05,points:[[0,0],[1,0.97],[2,2.01]]};
    const {scopeSha256} = scope(p,ledger);
    let ms = start-hour;
    for (const [k,v] of Object.entries(p.steps)) {
        if (level===5 && k==='safeStop') ms = start+109*hour;
        Object.assign(v,{status:'PASS',scopeSha256,artifactSha256:digest('record-'+k),atMs:ms+=1000});
    }
    if (p.fault) Object.assign(p.fault,{beforeEventMs:p.steps.communication.atMs,
        afterEventMs:p.steps.postRecovery.atMs-100});
    return p;
}

function saveSoak(p,file,data) {
    const bytes = JSON.stringify(data);
    p.soakSha256 = crypto.createHash('sha256').update(bytes).digest('hex');
    fs.writeFileSync(file,bytes);
}

module.exports = { sample, saveSoak, application, start, hour };

if (require.main===module) {
    try {
        const base = path.resolve(__dirname,'../../artifacts/driver-reliability');
        const name = process.argv[2];
        if (process.argv.length!==3) throw new Error();
        writeKit(base,name,select(compilePlans(),'ADC'));
        const write = (file,data) => fs.writeFileSync(path.join(base,name,file),
            JSON.stringify(data,null,2)+'\n',{flag:'wx'});
        const p = sample('ADC',5);
        const file = path.join(base,name,'simulation-soak.json');
        saveSoak(p,file,makeSoak(p.identity,start,p.steps.identity.scopeSha256));
        write('simulation-ADC.json',p);
        const result = report(p,ledger,file);
        write('simulation-report.json',result);
        console.log(JSON.stringify(result));
    } catch {
        console.error('Simulation blocked. Use one new local run name and check the driver inputs.');
        process.exitCode = 1;
    }
}
