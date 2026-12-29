'use strict';

// Pure host receipt logic: no network, firmware build or device access.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const { assess, descriptors, generate, checkBaseline, recheckPlan } = require('./driver-inventory');
const { parse, required, displayInputs, hostInputs, mergeSnapshots } = require('./driver-inventory-host');
const { verifyBuildRecord } = require('./driver-inventory-elf');
const p4 = require('./driver-inventory-p4');
const { OSPTEK,eligible,findProof,verifyProof,verifyBoard,checkImage,textSymbols } = require('./driver-inventory-elf');
const crypto = require('node:crypto');
const metadata = fs.readFileSync(path.resolve(__dirname,'../include/core/SensorDriverMetadata.h'),'utf8');
assert.throws(()=>descriptors(metadata.replace('0x44, 0x44, 0x45','0x42, 0x44, 0x45')),/非法地址/);
assert.throws(()=>descriptors(metadata.replace('temperatureHumidity, 2','temperatureHumidity, 9')),/通道/);
const text = 'test_example (test.unit.test_driver.DriverTests.test_example) ... ok\n'+
    'test_skipped (test_driver.DriverTests.test_skipped) ... skipped "compiler"\n\nRan 2 tests in 0.1s\n\nOK (skipped=1)\n';
assert.deepEqual([...parse(text)],['test_driver.test_example']);
assert.throws(()=>parse(text.replace('OK','FAILED')));
assert.throws(()=>parse(text.replace(/Ran[\s\S]+/,'') ));
assert.throws(()=>parse(text+text),/完整 unittest/);
assert.throws(()=>parse(text.replace('Ran 2','Ran 1')),/计数/);
assert.throws(()=>parse(text.replace(' (skipped=1)','')),/计数/);
assert.throws(()=>parse(text+'test_tail (test_driver.Fixture.test_tail) ... ok\n'),/完整 unittest/);
assert.deepEqual([...parse(text.replaceAll('\n','\r\n'))],['test_driver.test_example']);
assert.throws(()=>required({id:'UNREGISTERED'}));
const report = generate([]);
assert(report.drivers.every(d=>d.verification.level===0));
assert.throws(()=>checkBaseline(report,{catalog:['ADC'],compiled:[],simulated:['ADC']}),/验证退化/);
const row = report.drivers.find(d=>d.id==='ADC');
const target = row.environments[0];
const receipt = (stage,configuration='v1')=>({drivers:['ADC'],log:'fixture',stage,target,board:'generic',configuration});
const mock = receipt('simulation');
const build = receipt('compiled');
assert.equal(assess(row,[mock]).level,0);
assert.equal(assess(row,[build]).level,1);
assert.equal(assess(row,[mock,build,receipt('physical','B')]).level,2);
assert.equal(assess(row,[mock,build,receipt('physical'),receipt('longTerm')]).level,3);
assert.equal(assess(row,[mock,build,receipt('physical'),receipt('business')]).level,4);
assert.equal(assess(row,[mock,build,receipt('physical'),receipt('business'),receipt('longTerm')]).level,5);
assert.throws(()=>assess(row,[{...build,target:'unknown'}]),/不匹配/);
assert.throws(()=>generate([{...build,exitCode:0}]),/证据不完整/);
assert.throws(()=>generate([{...mock,exitCode:1}]),/证据不完整/);
const stale = {drivers:['ADC'],target:'host',stage:'simulation',exitCode:0,date:'2026-12-26',
    command:'fixture',logSha256:'1'.repeat(64),inputs:['platformio.ini','include/core/FeatureFlags.h'],
    inputSha256:'0'.repeat(64)};
assert.throws(()=>generate([{...stale,log:'artifacts/a.log'},{...stale,log:'artifacts/b.log'}]),
    /证据输入已变化[\s\S]*artifacts\/a\.log[\s\S]*artifacts\/b\.log/);

