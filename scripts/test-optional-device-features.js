'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const {plan} = require('./configure-build-features');
const {resolveBuildFlagsFromIni, capabilitiesFromBuildFlags} = require('./web-profile');
const {selectSource, keys} = require('./optional-device-features');
const {official} = require('./lib/firmware-identity');
const path = require('node:path');
const vm = require('node:vm');
const {createPrivateRuntimeMinifier, selectNetworkSource} = require('./web-private-properties');
const initial = fs.readFileSync('platformio.ini', 'utf8');
const clean = official.reduce((s,env) => plan(s,[env,'--reset']).text,initial);
function variant(env,on,ini=clean) {
    const args = [env,'--on',on];
    const {text} = plan(ini,args);
    assert.equal(plan(text,args).text,text);
    assert.equal(plan(text,[env,'--reset']).text,ini);
    const flags = resolveBuildFlagsFromIni(text,env).buildFlags;
    const caps = capabilitiesFromBuildFlags(flags,env);
    require('./validate-feature-budgets').check(env + ' ' + on, flags);
    for(const key of keys) assert.equal(!!caps[key],on.split(',').includes(key),key);
    return caps;
}
const big = 'esp32s3-F16R8';
for (const env of official) {
    for (const key of keys) {
        const before = resolveBuildFlagsFromIni(clean,env).buildFlags;
        assert(!capabilitiesFromBuildFlags(before,env)[key]);
        if (env.includes('F4R0')) assert.throws(()=>plan(clean,[env,'--on',key]));
    }
}
assert.throws(() => plan(clean,[big,'--on','modbusSlave,uartFrames,loraUart']), /两个位置/);
variant(big,'modbusSlave,uartFrames');
variant(big,'uartFrames,loraUart');
variant(big,'ble');
for (const [from,to] of [['esp32-s3-devkitc1-n16r8','esp32-s3-devkitc1-n8r8'],
    ['partitions/16MB.csv','partitions/8MB.csv'],['board_build.psram = enabled','board_build.psram = disabled']])
    assert.throws(() => plan(clean.replaceAll(from,to),[big,'--on','ble']), /板卡/);
variant('esp32-F8R0','uartFrames,loraUart');
variant('esp32s3-F8R8','sdBackground');
const pins = ['BCLK','WS','DOUT'].map((k,i)=>'\t-DFASTBEE_SD_I2S_'+k+'='+(14+i)).join('\n');
const fixture = clean.replace(/\r\n/g,'\n').replace(/(\[env:esp32s3-F16R8\][\s\S]*?\nbuild_flags =\n)/,'$1'+pins+'\n');
variant(big,'sdBackground,sdAudio',fixture);
for (const key of ['sdAudio','loraUart','uartFrames,ble','ble,espNow','modbusSlave,sdBackground'])
    assert.throws(()=>plan(clean,[big,'--on',key]));
assert.throws(()=>plan(clean,[big,'--on','modbusSlave','--off','modbus']));
assert.throws(()=>plan(clean,['esp32s3-F8R8','--on','ble']));
assert.throws(()=>plan(clean,['esp32-F8R0','--on','modbusSlave']));
const block = 'first\n/* ext:ble:start */\noptional\n/* ext:ble:end */\nend';
assert.equal(selectSource(block,{}),'first\nend');
assert.equal(selectSource(block,{ble:true}),'first\noptional\nend');
for(const invalid of [block.replace(':end',':start'),block.replace('ble:','other:'),block.slice(0,-7)])
    assert.throws(()=>selectSource(invalid,{}));
const auditor = createPrivateRuntimeMinifier();
const driverWeb = ['network.js','peripheral-io.js','peripheral-save.js','peripherals.js'];
for (const file of [...driverWeb,'feature-config.js','protocol/protocol-config.js']) {
    const src = fs.readFileSync(path.join('web-src/modules/runtime', file), 'utf8').replace(/^\uFEFF/,'');
    assert(src.includes('ext:'),file);
    for (const caps of [{ble:false}, {sdBackground:true}, {sdAudio:true}, {modbusSlave:true, uartFrames:true},
                        {loraUart:true, uartFrames:true}, {ble:true}]) {
        const selected = selectSource(src,caps);
        const text = file === 'network.js' ? selectNetworkSource(selected,{ble:false,...caps}) : selected;
        new vm.Script(text,{filename:file});
        assert(!text.includes('/* ext:'));
        if (file === 'network.js') {
            assert.equal(text.includes('_endBleView'), !!caps.ble);
            assert.equal(text.includes('/api/ble/provision/start'), !!caps.ble);
        }
        if (!caps.modbusSlave && file.includes('protocol')) assert(!text.includes('modbusSlave'));
    }
    if (file === 'network.js') {
        assert.throws(()=>auditor.minify(file, 'void 0;', {ble:false}), /changed after/);
        for (const ble of [false,true]) {
            const min = auditor.minify(file,src,{ble});
            assert.equal(min.includes('/api/ble/provision/start'),ble);
            assert.equal(min.includes('ble-prov-'),ble);
        }
    }
}
console.log('PASS opt-in device capabilities, reset, dependencies, exclusions and Web stripping');
