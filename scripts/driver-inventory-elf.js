'use strict';

// Read the final ELF, never an archive, map excerpt or object. LTO can leave
// only a source line inside the live caller. Such lines need explicit rules.
const fs = require('node:fs');
const path = require('node:path');
const assert = require('node:assert/strict');
const crypto = require('node:crypto');
const { execFileSync } = require('node:child_process');
const { drivers,sensors } = require('./driver-inventory-catalog');
const { hash,normalize } = require('./generate-build-capabilities');
const root = path.resolve(__dirname,'..');
const signatures = {
    UART:/PeripheralManager::(?:setupUartHardware|getUartSerial)\(/,
    I2C:/I2CBusManager::acquire\(/,SPI:/PeripheralManager::(?:setupSpiHardware|teardownSpiHardware)\(/,
    GPIO_IN:/PeripheralManager::(?:setupManagedDigital|readDigital)\(/,
    GPIO_OUT:/PeripheralManager::(?:writeDigital|writeManagedDigital|setupManagedDigital)\(/,
    GPIO_IRQ:/PeripheralManager::isrHandler\(void\*\)/,
    ADC:/PeripheralManager::(?:setupAnalogInput|readAnalogSample|readAnalogSampleByCStr)\(/,
    DAC:/ManagedPinIo::writeDac\(/,
    PWM:/PeripheralManager::(?:setupPWMPin|attachManagedLedc)\(/,
    SD:/SDCardManager::ensureMountedLocked\(/,
    SERVO:/PeripheralManager::(?:writeServoAngle|submitOrdinaryServo)\(/,
    STEPPER:/PeripheralManager::(?:setupStepperHardware|controlStepper|writeStepperPhase)\(/,
    ENCODER:/PeripheralManager::(?:setupEncoderHardware|getEncoderReading)\(/,
    RF:/RFLearnDriver::_isrHandler\(void\*\)/,
    RADAR:/PeripheralManager::(?:setupRadarHardware|readRadarState)\(/,
    NEOPIXEL:/fastbeeNeoPixelWrite|showNeoPixelChecked\(/,TM1637:/SevenSegmentDriver::writeSegments\(/,
    DS1302:/DS1302Driver::_writeByte\(/,LCD1602:/LCD1602Driver::_write4bits\(/,IR:/IRRemoteDriver::(?:check|stop)\(/,MFRC522:/RFIDDriver::selectCard\(/,
    PCF8574:/(?:IoExpanderProvider|Pcf8574ProviderSession)::\w+\(/,MCP23017:/MCP23017Provider::\w+\(/,
    PCA9557:/OsptekPca9557::(?:initialize|write|readInputs)\(/,PCA9685:/(?:PCA9685Provider::\w+|PeripheralManager::commandPca9685)\(/,
    MODBUS_RTU:/ModbusHandler::readRegistersOnce\(/,SSD1306:/^u8x8_d_ssd1306_128x64_noname$/,
    SH1106:/^u8x8_d_sh1106_128x64_noname$/,
    ST7789:/SpiTftDisplayBackend::initializeSt7789\(/,ILI9341:/SpiTftDisplayBackend::initializeIli9341\(/,
    ST7796:/SpiTftDisplayBackend::initializeSt7796\(/,CST816D:/Cst816dTouchBackend::begin\(/,
    RGB:/RgbDisplayBackend::begin\(/,FT6336:/Ft6336TouchBackend::begin\(/,
    JD9165:/JcDisplayBackend::begin\(/,
    GT911:/Gt911TouchBackend::begin\(/,XPT2046:/Xpt2046TouchBackend::begin\(/,
    ES8311:/AudioEs8311::start\(/,
    DHT11:/SensorDriver::readDHT\(/,DHT22:/SensorDriver::readDHT\(/,
    DS18B20:/SensorDriver::readDS18B20(?:Step)?\(/,ULTRASONIC:/SensorDriver::readUltrasonic\(/,
    CURRENT:/SensorDriver::readCurrent\(/,VOLTAGE:/SensorDriver::readVoltage\(/,
    NTC:/SensorDriver::readNTC\(/,CURRENT_LOOP:/SensorDriver::readCurrentLoop\(/
};
for (const id of Object.keys(sensors)) signatures[id] = new RegExp(id+'Driver::(?:init|read)\\(');
// SHT30 inherits SHT31's implementation. Require its own constructor factory too.
signatures.SHT30 = /_fastbee_create_SHT30Driver\(/;
const digest = buffer=>crypto.createHash('sha256').update(buffer).digest('hex');
const OSPTEK = 'osptek-touch-lcd-4-pro';
const chipIds = {esp32:0,esp32s3:9,esp32c3:5,esp32c6:13,esp32p4:18};
const profileTarget = 'esp32s3-F16R8';
const boardFlags = ['FASTBEE_BOARD_OSPTEK_4PRO','FASTBEE_ENABLE_AUDIO','FASTBEE_ENABLE_SCREEN_UI'];

function eligible(d, target, board) {
    if (board===OSPTEK) return target===profileTarget && d.profile==='osptek';
    return board==='generic' && d.environments.includes(target);
}

// Match an exact, model-specific statement in the live caller. The address
// must be covered by its defined text symbol, not a zero-address DWARF row.
const inline = {
    ST7789:['writeCommand(0xB2, porch, sizeof(porch))', /SpiTftDisplayBackend::begin\(/],
    ILI9341:['writeCommand(0xEF, ef, sizeof(ef))', /SpiTftDisplayBackend::begin\(/],
    ST7796:['!writeCommand(CMD_NORON, nullptr, 0) ||', /SpiTftDisplayBackend::begin\(/],
    // A 480x480-only build has the same begin() symbol. Require a PC from
    // the explicitly guarded direct-panel branch, even under LTO.
    RGB800:['if (directRgb && !directRgbPinsValid(config))', /RgbDisplayBackend::begin\(/],
    ULTRASONIC:['(float)duration * 0.034f', /PeriphExecExecutor::executeSensorReadAction\(/],
    CURRENT:['(voltage - inst.cal.offset) / inst.cal.sensitivity', /PeriphExecExecutor::executeSensorReadAction\(/],
    CURRENT_LOOP:['shuntVoltage * 1000.0f / cal.shuntResistance', /PeriphExecExecutor::executeSensorReadAction\(/],
    VOLTAGE:['measuredVoltage * inst.cal.ratio', /PeriphExecExecutor::executeSensorReadAction\(/]
};
function markers(d,source) {
    const lines = source.split(/\r?\n/);
    if (d.id==='ONE_WIRE') {
        // setup shares its pinMode with SENSOR_GENERIC after tail merging.
        // Require both the specific dispatch and its separate release path.
        const cases = lines.flatMap((s,i)=>s.includes('if (config.type == PeripheralType::ONE_WIRE)')?[i]:[]);
        assert.equal(cases.length,2,'ONE_WIRE setup/teardown changed');
        const release = lines.findIndex((s,i)=>i>cases[1] && i<cases[1]+6 && s.includes('pinMode(pin, INPUT);'));
        assert(release>0 && lines.slice(cases[0],cases[0]+10).some(s=>s.includes('pinMode(pin, INPUT_PULLUP);')));
        return [[cases[0]+1,/PeripheralManager::setupHardware\(/],[release+1,/PeripheralManager::teardownHardware\(/]];
    }
    const [statement,caller] = inline[d.id];
    const found = lines.flatMap((s,i)=>s.includes(statement)?[i+1]:[]);
    assert.equal(found.length,1,d.id+' 关键语句不唯一或已变化');
    return [[found[0],caller]];
}

function checkImage(target,data,app) {
    const chip = target.split('-')[0], id = chipIds[chip];
    assert(id!==undefined && data.length>=52 && data.subarray(0,6).equals(Buffer.from([127,69,76,70,1,1]))
        && data.readUInt16LE(16)===2 && data.readUInt16LE(18)===(/^esp32[cp]/.test(chip)?243:94),
        '仅接受目标架构的可执行 ELF');
    // ESP application descriptor after the 24-byte image + 8-byte segment headers.
    assert(app.length>=208 && app[0]===0xe9 && app.readUInt16LE(12)===id &&
        app.readUInt32LE(4)===data.readUInt32LE(24) && app.readUInt32LE(32)===0xabcd5432 &&
        app.subarray(176,208).toString('hex')===digest(data),'应用芯片、入口或内嵌 ELF 摘要不匹配');
}

// Diagnostic negative control only. SDK components can retain gc2145_detect
// when the FastBee camera implementation is switched off.
function disabledCamera(dir,nm) {
    const file=name=>fs.readFileSync(path.join(dir,name));
    const r=JSON.parse(file('receipt.json')), elf=file('firmware.elf'), bin=file('firmware.bin');
    assert(r.environment==='esp32p4-F16R32' && r.camera===false && r.releaseApproved===false &&
        r.mergedOfflineOnly===true && r.hashes['firmware.elf']===digest(elf) && r.hashes['firmware.bin']===digest(bin),
        '需要匹配的 P4 相机关停构建收据');
    checkImage(r.environment,elf,bin);
    const out=execFileSync(nm,['-C','--defined-only',path.join(dir,'firmware.elf')],
        {encoding:'utf8',timeout:60000,maxBuffer:32*1024*1024,windowsHide:true});
    const names=out.split(/\r?\n/).filter(line=>/^[0-9a-f]+ [tT] /.test(line));
    assert(names.some(s=>s.endsWith(' app_main')) && digest(elf)===digest(file('firmware.elf')));
    const sdk=names.find(s=>s.endsWith(' gc2145_detect'));
    const application=names.filter(s=>/CameraDriver|CameraPlatform/.test(s));
    assert(sdk && !application.length,'P4 负对照已变化，需重新审查');
    return {environment:r.environment,elfSha256:digest(elf),appSha256:digest(bin),sdk,
        camera:false,applicationSymbols:application.length,driver:'GC2145',result:'EXCLUDED'};
}

function textSymbols(table,demangle) {
    const symbols = [], mangled = [];
    for (const row of table.split(/\r?\n/)) {
        const m = row.match(/^([a-f0-9]+)\s+[lgw ]+\s*F\s+(\.(?:flash|iram0)\.text)\s+([a-f0-9]+)\s+(?:\.hidden )?(.+)$/);
        if (!m || !parseInt(m[1],16) || !parseInt(m[3],16)) continue;
        const name = m[4].replace(/(?:\$(?:lto_priv|isra|constprop|part)\$\d+)+$/,'');
        if (name.startsWith('_Z')) mangled.push(name);
        symbols.push({start:parseInt(m[1],16),size:parseInt(m[3],16),section:m[2],name});
    }
    if (mangled.length) {
        const names = demangle(mangled.join('\n')+'\n').trimEnd().split(/\r?\n/);
        assert.equal(names.length,mangled.length,'符号解码数量不符');
        let i=0;
        for (const sym of symbols) if (sym.name.startsWith('_Z')) sym.name=names[i++];
    }
    return symbols;
}

function findProof(d,symbols,locations,source) {
    const direct = signatures[d.id];
    if (direct) {
        const sym = symbols.find(s=>matchesFunction(direct,s.name));
        if (sym) return [{...sym}];
    }
    if (!inline[d.id] && d.id!=='ONE_WIRE') return null;
    const result=[];
    for (const [line,caller] of markers(d,source)) {
        const addresses = locations.get(path.basename(d.source)+':'+line) || [];
        const sym = symbols.find(s=>matchesFunction(caller,s.name) &&
            addresses.some(pc=>pc>=s.start && pc<s.start+s.size));
        if (!sym) return null;
        result.push({...sym,source:d.source,line,pc:addresses.find(pc=>pc>=sym.start && pc<sym.start+sym.size)});
    }
    return result;
}

function matchesFunction(pattern,name) {
    const match=pattern?.exec(name);
    // Reject a namespace lookalike, a thunk, or the name of an argument type.
    return !!match && /^(?:(?:FastBee|Screen|\(anonymous namespace\))::)*$/.test(name.slice(0,match.index))
        && !name.includes('::{lambda');
}

function verifyProof(d,proof,source) {
    assert(Array.isArray(proof) && proof.length,d.id+' 缺失链接证明');
    const expected = proof[0].line ? markers(d,source) : null;
    assert.equal(proof.length,expected?.length || 1);
    for (const [i,s] of proof.entries()) {
        assert(['.flash.text','.iram0.text'].includes(s.section) && Number.isSafeInteger(s.start) &&
            s.start>0 && Number.isSafeInteger(s.size) && s.size>0 && typeof s.name==='string');
        if (!expected) assert(matchesFunction(signatures[d.id],s.name),d.id+' 函数不匹配');
        else assert(s.source===d.source && s.line===expected[i][0] && matchesFunction(expected[i][1],s.name) &&
            Number.isSafeInteger(s.pc) && s.pc>=s.start && s.pc<s.start+s.size,d.id+' 内联证据不匹配');
    }
}

function inspect(environment,elf,nm,profileFile) {
    const board = profileFile ? OSPTEK : 'generic';
    const rows = require('./driver-inventory').generate([]).drivers.filter(d=>eligible(d,environment,board));
    assert(rows.length,'未登记环境或板级组合');
    assert(path.basename(path.dirname(elf))===environment && path.basename(elf)==='firmware.elf','ELF 路径不匹配');
    const bin = path.join(path.dirname(elf),'firmware.bin');
    const data=fs.readFileSync(elf), app=fs.readFileSync(bin);
    checkImage(environment,data,app);
    const elfSha256=digest(data), appSha256=digest(app);
    const profile = profileFile && JSON.parse(fs.readFileSync(profileFile,'utf8'));
    if (profile) verifyBoard(profile,elfSha256,appSha256);
    assert(/-nm(?:\.exe)?$/i.test(nm),'传入相应工具链的 nm 路径');
    const run = (name,args,input)=>execFileSync(nm.replace(/nm(?=\.exe$|$)/i,name),args,{
        input,encoding:'utf8',maxBuffer:160*1024*1024,timeout:120000,windowsHide:true
    });
    const symbols = textSymbols(run('objdump',['-tC',elf]),s=>run('c++filt',[],s));
    const locations = new Map();
    if (board==='generic') {
        const lines = run('readelf',['--debug-dump=decodedline',elf]);
        for (const m of lines.matchAll(/^(?:.*[/\\])?(PeripheralManager|SpiTftDisplayBackend|RgbDisplayBackend|SensorDriver)\.cpp\s+(\d+)\s+0x([a-f0-9]+)/gm)) {
            const key=m[1]+'.cpp:'+m[2];
            if (!locations.has(key)) locations.set(key,[]);
            locations.get(key).push(parseInt(m[3],16));
        }
    }
    assert(symbols.length && elfSha256===digest(fs.readFileSync(elf)) && appSha256===digest(fs.readFileSync(bin)),
        '检查中输入变化或无文本函数');
    const linked={}, unresolved=[];
    for (const d of rows) {
        const source=fs.readFileSync(path.join(root,d.source),'utf8');
        const proof=findProof(d,symbols,locations,source);
        if (proof) {
            verifyProof(d,proof,source);
            linked[d.id]=proof;
        } else unresolved.push(d.id);
    }
    return {environment,board,elfSha256,appSha256,tool:path.basename(nm),
        ...(profile && {profile:{boardProfile:profile.boardProfile,sourceStable:profile.sourceStable,
            exitCode:profile.exitCode,defines:profile.defines.filter(flag=>boardFlags.includes(flag.slice(2).split('=')[0])),
            iniSha256:profile.iniSha256,
            resolvedSdkconfigSha256:profile.resolvedSdkconfigSha256,files:profile.files}}),linked,unresolved};
}

function verifyBoard(profile,elfHash,appHash) {
    assert(profile?.boardProfile===OSPTEK && profile.sourceStable===true && profile.exitCode===0 &&
        /^[a-f0-9]{64}$/.test(profile.iniSha256) && /^[a-f0-9]{64}$/.test(profile.resolvedSdkconfigSha256) &&
        profile.files['firmware.elf']===elfHash && profile.files['firmware.bin']===appHash &&
        boardFlags.every(key=>
            profile.defines.filter(s=>s.startsWith('-D'+key+'=')).join('')==='-D'+key+'=1'),
        'OSPTek 需要同一专用构建的 SDK、宏和产物摘要');
}

// Extra translation units used by the proof, outside the primary catalog entry.
const inputsByDriver = {
    GPIO_IRQ:['src/core/PeripheralManagerDiagnostics.cpp','src/core/PeripheralManagerIo.cpp','src/core/ManagedPinIo.cpp'],
    DAC:['src/core/ManagedPinIo.cpp','src/core/PeripheralManager.cpp'],
    SHT30:['include/peripherals/drivers/SHT31Driver.h'],
    ES8311:['include/camera/boards/Jc1060P470C.h','src/core/AudioService.cpp','include/core/AudioService.h'],
    FT6336:['src/screen/ScreenRuntime.cpp'],
    CST816D:['src/screen/ScreenDevice.cpp','include/screen/ScreenBackend.h'],
    ST7796:['src/core/SpiBusInitializer.cpp','include/screen/ScreenBackend.h'],
    RGB800:['src/screen/SpiTftDisplayBackend.cpp','src/screen/ScreenRuntime.cpp','include/screen/ScreenBackend.h'],
    PCA9557:['include/peripherals/OsptekPca9557.h']
};
function proofInputs(ids) {
    const files=new Set(['platformio.ini','include/core/FeatureFlags.h','include/core/ChipConfig.h',
        'include/core/PeripheralTypes.h','include/core/PeripheralConfig.h']);
    for (const id of ids) {
        const d=drivers.find(x=>x.id===id);
        files.add(d.source);
        for (const file of inputsByDriver[id] || []) files.add(file);
        if (['CURRENT','CURRENT_LOOP','VOLTAGE','ULTRASONIC'].includes(id)) files.add('src/core/PeriphExecExecutor.cpp');
    }
    return [...files].sort();
}

// The locked build records these values while it still owns the artifacts.
// A later inspection must not pair an old binary with a fresh source snapshot.
function verifyBuildRecord(status,key,snapshotSha256,report) {
    const expected = { [key]:'0',['stable-'+key]:'0',['inputs-'+key]:snapshotSha256,
        ['elf-'+key]:report.elfSha256,['bin-'+key]:report.appSha256 };
    for (const [field,value] of Object.entries(expected))
        assert.deepEqual(status.filter(x=>x.startsWith(field+'=')),[field+'='+value],
            '构建记录缺失、重复或与输入产物不匹配 '+field);
}

// Print a candidate, never change the approved baseline.
function candidate(environment,elf,nm,snapshotFile,statusFile,date,command,profileFile) {
    assert(command && /^\d{4}-\d\d-\d\d$/.test(date),'缺少构建命令或日期');
    const status=fs.readFileSync(statusFile,'utf8').trim().split(/\s+/);
    const key=profileFile?OSPTEK:environment;
    for (const field of [key,'stable-'+key]) assert.deepEqual(status.filter(x=>x.startsWith(field+'=')),
        [field+'=0'],'构建或输入稳定性检查未通过 '+field);
    const bytes=fs.readFileSync(snapshotFile);
    const snapshot=JSON.parse(bytes);
    const report=inspect(environment,elf,nm,profileFile);
    verifyBuildRecord(status,key,digest(bytes),report);
    report.snapshotSha256=digest(bytes);
    const ids=Object.keys(report.linked);
    assert(ids.length,'无有效链接证据');
    const inputs=proofInputs(ids);
    for (const f of inputs) assert.equal(snapshot[f],digest(fs.readFileSync(path.join(root,f))),f+' 已变化');
    const configuration=report.profile?.iniSha256 || digest(bytes);
    const log='docs/driver-reliability/links/'+environment+'-'+report.board+'.json';
    const text=JSON.stringify({...report,configuration},null,2)+'\n';
    const receipt={stage:'compiled',target:environment,board:report.board,configuration,date,command,
        exitCode:0,log,logSha256:hash(normalize(text)),elfSha256:report.elfSha256,appSha256:report.appSha256,
        snapshotSha256:report.snapshotSha256,
        drivers:ids,inputs,inputSha256:require('./driver-inventory').fingerprint(inputs),checks:{linked:true}};
    return {receipt,report:JSON.parse(text)};
}
module.exports = {inspect,signatures,eligible,verifyProof,verifyBoard,textSymbols,checkImage,findProof,OSPTEK,proofInputs,candidate,verifyBuildRecord};
if (require.main===module) {
    const args=process.argv.slice(2);
    const result=args[0]==='--receipt'?candidate(...args.slice(1)):
        args[0]==='--p4-disabled'?disabledCamera(...args.slice(1)):inspect(...args);
    console.log(JSON.stringify(result,null,2));
}