// Same CPU family is insufficient. An ESP32 application cannot identify an S3 ELF.
const elf=Buffer.alloc(52), app=Buffer.alloc(208);
elf.set([127,69,76,70,1,1]);
elf.writeUInt16LE(2,16);
elf.writeUInt16LE(94,18);
app[0]=0xe9;
app.writeUInt32LE(0xabcd5432,32);
crypto.createHash('sha256').update(elf).digest().copy(app,176);
checkImage('esp32-F8R8',elf,app);
const s3='esp32s3-F16R8';
assert.throws(()=>checkImage(s3,elf,app));
app.writeUInt16LE(9,12);
checkImage(s3,elf,app);
app[176]^=1;
assert.throws(()=>checkImage(s3,elf,app));
elf.writeUInt16LE(1,16);
assert.throws(()=>checkImage(s3,elf,app),/可执行 ELF/);

const driver=id=>report.drivers.find(d=>d.id===id);
const cameraInputs=hostInputs([driver('GC2145')]);
const partial = recheckPlan([{...stale,drivers:['GC2145'],log:'artifacts/example.log'}]);
assert.equal(partial.tests,'NOT_RUN');
assert.equal(partial.groups[0].disposition,'RETEST_REQUIRED');
assert(partial.groups[0].missingBindings.includes('include/camera/gb/Udp.h'));
assert.equal(partial.drivers.find(d=>d.driver==='GC2145').disposition,'MISSING_GROUP');
assert.throws(()=>recheckPlan([{...stale,inputs:['src/../outside']}]),/超出范围/);
for (const name of ['Udp','Registrar','Registration','PlayDialog','PlayOffer','Messages','Sip','Digest'])
    assert(cameraInputs.includes('include/camera/gb/'+name+'.h'));
assert(cameraInputs.includes('include/camera/PsRtp.h'));
const hashA='a'.repeat(64), hashB='b'.repeat(64);
assert.equal(mergeSnapshots([{x:hashA},{x:hashA.toUpperCase()}]).x,hashA);
assert.throws(()=>mergeSnapshots([{x:hashA},{x:hashB}]),/快照冲突/);
for (const key of [s3,OSPTEK]) {
    const pair={elfSha256:hashB,appSha256:'c'.repeat(64)};
    const state=[key+'=0','stable-'+key+'=0','inputs-'+key+'='+hashA,
        'elf-'+key+'='+pair.elfSha256,'bin-'+key+'='+pair.appSha256];
    verifyBuildRecord(state,key,hashA,pair);
    for (const record of state) {
        assert.throws(()=>verifyBuildRecord(state.filter(x=>x!==record),key,hashA,pair),/构建记录/);
        assert.throws(()=>verifyBuildRecord([...state,record],key,hashA,pair),/构建记录/);
    }
    assert.throws(()=>verifyBuildRecord(state,key,hashB,pair),/构建记录/);
    assert.throws(()=>verifyBuildRecord(state,key,hashA,{...pair,elfSha256:hashA}),/构建记录/);
    assert.throws(()=>verifyBuildRecord(state,key,hashA,{...pair,appSha256:hashA}),/构建记录/);
}
const table=[
    '00000000 g     F .flash.text\t00000020 SensorDriver::readVoltage()',
    '42001000 g     F .flash.text\t00000000 SensorDriver::readVoltage()',
    '42001000 g     O .flash.rodata\t00000020 SensorDriver::readVoltage()',
    '0257892f  w    F .debug_info\t00000020 u8x8_d_ssd1306_128x64_noname',
    '42001000 g     F .flash.text\t00000020 .hidden gc2145_detect',
    '42001020 g     F .flash.text\t00000020 .hidden _ZN3Foo3barEv$lto_priv$1',
    '42001040 l     F .flash.text\t00000020 SpiTftDisplayBackend::begin()'
].join('\n');
const symbols=textSymbols(table,input=>{
    assert.equal(input,'_ZN3Foo3barEv\n');
    return 'Foo::bar()\n';
});
assert.equal(symbols.length,3);
assert.equal(symbols[1].name,'Foo::bar()');
assert.equal(findProof(driver('GC2145'),symbols,new Map(),''),null);
assert.equal(findProof(driver('SSD1306'),symbols,new Map(),''),null);
const display=driver('ST7789'), src='writeCommand(0xB2, porch, sizeof(porch))\nwriteCommand(0xEF, ef, sizeof(ef))';
const loc=new Map([['SpiTftDisplayBackend.cpp:1',[0x42001040]]]);
const proof=findProof(display,symbols,loc,src);
verifyProof(display,proof,src);
assert.throws(()=>verifyProof(driver('ILI9341'),proof,src));
assert.equal(findProof(driver('ILI9341'),symbols,loc,src),null);
for (const pc of [0,0x4200103f,0x42001060]) {
    loc.set('SpiTftDisplayBackend.cpp:1',[pc]);
    assert.equal(findProof(display,symbols,loc,src),null);
    assert.throws(()=>verifyProof(display,[{...proof[0],pc}],src));
}
// The same source file supplies four conversions. They must never qualify
// one another, even when all four are inlined into the same rule executor.
const conversions=['ULTRASONIC','CURRENT','VOLTAGE','CURRENT_LOOP'];
const sensorSource=fs.readFileSync(path.resolve(__dirname,'../src/peripherals/SensorDriver.cpp'),'utf8');
const sensorLines=sensorSource.split(/\r?\n/);
const expression=['distance = (float)duration','current = (voltage -','actualVoltage = measuredVoltage','currentMa = shuntVoltage'];
const caller={...symbols[2],name:'PeriphExecExecutor::executeSensorReadAction()'};
for (const [i,id] of conversions.entries()) {
    const line=sensorLines.findIndex(s=>s.includes(expression[i]))+1;
    const lines=new Map([['SensorDriver.cpp:'+line,[caller.start+2]]]);
    for (const candidate of conversions) {
        assert.equal(!!findProof(driver(candidate),[caller],lines,sensorSource),candidate===id,id+' / '+candidate);
    }
}
const pm=driver('ONE_WIRE');
const pmSrc=fs.readFileSync(path.resolve(__dirname,'..',pm.source),'utf8');
const pmLines=pmSrc.split(/\r?\n/);
const first=pmLines.findIndex(s=>s.includes('if (config.type == PeripheralType::ONE_WIRE)'))+1;
const last=pmLines.findIndex((s,i)=>i>first && pmLines[i-3]?.includes('PeripheralType::ONE_WIRE') &&
    s.includes('pinMode(pin, INPUT);'))+1;
