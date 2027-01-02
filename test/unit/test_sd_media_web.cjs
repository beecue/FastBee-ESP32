'use strict';

// Node only. No device, Web build, generated resources or HTTP server.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const { selectSource } = require('../../scripts/optional-device-features.js');
const root = path.resolve(__dirname, '../..');
const read = name => fs.readFileSync(path.join(root, name), 'utf8');
const js = read('web-src/modules/runtime/feature-config.js');
const html = read('web-src/pages/features.html');
const css = read('web-src/css/main.css');
const omitCodec = src => src.replace(/\/\* feature-audio:start \*\/[\s\S]*?\/\* feature-audio:end \*\//g, '');
const audio = (state = 'idle', busy = false) => ({
    key: 'sdAudio', name: 'SD 卡 WAV 播放', compiled: true, group: 'peripheral', userEnabled: true,
    active: true, budgetPassed: true, sdMediaState: state, sdPlaybackActive: busy
});
const background = state => ({...audio(), key:'sdBackground', name:'SD 卡屏幕背景', sdMediaState:state});
const response = (state, active, enabled = true) => ({success:true, data:{accepted:true, state, active, enabled}});

function fixture(caps) {
    let ui, hide, developer = true, bank = [], click, answer;
    const calls = [];
    const label = {textContent:''};
    const buttons = Object.fromEntries(['sdplay','status','stop'].map(sdCommand =>
        [sdCommand, {disabled: sdCommand === 'sdplay', dataset:{sdCommand}}]));
    const panel = {
        isConnected: true, dataset:{}, hidden: true,
        classList:{add(){ panel.hidden = true; }, remove(){ panel.hidden = false; }},
        querySelector(selector) {
            if (selector === '[role="status"]') return label;
            return buttons[selector.match(/"(\w+)"/)[1]];
        },
        addEventListener(type, handler) {
            assert.equal(type, 'click');
            assert.equal(click, undefined, 'duplicate handler');
            click = handler;
        }
    };
    const rows = {innerHTML:'', querySelectorAll: () => []};
    const elements = {'features-list':rows, 'feature-sd-play':panel};
    const globals = {
        AppState:{
            isDeveloperModeEnabled:()=>developer,
            getDeveloperModeDisabledText:()=>'disabled',
            registerModule(name, mod) { assert.equal(name,'feature-config'); ui=mod; },
            onPageHide(_, callback) { hide=callback; }
        },
        document:{getElementById:id=>elements[id] || null, querySelectorAll:()=>[]},
        window:{}, escapeHtml:value=>String(value).replaceAll('<','&lt;'),
        apiGetFresh(url) {
            assert.equal(url, '/api/features/status');
            return Promise.resolve({success:true, data:{features:bank.map(f=>({...f}))}});
        },
        apiPost(url, params) {
            assert.equal(url, '/api/features/audio');
            assert.deepEqual(Object.keys(params), ['command']);
            calls.push(params.command);
            return answer;
        }
    };
    vm.runInNewContext(omitCodec(selectSource(js,caps)), globals);
    return {
        ui, panel, rows, calls, buttons, label, hide,
        load(...features) { bank = features; return ui.loadFeatureStatus(); },
        developer(value) { developer=value; ui.applyFeatureDeveloperModeState(); },
        command(key, reply) {
            answer = reply;
            return click({target:{closest:()=>buttons[key] || {dataset:{sdCommand:key}}}});
        }
    };
}

async function check() {
    for (const sdAudio of [false,true]) for (const sdBackground of [false,true]) {
        const caps = {sdBackground,sdAudio};
        const source = selectSource(js,caps);
        new vm.Script(source);
        new vm.Script(omitCodec(source));
        assert.equal(source.includes('sdBackgroundText'),sdBackground);
        assert.equal(source.includes('sdPlaybackActive'),sdAudio);
        assert.equal(selectSource(html,caps).includes('feature-sd-play'),sdAudio);
        if (!sdAudio && !sdBackground) assert.doesNotMatch(source, /sdMediaState|sdplay|sdAudio|sdBackground/);
        const f = fixture(caps);
        await f.load(audio(),background('ready'));
        assert.equal(f.panel.hidden,!sdAudio);
        assert.equal(f.rows.innerHTML.includes('背景图已加载'),sdBackground);
        assert.equal(f.calls.length,0,'status GET must not trigger playback or an extra POST');
    }
    // Narrow screens use the existing wrapping toolbar and dependency column.
    assert.match(html, /feature-sd-play[\s\S]*fb-data-toolbar-leading/);
    assert.match(css, /\.fb-data-toolbar-leading\s*\{[^}]*flex-wrap:\s*wrap/);
    assert.match(css, /\.feature-dependency\s*\{[^}]*overflow-wrap:\s*anywhere/);

    const f = fixture({sdBackground:true,sdAudio:true});
    for(const [state, message] of [
        ['loading','正在读取'],['SD_BACKGROUND_BUSY','持续忙'],['SD_BACKGROUND_CHECKSUM','校验失败'],
        ['cleanup_pending','暂缓换卡'],
        ['SD_BACKGROUND_UNAVAILABLE','bg.rgb'],['SD_BACKGROUND_MEMORY','PSRAM'],['SD_BACKGROUND_TIMEOUT','超时'],
        ['constructor','状态未知'],['<img>','状态未知']
    ]) {
        await f.load(background(state));
        assert.ok(f.rows.innerHTML.includes(message));
        assert.ok(!f.rows.innerHTML.includes('<img>'));
    }
    await f.load({...audio('cleanup_pending',true),userEnabled:false,active:false});
    assert.match(f.rows.innerHTML,/释放未完成/);
    assert.equal(f.buttons.sdplay.disabled,true);
    assert.equal(f.buttons.stop.disabled,false);
    await f.load(audio('playing',false));
    assert.match(f.label.textContent,/未确认/);
    assert.equal(f.buttons.sdplay.disabled,true);
    await f.load(audio());
    assert.equal(f.buttons.sdplay.disabled,false);
    f.developer(false);
    assert.equal(f.panel.hidden,true);
    await f.command('sdplay');
    f.developer(true);
    await f.ui.onFeatureToggle('sdAudio',false);
    assert.equal(f.buttons.sdplay.disabled,true);
    await f.command('sdplay');
    await f.ui.onFeatureToggle('sdAudio',true);
    await f.command('unsupported');
    assert.equal(f.calls.length,0);

    let finish;
    const stale = f.command('sdplay',new Promise(resolve=>{finish=resolve;}));
    await f.command('sdplay');
    assert.equal(f.buttons.stop.disabled,false);
    await f.command('stop',response('stopping',true));
    finish(response('playing',true));
    await stale;
    assert.deepEqual(f.calls,['sdplay','stop']);
    assert.match(f.label.textContent,/正在停止/);
    assert.match(f.rows.innerHTML,/正在停止/);
    await f.command('status',response('transmitted',false));
    assert.match(f.label.textContent,/核对扬声器/);
    assert.equal(f.buttons.sdplay.disabled,false);
    await f.command('sdplay',Promise.reject(new Error('offline')));
    assert.match(f.label.textContent,/未确认/);
    assert.ok(f.buttons.sdplay.disabled && !f.buttons.status.disabled);
    await f.command('status',response('idle',false,false));
    assert.ok(f.buttons.sdplay.disabled);
    assert.match(f.label.textContent,/刷新功能配置/);
    await f.load(audio());
    const pending = f.command('status',new Promise(resolve=>{finish=resolve;}));
    f.hide();
    const old = f.rows.innerHTML;
    finish(response('playing',true));
    await pending;
    assert.equal(f.rows.innerHTML,old);
    const count = f.calls.length;
    await f.command('stop');
    assert.equal(f.calls.length,count);
    await f.load(audio());
    const detached = f.command('status',new Promise(resolve=>{finish=resolve;}));
    f.panel.isConnected=false;
    finish(response('playing',true));
    await detached;
    assert.equal(f.ui.findFeature('sdAudio').sdMediaState,'idle');
    console.log('PASS SD Web selection, rendering, pending edits, stop, unknown state, stale replies and detach');
}

check().catch(error => { console.error(error); process.exitCode=1; });
