'use strict';
const fs = require('node:fs');
const zlib = require('node:zlib');
const path = require('node:path');
const assert = require('node:assert/strict');
const {chromium} = require('../browser/node_modules/playwright');
const web = path.resolve(__dirname, '../../web-src');
const {selectCameraSlotSource, MAPPING} = require('../../scripts/web-private-properties');
const built = process.argv.includes('--built');
const read = file => fs.readFileSync(path.join(web, file), 'utf8');
const asset = file => built ? zlib.gunzipSync(fs.readFileSync(path.join(
    web, '../data/www', file.replace('modules/runtime/', 'js/modules/') + '.gz'))).toString('utf8') : read(file);
const cameraHtml = asset('pages/camera.html');
const editor = asset('modules/runtime/periph-exec.js');
const form = asset('modules/runtime/periph-exec-form.js');
const raw = read('modules/runtime/periph-exec.js');
const rawForm = read('modules/runtime/periph-exec-form.js');
const peripheralSource = read('modules/runtime/peripherals.js');
assert(!/cameraEvent/.test(selectCameraSlotSource('peripherals.js', peripheralSource, false)));
const trimmed = selectCameraSlotSource('periph-exec.js', raw, false);
assert(!/cameraDraft|openCameraRuleDraft|cameraCondition|presenceSeconds|cam:/.test(trimmed));
assert.equal(selectCameraSlotSource('periph-exec.js', raw, true), raw);
assert.equal(selectCameraSlotSource('periph-exec-form.js', rawForm, true), rawForm);
assert(!/cameraDraft|cameraCondition|pe-camera-field|cam:|presenceSeconds/.test(selectCameraSlotSource('periph-exec-form.js', rawForm, false)));

// The offline fixtures use source names for their stubbed private methods.
async function prepare(page) {
    if (built) await page.evaluate(names => {
        window.AppState = new Proxy(AppState, {
            get(obj, property) { return obj[names[property] || property]; },
            set(obj, property, value) { obj[names[property] || property] = value; return true; }
        });
    }, MAPPING);
}

