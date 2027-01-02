'use strict';

// P4 experiments never earn ordinary image or hardware credit. Verify them in
// their own scope, both on import and on a clean checkout without local ELFs.
const assert = require('node:assert/strict');
const crypto = require('node:crypto');
const fs = require('node:fs');
const path = require('node:path');
const root = path.resolve(__dirname, '..');
const target = 'esp32p4-F16R32';
const profiles = { JD9165:'jc1060p470c-i-w-y-v3', GC2145:'hiwonder-p4c5-cam' };
const digest = data => crypto.createHash('sha256').update(data).digest('hex');
const sha = value => assert.match(value, /^[0-9a-f]{64}$/, 'P4 缺少 SHA-256');
const model = '0bc5326cab0f004c9525a2e3e83899b3e7a68796debb2d21c13935329b8006cc';
const common = ['platformio.ini','include/core/FeatureFlags.h','include/core/ChipConfig.h',
    'include/core/BoardProfile.h','src/core/BoardProfile.cpp','src/main.cpp','scripts/idf/p4-application.lock',
    'scripts/idf/p4_driver_proof.py','scripts/idf/probe_p4_arduino.py','scripts/idf/probe_p4_atomic.py',
    'scripts/idf/camera_bsp.py','scripts/idf/libraries.json','scripts/idf/components.json',
    'scripts/idf/probe_p4_application.py','scripts/idf/entry.py','scripts/idf/build.py'];
const sources = {
    JD9165:['src/screen/JcDisplayBackend.cpp','src/screen/JcJd9165Init.h','src/screen/SpiTftDisplayBackend.cpp',
        'src/screen/Gt911TouchBackend.cpp','include/screen/ScreenBackend.h','include/core/PeripheralConfig.h',
        'src/core/PeripheralManager.cpp','src/core/RuntimeFeatureManager.cpp','src/peripherals/AudioEs8311.cpp',
        'src/screen/ScreenRuntime.cpp',
        'include/camera/boards/Jc1060P470C.h','scripts/idf/probe_jc1060.py','scripts/idf/jc_dsi_patch.py',
        'patches/idf/jc1060-dsi-5.5.4.inc'],
    GC2145:['include/camera/boards/HiwonderP4C5Cam.h','include/camera/p4/CsiSource.h',
        'include/camera/p4/CameraPlatform.h','include/camera/p4/VideoCapture.h','include/camera/p4/H264Encoder.h',
        'include/camera/p4/PersonDetector.h','include/camera/gb/Endpoint.h','include/core/CameraService.h',
        'include/peripherals/drivers/P4CameraDriver.h','scripts/idf/probe_camera.py',
        'scripts/idf/p4_firmware.py']
};
const proofInputs = id => [...common,...sources[id]].sort();

function checkScope(id, data) {
    assert(Object.hasOwn(profiles,id) && data.environment===target && data.profile===profiles[id] &&
        data.coprocessor===(id==='JD9165'?'esp32c6':'esp32c5'), 'P4 档案、协处理器或容量不匹配');
    assert(data.profileStatus==='UNVERIFIED' && data.hardware==='NOT_RUN' && data.written===false &&
        data.verified===false && data.releaseApproved===false && data.camera===false, 'P4 探针越过验证范围');
    assert(Number.isSafeInteger(data.applicationUnits) && data.applicationUnits>0);
    sha(data.inputs);
}

