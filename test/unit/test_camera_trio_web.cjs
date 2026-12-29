'use strict';
// Playwright fixture only. No server, device, real credentials or platform calls.
const fs = require('node:fs');
const path = require('node:path');
const assert = require('node:assert/strict');
const {gunzipSync} = require('node:zlib');
const root = path.resolve(__dirname, '../..');
const {chromium} = require(require.resolve('playwright', {paths:[
    path.join(root,'test/browser'), path.resolve(process.cwd(),'test/browser'),
    path.resolve(root,'../../../test/browser')
]}));
const built = process.argv.includes('--built');
const asset = name => built ? gunzipSync(fs.readFileSync(path.join(root, 'data/www',
    name.replace('modules/runtime/','js/modules/') + '.gz'))).toString('utf8') :
    fs.readFileSync(path.join(root,'web-src',name), 'utf8');
const html = asset('pages/camera.html'), code = asset('modules/runtime/camera.js'), css = asset('css/main.css');
const errors = [];
const press = (page, id) => page.evaluate(async key => {
    const node = document.getElementById('cam-' + key);
    if (node.disabled) throw Error('Disabled ' + key);
    await node.onclick();
}, id);
const text = (page, key) => page.locator('#cam-' + key).textContent();
const changed = (page, changes) => page.evaluate(obj => { Object.assign(mock, obj); }, changes);
const wait = (page, phrase, timeout = 4000) => page.waitForFunction(value =>
    document.getElementById('cam-live-state').textContent.includes(value), phrase, {timeout});
const empty = async page => assert.deepEqual(await page.evaluate(() => mock.pixel()), [0,0,0,0]);

async function fixture(context) {
    const page = await context.newPage();
    page.on('pageerror', error => errors.push(error.message));
    await page.setContent('<main id="app-container">' + html + '</main>');
    await page.addStyleTag({content:css});
    await page.evaluate(() => {
        document.getElementById('camera-page').classList.add('active');
        const mock = window.mock = {
            dev:true, caps:{localPreview:true, person:true, slotAvailable:true, concurrent:true, liveSettings:true,
                peripherals:[{id:'front', name:'入口', enabled:true}]},
            store:{revision:'10', passwordConfigured:true, config:{
                peripheralId:'front', name:'入口', video:false, person:false,
                device:'00000000000000000001', channel:'00000000000000000002', server:'00000000000000000003',
                domain:'example.test', realm:'test', sipIp:'192.0.2.10', mediaIp:'192.0.2.11',
                serverPort:5060, sipPort:5060, rtpPort:30000, firstMediaPort:10000, lastMediaPort:20000,
                lease:3600, heartbeat:60, hours:24, threshold:1, algorithm:'sha256'
            }},
            posts:[], confirms:[], frames:[], replies:[], failures:[], status:{}, gets:[],
            pixel:() => [...document.getElementById('cam-screen').getContext('2d').getImageData(0,0,1,1).data],
            frame:() => {
                const bytes = new Uint8Array(153600);
                bytes.set(mock.frames.length % 2 ? [0,248] : [224,7]);
                return new Response(bytes, {headers:{'Content-Type':'application/octet-stream'}});
            }
        };
        window.AppState = {
            currentPage:'camera',
            onPageHide(name, fn) { if (name === 'camera') this.hide = fn; },
            registerModule(name, methods) { Object.assign(this, methods); },
            isDeveloperModeEnabled:() => mock.dev, getDeveloperModeDisabledText:() => '仅查看'
        };
        window.FBConfirm = async ({message}) => {
            mock.confirms.push(message);
            if (mock.revoke) mock.dev = false;
            return !mock.reject;
        };
        const ok = data => ({success:true, data:structuredClone(data)});
        window.apiGetSilentFresh = async url => {
            mock.gets.push(url);
            if (url === '/api/camera/capabilities') return ok(mock.caps);
            if (url === '/api/camera/config') return ok(mock.store);
            if (url !== '/api/camera/status') throw Error(mock.failures.push(url));
            if (mock.readError) throw {status:mock.readError};
            if (mock.holdStatus) await new Promise(resolve => { mock.resumeStatus = resolve; });
            return ok({available:true, requested:true, cleanupPending:false,
                appliedRevision:mock.store.revision, detecting:mock.store.config.person,
                streaming:false, registered:false, previewLimited:false, previewPending:false,
                ...mock.status});
        };
        window.apiPostJson = async (url, body) => {
            mock.posts.push({url, body:structuredClone(body)});
            if (url === '/api/camera/stop') {
                mock.status.streaming = false;
                return ok({accepted:true});
            }
            if (url !== '/api/camera/config') throw Error(mock.failures.push(url));
            if (mock.postError) throw mock.postError;
            if (body.revision !== mock.store.revision) throw Error(mock.failures.push('revision'));
            mock.store.config = structuredClone(body.config);
            if (!body.config.video) {
                mock.status.streaming = false;
                mock.status.registered = false;
            }
            mock.store.revision = String(Number(body.revision) + 1);
            if (mock.holdSave) await new Promise(resolve => { mock.resumeSave = resolve; });
            return ok({revision:mock.mismatch ? '0' : mock.store.revision, restartRequired:false});
        };
        window.fetch = async (url, options) => {
            const {method, body, cache, credentials, redirect, mode, headers, signal} = options;
            mock.signal = signal;
            mock.frames.push(performance.now());
            if (url !== '/api/camera/preview' || method !== 'POST' || body !== '{"view":true}' ||
                credentials !== 'same-origin' || mode !== 'same-origin' || cache !== 'no-store' ||
                redirect !== 'error' || headers['Content-Type'] !== 'application/json' || !signal)
                mock.failures.push('preview contract');
            const reply = mock.replies.shift();
            if (reply === 'hold') return new Promise(resolve => { mock.reply = resolve; });
            if (reply === 'slow') return new Response(new ReadableStream({
                pull() { mock.reading = true; },
                cancel() { mock.cancelled = true; }
            }), {headers:{'Content-Type':'application/octet-stream'}});
            return reply ? new Response(null, {status:reply}) : mock.frame();
        };
    });
    if (built) await page.evaluate(names => {
        window.AppState = new Proxy(AppState, {
            get(obj, key) { return obj[names[key] || key]; },
            set(obj, key, value) { obj[names[key] || key] = value; return true; }
        });
    }, require('../../scripts/web-private-properties').MAPPING);
    await page.addScriptTag({content:code});
    await page.evaluate(() => AppState.loadCameraPage());
    assert.equal(await page.locator('#cam-live-controls').isVisible(), true);
    return page;
}