async function conditions(browser) {
    const page = await browser.newPage();
    await page.setContent('<div id="root"></div>');
    await page.evaluate(html => {
        document.body.append(new DOMParser().parseFromString(html, 'text/html').getElementById('periph-exec-modal'));
        window.escapeHtml = v => String(v ?? '').replaceAll('&','&amp;').replaceAll('"','&quot;').replaceAll('<','&lt;');
        window.AppState = {registerModule(name, methods) { Object.assign(this, methods); }};
    }, asset('pages/modals.html'));
    await prepare(page);
    await page.addScriptTag({content:editor});
    await page.addScriptTag({content:form});
    await page.addScriptTag({content:asset('modules/runtime/periph-exec-templates.js')});
    await page.evaluate(() => {
        const container = document.getElementById('periph-exec-triggers');
        document.getElementById('periph-exec-name').value = '条件测试';
        document.getElementById('periph-exec-record-history').checked = false;
        window.find = name => container.querySelector('.pe-' + name);
        window.load = async (compareValue, operatorType = 0, eventId = 'cam:front:person_enter') => {
            container.replaceChildren();
            AppState._createPeriphExecTriggerElement({triggerType:4,eventId,operatorType,compareValue}, 0);
            for (let i = 0; i < 20 && container.firstElementChild.eventLoad; ++i) await Promise.resolve();
        };
        window.checkSave = async () => {
            window.result = null;
            await AppState.savePeriphExecRule();
            return result;
        };
        Object.assign(AppState, {
            _peEditorDataReady:true, guardDeveloperModeAction:() => true, _getPeriphExecBlockLimit:() => 8,
            _hiddenClass:on => on ? '' : ' is-hidden', _updatePeriphExecAddButtons() {},
            _getPeriphExecBlock:() => container.firstElementChild,
            _setSectionVisible:(node,on) => node.classList.toggle('is-hidden', !on),
            _getPeriphExecEventCategories:async () => [{name:'摄像头'}],
            _getPeriphExecStaticEvents:async () => [],
            _getPeriphExecDynamicEvents:async () => ['person_enter','capture_error'].map(name =>
                ({id:'cam:front:' + name, category:'摄像头', name})),
            _collectPeriphExecActions:() => [], _clearAllFieldErrors() {}, clearInlineError() {},
            _getPeriphExecPageGeneration:() => null, _periphExecFormFingerprint:() => 'fixed',
            _highlightFieldError:(node,message) => {window.result = message;},
            _preflightPeriphExecSave:async data => {window.result = data.triggers[0]; return false;}
        });
    });
    const save = (value, op, event) => page.evaluate(async args => {
        await load(...args);
        return checkSave();
    }, [value, op, event || 'cam:front:person_enter']);
    const trigger = {triggerType:4, eventId:'cam:front:person_enter'};
    assert.deepEqual(await save('', 0), trigger);
    for (const [value, op] of [['presence:1',1],['active:0',0],['presenceSeconds:0',4],['count:4294967295',5]])
        assert.deepEqual(await save(value, op), {...trigger, operatorType:op, compareValue:value});
    for (const value of ['count:01','count:-1','count:4294967296','count:','count: 1','count:1.0'])
        assert.match(await save(value, 2), /整数/);
    assert.match(await save('presence:2', 0), /0 或 1/);
    assert.match(await save('registered:1', 2), /布尔/);
    assert.match(await save('count:3', 19), /操作符/);
    assert.match(await save('old:4', 0), /不可用/);
    assert.match(await save('count:2', 1, 'cam:front:capture_error'), /不可用/);
    assert.match(await save('count:2', 1, 'cam:old:person_enter'), /来源未列出/);
    await page.evaluate(async () => {
        await load('presenceSeconds:5', 2);
        find('event').value = 'cam:front:capture_error';
        AppState.onPeriphExecEventChangeInBlock(find('event').value, 0);
    });
    assert.match(await page.evaluate(() => checkSave()), /不可用/);
    assert.deepEqual(await page.evaluate(async () => {
        find('camera-field').value = '';
        find('camera-field').dispatchEvent(new Event('change'));
        return checkSave();
    }), {triggerType:4,eventId:'cam:front:capture_error'});
    assert.deepEqual(await page.evaluate(() => {
        find('event').add(new Option('数据源','ds:remote',true,true));
        AppState.onPeriphExecEventChangeInBlock('ds:remote', 0);
        find('event-operator').value = '8';
        find('event-compare').value = 'ok';
        return checkSave();
    }), {triggerType:4,eventId:'ds:remote', operatorType:8, compareValue:'ok'});
    const handoff = await page.evaluate(async () => {
        await load('', 0);
        const draft = {eventId:'cam:front:person_enter', targetPeriphId:'cam_person', name:'人形出现'};
        const action = {actionType:21, targetPeriphId:draft.targetPeriphId};
        const name = document.getElementById('periph-exec-name');
        name.value = draft.name;
        for (const field of ['enabled','report','record-history','panel-control'])
            document.getElementById('periph-exec-' + field).checked = false;
        const posts = [];
        let readback = false;
        window.apiPostJson = async (url, body) => {posts.push({url,body}); return {success:true};};
        window.apiGetSilentFresh = async () => ({success:true, data:{peripherals:[{
            id:'front', eventRules:[{id:'exec_camera_person_enter', index:0, name:draft.name, revision:'1',
                enabled:!readback, reportAfterExec:false, targetPeriphId:draft.targetPeriphId}]
        }]}});
        Object.assign(AppState, {
            cameraDraft:draft, _collectPeriphExecActions:() => [action],
            _preflightPeriphExecSave:async () => true, _isPeriphExecEditLoadActive:() => true,
            showInlineError:(_, text) => { window.result = text; },
            _invalidatePeriphExecRuntimeCaches() {}, closePeriphExecModal() {}
        });
        window.Notification = {success() {window.result = 'saved';}};
        document.getElementById('periph-exec-enabled').checked = true;
        const refused = await checkSave();
        document.getElementById('periph-exec-enabled').checked = false;
        const mismatch = await checkSave();
        readback = true;
        const saved = await checkSave();
        return {posts, refused, mismatch, saved};
    });
    assert.match(handoff.refused, /原样保存禁用草稿/);
    assert.match(handoff.mismatch, /回读/);
    assert.equal(handoff.saved, 'saved');
    assert.equal(handoff.posts.length, 2);
    for (const {url, body} of handoff.posts) {
        assert.equal(url, '/api/periph-exec');
        assert.equal(body.id, 'exec_camera_person_enter');
        assert.equal(body.enabled || body.reportAfterExec || body.recordHistory || body.allowPanelControl, false);
    }
    await page.close();
}

async function deviceEvent(page) {
    await page.evaluate(html => {
        const doc = new DOMParser().parseFromString(html, 'text/html');
        document.body.append(doc.getElementById('peripheral-modal'));
        window.ModuleLoader = {loadModule(name, ready) {mock.module = name;ready();}};
        AppState.changePage = async name => {
            AppState.hide();
            AppState.currentPage = name;
            const add = document.createElement('button');
            add.id = 'add-peripheral-btn';
            document.body.append(add);
        };
    }, asset('pages/peripheral-modals.html'));
    await page.addScriptTag({content:asset('modules/runtime/peripherals.js')});
    await page.evaluate(() => {
        Object.assign(AppState, {
            guardDeveloperModeAction:() => mock.developer, _loadPeripheralSaveModule() {},
            _ensureModalForAction:async id => document.getElementById(id), _loadPeripheralProviders() {},
            _periphTypeCatalog:[{value:60}, {value:11}], _resetPeripheralPreflight() {},
            _getPeripheralTypeDescriptor:() => ({implemented:true}), hideElement() {},
            onPeripheralTypeChange(type) {mock.targetType = type;},
            clearInlineError() {}, showModal() {mock.displayed = true;}
        });
        mock.beforeTarget = mock.calls;
        return document.getElementById('cam-add').onclick();
    });
    assert.deepEqual(await page.evaluate(() => [
        mock.module, AppState.currentPage, mock.targetType, mock.displayed, mock.calls === mock.beforeTarget
    ]), ['peripherals', 'peripheral', '60', true, true]);
    assert.equal(await page.locator('#peripheral-enabled-input').isChecked(), false);
    assert.equal(await page.locator('#peripheral-original-id').inputValue(), '');
    await page.evaluate(async html => {
        document.getElementById('peripheral-modal').remove();
        document.getElementById('add-peripheral-btn').remove();
        document.getElementById('camera-page').outerHTML = html;
        document.getElementById('camera-page').classList.add('active');
        AppState.currentPage = 'camera';
        await AppState.loadCameraPage();
        document.getElementById('cam-tab1').click();
    }, cameraHtml);
}