function checkFlags(flags,display,audio,jc,syntax=false) {
    const selected = flags.filter(f=>/^-DFASTBEE_(BOARD_|CAMERA_|ENABLE_(CAMERA|SCREEN_UI\b|SCREEN_PANEL\b|AUDIO\b|VOICE_CHAT\b)|JC_P4_DISPLAY\b)|^-UFASTBEE_|^-fsyntax-only$/.test(f));
    const expected = ['-DFASTBEE_ENABLE_CAMERA_PERSON=0','-DFASTBEE_ENABLE_VOICE_CHAT=0',
        '-DFASTBEE_ENABLE_CAMERA='+Number(syntax),'-DFASTBEE_ENABLE_AUDIO='+Number(audio),
        '-DFASTBEE_ENABLE_SCREEN_UI='+Number(display),'-DFASTBEE_ENABLE_SCREEN_PANEL='+Number(display),
        ...jc?['-DFASTBEE_BOARD_JC1060P470C=1','-DFASTBEE_JC_P4_DISPLAY='+Number(display)]:
            ['-DFASTBEE_BOARD_HIWONDER_P4C5_CAM=1']];
    if (syntax) expected.push('-fsyntax-only','-DFASTBEE_CAMERA_PROFILE_VERIFIED=1',
        '-DFASTBEE_CAMERA_MIN_DRAM_KB=1','-DFASTBEE_CAMERA_FLASH_KB=1','-DFASTBEE_CAMERA_RAM_BYTES=1');
    assert.deepEqual(selected.sort(),expected.sort(),'P4 开关冲突或仿真参数进入链接');
    return selected;
}

const entryPoints = ['app_main','_Z5setupv','_Z4loopv','esp_hosted_init'];
const displayFunctions = [/^_ZN7FastBee6Screen22createJcDisplayBackendERK19DisplayConfigParamsR6String$/,
    /^_ZN7FastBee6Screen12_GLOBAL__N_116JcDisplayBackend5beginERK19DisplayConfigParamsR6String$/,
    /^_ZN7FastBee6Screen12_GLOBAL__N_116JcDisplayBackend10pushPixelsEttttPKtj$/,
    /^_ZN7FastBee6Screen12_GLOBAL__N_116JcDisplayBackend4stopER6String$/,
    /^_ZN7FastBee6Screen12_GLOBAL__N_117Gt911TouchBackend5beginERK19DisplayConfigParamsR6String$/,
    'esp_lcd_new_dsi_bus','esp_lcd_new_panel_io_dbi','esp_lcd_new_panel_dpi'];
// Itanium encodes RGB565LE as Layout 2. A Packed420 instantiation, or merely
// mentioning CameraDriver in a parameter type, cannot satisfy these checks.
const rgbDriver = '_ZN7FastBee6Camera2P412CameraDriverI5BoardLNS1_12VideoCapture6LayoutE2ELb0EE';
const csi = '_ZN7FastBee6Camera2P49CsiSourceINS0_6Boards15HiwonderP4C5CamEE';
const cameraFunctions = ['fastbee_camera_link_probe',
    '_ZL8csiProbeRN7FastBee6Camera2P49CsiSourceINS0_6Boards15HiwonderP4C5CamEEE',
    '_ZL13endpointProbeRN7FastBee6Camera2Gb8EndpointINS0_13CameraServiceINS0_2P412CameraDriverI5Board'+
        'LNS4_12VideoCapture6LayoutE2ELb0EEE8FeaturesEENS1_3UdpEEEmybSt17basic_string_viewIcSt11char_traitsIcEEmy',
    rgbDriver+'4nextEbbyRNS0_10AccessUnitE',rgbDriver+'5startENS0_5StageE',rgbDriver+'7releaseENS0_5StageE',
    csi+'8openSlotEv',csi+'9closeSlotEv',
    'esp_video_init','esp_h264_enc_hw_new'];