async function close(page) {
    assert.deepEqual(await page.evaluate(() => mock.failures), []);
    await page.close();
}

async function orders(context) {
    const page = await fixture(context);
    const permutations = ['lvp','lpv','vlp','vpl','plv','pvl'];
    const seen = new Set(), controls = {l:'watch', v:'toggle-video', p:'toggle-person'};
    const active = new Set();
    for (const order of permutations) {
        for (const action of order + order) {
            const before = await page.evaluate(() => ({store:mock.store, posts:mock.posts.length}));
            const on = !active.has(action);
            if (on) active.add(action);
            else active.delete(action);
            await press(page, controls[action]);
            if (action === 'l' && on) await wait(page, '正在预览');
            if (action === 'v' && on) {
                assert.match(await text(page, 'video-state'), /未注册/);
                // Simulate the external platform after admission. No Web start-stream request.
                await changed(page, {status:{registered:true, streaming:true, session:'18446744073709551614'}});
                await press(page, 'status');
            }
            const after = await page.evaluate(() => ({store:mock.store, posts:mock.posts.length,
                last:mock.posts.at(-1), aborted:mock.signal?.aborted}));
            const {revision,config} = before.store;
            if (action === 'l') {
                assert.equal(after.posts, before.posts);
                assert.deepEqual(after.store, before.store);
                if (!on) await empty(page);
            } else {
                config[action === 'p' ? 'person' : 'video'] = on;
                assert.equal(after.posts, before.posts + 1);
                assert.deepEqual(after.last, {url:'/api/camera/config', body:{revision,config}});
                assert.deepEqual(after.store.config, config);
            }
            assert.equal(after.store.config.video, active.has('v'));
            assert.equal(after.store.config.person, active.has('p'));
            assert.equal((await text(page,'person-state')).includes('检测中'), active.has('p'));
            assert.equal((await text(page,'video-state')).includes('正在上行'), active.has('v'));
            assert.equal(await text(page,'watch'), active.has('l') ? '停止预览' : '开始预览');
            if (active.has('l')) {
                assert.equal(after.aborted, false);
                assert.equal(await page.evaluate(() => mock.pixel()[3]), 255);
            }
            assert.match(await text(page,'application'), /当前版本已应用/);
            if (active.size) seen.add([...active].sort().join(''));
        }
        assert.equal(active.size, 0);
    }
    assert.deepEqual([...seen].sort(), ['l','lp','lpv','lv','p','pv','v']);
    assert.equal(await page.evaluate(() => mock.posts.length), 24);
    await close(page);
}