const owners=[{...caller,name:'PeripheralManager::setupHardware()'},
    {...caller,start:caller.start+64,name:'PeripheralManager::teardownHardware()'}];
const addresses=new Map([['PeripheralManager.cpp:'+first,[owners[0].start]]]);
assert.equal(findProof(pm,owners,addresses,pmSrc),null);
addresses.set('PeripheralManager.cpp:'+last,[owners[1].start]);
verifyProof(pm,findProof(pm,owners,addresses,pmSrc),pmSrc);
for (const [id,name] of Object.entries({GPIO_IRQ:'PeripheralManager::isrHandler(void*)',
    DAC:'ManagedPinIo::writeDac()',SD:'SDCardManager::ensureMountedLocked()',RF:'RFLearnDriver::_isrHandler(void*)',
    RGB:'RgbDisplayBackend::begin()',XPT2046:'Xpt2046TouchBackend::begin()',PCA9557:'OsptekPca9557::write()',
    FT6336:'Ft6336TouchBackend::begin()',ES8311:'AudioEs8311::start()'})) {
    verifyProof(driver(id),[{...caller,name}],'');
    assert.throws(()=>verifyProof(driver(id),[{...caller,name:'Fake'+name}],''));
}
for (const id of ['PCA9557','ES8311','FT6336']) {
    assert(eligible(driver(id),s3,OSPTEK));
    assert(!eligible(driver(id),s3,'generic'));
    assert(!eligible(driver(id),'esp32s3-F8R8',OSPTEK));
}
assert(!eligible(driver('XPT2046'),s3,OSPTEK));
for (const id of ['ST7796','CST816D','RGB800']) {
    const d = driver(id);
    assert(!eligible(d,s3,OSPTEK) && !eligible(d,'esp32p4-F16R32','generic'));
    assert(d.environments.every(env=>env.startsWith('esp32s3-') && (id!=='RGB800' || env.endsWith('R8'))));
    assert.equal(d.status,'UNVERIFIED');
    const unit = fs.readFileSync(path.resolve(__dirname,'..',d.test),'utf8');
    for (const test of required(d)) assert(unit.includes('def '+test.split('.')[1]+'('),test);
    for (const file of displayInputs[id]) assert(fs.statSync(path.resolve(__dirname,'..',file)).size>0,file);
}
assert.equal(driver('CST816D').defaultAddress,'0x15');
verifyProof(driver('CST816D'),[{...caller,name:'Cst816dTouchBackend::begin()'}],'');
assert.throws(()=>verifyProof(driver('CST816D'),[{...caller,name:'Gt911TouchBackend::begin()'}],''));
for (const [id,method,statement] of [
    ['ST7796','SpiTftDisplayBackend::begin()','!writeCommand(CMD_NORON, nullptr, 0) ||'],
    ['RGB800','RgbDisplayBackend::begin()','if (directRgb && !directRgbPinsValid(config))']
]) {
    const d=driver(id), owner={...caller,name:method};
    const body=fs.readFileSync(path.resolve(__dirname,'..',d.source),'utf8');
    const line=body.split(/\r?\n/).findIndex(s=>s.includes(statement))+1;
    assert(line>0);
    assert.equal(findProof(d,[owner],new Map(),body),null);
    assert.throws(()=>verifyProof(d,[owner],body));
    const pcs=new Map([[path.basename(d.source)+':'+line,[owner.start+1]]]);
    verifyProof(d,findProof(d,[owner],pcs,body),body);
    assert.equal(findProof(d,[{...owner,name:'Fake'+method}],pcs,body),null);
}
assert(!eligible(driver('GC2145'),'esp32p4-F16R32','generic'));
assert.throws(()=>verifyBoard({boardProfile:OSPTEK,sourceStable:false},'a','b'));
assert.throws(()=>checkBaseline(report,{catalog:['ADC'],compiled:[],simulated:[],physical:[],
    business:[],longTerm:[],builds:[{target:s3,board:'generic',drivers:['ADC']}]}),/链接退化/);