function verifyElf(run, mode) {
    sha(run.elfSha256);
    const { machine, loads, symbols } = run.witness;
    assert(machine==='EM_RISCV' && loads.length && symbols.length,'P4 缺少 RISC-V ELF 证据');
    for (const [base,length,flags] of loads) {
        assert([base,length,flags].every(n=>Number.isSafeInteger(n) && n>=0) && base+length<=2**32 && flags<=7);
    }
    for (const s of symbols) {
        assert(Number.isInteger(s.segment) && loads[s.segment] && Number.isSafeInteger(s.address) &&
            Number.isSafeInteger(s.size) && s.size>0 && typeof s.name==='string');
        const [base,length,flags] = loads[s.segment];
        assert(s.address>=base && s.address+s.size<=base+length,'P4 符号超出加载段');
        assert(s.kind==='STT_OBJECT' ? s.section==='.flash.rodata' :
            s.kind==='STT_FUNC' && (flags&1) && /^\.(flash|iram\d*)\.text$/.test(s.section),'P4 符号类型或区域无效');
    }
    const camera = ['component','disabled'].includes(mode);
    const required = [...entryPoints,...camera?['gc2145_detect','__esp_cam_sensor_detect_fn_gc2145_detect_ESP_CAM_SENSOR_MIPI_CSI']:[],
        ...mode==='component'?cameraFunctions:[],...mode==='screen'?displayFunctions:[]];
    const keep = required.map(pattern=>{
        const row = symbols.find(s=>s.kind==='STT_FUNC' &&
            (typeof pattern==='string'?s.name===pattern:pattern.test(s.name)));
        assert(row,'P4 ELF 缺少 '+pattern);
        return row;
    });
    if (mode==='screen') {
        const table = symbols.find(s=>s.kind==='STT_OBJECT' && s.name==='_ZN7FastBee6ScreenL15kJcNewPanelInitE');
        assert(table && table.size===61*17,'缺少 JD9165 New Panel 完整初始化表');
        keep.push(table);
    } else assert(!symbols.some(s=>/JcDisplayBackend|kJcNewPanelInit|esp_lcd_new_dsi_bus/.test(s.name)),
        '关闭显示后仍有面板实现');
    if (mode!=='component') assert(!symbols.some(s=>/fastbee_camera_link_probe|CameraDriverI|CsiSourceI|csiProbe|endpointProbe|esp_video_init|esp_h264_enc_hw_new/.test(s.name)),
        '关闭相机探针后仍有相机实现');
    return keep;
}

function checkEffective(effective) {
    for (const key of ['sdkconfig','sdkconfig.defaults','dependencies.lock','main/CMakeLists.txt',
        'build/compile_commands.json']) sha(effective[key]);
    const lock=fs.readFileSync(path.join(root,'scripts/idf/p4-application.lock'),'utf8').replace(/\r\n/g,'\n');
    assert([digest(lock),digest(lock.replace(/\n/g,'\r\n'))].includes(effective['dependencies.lock']),
        'P4 实际依赖与仓库锁文件不匹配');
}

const loadBytes = run => run.witness.loads.reduce((n,s)=>n+s[1],0);

