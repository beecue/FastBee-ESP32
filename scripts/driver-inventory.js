'use strict';

const fs = require('node:fs');
const crypto = require('node:crypto');
const path = require('node:path');
const assert = require('node:assert/strict');
const { drivers, sensors } = require('./driver-inventory-catalog');
const { required, parse, hostInputs } = require('./driver-inventory-host');
const p4 = require('./driver-inventory-p4');
const { OSPTEK, eligible, verifyBoard, verifyProof, proofInputs } = require('./driver-inventory-elf');
const { collect, normalize, hash } = require('./generate-build-capabilities');
const { resolveBuildFlagsFromIni, resolveWebBuildContext } = require('./web-profile');
const root = path.resolve(__dirname, '..');
const prefix = 'docs/driver-reliability/inventory';
const read = file => normalize(fs.readFileSync(path.join(root, file), 'utf8'));
const typesFile = 'include/core/PeripheralTypes.h';
const metadataFile = 'include/core/SensorDriverMetadata.h';
const apiFile = 'src/network/handlers/PeripheralCatalogRoutes.cpp';
const webFile = 'web-src/modules/runtime/peripherals.js';
const unknown = '待验证';
const list = set => [...set].sort();
const unique = (values, name) => assert.equal(new Set(values).size, values.length, '重复 ' + name);
function enumerate(source, name) {
    const body = source.match(new RegExp('enum class ' + name + '[^{]*\\{([^}]+)\\}'))[1];
    let next = 0;
    const rows = body.replace(/\/\/[^\n]*/g, '').split(',').filter(v => v.trim()).map(item => {
        const [, key, index] = item.trim().match(/^(\w+)(?:\s*=\s*(\d+))?$/);
        if (index !== undefined) next = Number(index);
        return [key, next++];
    });
    unique(rows.map(x => x[1]), name);
    return Object.fromEntries(rows);
}

function descriptors(text) {
    const result = {};
    const addresses = Object.fromEntries([...text.matchAll(/uint8_t (\w+)\[\]\s*=\s*\{([^}]+)\}/g)]
        .map(([,id,values]) => [id,values.split(',').map(x => x.trim())]));
    const channelSets = Object.fromEntries([...text.matchAll(/SensorChannelMetadata (\w+)\[\]\s*=\s*\{([^;]+);/g)]
        .map(([,id,values]) => [id,[...values.matchAll(/\{"(\w+)",\s*"([^"]+)"(?:\s*"([^"]+)")?/g)]
            .map(([,name,unit,suffix]) => name+' '+unit.replace('\\xC2\\xB0','°').replace('\\xC2\\xB2','²')+(suffix||''))]));
    for (const [,id,fields] of text.matchAll(/\{"([A-Z0-9]+)",\s*(0x[^\}]+)\}/g)) {
        const [def,min,max,table,n,channels,count,,,ms,key] = fields.split(',').map(x => x.trim());
        const allowed = table==='nullptr' ? null : addresses[table];
        assert.equal(allowed ? allowed.length : 0, +n, id+' 地址数量');
        assert(+min>=8 && +max<=119 && +def>=+min && +def<=+max && (!allowed || allowed.includes(def)),id+' 非法地址');
        assert(channelSets[channels]?.length===+count && +count>0 && +ms>0,id+' 缺少通道、单位或采样间隔');
        assert(!result[id],id+' 重复元数据');
        result[id] = { defaultAddress:def, allowedAddresses:allowed ? allowed.join('/') : min===max ? min : min+'…'+max,
            channels:channelSets[channels].join('、'), minIntervalMs:+ms, feature:JSON.parse(key) };
    }
    return result;
}

