'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');
const {selectSource} = require('../../scripts/optional-device-features');
const {selectNetworkSource} = require('../../scripts/web-private-properties');
const {countStaticHtmlNodes} = require('../../scripts/web-quality-gate');

// The S3 F16R8 base page set leaves 26 static nodes for the provisioning card.
const networkPage = fs.readFileSync('web-src/pages/network.html', 'utf8');
const card = networkPage.match(/<div id="ble-provision-card"[\s\S]*?(?=<div class="config-tabs")/);
assert.ok(card && countStaticHtmlNodes(card[0]) <= 26);
for (const [action, text] of [['refresh','刷新'], ['start','启动蓝牙配网'], ['stop','停止']]) {
    const button = card[0].match(new RegExp('<button [^>]*id="ble-prov-' + action + '-btn"[^>]*>([\\s\\S]*?)</button>'));
    assert.equal(button?.[1].replace(/<[^>]+>/g, '').trim(), text);
}
const source = fs.readFileSync('web-src/modules/runtime/network.js','utf8');
for (const ble of [false,true]) {
    const caps = {ble, wifiCsi:false, wifiMap:false};
    const web = selectNetworkSource(selectSource(source,caps),caps);
    new vm.Script(web);
    for (const token of ['setupBleProvision', '_endBleView', '/api/ble/provision/start','/api/ble/provision/status'])
        assert.equal(web.includes(token),ble);
}
const section = source.slice(source.lastIndexOf('/* network-ble:start */'),source.lastIndexOf('/* network-ble:end */'));
assert.doesNotMatch(section, /(?:localStorage|sessionStorage|console\.|innerHTML|apiPost\(|location\.)/);
const ui = {};
const element = id => ui[id] ||= Object.assign(new EventTarget(),{
    classList:{add(){},remove(){},toggle(){}}, textContent:'', disabled:false
});
const document = Object.assign(new EventTarget(),{hidden:false,getElementById:element});
const window = new EventTarget();
let methods, done, running = false, posts = 0;
const jobs = new Map();
const apiGet = async path => {
    assert.equal(path,'/api/ble/provision/status');
    return {success:true,data:{state:running?'advertising':'idle',running,compiled:true,supported:true}};
};
const fetch = (path, options) => {
    assert.equal(path, '/api/ble/provision/start');
    for (const [key,value] of Object.entries({method:'POST',cache:'no-store',credentials:'same-origin',redirect:'error'}))
        assert.equal(options[key], value);
    posts++;
    return new Promise(resolve => {
        done = () => {
            running = true;
            resolve({ok:true,status:202,json:async()=>({success:true,data:{expiresIn:120,pairing:String(10 ** 5 + posts)}})});
        };
    });
};
vm.runInNewContext(source,{
    AppState:{registerModule(name,value){ methods = value; }},
    document, window, AbortController, apiGet, fetch,
    setTimeout(fn,ms){jobs.set(fn,ms);return fn;},
    clearTimeout(handle){jobs.delete(handle);}
});
const app = Object.assign({currentPage:'network',showElement(){},hideElement(){}},methods);
const tick = () => new Promise(resolve=>setImmediate(resolve));
const output = element('ble-prov-pairing');
const start = () => element('ble-prov-start-btn').dispatchEvent(new Event('click'));
(async () => {
    app.setupBleProvision();
    await tick();
    start(); start();
    assert.equal(posts,1);
    done();
    await tick();
    assert.ok(output.textContent.length > 0);
    const expiry = [...jobs].find(([,ms])=>ms>110000 && ms<=120000);
    assert.ok(expiry);
    expiry[0]();
    assert.equal(output.textContent,'');
    running=false;
    app.setupBleProvision();
    await tick();
    start();
    done();
    await tick();
    assert.ok(output.textContent.length > 0);
    document.hidden=true;
    document.dispatchEvent(new Event('visibilitychange'));
    assert.equal(output.textContent,'');
    running=false;
    document.hidden=false;
    document.dispatchEvent(new Event('visibilitychange'));
    await tick();
    start();
    app._endBleView();
    done();
    await tick();
    assert.equal(output.textContent,'');
    start();
    assert.equal(posts,3);
    console.log('PASS BLE view lifecycle, late responses and cap removal');
})().catch(error=>{console.error(error.name, 'BLE view lifecycle assertion failed');process.exitCode=1;});