async function admission(context) {
    const page = await fixture(context);
    await page.evaluate(() => {mock.store.config.video = true;});
    for (const [name,value] of [['liveSettings',null],['liveSettings','true'],['slotAvailable',false],
        ['concurrent',false],['person',false],['localPreview',false]]) {
        await page.evaluate(([key,val]) => {
            if (val === null) delete mock.caps[key];
            else mock.caps[key] = val;
        }, [name,value]);
        await press(page, 'refresh');
        assert.equal(await page.locator('#cam-live-controls').isVisible(), false);
        assert.equal(await page.locator('#cam-watch').isEnabled(), false);
        await page.evaluate(key => { mock.caps[key] = true; }, name);
    }
    await page.evaluate(() => {mock.caps.peripherals[0].enabled = false;});
    await press(page, 'refresh');
    assert.equal(await page.locator('#cam-live-controls').isVisible(), false);
    assert.equal(await page.locator('#cam-watch').isEnabled(), false);
    await page.evaluate(() => {
        mock.caps.peripherals[0].enabled = true;
        mock.store.config.video = false;
        mock.store.passwordConfigured = false;
    });
    await press(page, 'refresh');
    assert.equal(await text(page, 'toggle-video'), '配置国标');
    await press(page, 'toggle-video');
    assert.equal(await page.locator('#cam-video').isChecked(), true);
    assert.match(await text(page, 'message'), /认证密码/);
    assert.equal(await page.locator('#cam-toggle-person').isDisabled(), true);
    await press(page,'refresh');
    await changed(page, {reject:true});
    await press(page, 'toggle-person');
    await changed(page, {reject:false, revoke:true});
    await press(page, 'toggle-person');
    assert.equal(await page.locator('#cam-toggle-person').isDisabled(), true);
    assert.equal(await page.evaluate(() => mock.posts.length + mock.frames.length), 0);
    await close(page);
}