function validate(id, data) {
    checkScope(id,data);
    assert(data.temporaryElfOnly===true && !data.appSha256,'临时 ELF 不能作发布镜像');
    checkEffective(data.effective);
    const elfs = new Set();
    const link = (run,mode)=>{
        const rows = verifyElf(run,mode);
        assert(!elfs.has(run.elfSha256),'P4 对照组重复使用同一 ELF');
        elfs.add(run.elfSha256);
        return rows;
    };
    if (id==='JD9165') {
        assert(data.display===true && data.audio===true && data.voiceChat===false && data.sdioVerified===false &&
            Number.isInteger(data.revisionAssumption) && data.revisionAssumption>=301 && data.revisionAssumption<=399);
        const { screen, base } = data.comparisons;
        for (const run of [data,screen,base]) {
            checkFlags(run.buildFlags,run!==base,run===data,true);
            checkEffective(run.effective);
            for (const file of ['sdkconfig','dependencies.lock']) assert.equal(run.effective[file],data.effective[file]);
            for (const name of ['JcDisplayBackend.cpp','BoardProfile.cpp','Gt911TouchBackend.cpp','ScreenRuntime.cpp','AudioEs8311.cpp',
                ...run===base?[]:['esp_lcd_mipi_dsi_bus.c','esp_lcd_panel_io_dbi.c','esp_lcd_panel_dpi.c']])
                sha(run.objects[name]);
            assert.equal(run.loadSegmentBytes,loadBytes(run));
            link(run,run===base?'base':'screen');
        }
        assert.equal(new Set([data,screen,base].map(run=>run.effective['build/compile_commands.json'])).size,3,
            'JC 三组对照须分别生成编译命令');
        assert.notEqual(screen.objects['AudioEs8311.cpp'],data.objects['AudioEs8311.cpp']);
        const dsiFiles = ['esp_lcd_mipi_dsi_bus.c','esp_lcd_panel_io_dbi.c','esp_lcd_panel_dpi.c'];
        for (const file of dsiFiles) {
            const key = 'components/esp_lcd/dsi/'+file;
            sha(data.effective[key]);
            for (const run of [screen,base]) assert.equal(run.effective[key],data.effective[key],'DSI 补丁输入不一致');
            assert.equal(screen.objects[file],data.objects[file],'DSI 目标文件不一致');
        }
        assert.notEqual(screen.objects['JcDisplayBackend.cpp'],base.objects['JcDisplayBackend.cpp']);
        return {kind:'TEMPORARY_APPLICATION_ELF',control:'DISPLAY_OFF',revisionAssumption:data.revisionAssumption,
            screenOnlyElf:screen.elfSha256,baseElf:base.elfSha256,screenLoadDelta:screen.loadSegmentBytes-base.loadSegmentBytes,
            audioLoadDelta:data.loadSegmentBytes-screen.loadSegmentBytes};
    }
    assert(data.mode==='component' && data.synthetic===false && Number.isSafeInteger(data.compiledUnits) &&
        data.compiledUnits>data.applicationUnits);
    for (const run of [data,data.syntax]) assert(run.revisionAssumption===103 && run.minimumRevision===100 &&
        run.flashMHz===40,'幻尔 P4 修订组或 Flash 时钟不匹配');
    checkFlags(data.buildFlags,false,false,false);
    sha(data.anchorSha256);
    sha(data.archiveSha256);
    sha(data.bsp);
    sha(data.effective['camera_anchor.cpp']);
    for (const run of [data,data.disabled]) {
        sha(run.cmakeSha256);
        sha(run.ninjaSha256);
        link(run,run===data?'component':'disabled');
    }
    assert.notEqual(data.cmakeSha256,data.disabled.cmakeSha256);
    assert.notEqual(data.ninjaSha256,data.disabled.ninjaSha256);
    const detector = data.detector;
    assert(detector.mode==='STANDALONE_MODEL_ELF' && detector.inference==='NOT_RUN' &&
        detector.hardware==='NOT_RUN' && detector.modelSha256===model && !elfs.has(detector.elfSha256),
        '检测适配器只能由独立模型链接证明');
    for (const key of ['elfSha256','logSha256','inputSha256']) sha(detector[key]);
    const syntax = data.syntax;
    checkScope(id,syntax);
    checkEffective(syntax.effective);
    sha(syntax.effective['main_person.cpp']);
    checkFlags(syntax.buildFlags,false,false,false,true);
    assert(syntax.mode==='syntax' && syntax.synthetic===true && syntax.applicationObjects===0 &&
        syntax.linked===false && syntax.temporaryElfOnly===false && !syntax.elfSha256 && !syntax.witness &&
        syntax.applicationUnits===data.applicationUnits && syntax.compiledUnits===data.applicationUnits+1 &&
        syntax.bsp===data.bsp && syntax.effective['dependencies.lock']===data.effective['dependencies.lock'],
        'GC2145 语法检查必须同源、单独覆盖检测适配器且不产生应用对象');
    return {kind:'DORMANT_COMPONENT_ELF',control:'ANCHOR_REMOVED',disabledElf:data.disabled.elfSha256,
        componentLoadDelta:loadBytes(data)-loadBytes(data.disabled),
        revisionAssumption:data.revisionAssumption,minimumRevision:data.minimumRevision,flashMHz:data.flashMHz,
        syntheticSyntaxUnits:syntax.compiledUnits,applicationObjectsFromSyntax:0,detector};
}

function modelReceipt(directory) {
    const read = name=>fs.readFileSync(path.join(directory,name));
    const snapshot = read('person-inputs.json');
    assert(snapshot.equals(read('person-after.json')),'独立检测适配器输入变化');
    const files = JSON.parse(snapshot);
    for (const name of ['scripts/idf/probe_camera.py','scripts/idf/camera_bsp.py','include/camera/p4/PersonDetector.h'])
        assert.equal(files[name],digest(fs.readFileSync(path.join(root,name))),name);
    const log=read('person.log').toString('utf8').replace(/\r\n/g,'\n');
    const lines=log.trim().split('\n');
    for (const text of ['P4C5 host config verified, hardware NOT_RUN','CONFIG_IDF_TARGET="esp32p4"',
        'CONFIG_ESP_HOSTED_IDF_SLAVE_TARGET="esp32c5"','Embedded PICO_S8_V1 SHA256 '+model,
        'Pedestrian adapter and PICO_S8_V1 linked. Inference NOT_RUN'])
        assert(lines.includes(text),'缺少独立模型证据 '+text);
    const matches = [...log.matchAll(/^ELF SHA256 ([a-f0-9]{64})$/gm)];
    assert.equal(matches.length,1);
    return {mode:'STANDALONE_MODEL_ELF',inputSha256:digest(snapshot),logSha256:digest(log),
        elfSha256:matches[0][1],modelSha256:model,inference:'NOT_RUN',hardware:'NOT_RUN'};
}