function checkSources() {
    const source = read(typesFile);
    const types = enumerate(source,'PeripheralType');
    const implemented = [...source.split('inline bool isPeripheralTypeImplemented(')[1].split('default:')[0]
        .matchAll(/case PeripheralType::(\w+):/g)].map(m => m[1]);
    const legacy = enumerate(read('include/peripherals/SensorDriver.h'),'SensorDriverType');
    const catalog = descriptors(read(metadataFile));
    const register = [];
    for (const file of fs.readdirSync(path.join(root,'src/peripherals/drivers')).filter(x=>x.endsWith('.cpp'))) {
        const sourceFile = 'src/peripherals/drivers/'+file;
        const cpp = read(sourceFile);
        if (file.endsWith('Driver.cpp')) assert(drivers.some(d=>d.source===sourceFile),
            sourceFile+' 缺少驱动登记、基础测试或注册入口');
        for (const [,id] of cpp.matchAll(/^\s*FASTBEE_REGISTER_SENSOR\s*\(\s*"([^"]+)"/gm)) {
            register.push(id);
            const driver = drivers.find(x => x.id===id);
            assert(driver && driver.source===sourceFile,id+' 新驱动必须登记、补充测试并核对源文件');
            assert(cpp.includes('#if '+driver.macros[0]), id+' 编译条件变化');
            assert.equal(driver.feature,catalog[id]?.feature,id+' 功能开关漂移');
        }
    }
    const capacity = Number(read('include/core/DriverRegistry.h').match(/#define FASTBEE_SENSOR_DRIVER_CAPACITY\s+(\d+)/)[1]);
    assert(register.length<=capacity,'默认注册容量不足');
    unique(drivers.map(d=>d.id),'驱动 ID');
    assert.deepEqual(list(register),list(Object.keys(catalog)),'工厂与元数据不一致');
    assert.deepEqual(list(register),list(Object.keys(sensors)),'注册与测试清单不一致');
    assert.deepEqual(list(Object.keys(legacy)),list(drivers.filter(d=>d.types.includes('SENSOR_GENERIC') && !catalog[d.id]).map(d=>d.id)));
    assert.deepEqual(list(implemented),list(new Set([...drivers.flatMap(d=>d.types),'DEVICE_EVENT'])),'外设类型缺少登记或测试');
    assert(read(apiFile).includes('driverDescriptors') && read(apiFile).includes('DriverRegistry::getInstance()')
        && read(webFile).includes('descriptor.driverDescriptors'),'Web/API 驱动目录契约漂移');
    for (const d of drivers) {
        required(d);
        assert(read(d.source).trim() && d.test && read(d.test).includes('unittest'),d.id+' 缺少源码或基础测试入口');
        assert(!/^\s*#\s*include\s*[<"][^>"]*(?:mock|fixture|test\/)/im.test(read(d.source)),d.id+' 生产驱动引入模拟实现');
        for (const key of ['id','name','bus','category','resources','risk']) assert(d[key],d.id+' '+key);
        for (const type of d.types) assert(types[type] && source.includes('PeripheralType::'+type),d.id+' 无类型 '+type);
        assert(d.channels || catalog[d.id], d.id+' 缺通道');
    }
    return {types,implemented,legacy,catalog,capacity};
}

const addresses = {
    SSD1306:['0x3C'],SH1106:['0x3C'],PCA9557:['0x19'],ES8311:['0x18'],FT6336:['0x38'],
    GT911:[unknown,'0x5D/0x14'],CST816D:['0x15'],LCD1602:['须显式指定','0x20…0x27/0x38…0x3F'],
    PCF8574:[unknown,'0x20…0x27'],MCP23017:[unknown,'0x20…0x27'],PCA9685:[unknown,'0x40…0x77，排除 0x70']
};
const services = {
    WIFI:'src/network/WiFiManager.cpp', W5500:'src/network/EthernetAdapter.cpp',
    EC801E_CN:'src/network/CellularAdapter.cpp', BLE:'src/network/BLEProvisioner.cpp',
    LittleFS:'src/systems/ConfigStorage.cpp', NVS:'src/core/VoiceBindingStore.h',
    MOTOR:'src/core/MotorControlService.cpp', VOICE:'src/core/AudioService.cpp',
    SCREEN:'src/screen/ScreenRuntime.cpp', CAMERA:'include/core/CameraService.h'
};
function environments() {
    const ini = read('platformio.ini');
    const { development } = require('./lib/firmware-identity');
    return collect(ini).environments.filter(row => !development.includes(row.environment)).map(({environment,chip,board}) => {
        const {buildFlags} = resolveBuildFlagsFromIni(ini,environment);
        const {definitions: flags} = resolveWebBuildContext({environment,buildFlags,source:'platformio.ini',argv:[]});
        const definitions = {...flags};
        // FeatureFlags.h derives these defaults when the ini does not override
        // them. Never infer a driver on an incompatible target or fixed board.
        const generic = chip==='esp32s3' && definitions.FASTBEE_ENABLE_SCREEN_UI==='1' &&
            definitions.FASTBEE_BOARD_OSPTEK_4PRO!=='1';
        for (const key of ['FASTBEE_ENABLE_CST816D','FASTBEE_ENABLE_ST7796','FASTBEE_ENABLE_RGB_800X480']) {
            const available = generic && (key!=='FASTBEE_ENABLE_RGB_800X480' || definitions.FASTBEE_USE_PSRAM==='1');
            definitions[key] = available ? definitions[key] ?? '1' : '0';
        }
        return {environment,chip,board,definitions};
    });
}
function matches(d,env) {
    return (!d.profile || d.profile===env.chip) && d.macros.every(key=>env.definitions[key]==='1');
}

// Evidence records are reviewed, sanitised test receipts. No input flag sets a level directly.
const stages = ['compiled','functional','fault','physical','business','longTerm'];
const checks = {
    compiled:['linked'],
    physical:['identity','initialized','physicalConfirmed'], business:['web','api','config','rule','communication','recovery'],
    longTerm:['resourceLimits','continuous','duration','recovery','businessData']
};
function fingerprint(files, digestFile=file=>hash(read(file))) {
    return hash(list(new Set(files)).map(file=>file+':'+digestFile(file)).join('\n'));
}
function safeInput(file) {
    return typeof file==='string' && (file==='platformio.ini' ||
        /^(src|include|test|data|scripts|patches|vendor)\//.test(file)) &&
        !file.includes('..') && !file.includes('\\') && !file.includes(':');
}

// Inventory of the files to freeze, not a validation run. Never write to the
// approved ledger, nor promote a driver when its source hashes happen to match.
function recheckPlan(receipts) {
    const rawSha256 = {}, normalized = new Map();
    function capture(file) {
        assert(safeInput(file),'驱动输入路径超出范围');
        if (!normalized.has(file)) {
            const bytes = fs.readFileSync(path.join(root,file));
            rawSha256[file] = crypto.createHash('sha256').update(bytes).digest('hex');
            normalized.set(file,hash(bytes.toString('utf8')));
        }
        return normalized.get(file);
    }
    const groups = receipts.filter(r=>['simulation','compiled','probe'].includes(r.stage)).map(r=>{
        const selected = r.drivers.map(id=>drivers.find(d=>d.id===id));
        assert(selected.length && selected.every(Boolean),'驱动范围未知');
        const requiredFiles = r.stage==='simulation' ? hostInputs(selected) :
            r.stage==='probe' ? p4.proofInputs(r.drivers[0]) : proofInputs(r.drivers);
        const paths = list(new Set([...r.inputs,...requiredFiles]));
        const missingBindings = requiredFiles.filter(file=>!r.inputs.includes(file));
        const observed = fingerprint(r.inputs,capture);
        const next = fingerprint(paths,capture);
        return {stage:r.stage,target:r.target,board:r.board,log:r.log,drivers:r.drivers,
            registeredInputSha256:r.inputSha256,observedInputSha256:observed,
            requiredInputSha256:next,inputs:paths,missingBindings,
            disposition:observed===r.inputSha256 && !missingBindings.length ?
                'REVIEW_REQUIRED':'RETEST_REQUIRED'};
    });
    const rows = drivers.map(d=>{
        const linked = groups.filter(g=>g.drivers.includes(d.id));
        const covered = linked.some(g=>g.stage==='simulation') && linked.some(g=>g.stage!=='simulation');
        return {driver:d.id,methods:required(d),groups:linked.map(g=>g.log),
            disposition:!covered?'MISSING_GROUP':linked.some(g=>g.disposition==='RETEST_REQUIRED')?
                'RETEST_REQUIRED':'REVIEW_REQUIRED',
            physical:'NOT_RUN',business:'NOT_RUN',longTerm:'NOT_RUN'};
    });
    return {kind:'INPUT_PLAN_ONLY',tests:'NOT_RUN',groups,drivers:rows,rawSha256};
}
function validateInputs(receipts) {
    const stale = [];
    for (const r of receipts) {
        const host = r.stage==='simulation';
        assert((host || r.stage==='probe' || Object.hasOwn(checks,r.stage)) && r.exitCode===0 && r.command && r.date
            && /^(artifacts|docs)\/[\w./-]+$/.test(r.log) && !r.log.includes('..')
            && /^[a-f0-9]{64}$/.test(r.logSha256), '证据不完整');
        assert(Array.isArray(r.inputs) && r.inputs.every(safeInput) && r.inputs.includes('platformio.ini') &&
            r.inputs.includes('include/core/FeatureFlags.h'), '证据输入不完整');
        if (r.inputSha256!==fingerprint(r.inputs)) stale.push(r.stage+' '+r.log);
    }
    // A shared header may invalidate several independent scopes. Report each
    // affected receipt in one pass, before attributing any verification level.
    assert(!stale.length,'证据输入已变化，需要重验\n'+stale.join('\n'));
}
function validateReceipt(r) {
        const host = r.stage==='simulation';
        const file = path.join(root,r.log);
        if (r.stage==='probe') {
            const [id] = r.drivers;
            assert(r.drivers.length===1 && r.log==='docs/driver-reliability/links/p4-'+id+'.json');
            assert.deepEqual(r.inputs,p4.proofInputs(id),'P4 输入不完整');
            const text = read(r.log);
            assert.equal(hash(text),r.logSha256,'P4 链接清单摘要不匹配');
            const data = JSON.parse(text);
            assert(r.target===data.environment && r.board===data.profile && r.elfSha256===data.elfSha256);
            return {driver:id,target:r.target,board:r.board,elfSha256:r.elfSha256,log:r.log,
                applicationUnits:data.applicationUnits,hardware:data.hardware,...p4.validate(id,data)};
        }
        if (r.stage==='compiled') {
            assert(r.log.startsWith('docs/driver-reliability/links/') && fs.existsSync(file),'缺少可复核的链接清单');
            const data = JSON.parse(read(r.log));
            assert(data.environment===r.target && data.board===r.board && data.configuration===r.configuration &&
                data.elfSha256===r.elfSha256 &&
                data.appSha256===r.appSha256 && [r.elfSha256,r.appSha256,r.configuration].every(v=>/^[a-f0-9]{64}$/.test(v)),
                '应用、ELF 或板级身份不匹配');
            assert.deepEqual(list(Object.keys(data.linked)),list(r.drivers),'链接清单与收据不一致');
            if (Object.hasOwn(r,'snapshotSha256') || Object.hasOwn(data,'snapshotSha256')) {
                assert(/^[a-f0-9]{64}$/.test(r.snapshotSha256) && data.snapshotSha256===r.snapshotSha256 &&
                    (r.board===OSPTEK || r.configuration===r.snapshotSha256),'应用构建快照不匹配');
            }
            assert.deepEqual(proofInputs(r.drivers),r.inputs,'缺少链接证明的源文件输入');
            if (r.board===OSPTEK) {
                verifyBoard(data.profile,r.elfSha256,r.appSha256);
                assert.equal(data.profile.iniSha256,r.configuration);
            } else assert(!data.profile && r.board==='generic','板卡不匹配');
            for (const id of r.drivers) {
                const d = drivers.find(x=>x.id===id);
                verifyProof(d,data.linked[id],read(d.source));
            }
            if (r.drivers.includes('SHT30')) assert(r.drivers.includes('SHT31'),'缺少共享的 SHT31 实现');
        }
        if (fs.existsSync(file)) {
            const text = read(r.log);
            assert.equal(hash(text),r.logSha256,r.log+' 日志摘要不匹配');
            if (host) {
                const ok = parse(text);
                assert(r.methods.every(m=>ok.has(m)),r.log+' 测试方法缺少成功记录');
            }
        }
        if (!host) assert(checks[r.stage].every(k=>r.checks[k]===true),'缺少目标验收项');
        for (const id of r.drivers) {
            const d = drivers.find(x=>x.id===id);
            assert(r.inputs.includes(d.source),id+' 缺少驱动输入');
            if (host) assert(r.target==='host' && r.inputs.includes(d.test) && required(d).length &&
                hostInputs([d]).every(file=>r.inputs.includes(file)) &&
                required(d).every(method=>r.methods.includes(method)), id+' 缺少正常或故障场景');
        }
}
function assess(d,receipts,probe) {
    const scopes = new Map();
    for (const r of receipts.filter(r=>r.stage!=='probe' && r.drivers.includes(d.id))) {
        const host = r.stage==='simulation';
        assert(host || (eligible(d,r.target,r.board) && r.configuration),d.id+' 证据与目标不匹配');
        const key = host ? 'host' : [r.target,r.board,r.configuration].join('/');
        if (!scopes.has(key)) scopes.set(key,{});
        if (host) {
            scopes.get(key).functional = r.log;
            scopes.get(key).fault = r.log;
        } else scopes.get(key)[r.stage] = r.log;
    }
    const results = [...scopes].map(([scope,evidence])=>{
        const mock = scopes.get('host') || {};
        const passed = { ...mock,...evidence };
        const simulated = !!(passed.functional && passed.fault);
        const order = [passed.compiled,simulated,passed.physical,passed.business,passed.longTerm];
        const level = order.findIndex(v=>!v);
        return {scope,evidence,level:level<0?5:level};
    });
    const passed = key=>results.some(r=>r.evidence[key]);
    const flags = Object.fromEntries(stages.map(k=>[k,passed(k)]));
    flags.simulated = results.some(r=>r.evidence.functional && r.evidence.fault);
    flags.targetCompiled = flags.compiled || !!probe;
    if (probe) {
        // Only a validated final executable with the driver implementation can
        // earn target compilation. No probe scope can inherit a hardware stage.
        assert.equal(probe.driver,d.id);
        flags.offlineProbe = probe;
        results.push({scope:[probe.target,probe.board,probe.kind].join('/'),
            evidence:{probe:probe.log},level:flags.simulated?2:1});
    }
    return { ...flags,level:Math.max(0,...results.map(r=>r.level)),results };
}

function generate(receipts) {
    const {types,implemented,legacy,catalog,capacity} = checkSources();
    const envs = environments();
    const features = JSON.parse(read('data/config/features.json')).features;
    const purchase = new Map();
    const mapping = read('docs/driver-reliability/purchase.md').split('## 驱动与采购件映射')[1] || '';
    for (const [,id,item] of mapping.matchAll(/^\| (\w+) \| (H\d+|—) \|/gm)) {
        assert(!purchase.has(id),id+' 重复采购映射');
        purchase.set(id,item==='—'?null:item);
    }
    assert.deepEqual(list(purchase.keys()),list(drivers.map(d=>d.id)),'采购映射缺少驱动或含过期条目');
    for (const entry of Object.values(services)) assert(read(entry).trim(),entry);
    for (const r of receipts) assert(r.drivers.length && r.drivers.every(id=>drivers.some(d=>d.id===id)), '证据包含未知驱动');
    validateInputs(receipts);
    const probes = receipts.map(validateReceipt).filter(Boolean);
    // A collection of boolean checks cannot prove a field run or join devices.
    if (receipts.some(r=>['physical','business','longTerm'].includes(r.stage)))
        require('./driver-hil-evidence').validateFieldReceipts(receipts,root);
    unique(probes.map(p=>p.driver),'P4 探针');
    const rows = drivers.map(item=>{
        const [def,range] = addresses[item.id] || ['NOT_APPLICABLE'];
        const d = { ...item,defaultAddress:def,allowedAddresses:range||def,minIntervalMs:null,...catalog[item.id] };
        d.registration = catalog[d.id]?'FASTBEE_REGISTER_SENSOR':d.id in legacy?'SensorDriverType::'+d.id:
            d.id==='ES8311'?'AudioService':'PeripheralManager::initHardware';
        d.environments = envs.filter(e=>matches(d,e)).map(e=>e.environment);
        d.factoryEnabled = d.feature ? features[d.feature]?.enabled ?? null : null;
        d.status = ['hiwonder','jc1060'].includes(d.profile)?'EXPERIMENTAL':'UNVERIFIED';
        d.resourcesMeasured = {flash:null,staticRam:null,dynamicRam:null};
        d.recommendedIntervalMs = null;
        d.contracts = {web:catalog[d.id]?'driverDescriptors':unknown,api:catalog[d.id]?'DriverRegistry':unknown,
            mqtt:unknown,rule:unknown,screen:unknown,mcp:unknown};
        d.stock = '待确认';
        d.purchaseItem = purchase.get(d.id);
        const probe = probes.find(p=>p.driver===d.id);
        d.verification = assess(d, receipts, probe);
        d.requiredHostCases = required(d);
        return d;
    });
    const ids = predicate=>rows.filter(predicate).map(d=>d.id);
    const counts = Object.fromEntries([...stages,'simulated','targetCompiled'].map(k=>[k,ids(d=>d.verification[k]).length]));
    const chips = Object.fromEntries(list(new Set(envs.map(e=>e.chip))).map(chip=>[chip,{
        candidates:ids(d=>d.environments.some(name=>name.startsWith(chip+'-'))).length,
        genericLinked:ids(d=>d.verification.results.some(r=>r.scope.startsWith(chip+'-') && r.scope.includes('/generic/') && r.evidence.compiled)).length,
        boardLinked:ids(d=>d.verification.results.some(r=>r.scope.startsWith(chip+'-') && !r.scope.includes('/generic/') && r.evidence.compiled)).length,
        compiled:ids(d=>d.verification.results.some(r=>r.scope.startsWith(chip+'-') && r.evidence.compiled)).length
    }]));
    chips.esp32p4 = {candidates:null,genericLinked:null,boardLinked:null,compiled:null,
        offlineProbes:probes.map(p=>p.driver)};
    const levels = Array.from({length:6},(_,i)=>ids(d=>d.verification.level===i).length);
    const builds = receipts.filter(r=>r.stage==='compiled').map(r=>({
        target:r.target,board:r.board,configuration:r.configuration,elfSha256:r.elfSha256,appSha256:r.appSha256,
        log:r.log,linked:r.drivers,unresolved:ids(d=>eligible(d,r.target,r.board) && !r.drivers.includes(d.id))
    }));
    for (const b of builds) {
        const proof=JSON.parse(read(b.log));
        assert.deepEqual(list(proof.unresolved),list(b.unresolved),'未定位驱动清单与实际目标不符');
        b.inline=Object.keys(proof.linked).filter(id=>proof.linked[id][0].line);
    }
    return { schemaVersion:3, types,implemented,legacy,capacity,services,chips,builds,
        summary:{drivers:rows.length,types:implemented.length,registry:Object.keys(catalog).length,
            testEntrypoints:ids(d=>d.test).length,levels,...counts,offlineProbes:probes.length},
        gaps:{noLink:ids(d=>!d.verification.compiled),noSimulation:ids(d=>!d.verification.simulated),noFaultTestEvidence:ids(d=>!d.verification.fault),
            noDocReference:ids(d=>!d.documentation),highRisk:ids(d=>d.risk==='高'),noPhysicalEvidence:ids(d=>!d.verification.physical),
            inventoryUnknown:ids(d=>d.stock==='待确认'),confirmedMissing:ids(d=>d.stock==='缺少'),
            noVerifiedDatasheet:ids(d=>!d.datasheet),
            noImageOrProbe:ids(d=>!d.verification.targetCompiled)},
        drivers:rows };
}

function checkBaseline(report,baseline) {
    const rows = new Map(report.drivers.map(d=>[d.id,d]));
    assert(Array.isArray(baseline.catalog) && baseline.catalog.length,'驱动基线不能为空');
    for (const id of baseline.catalog) assert(rows.has(id),id+' 登记退化');
    for (const key of ['compiled','simulated','physical','business','longTerm']) {
        assert(Array.isArray(baseline[key]),'基线缺少 '+key);
        for (const id of baseline[key]) assert(rows.get(id)?.verification[key],id+' 验证退化 '+key);
    }
    for (const {target,board,drivers} of baseline.builds || []) {
        const match=report.builds.find(b=>b.target===target && b.board===board);
        for (const id of drivers) assert(match?.linked.includes(id),target+'/'+board+' 链接退化 '+id);
    }
    for (const [id,kind] of Object.entries(baseline.offlineProbes || {}))
        assert.equal(rows.get(id)?.verification.offlineProbe?.kind,kind,id+' P4 探针退化');
}
module.exports = { generate, assess, fingerprint, descriptors, checkBaseline, render, recheckPlan };

function render(r) {
    const {summary:s} = r;
    const plans = require('./driver-hil-cases.json');
    const lines = [
        '# 外设驱动覆盖与验证矩阵',
        '',
        '由 scripts/driver-inventory.js 渲染已登记数据，--write 生成新矩阵，--check 只读校验。[完整字段](inventory.json) · [验证收据](inventory-evidence.json) · [审查注释](../../scripts/driver-inventory-catalog.js) · [逐项验收卡](acceptance.md) · [实物验证手册](hil.md)',
        '',
        '## 已登记版本与待复验范围',
        '',
        '下表的等级和 PASS 仅针对[登记收据](inventory-evidence.json)绑定的输入。2026-12-26 23:33 的[第六轮离线复验](../peripheral-driver-reliability-plan-20261224.md#第六轮离线复验)发现 7 组摘要变化，当时 57 项均待统一复验。未沿用旧等级判定新输入。',
        '',
        '按[第七轮收据复验](../peripheral-driver-reliability-plan-20261224.md#第七轮收据复验)准备 2 组主机、3 组应用及 2 组 P4 的新证据。使用 node scripts/driver-inventory.js --recheck-plan 导出每个驱动对应的收据、所需主机方法、待绑定文件与快照。仅生成计划不执行测试。',
        '',
        '每行的台架链接打开该驱动的故障、隔离和恢复判据。许可按最高目标 L5 列出，实际权限须按场次另行确认。L3、L4、L5 依次核实实物、业务和长稳，空表、离线演示与脚本预检均不提升等级。',
        '',
        '## 统计口径',
        '',
        'PeripheralType 共 '+Object.keys(r.types).length+' 个枚举槽，isPeripheralTypeImplemented 有 '+s.types+' 个条件分支（含逻辑 DEVICE_EVENT 和受档案限制的 CAMERA）。其余槽位为 '+Object.keys(r.types).filter(t=>!r.implemented.includes(t)).join('、')+'。ETHERNET 槽不等于网络服务 W5500。未配置和保留槽无业务语义。',
        '',
        '分母为 '+s.drivers+' 个外接驱动、可独立选择的型号或接口实现。上下拉、触发沿、ADC/PWM 同实现别名合并。SHT30/SHT31 各自注册，LCD 别名按控制器拆分。I²C 工厂 '+s.registry+' 个注册名，默认容量 '+r.capacity+'。另有 '+Object.keys(r.legacy).length+' 个内建传感器枚举。平台服务、逻辑设备、协议子设备、板卡探针及同一驱动的不同接线不重复计数。',
        '',
        '|证据维度|驱动数 / '+s.drivers+'|口径|',
        '|---|---:|---|',
        '|源码关联|'+s.testEntrypoints+'|关联到可读的测试入口，含间接场景，不代表分支或行覆盖|',
        '|目标芯片编译|'+s.targetCompiled+'|能在指定目标最终 ELF 中定位驱动，含下列两种范围，按驱动去重|',
        '|应用镜像|'+s.compiled+'|指定环境的 ELF 与应用镜像匹配，且能定位驱动|',
        '|P4 离线探针|'+s.offlineProbes+'|临时应用或组件 ELF，仅限已链接的实现，最高 L2，不计入镜像|',
        '|正常功能|'+s.functional+'|有正常及协议断言|',
        '|异常场景|'+s.fault+'|故障、边界或争用断言|',
        '|模拟闭环|'+s.simulated+'|同一范围的正常、异常均有凭证|',
        '|实物|'+s.physical+'|身份、初始化、实际反馈|',
        '|业务|'+s.business+'|Web、API、配置、规则、通信、恢复|',
        '|长稳|'+s.longTerm+'|足时连续、资源达标、业务与恢复|',
        '',
        '|级别|数量|占比|进入条件（逐级累计）|',
        '|---|---:|---:|---|',
        ...s.levels.map((n,i)=>'|L'+i+'|'+n+'|'+(100*n/s.drivers).toFixed(1)+'%|'+['源码与注册入口','指定目标链接','主机模拟闭环','实物反馈','业务链路','长期稳定'][i]+'|'),
        '',
        '主机结果可与相同版本的目标构建合并，不跨板卡或配置拼接实测。级别取单一范围最高值，逐范围见 JSON verification.results。缺证据显示 —，代表 NOT_RUN 或未收录，不能据此判失败。临时日志按收据的 LF 规范化 SHA-256 核对。输入不匹配时拒绝使用旧收据。人工复核命令、输入和结论后才登记，禁止手填级别。',
        '',
        '新增驱动在审查注释中关联实际实现和测试，在 scripts/driver-inventory-host.js 登记通过所需方法。执行带 -v 的 unittest 后，使用 node scripts/driver-inventory-host.js 日志 状态文件 状态键 日期 "测试命令" 输入快照.json 输出待复核收据。状态文件须有唯一的 键=0，快照为执行前的仓库相对路径到原始 SHA-256 的映射。人工复核后录入 inventory-evidence.json，再生成和校验矩阵。基线 inventory-baseline.json 独立维护，--write 不会覆盖已有准入范围。','',
        '## 芯片与编译候选',
        '',
        '|系列|常规候选|通用镜像已链接|专用板已链接|合计去重|',
        '|---|---:|---:|---:|---:|',
        ...Object.entries(r.chips).map(([chip,x])=>'|'+chip+'|'+(x.candidates??'待板级准入')+'|'+
            (x.genericLinked??'—')+'|'+(x.boardLinked??'—')+'|'+(x.compiled??'—')+'|'),
        '',
        '十个常规环境按 platformio.ini 的显式宏解算。候选还需板级资源、用户启用、预算、实例配置及初始化准入。RF 以学习能力计，普通发送另走 PeripheralManagerRf.cpp。常规环境中的 PCA9557、FT6336U、ES8311 仅列 OSPTek 4 Pro 专用组合。XPT2046 仅限非 OSPTek 的 S3。JC1060 的 JD9165、GT911 和直连功放 ES8311 限于 P4 离线探针。P4 相机为实验路径，需专用构建、已核实的固定槽和绑定。微雪 7B/7B-C、OV5647、MIPI DSI 不从 GC2145 或 RGB 推导。',
        '',
        '## 实际应用链接证据',
        '',
        '|目标|板级范围|已链接|其中通过源码行定位|范围内未定位|可复核证据|',
        '|---|---|---:|---|---|---|',
        ...r.builds.map(b=>'|'+b.target+'|'+b.board+'|'+b.linked.length+'|'+(b.inline.join('、')||'无')+'|'+(b.unresolved.join('、')||'无')+
            '|['+b.elfSha256.slice(0,12)+']('+b.log.replace('docs/driver-reliability/','')+')|'),
        '',
        '各行范围有重叠。专用板只核算专用驱动。通用镜像不能证明专用板可用。仍缺少匹配应用镜像的驱动为 '+(r.gaps.noLink.join('、')||'无')+'。',
        '',
        'ELF 与应用头中的芯片、入口和完整 ELF 摘要交叉核验。仅采信最终代码段的非空函数，内联时同时要求特定源语句的 DWARF 地址处在对应调用函数范围内。符号、源码行、地址及 SHA-256 见表中清单。检查流程和 P4 限制见[专项记录](../peripheral-driver-reliability-plan-20261224.md)。',
        '',
        '## P4 离线编译与链接',
        '',
        '|驱动|板级范围|可复核证据|对照与限制|',
        '|---|---|---|---|',
        ...r.drivers.filter(d=>d.verification.offlineProbe).map(d=>{
            const p=d.verification.offlineProbe;
            const jc=p.kind==='TEMPORARY_APPLICATION_ELF';
            return '|'+d.id+'|'+p.target+' / '+p.board+'|['+(jc?'临时应用 ELF':'组件 ELF')+' · '+
                p.elfSha256.slice(0,12)+']('+p.log.replace('docs/driver-reliability/','')+')，应用 '+p.applicationUnits+' 单元|'+
                (jc?'显示相对关闭显示的加载段差值 '+p.screenLoadDelta+' B，叠加音频差值 '+p.audioLoadDelta+' B。修订号 '+p.revisionAssumption+' 为构建假设':
                    '按修订号 '+p.revisionAssumption+'、'+p.flashMHz+' MHz 构建。组件相对移除强制引用的加载段差值 '+p.componentLoadDelta+' B，对照保留 SDK 探测。相机开启仅做 '+
                    p.syntheticSyntaxUnits+' 单元语法检查，使用模拟预算，应用对象 0。独立模型 ELF '+p.detector.elfSha256.slice(0,12)+'，推理 NOT_RUN')+'|';
        }),
        '',
        'JD9165 对应 P4+C6，GC2145 对应 P4+C5，两份档案均为 UNVERIFIED。GC2145 组件未由应用启动。仅语法检查、SDK 探测函数、目标文件或静态库均不授予 L1。加载段差值按 ELF 各 PT_LOAD 的 p_filesz 求和后相减，包含相关依赖，不能作为独立驱动 Flash、运行堆或任务栈测量值。实物、发布及长稳待验证。',
        '',
        '下表镜像列只列已核对的应用镜像，候选系列不表示每个系列均已编译。',
        '',
        '## 支持与可靠性',
        '',
        '|驱动|名称|类型号|接口|候选系列或受限档案|镜像|模拟|实物|业务|长稳|风险|登记级别|台架与许可|',
        '|---|---|---|---|---|---|---|---|---|---|---|---|---|',
    ];
    for (const d of r.drivers) {
        const status = k=>k==='compiled' ? r.builds.filter(b=>b.linked.includes(d.id))
            .map(b=>'['+(b.board===OSPTEK?'OSPTek':b.target)+']('+b.log.replace('docs/driver-reliability/','')+')')
            .join('<br>') || '—' : d.verification[k]?'PASS':'—';
        const chip = list(new Set(d.environments.map(env=>env.split('-')[0]))).join(' / ') ||
            ({osptek:'S3 OSPTek 专用',hiwonder:'P4 幻尔实验',jc1060:'P4 JC 离线探针'}[d.profile] || '待核对');
        const plan = plans[d.id];
        const bench = '['+plan.bench+'](acceptance.md#'+d.id.toLowerCase()+') '+plan.modes.join('/');
        lines.push('|['+d.id+'](../../'+d.source+')|'+d.name+'|'+(d.types.map(t=>r.types[t]).join('/')||'板载')+'|'+d.bus+'|'+chip+
            '|'+['compiled','simulated','physical','business','longTerm'].map(status).join('|')+'|'+d.risk+'|L'+d.verification.level+'|'+bench+'|');
    }
    lines.push('','## 接口与测试入口','',
        '宏省略 FASTBEE_ENABLE_ 前缀。— 表示无独立开关或不适用，采样间隔仅取生产元数据最小值，不代表推荐轮询周期。地址是固件约束，不能据此识别实物。','',
        '|驱动与测试|宏|运行时功能|默认地址 / 可用地址|最短 ms|通道与单位|资源|',
        '|---|---|---|---|---:|---|---|');
    for (const d of r.drivers) {
        const addr = d.defaultAddress==='NOT_APPLICABLE'?'—':d.defaultAddress+(d.allowedAddresses===d.defaultAddress?'':' / '+d.allowedAddresses);
        lines.push('|['+d.id+'](../../'+d.test+')|'+(d.macros.map(x=>x.slice('FASTBEE_ENABLE_'.length)).join(' + ')||'—')+'|'+(d.feature||'—')+'|'+addr+'|'+(d.minIntervalMs??'待核')+'|'+d.channels+'|'+d.resources+'|');
    }
    lines.push('','## 风险与缺口','',
        '风险反映误输出、失效或资源影响，不是已发现缺陷的数量。高风险范围为 '+r.gaps.highRisk.join('、')+'。库存依采购表核对，不把缺少实测等同于缺货。无独立文档引用 '+r.gaps.noDocReference.length+' 项，未收录逐驱动数据手册核验 '+r.gaps.noVerifiedDatasheet.length+' 项。详情见 JSON 的 gaps。逐驱动静态 RAM、动态 RAM、Flash 和推荐周期缺少隔离测量时为 null。',
        '',
        'I²C 驱动的通道与地址来自 [元数据](../../'+metadataFile+')。已核对 [API](../../'+apiFile+') 与 [Web](../../'+webFile+') 的 driverDescriptors 路径。完整 MQTT、规则、屏幕、MCP 业务准入需单独执行，不能由字段存在推定。未取得实物证据的组合不进入默认推荐。',
        '',
        'documentation 字段以 FastBee-doc 为根，仅记录相关页面。缺少对应 v2 页面索引的型号为 '+r.gaps.noDocReference.join('、')+'。可运行 node scripts/driver-inventory.js --check-docs <FastBee-doc 根目录> 复核路径。详见[采购映射](purchase.md)。','',
        '## 平台服务及能力边界','',
        Object.entries(r.services).map(([k,v])=>'['+k+'](../../'+v+')').join(' · '),
        '',
        '平台服务单独跟踪。BLE 默认裁剪。LittleFS 和 NVS 是配置与持久化依赖。电机命令复用 Modbus、运动控制服务与行程保护。板载 ES8311 由音频服务独占，启停检查总线、功放、DMA 与采录允许状态。RGB 需复核持续刷新、背光及共享触摸资源。GC2145 路径还需实测帧格式、缓冲归还、H.264 与可选检测并发。上述检查不能由主机结果替代。',
        '',
        '仅用通用 GPIO 或 ADC 接入的按键、门磁、人体感应、低压继电器、霍尔和光敏部件不另计型号驱动。ONE_WIRE 类型仅做引脚准备；DS18B20 负责实际采样。RS232/RS485 是串口电气适配，不能直连。CAN/TWAI、JTAG、SWD、原生触摸 GPIO、独立 EEPROM、HX711、BME280、INA219、DS1307、DS3231 在本目录未发现独立可配置驱动。LCD2004 依据 LCD1602 行列配置，不等于所有转接板均兼容。','');
    return lines.join('\n');
}

function main(mode) {
    if (mode==='--recheck-plan') {
        console.log(JSON.stringify(recheckPlan(JSON.parse(read(prefix+'-evidence.json'))),null,2));
        return;
    }
    if (mode==='--check-docs') {
        assert(process.argv[3], '需要 FastBee-doc 仓库路径');
        const mapped = drivers.filter(d=>d.documentation);
        for (const d of mapped) {
            const file = path.resolve(process.argv[3],d.documentation);
            assert(fs.statSync(file).size>0, d.id+' 缺少文档 '+file);
        }
        console.log('FastBee-doc: '+mapped.length+'/'+drivers.length+' references checked');
        return;
    }
    assert(['--write','--check'].includes(mode),'node scripts/driver-inventory.js --write | --check');
    const report = generate(JSON.parse(read(prefix+'-evidence.json')));
    checkBaseline(report,JSON.parse(read(prefix+'-baseline.json')));
    for (const [ext,body] of [['json',JSON.stringify(report,null,2)+'\n'],['md',render(report)]]) {
        const file = prefix+'.'+ext;
        if (mode==='--write') fs.writeFileSync(path.join(root,file),body);
        else assert(read(file)===body,file+' 已过期，核对证据后运行 node scripts/driver-inventory.js --write');
    }
    console.log(JSON.stringify(report.summary));
}
if (require.main===module) main(process.argv[2]||'--check');
