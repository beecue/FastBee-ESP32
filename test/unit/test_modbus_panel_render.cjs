'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const helpers = require('../../scripts/web-private-properties');
const source = fs.readFileSync(path.resolve(__dirname, '../../web-src/modules/runtime/periph-exec-modbus.js'), 'utf8');
const output = helpers.createPrivateRuntimeMinifier().minify('periph-exec-modbus.js', source);
for (const [code, key] of [[source, k => k], [output, k => helpers.MAPPING[k] || k]]) {
    const app = {[key('_setSectionVisible')](box, visible) { box.visible = visible; }};
    vm.runInNewContext(code, {AppState:app, escapeHtml: s => s.replace(/"/g, '&quot;')});
    const box = {classList:new Set()};
    box.classList.remove = box.classList.delete;
    for (const trigger of [false,true]) {
        const show = raw => app[key(trigger ? '_showModbusTriggerCtrlPanel' : '_showModbusCtrlPanel')](box, trigger ? 0 : 'modbus:0', raw);
        app[key('_modbusDevices')] = [];
        show('{}');
        assert.ok(box.visible && box.innerHTML.includes('未找到对应子设备'));
        for (const type of ['motor','pwm','relay','pid']) {
            app[key('_modbusDevices')] = [{deviceType:type,channelCount:3,pwmResolution:10}];
            show(JSON.stringify({ctrl:[{c:2, a:type==='motor'?'stop':'off', v:321, p:'D'}]}));
            assert.equal(box.classList.has('pe-ctrl-single'), !trigger && type==='motor');
            if (type !== 'motor') assert.ok(box.innerHTML.includes(trigger ? '匹配通道' : '选择通道') && box.innerHTML.includes('value="2" selected'));
            if (type === 'motor' || type === 'relay') {
                assert.ok(box.innerHTML.includes(trigger ? '匹配动作' : '子设备动作'));
                assert.ok(box.innerHTML.includes(type==='motor'?'value="stop" selected':'value="off" selected'));
            } else assert.ok(box.innerHTML.includes('value="321"') &&
                box.innerHTML.includes(type === 'pid' ? 'value="D" selected' : 'max="1023"'));
        }
    }
}
console.log('Modbus trigger/action controls passed for the source and release writer.');
