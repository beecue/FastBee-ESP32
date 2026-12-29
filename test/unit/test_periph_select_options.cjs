'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const {MAPPING, createPrivateRuntimeMinifier} = require('../../scripts/web-private-properties');
const writer = createPrivateRuntimeMinifier();
const loads = [];
for (const minified of [false, true]) {
    const key = name => minified ? MAPPING[name] || name : name;
    const app = {registerModule(name, methods) { Object.assign(this, methods); }};
    const escapeHtml = s => String(s).replace(/&/g, '&amp;').replace(/"/g, '&quot;').replace(/</g, '&lt;');
    const ctx = vm.createContext({AppState: app, window: {}, document: {
        getElementById() { return null; }, createElement() { return {}; }
    }, escapeHtml});
    for (const name of ['periph-exec.js', 'periph-exec-modbus.js']) {
        const src = fs.readFileSync(path.join(__dirname, '../../web-src/modules/runtime', name), 'utf8');
        vm.runInContext(minified ? writer.minify(name, src) : src, ctx);
    }
    const tasks = app[key('_masterTasks')] = [
        {enabled:false, name:'disabled'},
        {name:'A<B', functionCode:2, startAddress:7, quantity:8},
        {slaveAddress:3, functionCode:99}
    ];
    const devices = app[key('_modbusDevices')] = [{enabled:false}, {deviceType:'motor', name:'B&C'}];
    app[key('_pePeripherals')] = [{id:'io', type:13, name:'Input'}, {id:'io2', type:14, name:'Other'},
        {id:'ev"', type:60, name:'<evt>'}, {id:'hidden', type:51, name:'Private'}];
    app[key('_peExecRules')] = [{id:'r"', enabled:false}, {id:'r2', name:'Run'}];
    const select = (poll, event, rule) => {
        const node = {};
        app[key('_populatePeriphSelect')](node, 'keep', poll, event, rule);
        assert.equal(node.value, 'keep');
        return node.innerHTML;
    };
    assert.equal(select(true, true, true), '<option value="">-- 选择执行规则 --</option><optgroup label="执行规则">' +
        '<option value="r&quot;">r&quot; [禁用]</option><option value="r2">Run [启用]</option></optgroup>');
    assert.equal(select(true, true), '<option value="">-- 选择外设 --</option><optgroup label="设备事件">' +
        '<option value="ev&quot;">&lt;evt> (ev&quot;)</option></optgroup>');
    const hardware = select();
    assert.ok(hardware.includes('硬件外设') && !hardware.includes('Private'));
    assert.ok(hardware.includes('<option value="modbus:1">B&amp;C (步进电机, Addr 1)</option>'));
    assert.equal(select(true), '<option value="">-- 选择外设 --</option><optgroup label="采集设备">' +
        '<option value="modbus-task:1">A&lt;B (FC02 @7 x8)</option><option value="modbus-task:2">Slave 3 (FC03 @0 x10)</option></optgroup>');
    const panel = {}, show = value => { app[key('_populateModbusDevicePanel')](panel, value); return panel.innerHTML; };
    assert.ok(show('{"poll":[1]}').includes('value="sensor-1" selected>A&lt;B (FC02 @7 x8)'));
    assert.ok(show('2,1').includes('value="sensor-2" selected>Slave 3 (FC03 @0 x10)'));
    assert.ok(!show('{bad').includes(' selected'));
    tasks.forEach(t => t.enabled = false);
    devices[1].enabled = false;
    assert.equal(select(true), '<option value="">-- 选择外设 --</option>');
    assert.ok(!select().includes('Modbus 子设备'));
    assert.ok(!show('0').includes('sensor-'));
    tasks.length = 0;
    assert.equal(show(''), '<span class="pe-empty-inline">暂无子设备</span>');
    for (const button of [false, true]) {
        const node = {options: [], appendChild(option) { this.options.push(option); }};
        app[key(button ? '_populateButtonPeriphSelect' : '_populateTriggerPeriphSelect')](node, 'io2');
        assert.equal(node.value, 'io2');
        assert.deepEqual(node.options.map(o => o.value), button ? ['io','io2'] : ['io','io2','ev"','hidden']);
        assert.equal(node.options[0].textContent, 'Input (io)');
    }
    const poll = {triggerType:5, intervalSec:1, pollResponseTimeout:3100, pollMaxRetries:3, pollInterPollDelay:50};
    const warnings = app[key('_buildPeriphExecFormWarnings')]([null, poll, poll, {...poll, triggerType:2}]);
    assert.deepEqual(Array.from(warnings), ['轮询间隔 (秒) < 5s','响应超时 (ms) > 3000ms','最大重试次数 > 2','请求间隔 (ms) < 100ms']);
    assert.equal(app[key('_resolvePeriphExecRiskLevel')](0, {riskLevel:'low'}), 'medium');
    assert.equal(app[key('_resolvePeriphExecRiskLevel')](2, {riskLevel:'low'}), 'high');
    loads.push(checkEditLoad(app, ctx, key));
}

async function checkEditLoad(app, ctx, key) {
    const requests = [];
    const task = {enabled:true, mappings:[{sensorId:'temp'}], name:'Meter'};
    const rtu = {enabled:true, master:{tasks:[task], devices:[{name:'Valve'}]}};
    const protocol = {modbusRtu:rtu, degraded:true};
    const rules = {success:true, data:[{name:'Run'}], sensorSources:[{id:'temp'}]};
    const peripherals = [{id:'pin'}];
    let active = true;
    ctx.document.getElementById = () => ({});
    ctx.apiGet = async (url, query) => {
        requests.push(url);
        if (url === '/api/periph-exec') return query.id ? {success:true, data:{name:'Edit'}} : rules;
        if (url === '/api/protocol/config') return {success:true, data:protocol};
        if (url === '/api/peripherals/types') return {success:true, data:[]};
        assert.equal(url, '/api/peripherals');
        return {success:true, data:peripherals};
    };
    for (const name of ['_createPeriphExecTriggerElement','_createPeriphExecActionElement','_refreshPeriphExecRiskNotice',
        '_hasSetModeTrigger','_loadPeriphExecRemoteChoices']) app[key(name)] = () => false;
    app[key('_isPeriphExecEditLoadActive')] = () => active;
    const edit = () => app[key('_loadPeriphExecEditData')]('rule', 0, 1, 2);
    await edit();
    assert.deepEqual(requests, ['/api/periph-exec', '/api/peripherals', '/api/peripherals/types',
        '/api/protocol/config', '/api/periph-exec']);
    assert.equal(app[key('_peTemplateModbusConfig')], null);
    assert.equal(app[key('_pePeripherals')], peripherals);
    assert.equal(app[key('_masterTasks')], rtu.master.tasks);
    assert.equal(app[key('_modbusDevices')], rtu.master.devices);
    assert.equal(app[key('_peDataSources')][0].label, 'Meter/temp');
    assert.equal(app[key('_peExecRules')], rules.data);
    assert.equal(app[key('_peSensorSources')], rules.sensorSources);
    protocol.degraded = false;
    await edit();
    assert.equal(app[key('_peTemplateModbusConfig')], rtu);
    protocol.modbusRtu = null;
    app[key('_loadPeriphExecRemoteChoices')] = () => { active = false; };
    await edit();
    assert.equal(app[key('_peTemplateModbusConfig')], rtu, 'cancelled editor cannot replace choices');
    active = true;
    app[key('_loadPeriphExecRemoteChoices')] = () => {};
    await edit();
    assert.equal(app[key('_peTemplateModbusConfig')], null);
    assert.equal(app[key('_masterTasks')].length, 0);
    assert.equal(app[key('_modbusDevices')].length, 0);
}
Promise.all(loads).then(() => console.log('Peripheral/Modbus selectors, task indices, escaping, warnings and serial editor loads passed.'))
    .catch(error => { console.error(error); process.exitCode = 1; });