// Explicitly requested, receipt-free development check. The normal driver
// gate always checks the approved baseline and all real receipts.
if (require.main===module && process.argv[2]==='--catalog') {
    console.log('Catalog-only checks passed. Application receipts and release baseline NOT_RUN.');
    process.exit(0);
}

// Use the real compact receipts. The protected application-image count must
// stay unchanged even when a P4 driver reaches its maximum offline level.
const receipts = require('../docs/driver-reliability/inventory-evidence.json');
const controlsOnly = require.main===module && process.argv[2]==='--controls';
const actual = controlsOnly ? null : generate(receipts);
for (const id of ['GC2145','JD9165']) {
    const receipt = receipts.find(r=>r.stage==='probe' && r.drivers.includes(id));
    const raw = require('../docs/driver-reliability/links/p4-'+id+'.json');
    const proof = p4.validate(id,raw);
    if (actual) {
        const verified = actual.drivers.find(d=>d.id===id).verification;
        assert.equal(verified.offlineProbe.kind,proof.kind);
        assert(verified.targetCompiled && !verified.compiled && verified.level===2);
        for (const field of ['physical','business','longTerm']) assert(!verified[field]);
        assert.equal(generate([receipt]).drivers.find(d=>d.id===id).verification.level,1);
        assert.throws(()=>generate([receipt,receipt]),/重复/);
        assert.throws(()=>generate([{...receipt,logSha256:'0'.repeat(64)}]),/摘要/);
    }
    const reject = change=>{
        const value=structuredClone(raw);
        change(value);
        assert.throws(()=>p4.validate(id,value));
    };
    for (const key of ['releaseApproved','verified','written','camera']) reject(d=>d[key]=true);
    reject(d=>d.hardware='PASS');
    reject(d=>d.temporaryElfOnly=false);
    reject(d=>d.coprocessor=id==='GC2145'?'esp32c6':'esp32c5');
    reject(d=>d.environment='esp32p4-F32R32');
    reject(d=>d.buildFlags.push('-DFASTBEE_CAMERA_PROFILE_VERIFIED=1'));
    reject(d=>d.buildFlags.push('-DFASTBEE_ENABLE_AUDIO'));
    reject(d=>d.buildFlags.push('-UFASTBEE_ENABLE_CAMERA'));
    reject(d=>{
        for (const run of [d,...Object.values(d.comparisons||{}),d.syntax].filter(Boolean))
            run.effective['dependencies.lock']='f'.repeat(64);
    });
    reject(d=>d.witness.machine='EM_XTENSA');
    reject(d=>d.witness.symbols[0].size=0);
    reject(d=>d.witness.symbols[0].section='.debug_info');
    reject(d=>d.witness.symbols[0].address=0xffffffff);
    reject(d=>d.witness.loads[d.witness.symbols[0].segment][2]=4);
    if (id==='JD9165') {
        reject(d=>delete d.objects['JcDisplayBackend.cpp']);
        reject(d=>d.objects['AudioEs8311.cpp']=d.comparisons.screen.objects['AudioEs8311.cpp']);
        reject(d=>d.effective['build/compile_commands.json']=d.comparisons.screen.effective['build/compile_commands.json']);
        reject(d=>d.comparisons.screen.effective.sdkconfig='0'.repeat(64));
        reject(d=>d.comparisons.screen.objects['esp_lcd_panel_dpi.c']='0'.repeat(64));
        reject(d=>delete d.comparisons.base.effective['components/esp_lcd/dsi/esp_lcd_panel_io_dbi.c']);
        reject(d=>d.comparisons.base.witness=d.witness);
        reject(d=>d.witness.symbols.find(s=>s.name.includes('kJcNewPanelInit')).size--);
        reject(d=>d.witness.symbols.find(s=>s.name.includes('5beginE')).name+='Extra');
        reject(d=>d.comparisons.screen.witness.symbols=d.witness.symbols.filter(s=>!s.name.includes('pushPixels')));
    } else {
        assert.equal(proof.componentLoadDelta, raw.witness.loads.reduce((n,s)=>n+s[1],0) -
            raw.disabled.witness.loads.reduce((n,s)=>n+s[1],0));
        reject(d=>d.compiledUnits=String(d.compiledUnits));
        reject(d=>d.witness=d.disabled.witness);
        reject(d=>d.disabled.witness=d.witness);
        reject(d=>d.disabled.elfSha256=d.elfSha256);
        reject(d=>d.disabled.ninjaSha256=d.ninjaSha256);
        reject(d=>d.witness.symbols.find(s=>s.name==='gc2145_detect').name+='_stub');
        reject(d=>d.witness.symbols=d.witness.symbols.filter(s=>!s.name.includes('endpointProbe')));
        reject(d=>d.witness.symbols=d.witness.symbols.filter(s=>!s.name.includes('8openSlotE')));
        reject(d=>{
            for (const s of d.witness.symbols) s.name=s.name.replace('6LayoutE2','6LayoutE1');
        });
        reject(d=>d.syntax.applicationObjects=1);
        reject(d=>d.flashMHz=80);
        reject(d=>d.syntax.revisionAssumption=301);
        reject(d=>d.detector.inference='PASS');
        reject(d=>d.detector.modelSha256='0'.repeat(64));
        reject(d=>d.detector.elfSha256=d.elfSha256);
        reject(d=>d.syntax.linked=true);
        reject(d=>d.syntax.compiledUnits--);
        reject(d=>d.syntax.bsp='0'.repeat(64));
        reject(d=>d.syntax.buildFlags=d.syntax.buildFlags.filter(f=>f!=='-fsyntax-only'));
    }
}
assert.throws(()=>checkBaseline(report, {catalog:['ADC'],compiled:[],simulated:[],physical:[],business:[],longTerm:[],
    offlineProbes:{JD9165:'TEMPORARY_APPLICATION_ELF'}}),/探针退化/);
console.log(controlsOnly ? 'Offline controls only. Current receipts, builds and hardware NOT_RUN.' :
    'Driver inventory negative controls and scope isolation passed.');
