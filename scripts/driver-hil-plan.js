'use strict';

// Mode A only. This entry point never imports a device client.
const fs = require('node:fs');
const path = require('node:path');
const { isDeepStrictEqual } = require('node:util');
const { drivers } = require('./driver-inventory-catalog');
const { digest, template, readPacket, scope, report } = require('./driver-hil-evidence');
const cases = require('./driver-hil-cases.json');
const inventory = require('../docs/driver-reliability/inventory.json');
const ledger = require('../docs/driver-reliability/inventory-evidence.json');
const root = path.resolve(__dirname,'..');
const manual = path.join(root,'docs/driver-reliability/acceptance.md');
const fields = ['bench','setup','stimulus','observe','fault','isolation','recovery','business','soak','stop'];
const stages = {physical:'NOT_RUN',business:'NOT_RUN',longTerm:'NOT_RUN'};

function check(ok, code) {
    if (!ok) throw new Error(code);
}

function compilePlans(source=cases) {
    const expected = drivers.map(d=>d.id).sort();
    for (const ids of [Object.keys(source),inventory.drivers.map(d=>d.id)])
        check(isDeepStrictEqual(ids.sort(),expected),'DRIVER_SET');
    for (const field of fields.slice(1))
        check(new Set(Object.values(source).map(c=>c[field])).size===expected.length,'SHARED_SCENARIO');
    return inventory.drivers.map(d=>{
        const c = source[d.id];
        check(Object.keys(c).length===fields.length+1 && fields.every(k=>typeof c[k]==='string' &&
            c[k].trim().length>=(k==='bench'?2:8) && !/[|\r\n]/.test(c[k])),'CASE_'+d.id);
        check(['BCE','BCDE'].some(s=>isDeepStrictEqual(c.modes,[...s])),'PERMISSIONS_'+d.id);
        if (d.risk==='高' || d.category==='执行器')
            check(c.modes.includes('D'),'ACTUATION_'+d.id);
        const builds = ledger.filter(b=>b.stage==='compiled' && b.exitCode===0 && b.drivers.includes(d.id));
        const probe = d.verification.offlineProbe;
        check(builds.length>0 || !!probe,'NO_TARGET_'+d.id);
        check(/^H[0-9]+$/.test(d.purchaseItem),'MISSING_MATERIAL_'+d.id);
        return {driver:d.id,name:d.name,category:d.category,risk:d.risk,bus:d.bus,resources:d.resources,
            feature:d.feature||null,macros:d.macros,channels:d.channels,minIntervalMs:d.minIntervalMs,
            purchase:d.purchaseItem,plan:c,caseSha256:digest(c),
            applications:builds.map(({target,board,appSha256,configuration})=>({target,board,appSha256,configuration})),
            probeOnly:builds.length===0 ? {target:probe.target,board:probe.board} : null,
            blocker:builds.length ? 'INVENTORY_IDENTITY_AND_PERMISSION' : 'APPLICATION_REQUIRED',...stages};
    });
}

function select(plans,id) {
    const rows = id ? plans.filter(p=>p.driver===id) : plans;
    check(rows.length>0,'UNKNOWN_DRIVER');
    return rows;
}

function render(plans) {
    const lines = ['# 驱动实物验收卡','',
        '由 node scripts/driver-hil-plan.js --write 生成。共 '+plans.length+' 项。每张卡是单件测试计划，未授予任何现场权限。结果见[验证矩阵](inventory.md)。',
        '',
        '先看[开台、取证与停止规则](hil.md)和[采购映射](purchase.md)。环境来自已定位该驱动的应用，只提供选板依据。必须另核容量、修订、板图和实际镜像。所有场次都从 A 离线准备开始，B 只读、C 配置、D 动作、E 故障需分开授权。故障与正常长稳窗口独立。',
        '',
        'L3 取独立实测，L4 加业务和恢复，L5 再按[连续性与资源门槛](soak.md)分别完成 8、24、72 小时验收。缺样、未授权、输入不符或结果不明即停止。',''];
    const groups = new Map();
    for (const p of plans) {
        if (!groups.has(p.plan.bench)) groups.set(p.plan.bench,[]);
        groups.get(p.plan.bench).push(p);
    }
    for (const [bench,rows] of groups)
        lines.push('- '+bench+'　'+rows.map(p=>'['+p.driver+'](#'+p.driver.toLowerCase()+')').join(' · '));
    lines.push('');
    for (const p of plans) {
        const c = p.plan;
        const targets = p.applications.map(a=>a.target+' / '+a.board).join('、') ||
            p.probeOnly.target+' / '+p.probeOnly.board+' **仅探针，缺少可验收应用**';
        lines.push('## '+p.driver,'',
            '**'+p.name+'** · '+c.bench+' · '+p.risk+'风险 · '+c.modes.join(' / ')+' · '+(p.purchase||'另核配套件'),'',
            '候选环境 '+targets+'。资源核对 '+p.resources+'。','',
            '|环节|步骤与判据|','|---|---|',
            '|开台|'+c.setup+'|','|L3 施加已知条件|'+c.stimulus+'|','|L3 独立观测|'+c.observe+'|',
            '|L4 业务链路|'+c.business+'|','|E 单独故障窗口|'+c.fault+'|',
            '|故障隔离|'+c.isolation+'|','|解除故障后复核|'+c.recovery+'|',
            '|L5 正常负载|'+c.soak+'|','|停止与回读|'+c.stop+'|','');
    }
    return lines.join('\n');
}