async function template(page) {
    const modals = asset('pages/modals.html');
    await page.evaluate(html => {
        const doc = new DOMParser().parseFromString(html, 'text/html');
        document.body.append(doc.getElementById('periph-exec-modal'));
        window.ModuleLoader = {loadModule:(name, ready) => ready()};
        AppState.changePage = async name => {
            if (AppState.currentPage === 'camera') AppState.hide();
            AppState.currentPage = name;
        };
        window.apiGet = async url => url === '/api/peripherals' ? apiGetSilentFresh(url) : {success:true, data:[]};
    }, modals);
    await page.addScriptTag({content:editor});
    await page.evaluate(() => {
        Object.assign(AppState, {
            guardDeveloperModeAction:() => true, _isPeriphExecCapacityFull:() => false,
            _ensurePeriphExecEditor:async () => {}, _isPeriphExecEditorReady:() => true,
            _ensureModalForAction:async id => document.getElementById(id),
            clearInlineError() {}, showModal() {}, _clearPeriphExecRiskNotice() {}, _refreshPeriphExecRiskNotice() {},
            _loadPeriphExecRemoteChoices() {}, _extractDataSources:() => [], _clearPeriphExecEventCatalogCache() {},
            _getPeriphExecDynamicEvents:async () => (await apiGetSilentFresh('/api/periph-exec/events/dynamic')).data,
            _createPeriphExecTriggerElement(item) { mock.trigger = item; },
            _createPeriphExecActionElement(item) {
                mock.action = item;
                document.getElementById('periph-exec-actions').innerHTML =
                    '<div class="pe-target-group"><select class="pe-target-periph"><option value="cam_person">目标</option></select></div><div class="pe-action-lazy-host"></div>';
            }
        });
        mock.beforeDraft = mock.calls;
        document.getElementById('cam-wizard').open = true;
        return document.getElementById('cam-sources').onclick();
    });
    assert.equal(await page.locator('#cam-source option').count(), 2);
    assert.equal(await page.locator('#cam-target option').count(), 2);
    const select = () => page.locator('#cam-source').selectOption('cam:front:person_enter');
    const read = async (mask, topics, rules = []) => {
        await page.evaluate(([mask, topics, rules]) => {
            Object.assign(mock.peripherals[0], {eventMask:mask, eventRules:rules});
            mock.eventTopicCount = topics;
            return document.getElementById('cam-sources').onclick();
        }, [mask, topics, rules]);
        await select();
    };
    const create = () => page.evaluate(() => document.getElementById('cam-create').onclick());
    const preview = () => page.locator('#cam-preview').textContent();
    await select();
    assert.match(await preview(), /同源规则状态未知.*数量为 未知/);
    assert.equal(await page.locator('#cam-create').isDisabled(), true);
    await read(1, 0);
    assert.match(await preview(), /已有同源规则.*请到自动化中核对.*数量为 0.*仅允许禁用草稿/);
    assert.equal(await page.locator('#cam-create').isDisabled(), true);
    const shortcut = {id:'exec_camera_person_enter', name:'人形出现', index:0, targetPeriphId:'cam_person',
        revision:'18446744073709551610', enabled:false, reportAfterExec:false};
    for (const rule of [{...shortcut, id:'custom'}, {...shortcut, revision:null}, {index:0, multiple:true}]) {
        await read(1, 1, [rule]);
        assert.match(await preview(), /已有同源规则/);
        assert.equal(await page.locator('#cam-create').isDisabled(), true);
    }
    for (const topics of [0, 2, null]) {
        await read(1, topics, [shortcut]);
        assert.equal(await page.locator('#cam-create').isDisabled(), true);
    }
    await page.evaluate(() => { mock.noTarget = true; });
    await read(0, 1);
    assert.match(await preview(), /添加并启用设备事件/);
    assert.equal(await page.locator('#cam-create').isDisabled(), true);
    await read(1, 1, [shortcut]);
    assert.equal(await page.locator('#cam-create').isDisabled(), true);
    await page.evaluate(() => { mock.noTarget = false; mock.confirm = false; });
    await read(1, 1, [shortcut]);
    assert.equal(await page.locator('#cam-target').isDisabled(), true);
    await create();
    await page.evaluate(() => { mock.confirm = true; mock.revoke = true; });
    await create();
    assert.deepEqual(await page.evaluate(() => mock.links), []);
    await page.evaluate(() => {
        mock.revoke = false;
        mock.developer = true;
        AppState.updateCameraDeveloperMode();
    });
    await create();
    assert.match(await preview(), /模板已保存并回读.*已启用/);
    assert.deepEqual(await page.evaluate(() => mock.links), [{cameraLink:{id:shortcut.id,
        revision:shortcut.revision, targetPeriphId:'cam_person', enabled:true, reportAfterExec:true,
        eventId:'cam:front:person_enter'}}]);
    await page.evaluate(() => {
        mock.noTarget = mock.noSource = true;
        mock.peripherals[0].enabled = false;
    });
    await read(1, 0, [{...shortcut, enabled:true, reportAfterExec:true, revision:'11'}]);
    await create();
    assert.match(await preview(), /模板已保存并回读.*已停用/);
    assert.deepEqual(await page.evaluate(() => mock.links.at(-1)), {cameraLink:{id:shortcut.id, revision:'11',
        targetPeriphId:'cam_person', enabled:false, reportAfterExec:false, eventId:'cam:front:person_enter'}});
    await page.evaluate(() => {
        mock.noTarget = mock.noSource = false;
        mock.peripherals[0].enabled = true;
        mock.staleLink = true;
    });
    await read(1, 1, [shortcut]);
    await create();
    assert.match(await preview(), /变更未确认/);
    assert.equal(await page.locator('#cam-create').isDisabled(), true);
    await page.evaluate(() => { mock.staleLink = false; });
    await read(128, 1);
    assert.equal(await page.locator('#cam-target').inputValue(), 'cam_person');
    assert.match(await preview(), /未发现同源规则.*数量为 1.*上线后测试/);
    await page.evaluate(() => { mock.peripherals[0].eventMask |= 1; });
    await create();
    assert.match(await preview(), /已有同源规则/);
    assert.equal(await page.locator('#cam-create').isDisabled(), true);
    await read(0, 1);
    await page.evaluate(() => { mock.eventTopicCount = 2; });
    await create();
    assert.match(await preview(), /已变化.*数量为 2.*仅允许禁用草稿/);
    assert.equal(await page.evaluate(() => AppState.currentPage), 'camera');
    assert.equal(await page.locator('#cam-save').isDisabled(), true);
    await create();
    await page.waitForFunction(() => AppState._peEditorDataReady, null, {timeout:4000});
    assert.deepEqual(await page.evaluate(() => mock.trigger), {triggerType:4, eventId:'cam:front:person_enter'});
    assert.deepEqual(await page.evaluate(() => mock.action), {actionType:21, targetPeriphId:'cam_person'});
    assert.equal(await page.locator('#periph-exec-name').inputValue(), '人形出现');
    assert.equal(await page.evaluate(() => mock.beforeDraft === mock.calls), true);
    for (const field of ['enabled','report','record-history','panel-control'])
        assert.equal(await page.locator('#periph-exec-' + field).isChecked(), false);
    await page.evaluate(async html => {
        document.getElementById('camera-page').outerHTML = html;
        document.getElementById('camera-page').classList.add('active');
        AppState.currentPage = 'camera';
        await AppState.loadCameraPage();
    }, cameraHtml);
}