async function isolation(context) {
    const page = await fixture(context);
    await press(page,'watch');
    await wait(page, '正在预览');
    await changed(page,{status:{appliedRevision:'10',detecting:false,personReason:'CAMERA_PERSON_UNAVAILABLE',
        reason:'CAMERA_WORKER_BUDGET'}, holdSave:true});
    await page.evaluate(() => {
        mock.pendingSave = document.getElementById('cam-toggle-person').onclick();
    });
    await page.waitForFunction(() => !!mock.resumeSave);
    await page.evaluate(() => document.getElementById('cam-toggle-video').onclick());
    assert.equal(await page.evaluate(() => mock.posts.length), 1);
    await page.waitForFunction(() => mock.frames.length >= 2);
    assert.equal(await page.evaluate(() => mock.signal.aborted), false);
    await page.evaluate(() => {
        mock.holdSave = false;
        mock.resumeSave();
        return mock.pendingSave;
    });
    assert.match(await text(page,'application'), /等待应用.*任务资源不足/);
    assert.match(await text(page,'person-state'), /已启用.*人形检测不可用/);
    assert.equal(await page.locator('#cam-toggle-video').isDisabled(), true);
    await changed(page,{status:{detecting:false,personReason:'CAMERA_PERSON_TIMEOUT'}});
    await press(page,'status');
    await press(page,'toggle-video');
    assert.match(await text(page,'application'), /当前版本已应用/);
    assert.match(await text(page,'person-state'), /检测超时/);
    await changed(page,{status:{detecting:false,personReason:'CAMERA_PERSON_CLEANUP',
        videoReason:'CAMERA_ENCODER_CLEANUP', previewLimited:true}});
    await press(page,'status');
    assert.match(await text(page,'video-state'), /释放编码器/);
    assert.match(await text(page,'person-state'), /释放检测资源/);
    assert.match(await text(page,'live-state'), /降低取帧频率/);
    for (const width of [320,360,390,1440]) {
        await page.setViewportSize({width,height:900});
        assert(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth + 1));
        for (const id of ['watch','toggle-video','toggle-person','status']) {
            const box = await page.locator('#cam-' + id).boundingBox();
            assert(box && box.width > 0 && box.height >= 44 && box.x >= -1 && box.x + box.width <= width + 1);
        }
    }
    for (const sample of [
        {readError:503}, {readError:0,status:{available:false,reason:'OWNER_UNAVAILABLE'}},
        {status:{videoReason:'CAMERA_NETWORK_UNAVAILABLE'}},
        {status:{registered:true, streaming:true, session:'18446744073709551614'}}
    ]) {
        await changed(page,sample);
        await press(page,'status');
        assert.equal(await text(page,'watch'), '停止预览');
        assert.equal(await page.evaluate(() => mock.signal.aborted), false);
    }
    assert.match(await text(page,'video-state'), /上行/);
    await press(page,'stop');
    assert.deepEqual(await page.evaluate(() => mock.posts.at(-1)),
        {url:'/api/camera/stop',body:{session:'18446744073709551614'}});
    assert.match(await text(page,'video-state'), /已注册，等待平台点播/);
    assert.match(await text(page,'person-state'), /检测中/);
    assert.equal(await text(page,'watch'), '停止预览');
    assert.equal(await page.evaluate(() => mock.posts.length), 3);
    await changed(page,{postError:{status:409,data:{error:'CAMERA_BUSY'}}});
    await press(page,'toggle-person');
    assert.match(await text(page,'message'), /设备忙/);
    assert.equal(await page.evaluate(() => mock.store.config.person), true);
    await changed(page,{postError:{status:503,data:{error:'CAMERA_MEMORY'}}});
    await press(page,'toggle-video');
    assert.match(await text(page,'message'), /内存不足/);
    assert.equal(await page.locator('#cam-toggle-video').isDisabled(), true);
    assert.equal(await text(page,'watch'), '停止预览');
    await press(page,'status');
    assert.equal(await page.evaluate(() => mock.posts.length), 5);
    await changed(page,{postError:null, mismatch:true});
    await press(page,'refresh');
    await empty(page);
    await press(page,'toggle-person');
    assert.match(await text(page,'message'), /回读异常/);
    assert.equal(await page.locator('#cam-toggle-person').isDisabled(), true);
    await close(page);
}

async function pressure(context) {
    const page = await fixture(context);
    await changed(page,{status:{previewPending:true,previewLimited:true}, replies:[202,503]});
    await press(page,'status');
    await press(page,'watch');
    await wait(page, '等待新帧');
    await empty(page);
    await wait(page, '设备繁忙');
    await empty(page);
    await wait(page, '正在预览');
    await page.waitForFunction(() => mock.frames.length >= 4);
    const frames = await page.evaluate(() => mock.frames);
    assert(frames[1] - frames[0] >= 950 && frames[2] - frames[1] >= 1950 && frames[3] - frames[2] >= 950);
    await changed(page,{status:{}});
    await press(page,'status');
    assert.doesNotMatch(await text(page,'live-state'), /降低/);
    await press(page,'watch');
    await empty(page);
    await changed(page,{replies:[429,503,503]});
    const count = await page.evaluate(() => mock.frames.length);
    await press(page,'watch');
    await wait(page, '待内存释放', 9000);
    assert.equal(await page.evaluate(() => mock.frames.length), count + 3);
    await empty(page);
    await press(page,'watch');
    await wait(page, '正在预览');
    await changed(page,{status:{requested:false,cleanupPending:true}});
    await press(page,'status');
    assert.equal(await page.locator('#cam-watch').isDisabled(), true);
    await empty(page);
    assert.equal(await page.evaluate(() => mock.posts.length), 0);
    await close(page);
}