function writeKit(base,name,plans) {
    check(typeof name==='string' && /^[a-z0-9][a-z0-9_-]{0,60}$/i.test(name) &&
        !/^(con|prn|aux|nul|com\d|lpt\d)$/i.test(name),'RUN_NAME');
    const folder = path.join(base,name);
    fs.mkdirSync(base,{recursive:true});
    fs.mkdirSync(folder); // Exclusive. Never merge into or resume an old run.
    const write = (file,value) => fs.writeFileSync(path.join(folder,file),JSON.stringify(value,null,2)+'\n',{flag:'wx'});
    for (const level of [3,4,5]) {
        // Keep the existing top-level L5 filename for the long-term workflow.
        const prefix = level===5 ? '' : 'L'+level+'/';
        if (prefix) fs.mkdirSync(path.join(folder,prefix));
        for (const p of plans) write(prefix+p.driver+'.json',template(p.driver,level,p.applications[0]));
    }
    write('soak-template.json',require('./driver-hil-soak').soakTemplate());
    write('plan.json',{mode:'A',authorized:false,plans,inventorySha256:digest(inventory),...stages});
    return {mode:'A',run:name,count:plans.length,authorized:false,...stages};
}

function main(args) {
    const [command,first,second] = args;
    check(args.length<=3,'USAGE');
    const plans = compilePlans();
    if (command==='--check' || command==='--write') {
        check(args.length===1,'USAGE');
        const body = render(plans);
        if (command==='--write') fs.writeFileSync(manual,body);
        else check(fs.readFileSync(manual,'utf8').replace(/\r\n/g,'\n')===body,'STALE_ACCEPTANCE_PLAN');
        return {plans:plans.length,mode:'A',probeOnly:plans.filter(p=>p.probeOnly).map(p=>p.driver),...stages};
    }
    if (command==='--kit') return writeKit(path.join(root,'artifacts/driver-reliability'),first,select(plans,second));
    if (command==='--form') {
        check(first && second,'USAGE');
        const [p] = select(plans,first);
        return template(p.driver,Number(second),p.applications[0]);
    }
    check(command==='--report' || !second,'USAGE');
    if (command==='--scope' || command==='--report') {
        const packet = readPacket(first);
        const {scopeSha256} = scope(packet,ledger);
        const current = require('./driver-inventory').generate(ledger);
        const driver = current.drivers.find(d=>d.id===packet.identity.driver);
        check(driver?.verification.level>=2 && driver.verification.compiled,'L2_REQUIRED');
        if (command==='--scope') return {scopeSha256};
        return report(packet,ledger,second);
    }
    check(!first,'USAGE');
    if (command==='--inventory') return plans.map(p=>({driver:p.driver,purchase:p.purchase,
        bench:p.plan.bench,stock:'UNKNOWN',blocker:p.blocker}));
    return {mode:'A',authorized:false,plans:select(plans,command)};
}

if (require.main===module) {
    try {
        console.log(JSON.stringify(main(process.argv.slice(2)),null,2));
    } catch (err) {
        const reason = err.code==='EEXIST'?'RUN_EXISTS':
            /^[A-Z][A-Z0-9_]{1,80}$/.test(err.message) ? err.message : 'INVALID_INPUT';
        console.error(JSON.stringify({preflight:'BLOCKED',reason,...stages}));
        process.exitCode = 1;
    }
}
module.exports = {compilePlans,select,render,writeKit,main};