async function localPreview(page, refresh, fit) {
    const view = page.locator('#cam-watch');
    const frame = page.locator('#cam-screen');
    const pixel = () => frame.evaluate(c => [...c.getContext('2d').getImageData(0, 0, 3, 1).data]);
    const blank = async () => assert.deepEqual(await pixel(), Array(12).fill(0));
    const wait = text => page.waitForFunction(t =>
        document.getElementById('cam-live-state').textContent.includes(t), text, {timeout:3000});
    assert.equal(await view.isVisible(), false);
    await page.evaluate(() => {
        mock.local = true;
        mock.peripherals = [{id:'front', name:'入口', enabled:true}];
        mock.requests = [];
        mock.origFetch = window.fetch;
        mock.origGet = window.apiGetSilentFresh;
        window.apiGetSilentFresh = async url => {
            const res = await mock.origGet(url);
            if (url.endsWith('/status')) res.data.active = false;
            return res;
        };
        mock.frame = () => {
            const bytes = new Uint8Array(320 * 240 * 2);
            bytes.set([0,248,224,7,31,0]);
            return new Response(bytes, {headers:{'Content-Type':'application/octet-stream'}});
        };
        window.fetch = async (url, options) => {
            const {method, body, cache, credentials, mode, headers, signal} = options;
            mock.signal = signal;
            mock.requests.push({url, method, body, cache, credentials, mode, type:headers['Content-Type'],
                time:performance.now()});
            if (mock.reply === 'hold') return new Promise(resolve => {mock.resolve = resolve;});
            if (mock.reply === 'short') return new Response(new Uint8Array(3),
                {headers:{'Content-Type':'application/octet-stream'}});
            if (mock.reply === 'html') return new Response('<html>login</html>');
            if (mock.reply) return new Response(null, {status:mock.reply});
            return mock.requests.length === 1 ? new Response(null, {status:202}) : mock.frame();
        };
    });
    await refresh();
    assert.equal(await view.isVisible(), true);
    assert.equal(await view.isDisabled(), true);
    await page.evaluate(() => {
        Object.assign(mock.store.config, {peripheralId:'front', name:'入口'});
        mock.requested = false;
    });
    await refresh();
    assert.equal(await view.isDisabled(), true);
    await page.evaluate(() => {
        mock.requested = true;
        mock.store.config.video = true;
        mock.stopped = true;
    });
    await refresh();
    await wait('国标待机');
    assert.equal(await view.isDisabled(), true);
    await page.evaluate(() => {mock.stopped = false;});
    await refresh();
    assert.equal(await view.isEnabled(), true);
    await page.evaluate(() => {Object.assign(mock.store.config, {video:false, person:true});});
    await refresh();
    await wait('人形检测尚未运行');
    assert.equal(await view.isDisabled(), true);
    await page.evaluate(() => {mock.detecting = true;});
    await refresh();
    assert.equal(await view.isEnabled(), true);
    await page.evaluate(() => {mock.store.config.person = mock.detecting = false;});
    await refresh();
    assert.equal(await page.evaluate(() => mock.requests.length), 0);
    assert.equal(await view.isEnabled(), true);
    await view.click();
    await wait('正在预览');
    await fit();
    assert.deepEqual(await pixel(), [255,0,0,255,0,255,0,255,0,0,255,255]);
    await page.waitForFunction(() => !document.getElementById('cam-rate').textContent.includes('—'));
    const requests = await page.evaluate(() => mock.requests);
    const {time, ...first} = requests[0];
    assert.deepEqual(first, {url:'/api/camera/preview', method:'POST', body:'{"view":true}',
        cache:'no-store', credentials:'same-origin', mode:'same-origin', type:'application/json'});
    assert(requests[1].time - time >= 340);
    if (page.viewportSize().width === 390) {
        const before = await page.evaluate(() => {mock.reply = 202; return mock.requests.length;});
        await page.waitForFunction(n => mock.requests.length > n, before, {timeout:1500});
        assert.equal((await pixel())[0], 255);
        await wait('等待摄像头出图');
        await blank();
        await page.evaluate(() => {mock.reply = null;});
        await wait('正在预览');
    }
    await view.click();
    await blank();
    for (const [reply, message] of [[409,'当前无法'], [503,'繁忙'], [401,'登录'], [403,'登录'],
        ['short','长度异常'], ['html','格式']]) {
        await page.evaluate(value => {mock.reply = value;}, reply);
        await view.click();
        await wait(message);
        await blank();
    }
    await page.evaluate(() => {mock.reply = 'hold';});
    if (page.viewportSize().width === 320) {
        const before = await page.evaluate(() => mock.requests.length);
        await view.click();
        await page.waitForFunction(() => document.getElementById('cam-live-state').textContent.includes('超时'),
            null, {timeout:7000});
        assert.equal(await page.evaluate(() => mock.requests.length), before + 1);
        assert.equal(await page.evaluate(() => mock.signal.aborted), true);
        await page.evaluate(() => {mock.resolve(mock.frame()); mock.resolve = null;});
        await blank();
    }
    const logout = async () => {
        await page.evaluate(() => {
            document.getElementById('cam-secret').value = 'draft';
            document.getElementById('app-container').classList.add('fb-hidden');
        });
        assert.equal(await page.locator('#cam-secret').inputValue(), '');
        await page.evaluate(() => {
            document.getElementById('app-container').classList.remove('fb-hidden');
            return AppState.loadCameraPage();
        });
    };
    await logout();
    for (const action of ['refresh','hidden','logout','leave']) {
        await view.click();
        await page.waitForFunction(() => typeof mock.resolve === 'function');
        if (action === 'refresh') await refresh();
        if (action === 'hidden') await page.evaluate(() => {
            Object.defineProperty(document, 'hidden', {configurable:true, value:true});
            document.dispatchEvent(new Event('visibilitychange'));
            delete document.hidden;
        });
        if (action === 'logout') await logout();
        if (action === 'leave') await page.evaluate(() => AppState.hide());
        assert.equal(await page.evaluate(() => mock.signal.aborted), true);
        await page.evaluate(() => {
            document.getElementById('app-container').classList.remove('fb-hidden');
            mock.resolve(mock.frame());
            mock.resolve = null;
        });
        await blank();
    }
    await page.evaluate(() => {
        window.fetch = mock.origFetch;
        window.apiGetSilentFresh = mock.origGet;
        mock.local = false;
        mock.peripherals = [];
        Object.assign(mock.store.config, {peripheralId:'', name:''});
        return AppState.loadCameraPage();
    });
    assert.equal(await view.isVisible(), false);
    assert.equal(await page.evaluate(() => mock.stopped), false);
}