async function release(context) {
    const page = await fixture(context);
    for (const reply of [401,403]) {
        await changed(page,{replies:[reply]});
        await press(page,'watch');
        await wait(page,'登录');
        assert.equal(await page.evaluate(() => mock.signal.aborted), true);
        await empty(page);
    }
    await press(page,'watch');
    await wait(page,'正在预览');
    await changed(page,{readError:401});
    await press(page,'status');
    await wait(page,'登录');
    await empty(page);
    await changed(page,{readError:0});
    await press(page,'refresh');
    await changed(page,{replies:['slow'], holdStatus:true});
    await press(page,'watch');
    await page.waitForFunction(() => !!mock.reading);
    await page.evaluate(() => { mock.poll = document.getElementById('cam-status').onclick(); });
    await page.waitForFunction(() => !!mock.resumeStatus);
    await press(page,'watch');
    assert.equal(await page.evaluate(() => mock.signal.aborted && mock.cancelled), true);
    await page.evaluate(() => {
        mock.holdStatus = false;
        mock.resumeStatus();
        return mock.poll;
    });
    for (const action of ['refresh','hidden','leave','login','pagehide','timeout']) {
        await changed(page, {replies:['hold']});
        await press(page,'watch');
        await page.waitForFunction(() => !!mock.reply);
        if (action === 'refresh') await press(page,'refresh');
        else if (action === 'timeout') await wait(page,'超时',7000);
        else await page.evaluate(reason => {
            if (reason === 'hidden') {
                Object.defineProperty(document,'hidden',{configurable:true,value:true});
                document.dispatchEvent(new Event('visibilitychange'));
            } else if (reason === 'login') {
                document.getElementById('app-container').classList.add('fb-hidden');
            } else if (reason === 'leave') AppState.hide();
            else window.dispatchEvent(new Event('pagehide'));
        }, action);
        assert.equal(await page.evaluate(() => mock.signal.aborted), true, action);
        await page.evaluate(() => {
            mock.reply(mock.frame());
            mock.reply = null;
        });
        await empty(page);
        if (action === 'hidden') await page.evaluate(() => {
            delete document.hidden;
            document.dispatchEvent(new Event('visibilitychange'));
        });
        if (['login','leave','pagehide'].includes(action)) await page.evaluate(() => {
            document.getElementById('app-container').classList.remove('fb-hidden');
            return AppState.loadCameraPage();
        });
        await press(page,'watch');
        await wait(page,'正在预览');
        await press(page,'watch');
        await empty(page);
    }
    assert.equal(await page.evaluate(() => mock.posts.length), 0);
    // The write has been sent. Leaving must not wait for or replay its reply.
    await changed(page, {holdSave:true});
    await press(page,'watch');
    await wait(page,'正在预览');
    await page.evaluate(() => {mock.pendingSave = document.getElementById('cam-toggle-person').onclick();});
    await page.waitForFunction(() => !!mock.resumeSave);
    assert.equal(await page.evaluate(() => AppState.confirmCameraLeave()), true);
    await page.evaluate(async () => {
        AppState.hide();
        document.getElementById('cam-message').textContent = '已离开';
        mock.resumeSave();
        await mock.pendingSave;
    });
    assert.equal(await text(page,'message'), '已离开');
    assert.equal(await page.evaluate(() => mock.posts.length), 1);
    await empty(page);
    await close(page);
}

(async () => {
    const browser = await chromium.launch({headless:true});
    try {
        const context = await browser.newContext({offline:true,serviceWorkers:'block'});
        await context.route('**/*', route => {
            errors.push('Unexpected network request');
            return route.abort();
        });
        for (const check of [orders, admission, isolation, pressure, release]) {
            await check(context);
            assert.deepEqual(errors, []);
            console.log('Camera Web fixture passed', check.name);
        }
        await context.close();
        console.log('Camera trio offline only', built ? 'gzip' : 'source');
    } finally {
        await browser.close();
    }
})().catch(error => { console.error(error); process.exitCode = 1; });