// The input map is a flat dictionary of paths to SHA-256, encoded by entry.digest().
function readRun(id,folder) {
    const read = name=>JSON.parse(fs.readFileSync(path.join(folder,name),'utf8'));
    const files = read('inputs.json'), raw = read('receipt.json');
    const manifest = '{'+Object.keys(files).sort().map(key=>JSON.stringify(key)+': '+JSON.stringify(files[key])).join(', ')+'}';
    const ascii = manifest.replace(/[^\x00-\x7f]/g,c=>'\\u'+c.charCodeAt(0).toString(16).padStart(4,'0'));
    assert.equal(digest(ascii),raw.inputs,'P4 输入清单与收据不一致');
    for (const file of proofInputs(id)) assert.equal(digest(fs.readFileSync(path.join(root,file))),files[file],file+' 构建输入已变化');
    return raw;
}

// Retain a small reviewable subset of the raw receipt. Validate BEFORE dropping
// candidate symbols so a negative control cannot hide unexpected definitions.
function compact(id,raw) {
    validate(id,raw);
    function trim(run,mode,display=false,audio=false) {
        run.witness.symbols=verifyElf(run,mode);
        if (run.buildFlags) run.buildFlags=checkFlags(run.buildFlags,display,audio,id==='JD9165');
        if (run.effective) {
            run.effective=Object.fromEntries(Object.entries(run.effective).filter(([key])=>
                !key.startsWith('components/') || key.startsWith('components/esp_lcd/dsi/')));
        }
        delete run.sections;
    }
    if (id==='JD9165') {
        trim(raw,'screen',true,true);
        trim(raw.comparisons.screen,'screen',true,false);
        trim(raw.comparisons.base,'base');
    } else {
        trim(raw,'component');
        trim(raw.disabled,'disabled');
        raw.syntax.buildFlags=checkFlags(raw.syntax.buildFlags,false,false,false,true);
    }
    validate(id,raw);
    return raw;
}

function candidate(id,status,date,command,folder,syntax) {
    assert(Object.hasOwn(profiles,id) && status && folder && !!syntax===(id==='GC2145') &&
        /^\d{4}-\d\d-\d\d$/.test(date) && command,
        'node scripts/driver-inventory-p4.js JD9165|GC2145 status date command receipt-directory [syntax-directory]');
    const codes = fs.readFileSync(status,'utf8').trim().split(/\s+/);
    for (const key of id==='JD9165'?['jc']:['gc103','syntax103','person','stable-person'])
        assert.deepEqual(codes.filter(x=>x.startsWith(key+'=')),[key+'=0'],'缺少唯一的零退出码 '+key);
    const raw = readRun(id,folder);
    if (syntax) {
        raw.syntax=readRun(id,syntax);
        raw.detector=modelReceipt(path.dirname(status));
    }
    const proof = compact(id,raw);
    const inputs = proofInputs(id);
    const { fingerprint } = require('./driver-inventory');
    const log = 'docs/driver-reliability/links/p4-'+id+'.json';
    const receipt = {stage:'probe',target,board:proof.profile,date,command,exitCode:0,log,
        logSha256:digest(JSON.stringify(proof,null,2)+'\n'),elfSha256:proof.elfSha256,
        drivers:[id],inputs,inputSha256:fingerprint(inputs)};
    return {receipt,proof};
}

module.exports = { proofInputs, validate, verifyElf, candidate };
if (require.main===module) console.log(JSON.stringify(candidate(...process.argv.slice(2)),null,2));