async function check(browser, width) {
    const page = await browser.newPage({viewport:{width, height:860}});
    const errors = [];
    page.on('pageerror', err => errors.push(err.name));
    await page.setContent(cameraHtml);
    await page.addStyleTag({content:asset('css/main.css')});
    await page.evaluate(() => {
        document.getElementById('camera-page').classList.add('active');
        const app = document.createElement('div');
        app.id = 'app-container';
        document.body.append(app);
        const config = {peripheralId:'', name:'', device:'', channel:'', server:'', domain:'', realm:'',
            sipIp:'', mediaIp:'', serverPort:5060, sipPort:5060, rtpPort:30000, firstMediaPort:0, lastMediaPort:0,
            lease:3600, heartbeat:60, hours:24, threshold:1, algorithm:'sha256', video:false, person:false};
        const store = {revision:'0', passwordConfigured:false, config};
        const id = '18446744073709551614';
        window.mock = {store, calls:0, requested:true, stopped:false, person:true, confirm:true,
            developer:false, peripherals:[], links:[], disables:[]};
        window.FBConfirm = async () => {
            if (mock.revoke) mock.developer = false;
            return mock.confirm;
        };
        window.AppState = {
            currentPage:'camera',
            registerModule(name, methods) { Object.assign(this, methods); },
            onPageHide(name, fn) {if (name === 'camera') this.hide = fn;},
            isDeveloperModeEnabled:() => mock.developer,
            getDeveloperModeDisabledText:() => '仅可查看'
        };
        window.apiGetSilentFresh = async url => {
            if (url.endsWith('/events/dynamic')) return {success:true, data:mock.noSource ? [] : [
                {category:'摄像头', name:'入口 · 人形出现', id:'cam:front:person_enter'},
                {category:'摄像头', name:'另一通道', id:'cam:back:person_enter'}]};
            if (url.endsWith('/peripherals')) return {success:true, data:mock.noTarget ? [] : [
                {id:'cam_person', name:'人形出现', type:60, enabled:true},
                {id:'relay', name:'继电器', type:12, enabled:true},
                {id:'cam_old', name:'旧事件', type:60, enabled:false}]};
            if (url.endsWith('/capabilities')) return {success:true, data:{person:mock.person, rulesSupported:true,
                concurrent:mock.concurrent, localPreview:mock.local,
                eventTopicCount:mock.eventTopicCount, peripherals:structuredClone(mock.peripherals)}};
            if (url.endsWith('/config')) return {success:true, data:structuredClone(store)};
            if (url.endsWith('/status') && mock.unavailable) return {success:true, data:{
                available:false, active:false, freeInternal:0, reason:mock.unavailable}};
            if (url.endsWith('/status')) return {success:true, data:{session:id, registered:false,
                published:mock.published, publishSource:mock.publishSource,
                requested:mock.requested, available:true, cleanupPending:!!mock.pending, active:mock.requested,
                streaming:!mock.stopped, detecting:mock.detecting, count:0, freeInternal:0, reason:'<b>test</b>'}};
            throw new Error();
        };
        window.apiPostJson = async (url, body) => {
            if (url === '/api/periph-exec/update') {
                mock.links.push(structuredClone(body));
                const saved = mock.peripherals[0].eventRules[0];
                if (body.cameraLink.revision !== saved.revision) return {success:false};
                const {enabled,reportAfterExec} = body.cameraLink;
                if (!mock.staleLink) Object.assign(saved, {enabled,reportAfterExec,revision:'12'});
                return {success:true};
            }
            if (url === '/api/features/config') {
                mock.disables.push(structuredClone(body));
                if (mock.disableError) throw {data:{error:'CAMERA_DISABLE_NOT_SAVED'}};
                if (!mock.staleDisable) mock.requested = false;
                return {success:true, data:{camera:{requested:false, cleanupPending:!!mock.pending},
                    requiresRestart:false}};
            }
            if (url.endsWith('/stop')) {
                mock.stopped = body.session === id;
                return {success:mock.stopped};
            }
            if (!url.endsWith('/config')) throw new Error();
            mock.calls++;
            if (mock.conflict || store.revision !== body.revision) return {success:false, message:'revision'};
            if (body.unlink) {
                mock.unlink = Object.keys(body).sort().join(',');
                mock.unlinkCount = (mock.unlinkCount || 0) + 1;
                if (mock.rejectUnlink) throw new Error();
                store.config = structuredClone(config);
                store.passwordConfigured = false;
                store.revision = String(+store.revision + 1);
                return {success:true, data:structuredClone(store)};
            }
            if (mock.pause) return new Promise(resolve => {mock.done = resolve;});
            mock.hasPassword = !!body.password;
            if (body.password) store.passwordConfigured = true;
            if (body.clearPassword) store.passwordConfigured = false;
            store.revision = String(+store.revision + 1);
            store.config = structuredClone(body.config);
            return {success:true, data:{revision:store.revision, restartRequired:true}};
        };
    });
    await prepare(page);
    await page.addScriptTag({content:asset('modules/runtime/camera.js')});
    await page.evaluate(() => AppState.loadCameraPage());
    // Real pages also have the delegated config-tab handlers in state.js.
    await page.evaluate(() => {
        document.addEventListener('click', e => {
            const tab = e.target.closest('#camera-page .config-tab');
            if (!tab) return;
            const target = tab.getAttribute('data-tab');
            document.querySelectorAll('#camera-page .config-content').forEach(panel => {
                panel.classList.toggle('active', panel.id === target);
            });
        });
        document.addEventListener('keydown', e => {
            if (e.key === 'ArrowRight' && e.target.closest('#camera-page .config-tab'))
                document.getElementById('cam-tab2').focus();
        });
    });
    for (const [i, name] of ['platform', 'events', 'diagnostics'].entries()) {
        const tab = page.locator('#cam-tab' + i);
        assert.equal(await tab.getAttribute('data-tab'), 'cam-' + name);
        await tab.click();
        assert.equal(await page.locator('#cam-' + name).isVisible(), true);
        assert.equal(await page.locator('#camera-page .config-content.active').count(), 1);
    }
    await page.locator('#cam-tab0').click();
    await page.keyboard.press('ArrowRight');
    assert.equal(await page.evaluate(() => document.activeElement.id), 'cam-tab1');
    await page.locator('#cam-tab0').click();
    const el = name => page.locator('#cam-' + name);
    const fit = async () => assert.equal(await page.evaluate(() =>
        document.documentElement.scrollWidth <= innerWidth + 1), true);
    const save = () => page.evaluate(() => document.getElementById('cam-save').onclick());
    const refresh = () => page.evaluate(() => document.getElementById('cam-refresh').onclick());
    assert.equal(await el('sip').isVisible(), false);
    assert.equal(await el('name').isDisabled(), true);
    assert.match(await el('message').textContent(), /添加摄像头/);
    await localPreview(page, refresh, fit);
    await page.evaluate(() => {
        mock.developer = true;
        mock.peripherals = [{id:'front', name:'<img src=x>', enabled:true}];
        AppState.updateCameraDeveloperMode();
    });
    await refresh();
    assert.equal(await el('peripheralId').inputValue(), '');
    assert.equal(await el('name').inputValue(), '');
    assert.equal(await el('algorithm').inputValue(), 'sha256');
    assert.equal(await el('video').isChecked(), false);
    assert.equal(await el('person').isChecked(), false);
    await el('peripheralId').selectOption('front');
    await el('name').fill('入口');
    await el('tab0').press('ArrowRight');
    assert.equal(await el('tab1').getAttribute('aria-selected'), 'true');
    await el('person').check();
    await fit();
    await page.evaluate(() => {mock.confirm = false;});
    await save();
    assert.equal(await page.evaluate(() => mock.calls), 0);
    assert.equal(await page.evaluate(() => AppState.confirmCameraLeave()), false);
    await page.evaluate(() => {mock.confirm = true;});
    await save();
    assert.equal(await page.evaluate(() => mock.store.revision), '1');
    await deviceEvent(page);
    await template(page);
    assert.equal(await page.evaluate(() => mock.store.config.person && !mock.store.config.video), true);
    assert.equal(await page.locator('#camera-page img').count(), 0);
    await el('tab0').click();
    // Older firmware omits concurrent capability. No combined save is safe.
    const beforeDual = await page.evaluate(() => mock.calls);
    await el('video').check();
    assert.equal(await el('save').isDisabled(), true);
    assert.match(await el('modes').textContent(), /未验证.*并发/);
    await save();
    assert.equal(await page.evaluate(() => mock.calls), beforeDual);
    await page.evaluate(() => { mock.concurrent = true; });
    await refresh();
    await el('video').check();
    await save();
    assert.equal(await page.evaluate(() => document.activeElement.id), 'cam-device');
    await page.evaluate(() => {
        document.getElementById('cam-advanced').open = true;
    });
    await fit();
    const device = '00000000000000000001';
    for (const [key, value] of Object.entries({device, channel:'00000000000000000002', server:'00000000000000000003',
        domain:'example.test', realm:'test', sipIp:'192.0.2.10', mediaIp:'192.0.2.11',
        firstMediaPort:'10000', lastMediaPort:'20000'})) await el(key).fill(value);
    await el('secret').fill('fixture-only');
    await save();
    assert.equal(await page.evaluate(() => mock.store.config.device), device);
    assert.equal(await el('secret').inputValue(), '');
    assert.match(await el('message').textContent(), /重启/);
    // Moving back to a single-mode profile must not rewrite saved settings.
    const dualStore = await page.evaluate(() => structuredClone(mock.store));
    await page.evaluate(() => { mock.concurrent = false; });
    await refresh();
    assert.equal(await el('video').isChecked(), true);
    assert.equal(await el('person').isChecked(), true);
    await el('name').fill('入口 2');
    assert.equal(await el('save').isDisabled(), true);
    await save();
    assert.deepEqual(await page.evaluate(() => mock.store), dualStore);
    await el('tab1').click();
    await el('person').uncheck();
    assert.equal(await el('save').isDisabled(), false);
    await el('tab0').click();
    await el('name').fill('入口 2');
    await save();
    assert.equal(await page.evaluate(() => mock.hasPassword), false);
    await el('tab2').click();
    await fit();
    assert.match(await el('state').textContent(), /内部空闲（B） · 0/);
    assert.match(await el('state').textContent(), /MQTT 事件发布 · 暂无有效记录/);
    await page.evaluate(() => { mock.published = true; mock.publishSource = '采集异常'; });
    await refresh();
    assert.match(await el('state').textContent(), /采集异常，本机调用成功，平台接收待核实/);
    await page.evaluate(() => { mock.published = false; });
    await refresh();
    assert.match(await el('state').textContent(), /采集异常，本机调用失败/);
    assert.equal(await el('state').locator('b').count(), 0);
    await el('stop').click();
    assert.equal(await page.evaluate(() => mock.stopped), true);
    const disable = () => page.evaluate(() => document.getElementById('cam-disable').onclick());
    await page.evaluate(() => {mock.confirm = false;});
    await disable();
    assert.deepEqual(await page.evaluate(() => mock.disables), []);
    await page.evaluate(() => {mock.confirm = true;mock.disableError = true;});
    await disable();
    assert.match(await el('message').textContent(), /未保存.*重启/);
    await page.evaluate(() => {mock.disableError = false;mock.staleDisable = true;});
    await disable();
    assert.match(await el('message').textContent(), /未确认/);
    await page.evaluate(() => {mock.staleDisable = false;mock.pending = true;});
    await disable();
    assert.match(await el('message').textContent(), /已回读.*资源释放/);
    assert.equal(await el('disable').isDisabled(), true);
    assert.deepEqual(await page.evaluate(() => mock.disables), Array(3).fill({features:{camera:{enabled:false}}}));
    for (const [reason, label] of [['CAMERA_SLOT_INVALID','插槽不可用'],['OWNER_UNAVAILABLE','暂时无法读取状态快照']]) {
        await page.evaluate(value => { mock.unavailable = value; }, reason);
        await refresh();
        const state = await el('state').textContent();
        assert(state.includes(label) && state.includes('可读取状态快照 · 否'));
        assert(state.includes('运行中 · 未知') && state.includes('内部空闲（B） · 0'));
        assert.equal(await el('stop').isDisabled(), true);
        await fit();
    }
    await page.evaluate(() => { mock.unavailable = null; });
    await refresh();
    await el('tab0').click();
    await el('video').uncheck();
    await el('clear').check();
    await save();
    assert.equal(await page.evaluate(() => mock.store.passwordConfigured), false);
    await page.evaluate(() => {mock.person = false; mock.store.config.person = false; mock.conflict = true;});
    await refresh();
    assert.equal(await el('person').isDisabled(), true);
    await el('name').fill('冲突保留');
    await save();
    assert.equal(await el('name').inputValue(), '冲突保留');
    assert.equal(await el('save').isDisabled(), true);
    await refresh();
    const unlink = () => page.evaluate(() => document.getElementById('cam-unlink').onclick());
    await page.evaluate(() => { mock.conflict = false; mock.confirm = false; });
    await unlink();
    assert.equal(await page.evaluate(() => mock.unlinkCount), undefined);
    await page.evaluate(() => {mock.confirm = true; mock.rejectUnlink = true;});
    await unlink();
    assert.equal(await page.evaluate(() => mock.unlinkCount), 1);
    assert.equal(await el('unlink').isDisabled(), true);
    await refresh();
    await page.evaluate(() => {mock.rejectUnlink = false;});
    await unlink();
    assert.equal(await page.evaluate(() => mock.unlink), 'revision,unlink');
    assert.equal(await el('peripheralId').inputValue(), '');
    assert.match(await el('message').textContent(), /重启/);
    await el('peripheralId').selectOption('front');
    await page.evaluate(() => {mock.pause = true;});
    await el('name').fill('离页');
    await el('save').click();
    await page.evaluate(async () => {
        AppState.hide();
        AppState.currentPage = 'dashboard';
        const message = document.getElementById('cam-message');
        message.textContent = '已离开';
        mock.done({success:true});
        await Promise.resolve();
    });
    assert.equal(await el('message').textContent(), '已离开');
    // Leave while the final duplicate check is pending. No late navigation or DOM update.
    await page.evaluate(async html => {
        const doc = new DOMParser().parseFromString(html, 'text/html');
        document.getElementById('camera-page').replaceWith(doc.getElementById('camera-page'));
        AppState.currentPage = 'camera';
        mock.store.config.peripheralId = 'front';
        await AppState.loadCameraPage();
        await document.getElementById('cam-sources').onclick();
        for (const key of ['source', 'target']) {
            const input = document.getElementById('cam-' + key);
            input.selectedIndex = 1;
            input.dispatchEvent(new Event('change', {bubbles:true}));
        }
        const read = window.apiGetSilentFresh;
        window.apiGetSilentFresh = url => url.endsWith('/capabilities') ?
            new Promise(resolve => {mock.releaseCaps = () => resolve(read(url));}) : read(url);
        mock.pendingDraft = document.getElementById('cam-create').onclick();
    }, cameraHtml);
    await page.waitForFunction(() => !!mock.releaseCaps, null, {timeout:4000});
    await page.evaluate(async () => {
        AppState.hide();
        AppState.currentPage = 'dashboard';
        document.getElementById('cam-preview').textContent = '已离开';
        mock.releaseCaps();
        await mock.pendingDraft;
    });
    assert.equal(await page.evaluate(() => AppState.currentPage), 'dashboard');
    assert.equal(await el('preview').textContent(), '已离开');
    assert.deepEqual(errors, []);
    await page.close();
}

(async () => {
    const browser = await chromium.launch({headless:true});
    try {
        await conditions(browser);
        for (const width of [320, 360, 390, 1440]) await check(browser, width);
        console.log('Camera page: mocked offline Chromium 320/360/390/1440 passed (' + (built ? 'gzip' : 'source') + ')');
    } finally { await browser.close(); }
})().catch(err => { console.error(err); process.exitCode = 1; });
