'use strict';
// Offline browser contracts. No stream, camera or SIP endpoint is opened.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const {gunzipSync} = require('node:zlib');
const {chromium} = require('../browser/node_modules/playwright');
const {resolveWebBuildContext, shouldIncludeMenu, shouldIncludeAsset, readWebResourceManifest} =
    require('../../scripts/web-profile');
const {compiledModuleSequences} = require('../../scripts/build-web-modules');
const root = path.resolve(__dirname, '../..');
const built = process.argv.includes('--built');
const www = process.argv.find(arg => arg.startsWith('--www='))?.slice(6) || path.join(root, 'data/www');
const read = name => fs.readFileSync(path.join(root, 'web-src', name), 'utf8');
const asset = name => gunzipSync(fs.readFileSync(path.join(www, name + '.gz'))).toString('utf8');

function profiles() {
    const flags = ['BOARD_JC1060P470C', 'JC_P4_DISPLAY', 'JC_V3_APP', 'JC_V3_GB',
        'ENABLE_WEB_SERVER', 'ENABLE_WEB_STATIC', 'ENABLE_WEB_API', 'ENABLE_SESSION', 'ENABLE_AUTH',
        'ENABLE_SCREEN_PANEL'].map(name => '-DFASTBEE_' + name + '=1');
    const profile = (buildFlags, environment = 'esp32p4-F16R32') => resolveWebBuildContext({environment, buildFlags});
    for (const other of [profile(flags, 'esp32p4-F32R32'), profile([...flags, '-DFASTBEE_BOARD_UNKNOWN=1']),
        ...flags.map(skip => profile(flags.filter(f => f !== skip)))]) {
        assert(!other.compiledCapabilities.jcGb);
        assert(!shouldIncludeMenu('camera', other));
        assert(!shouldIncludeAsset('pages/camera.html', other));
        assert(!compiledModuleSequences(other).camera);
    }
    const jc = profile(flags);
    assert.equal(jc.compiledCapabilities.jcGb, true);
    assert.equal(jc.compiledCapabilities.camera, false);
    assert(shouldIncludeMenu('camera', jc));
    assert(shouldIncludeAsset('pages/camera.html', jc));
    assert(!shouldIncludeAsset('js/modules/camera.js', jc));
    assert(shouldIncludeAsset('js/modules/jc-monitor.js', jc));
    assert.deepEqual(compiledModuleSequences(jc).camera, ['jc-monitor']);
    const generic = profile(['-DFASTBEE_ENABLE_CAMERA=1']);
    assert(!generic.compiledCapabilities.jcGb);
    assert.deepEqual(compiledModuleSequences(generic).camera, ['camera']);
    if (built) {
        const manifest = readWebResourceManifest(www);
        assert.equal(manifest.compiledCapabilities.jcGb, true);
        assert.equal(manifest.compiledCapabilities.camera, false);
        assert(!manifest.resources.includes('js/modules/camera.js'));
        assert.match(asset('index.html'), /id="menu-camera">平台监控/);
        assert.match(asset('js/chunk-2-app.js'), /["']?camera["']?:\s*\[["']jc-monitor["']\]/);
        assert.match(asset('js/chunk-3-state.js'), /confirmCameraLeave/);
    }
}

// The local viewer and platform settings share a lazy file. Hold the
// static transfer slot and race both entry points, in either order.
async function sharedFile(browser, script) {
    for (const viewerFirst of [true, false]) {
        const page = await browser.newPage();
        try {
            await page.route('**/*', route => route.abort());
            await page.addScriptTag({content:built ? asset('js/chunk-2-app.js') : read('js/module-loader.js')});
            const early = await page.evaluate(({viewerFirst,built}) => {
                if (!built) ModuleLoader._sequenceMap.camera = ['jc-monitor'];
                window.AppState = {
                    onPageHide() {},
                    registerModule(name, methods) { ModuleLoader.registerModule(name, methods, this); }
                };
                window.results = [];
                window.transfers = 0;
                window.__fastbeeQueueStaticAsset = () => new Promise(resolve => {
                    transfers++;
                    window.release = resolve;
                });
                const viewer = () => ModuleLoader.loadOptional('jc-monitor', () =>
                    results.push(typeof AppState.openJcMonitor === 'function' ? 'viewer' : 'early'));
                const settings = () => ModuleLoader.loadModule('camera', () =>
                    results.push(typeof AppState.loadCameraPage === 'function' ? 'settings' : 'early'));
                if (viewerFirst) { viewer(); settings(); }
                else { settings(); viewer(); }
                return ModuleLoader.isLoaded('camera') || ModuleLoader.isLoaded('jc-monitor') || results.length > 0;
            }, {viewerFirst,built});
            assert.equal(early, false);
            // Deliver the actual shared file before its load completion.
            await page.addScriptTag({content:script});
            await page.evaluate(() => window.release());
            await page.waitForFunction(() => results.length >= 2, null, {timeout:3000});
            assert.deepEqual(await page.evaluate(() => [transfers,...results.sort()]), [1,'settings','viewer']);
        } finally { await page.close(); }
    }
}

async function exercise(browser) {
    const page = await browser.newPage({viewport:{width:390, height:844}});
    page.setDefaultTimeout(4000);
    const errors = [];
    page.on('pageerror', e => errors.push(e.name));
    await page.route('**/*', route => route.abort());
    const html = built ? asset('pages/camera.html') : read('boards/jc7/camera.html');
    const script = built ? asset('js/modules/jc-monitor.js') :
        read('modules/runtime/jc-monitor.js') + '\n;\n' + read('boards/jc7/camera.js');
    assert.doesNotMatch(script, /(?:localStorage|sessionStorage|\/camera\/preview|console\.)/);
    await sharedFile(browser, script);
    await page.setContent('<div id="app-container">' + html + '</div>');
    await page.addStyleTag({content:built ? asset('css/main.css') : read('css/main.css')});
    await page.evaluate(() => {
        document.querySelector('#camera-page').classList.add('active');
        window.defaults = {video:false, algorithm:'sha256', name:'', server:'', device:'', channel:'',
            domain:'', realm:'', sipIp:'', mediaIp:'', serverPort:5060, sipPort:5060, rtpPort:30000,
            firstMediaPort:0, lastMediaPort:0, lease:3600, heartbeat:60};
        window.fixture = {
            capabilities:{jcGb:true, slotAvailable:true, person:false, liveSettings:true},
            config:{revision:'0', passwordConfigured:false, config:{...defaults}},
            status:{requested:false, active:false, available:true, registered:false, streaming:false,
                firstFrameSent:false, cleanupPending:false, appliedRevision:'0'}
        };
        window.reads = [];
        window.writes = [];
        window.approve = false;
        window.dev = true;
        window.FBConfirm = async options => {
            window.question = options;
            return approve;
        };
        window.AppState = {
            currentPage:'camera',
            isDeveloperModeEnabled:() => dev,
            getDeveloperModeDisabledText:() => '只读',
            onPageHide(name, fn) { this.closePage = fn; },
            changePage(name) { this.target = name; },
            registerModule(name, methods) { Object.assign(this, methods); }
        };
        window.apiGetSilentFresh = async (url, params) => {
            const k = url.split('/').pop();
            reads.push([url,params._t]);
            const response = {success:true, data:structuredClone(fixture[k])};
            if (k === 'status' && window.pauseStatus) {
                window.pauseStatus = false;
                await new Promise(resolve => { window.resumeStatus = resolve; });
            }
            if (window.stale && k === 'config') response.data.config.name += '!';
            return response;
        };
        window.apiPostJson = async (url, body) => {
            const {password, ...visible} = body;
            writes.push({url, body:structuredClone(visible), supplied:!!password});
            if (url === '/api/camera/stop') {
                if (window.rejectStop) throw new Error();
                if (!window.pendingStop) fixture.status.streaming = false;
                return {success:true, data:{accepted:true}};
            }
            if (url !== '/api/camera/config' || body.revision !== fixture.config.revision) throw new Error();
            const revision = String(Number(body.revision) + 1);
            fixture.config = {revision, config:structuredClone(body.unlink ? defaults : body.config),
                passwordConfigured:!body.unlink && !body.clearPassword && !!(password || fixture.config.passwordConfigured)};
            return {success:true, data:{revision}};
        };
    });
    await page.addScriptTag({content:script});
    assert(await page.evaluate(() => typeof AppState.openJcMonitor === 'function' && !reads.length && !writes.length));
    const field = k => page.locator('#gb-' + k);
    const content = k => field(k).textContent();
    const click = async k => {
        await field(k).click();
        await page.waitForFunction(() => !document.querySelector('#gb-reset').disabled);
    };
    const count = () => page.evaluate(() => writes.length);
    const last = () => page.evaluate(() => writes.at(-1));
    const type = async (k, value) => field(k).fill(String(value));
    const status = async changes => {
        await page.evaluate(v => Object.assign(fixture.status,v), changes);
        await click('refresh');
    };
    await page.evaluate(() => AppState.loadCameraPage());
    assert.deepEqual(await page.evaluate(() => reads.map(r => r[0])), [
        '/api/camera/capabilities','/api/camera/config','/api/camera/status'
    ]);
    assert(await field('features').isVisible());
    await click('features');
    assert.equal(await page.evaluate(() => AppState.target), 'features');
    assert.equal(await field('algorithm').inputValue(), 'md5');
    assert(await field('network').isHidden());
    for (const width of [320,390,1440]) {
        await page.setViewportSize({width, height:850});
        await page.locator('#gb-advanced summary').click();
        assert(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth &&
            [...document.querySelectorAll('#gb-editor input,#gb-editor select')].every(n => n.getBoundingClientRect().right <= innerWidth)),
            'horizontal overflow at ' + width);
        const first = await field('platform').boundingBox(), second = await field('name').boundingBox();
        assert.equal(first.y === second.y, width === 1440);
        await page.locator('#gb-advanced summary').click();
    }
    const values = {name:'测试通道', server:'00000000000000000001', device:'00000000000000000002',
        channel:'00000000000000000003', domain:'0000000001', sipIp:'192.168.1.78',
        firstMediaPort:'30000', lastMediaPort:'30199'};
    for (const [key,value] of Object.entries(values)) await type(key,value);
    await field('video').check();
    for (const [key,value] of [['sipIp','203.0.113.2'], ['sipIp','172.32.0.1'], ['device','123'],
        ['firstMediaPort','65536'], ['lastMediaPort','29999']]) {
        await type(key,value);
        await click('save');
        assert.equal(await count(), 0);
        assert.equal(await page.evaluate(() => document.activeElement.id), 'gb-' + key);
        await type(key,values[key]);
    }
    await click('save');
    assert.match(await content('message'), /密码/);
    await type('password','测'.repeat(43));
    await click('save');
    assert.match(await content('message'), /128/);
    await type('password','p'.repeat(128));
    await click('save');
    assert.equal(await count(), 0);
    assert(await page.evaluate(() => question.requireCheck === true));
    await page.evaluate(() => { window.approve = true; });
    await click('save');
    assert.equal(await count(), 1);
    const initial = await last();
    assert.equal(initial.url, '/api/camera/config');
    assert.equal(initial.supplied, true);
    assert.equal(initial.body.revision, '0');
    assert.equal(Object.keys(initial.body.config).length, 17);
    assert.equal(initial.body.config.algorithm, 'md5');
    assert.equal(initial.body.config.video, true);
    assert.equal(initial.body.config.device, values.device);
    assert.equal(initial.body.config.realm, values.domain);
    assert.equal(initial.body.config.mediaIp, values.sipIp);
    assert.equal(await field('password').inputValue(), '');
    assert.match(await content('message'), /已保存并回读/);
    assert(await field('features').isVisible());

    await status({requested:true, active:true, registered:true, catalogSent:true, appliedRevision:'1'});
    assert.match(await content('state'), /等待平台点播/);
    assert(await field('features').isHidden());
    await status({streaming:true, firstFrameSent:true, session:'18446744073709551616', frames:null, dropped:0});
    assert.match(await content('detail'), /已发帧数 — · 丢帧数 0/);
    assert(await field('stop').isHidden());
    const session = '18446744073709551615';
    await status({session});
    await page.evaluate(() => { window.pendingStop = true; });
    await click('stop');
    assert.deepEqual(await last(), {url:'/api/camera/stop', body:{session}, supplied:false});
    assert.match(await content('message'), /已受理/);
    await page.evaluate(() => { window.rejectStop = true; });
    await click('stop');
    assert.equal(await count(), 3);
    assert.match(await content('message'), /停止未确认/);
    assert(await field('stop').isHidden());
    await status({session:'12'});
    await page.evaluate(() => { window.rejectStop = window.pendingStop = false; });
    await click('stop');
    assert.deepEqual((await last()).body,{session:'12'});
    assert.match(await content('message'), /已停止/);
    assert(await field('stop').isHidden());

    await type('name', '未保存名称');
    await click('disable');
    assert.deepEqual((await last()).body,{revision:'1', config:{...initial.body.config, video:false}});
    assert.equal(await field('name').inputValue(), values.name);
    assert(!(await field('video').isChecked()));
    await status({appliedRevision:'2', active:false, registered:false, cleanupPending:true});
    assert.match(await content('state'), /释放/);
    await status({cleanupPending:false});
    assert.match(await content('state'), /停用/);
    await field('platform').selectOption('java');
    await type('domain', 'example');
    await field('video').check();
    await click('save');
    assert.match(await content('message'), /10 位数字/);
    await type('domain', values.domain);
    await click('save');
    assert.match(await content('message'), /密码/);
    assert.equal(await count(), 5);
    await page.locator('#gb-advanced summary').click();
    assert(await field('algorithm').isHidden());
    assert(await field('realm').isHidden());
    await type('lease',61);
    await type('heartbeat',30);
    await click('save');
    assert.match(await content('message'), /心跳/);
    await type('heartbeat',29);
    await type('sipPort',30000);
    await click('save');
    assert.match(await content('message'), /本机 SIP/);
    await type('sipPort',5062);
    await type('password', 'x'.repeat(12));
    await click('save');
    assert.equal((await last()).body.config.algorithm, 'java');
    assert.equal((await last()).body.config.realm, values.domain);
    assert.equal((await last()).body.config.sipPort, 5062);
    assert.equal(await count(), 6);

    await type('password','x'.repeat(8));
    await type('sipIp','10.1.1.8');
    assert.equal(await field('password').inputValue(), '');
    await click('save');
    assert.equal(await count(), 6);
    await click('reset');
    await field('video').uncheck();
    await field('clear').check();
    assert(await field('password').isDisabled());
    await click('save');
    assert.equal((await last()).body.clearPassword,true);
    assert.equal((await last()).supplied,false);
    assert(await field('clear').isHidden());
    await click('unlink');
    assert.deepEqual((await last()).body,{revision:'4', unlink:true});
    assert.match(await content('message'), /已解除/);
    assert.equal(await field('name').inputValue(), '');

    await page.evaluate(() => {
        fixture.capabilities.jcGb = false;
        reads.length = 0;
    });
    await click('reset');
    assert(await field('name').isDisabled());
    assert.deepEqual(await page.evaluate(() => reads.map(r => r[0])), ['/api/camera/capabilities']);
    await page.evaluate(c => {
        fixture.capabilities.jcGb = true;
        fixture.config = {revision:'6', passwordConfigured:true, config:c};
    }, initial.body.config);
    await click('reset');
    await type('password','x'.repeat(9));
    await page.evaluate(() => { window.dev = false; AppState.updateCameraDeveloperMode(); });
    assert.equal(await field('password').inputValue(), '');
    assert(await field('disable').isDisabled());
    assert(await field('save').isDisabled());
    await page.evaluate(() => { window.dev = true; AppState.updateCameraDeveloperMode(); window.stale = true; });
    await type('name','回读测试');
    await click('save');
    assert(!(await last()).supplied);
    assert.match(await content('message'), /保存未确认/);
    assert(await field('save').isDisabled());
    assert.equal(await count(), 9);

    // An old request cannot repaint a fresh visit, even on the same DOM.
    await page.evaluate(() => {
        window.stale = false;
        window.pauseStatus = true;
        document.querySelector('#gb-refresh').click();
    });
    await page.waitForFunction(() => !!window.resumeStatus);
    await page.evaluate(async () => {
        AppState.closePage();
        Object.assign(fixture.status, {requested:true, active:true, registered:true, appliedRevision:'7', streaming:true});
        await AppState.loadCameraPage();
        resumeStatus();
    });
    assert.match(await content('state'), /点播中/);
    assert(await page.evaluate(() => new Set(reads.map(r => r[1])).size === reads.length));
    await type('password','x'.repeat(11));
    await page.evaluate(() => document.querySelector('#app-container').classList.add('fb-hidden'));
    assert.equal(await field('password').inputValue(), '');
    assert.equal(await count(), 9);
    assert.deepEqual(errors, []);
}

(async () => {
    profiles();
    const browser = await chromium.launch();
    try { await exercise(browser); }
    finally { await browser.close(); }
    console.log('JC7 GB28181 offline Web checks passed (' + (built ? 'gzip' : 'source') + ')');
})().catch(e => { console.error(e); process.exitCode = 1; });
