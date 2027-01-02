'use strict';

// Offline Chromium probe for dynamic text in the generated bundles.
// node scripts/test-web-locale-dynamic.cjs <zh-www> <en-www> [new-screenshot-dir]
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const { createHash, randomUUID } = require('node:crypto');
const { gunzipSync } = require('node:zlib');
const { MAPPING } = require('./web-private-properties');
const paths = [];
for (let dir = __dirname; path.dirname(dir) !== dir; dir = path.dirname(dir)) paths.push(path.join(dir, 'test/browser'));
const { chromium } = require(require.resolve('playwright', { paths }));
const [zh, en, shots] = process.argv.slice(2);
const origin = 'http://dynamic.invalid';
const raw = '设置 "<b>离线</b>" & A';
const json = dir => JSON.parse(fs.readFileSync(path.join(dir, 'web-resource-manifest.json'), 'utf8'));
const hash = bytes => createHash('sha256').update(bytes).digest('hex');

async function exercise(browser, dir, lang, assets) {
    const chinese = lang === 'zh-CN';
    const context = await browser.newContext({
        serviceWorkers: 'block', viewport: { width: 320, height: 780 }, locale: chinese ? 'en-US' : 'zh-CN'
    });
    const page = await context.newPage();
    page.setDefaultTimeout(8000);
    const hashes = {}, ui = {}, checks = [], review = [], violations = [];
    const secret = randomUUID();
    const read = name => {
        const file = path.resolve(dir, name);
        assert.ok(file.startsWith(path.resolve(dir) + path.sep), 'invalid path');
        const gz = fs.existsSync(file + '.gz');
        assert.ok(gz || ['assets/favicon.ico', 'assets/logo.png'].includes(name), 'missing gzip ' + name);
        const bytes = fs.readFileSync(gz ? file + '.gz' : file);
        hashes[name] = hash(bytes);
        return gz ? gunzipSync(bytes, { maxOutputLength: 4 * 1024 * 1024 }) : bytes;
    };
    const label = async (key, selector, zhCopy, enCopy) => {
        const el = page.locator(selector).last();
        const value = (await el.textContent()).trim();
        assert.match(value, chinese ? zhCopy : enCopy, lang + ' ' + key + ' text mismatch');
        if (!chinese) assert.doesNotMatch(value.replaceAll(raw, ''), /[\u3400-\u9fff]/, 'untranslated ' + key);
        ui[key] = value;
    };
    const fit = async (name, selector) => {
        const node = page.locator(selector).last();
        await node.scrollIntoViewIfNeeded();
        const box = await node.evaluate(el => {
            const b = el.getBoundingClientRect();
            const hit = document.elementFromPoint(b.left + b.width / 2, b.top + b.height / 2);
            return { left: Math.round(b.left), right: Math.round(b.right), visible: b.width > 0 && b.height > 0,
                covered: !el.contains(hit), clipped: el.clientWidth > 0 && el.scrollWidth > el.clientWidth + 2 };
        });
        checks.push({ name, ...box });
        assert.ok(box.visible && box.left >= -1 && box.right <= 321, lang + ' off-screen: ' + name);
        if (box.covered || box.clipped) review.push(name);
    };
    const shot = async name => {
        if (shots) await page.screenshot({ path: path.join(shots, lang + '-320-' + name + '.png'),
            animations: 'disabled', mask: name === 'login' ? [page.locator('#password')] : [] });
    };
    const mount = async (file, modules) => {
        await page.evaluate(html => {
            document.querySelector('#login-page').style.display = 'none';
            document.querySelector('#notification-container')?.replaceChildren();
            document.querySelector('#locale-fixture')?.remove();
            const container = document.createElement('div');
            container.id = 'locale-fixture';
            container.innerHTML = html;
            document.body.appendChild(container);
            for (const el of container.querySelectorAll('.page')) el.classList.add('active');
        }, read('pages/' + file + '.html').toString());
        for (const name of modules) {
            await page.addScriptTag({ content: read('js/modules/' + name + '.js').toString() });
        }
    };

    try {
        page.on('pageerror', error => violations.push('script failure: ' + error.name));
        page.on('websocket', () => violations.push('socket'));
        page.on('console', message => { if (message.text().includes(secret)) violations.push('echo'); });
        await context.route('**/*', async route => {
            const req = route.request();
            const url = new URL(req.url());
            const name = url.pathname.slice(1) || 'index.html';
            if (url.origin !== origin || req.method() !== 'GET' || url.href.includes(secret) ||
                /i18n|locale|language/i.test(name)) {
                violations.push('unexpected request');
                return route.abort();
            }
            if (name === 'api/auth/session') return route.fulfill({ json: { success: true, data: { sessionValid: false } } });
            const contentType = { '.html': 'text/html; charset=utf-8', '.js': 'application/javascript; charset=utf-8',
                '.css': 'text/css', '.ico': 'image/x-icon', '.png': 'image/png' }[path.extname(name)];
            if (contentType && (assets.includes(name) || ['assets/favicon.ico', 'assets/logo.png', 'index.html'].includes(name))) {
                return route.fulfill({ contentType, body: read(name) });
            }
            violations.push('unknown resource ' + (name.startsWith('api/') ? 'API' : path.extname(name)));
            return route.abort();
        });
        await page.goto(origin + '/');
        await page.waitForFunction(() => window.__fastbeeBootReady && typeof window.AppState?.handleLogin === 'function');
        await page.locator('#login-button').waitFor({ state: 'visible' });
        assert.equal(await page.locator('html').getAttribute('lang'), lang);
        // Only transport calls are mocked. Use the boot bundle's own form and notification renderer.
        await page.evaluate(() => {
            window.probe = { calls: [], unexpected: false };
            window.apiPost = (url, data) => {
                if (url !== '/api/auth/login' || !data.username || !data.password) probe.unexpected = true;
                probe.calls.push('POST /api/auth/login');
                return new Promise(resolve => { probe.release = resolve; });
            };
            document.getElementById('username').value = '';
            document.getElementById('password').value = '';
            AppState.handleLogin();
        });
        await fit('login', '#login-button');
        await label('blank', '.notification-body', /请输入用户名和密码/, /enter username and password/i);
        assert.equal(await page.evaluate(() => probe.calls.length), 0);
        for (const error of ['invalid credentials', raw]) {
            await page.evaluate(value => {
                document.getElementById('username').value = 'offline';
                document.getElementById('password').value = value;
                AppState.handleLogin();
                document.getElementById('password').value = '';
            }, secret);
            assert.ok(await page.locator('#login-button').isDisabled());
            await label('busy', '#login-button', /登录中/, /signing in/i);
            await page.evaluate(message => probe.release({ success: false, error: message }), error);
            await page.waitForFunction(() => !document.getElementById('login-button').disabled);
            await label('failed', '.notification-title span', /登录失败/, /login failed/i);
            if (error === raw) {
                assert.equal(await page.locator('.notification-body').last().textContent(), raw);
                assert.equal(await page.locator('.notification-body b').count(), 0);
            } else {
                await label('credentials', '.notification-body', /用户名或密码错误/, /invalid username or password/i);
                await shot('login');
            }
        }
        await page.evaluate(message => {
            document.querySelector('#notification-container')?.replaceChildren();
            probe.confirm = window.FBConfirm({ message, danger: true, requireCheck: true });
        }, raw);
        await label('confirmTitle', '#fb-confirm-title', /确认操作/, /confirm action/i);
        await fit('risk-text', '#fb-confirm-modal label');
        await label('risk', '#fb-confirm-modal label', /我已了解风险/, /understand the risks/i);
        await label('confirm', '#fb-confirm-ok', /确认/, /confirm/i);
        await label('cancel', '#fb-confirm-modal .modal-footer [data-fbc-close]', /取消/, /cancel/i);
        assert.equal(await page.locator('#fb-confirm-modal p').textContent(), raw);
        assert.equal(await page.locator('#fb-confirm-modal p b').count(), 0);
        assert.ok(await page.locator('#fb-confirm-ok').isDisabled());
        await fit('confirm', '#fb-confirm-ok');
        await fit('cancel', '#fb-confirm-modal .modal-footer [data-fbc-close]');
        await shot('confirm');
        await page.locator('#fb-confirm-modal .modal-footer [data-fbc-close]').click();
        assert.equal(await page.evaluate(() => probe.confirm), false);

        await mount('dashboard', ['dashboard']);
        await page.locator('#monitor-network-details > summary').click();
        await label('networkDetails', '#monitor-network-details > summary',
            /^网络详情与连接统计$/, /^Network details and statistics$/);
        for (const status of ['connected', raw, null]) {
            await page.evaluate(() => {
                window.apiBatchGetMany = () => { throw new Error('Refresh must request fresh data'); };
                window.apiBatchGetManyFresh = requests => {
                    probe.calls.push(...requests.map(item => 'GET ' + item.url));
                    return new Promise(resolve => { probe.release = resolve; });
                };
                probe.refresh = AppState.loadSystemMonitor({ noCache: true });
            });
            const button = page.locator('#monitor-refresh-btn');
            assert.ok(await button.isDisabled());
            await label('refreshing', '#monitor-refresh-btn', /刷新中/, /refreshing/i);
            await page.evaluate(({ status, raw }) => {
                probe.release([
                    { success: true, data: { device: { chipModel: 'ESP32' } } },
                    { success: !!status, data: { status, ssid: raw, ipAddress: '192.0.2.7' } }
                ]);
                return probe.refresh;
            }, { status, raw });
            assert.ok(await button.isEnabled());
            assert.equal(await page.textContent('#monitor-chip-model'), 'ESP32');
            await label('refresh', '#monitor-refresh-btn', /^刷新全部$/, /^Refresh all$/);
            if (status === null) {
                await label('networkFailure', '.notification-body', /获取网络状态失败/, /could not read network status/i);
                await shot('dashboard-error');
            } else {
                if (status === 'connected') {
                    await label('connected', '#ns-status .badge-success', /已连接/, /connected/i);
                    await fit('network-refresh', '#monitor-refresh-btn');
                    await shot('dashboard');
                } else assert.equal(await page.locator('#ns-status .badge-info').textContent(), raw);
                assert.equal(await page.locator('#ns-ssid').textContent(), raw);
                assert.equal(await page.locator('#ns-ip').textContent(), '192.0.2.7');
                assert.equal(await page.locator('#ns-ssid b,#ns-status b').count(), 0);
            }
        }

        const editor = ['periph-exec', 'periph-exec-modbus', 'periph-exec-form', 'periph-exec-templates'];
        await mount('modals', editor.filter(name => name !== 'periph-exec-modbus' ||
            assets.includes('js/modules/periph-exec-modbus.js')));
        const mapping = Object.fromEntries(Object.entries(MAPPING).filter(([k]) => /^_pe|PeriphExec/.test(k)));
        await page.evaluate(({ mapping, raw }) => {
            const app = AppState;
            const key = k => k in app ? k : (mapping[k] || k);
            window.apiGet = window.apiGetFresh = async url => {
                if (url !== '/api/periph-exec/events/categories') probe.unexpected = true;
                probe.calls.push('GET /api/periph-exec/events/categories');
                return { success: true, data: [{ name: '按键' }, { name: '数据源' }, { name: raw }] };
            };
            app[key('_pePeripherals')] = [{ id: 'pin_01', name: raw }];
            app[key('_peDataSources')] = [{ id: 'temp_01', label: raw }];
            app.showModal(document.getElementById('periph-exec-modal'));
            const create = key('_createPeriphExecTriggerElement');
            app[create]({ triggerType: 0, compareValue: raw, triggerPeriphId: 'pin_01' }, 0);
            app[create]({ triggerType: 4, eventId: 'ds:temp_01', compareValue: raw }, 1);
        }, { mapping, raw });
        const blocks = page.locator('#periph-exec-triggers .periph-exec-config-item');
        assert.equal(await blocks.count(), 2);
        const gaps = await blocks.evaluateAll(rows => rows.map(row => {
            const rect = selector => row.querySelector(selector).getBoundingClientRect();
            return rect('.fb-form-group label').top -
                Math.max(rect('.mqtt-topic-index').bottom, rect('.mqtt-topic-delete').bottom);
        }));
        assert.ok(gaps.every(px => px >= 0), lang + ' trigger label overlaps its header: ' + gaps);
        checks.push({ name: 'trigger-header-clearance', gaps });
        const first = blocks.first(), last = blocks.last();
        await page.waitForFunction(() => document.querySelectorAll('#periph-exec-triggers .pe-event')[1]?.value === 'ds:temp_01');
        await label('trigger', '#periph-exec-triggers .fb-form-group:has(> .pe-trigger-type) > label',
            /触发类型/, /trigger type/i);
        await label('event', '#periph-exec-triggers .pe-trigger-type option[value="4"]', /事件触发/, /event/i);
        await label('dataSource', '#periph-exec-triggers .pe-event-category option[value="数据源"]', /数据源/, /data source/i);
        await label('button', '#periph-exec-triggers .pe-event-category option[value="按键"]', /按键/, /button/i);
        assert.equal(await first.locator('.pe-trigger-periph').inputValue(), 'pin_01');
        assert.equal(await first.locator('.pe-trigger-periph option:checked').textContent(), raw + ' (pin_01)');
        assert.equal(await first.locator('.pe-compare-value').inputValue(), raw);
        assert.equal(await last.locator('.pe-event-category').inputValue(), '数据源');
        assert.equal(await last.locator('.pe-event-category option').last().textContent(), raw);
        assert.equal(await last.locator('.pe-event option:checked').textContent(), raw);
        assert.equal(await last.locator('.pe-event-compare').inputValue(), raw);
        assert.equal(await blocks.locator('b').count(), 0);
        const fields = await blocks.evaluateAll(rows => rows.map(row =>
            [...row.querySelectorAll('select,input')].map(el => [
                el.className, el.value, el.disabled, [...(el.options || [])].map(o => o.value)
            ])));
        await fit('event-category', '#periph-exec-triggers .pe-event-category');
        await fit('event-selector', '#periph-exec-triggers .pe-event');
        await fit('event-value', '#periph-exec-triggers .pe-event-compare');
        await shot('execution');
        await page.evaluate(() => AppState.hideModal(document.getElementById('periph-exec-modal')));

        const panel = assets.includes('pages/screen-panel.html');
        const screenPaths = ['/api/screen-panel/config', '/api/screen-panel/choices', '/api/peripherals',
            '/api/screen-panel/state', '/api/periph-exec/history/config', '/api/screen-panel/weather', '/api/network/status'];
        if (panel) {
            await mount('screen-panel', ['screen-panel-model', 'screen-panel-geometry', 'screen-panel']);
            await page.waitForFunction(() => [...document.styleSheets].some(x => x.href?.includes('screen-panel.css')));
            for (const mode of ['pending', 'memory', 'failure']) {
                const loaded = await page.evaluate(async ({ mode, raw, screenPaths }) => {
                    const application = mode === 'pending'
                        ? { status: 'pending_restart', pendingRestart: true, reason: raw }
                        : { status: 'running', runtime: { error: 'SCREEN_INTERNAL_RAM_LOW' } };
                    const config = { settings: { homePageId: 'home' }, pages: [{ id: 'home', title: raw, cards: [] }] };
                    window.apiGetFresh = window.apiGet = async url => {
                        if (!screenPaths.includes(url)) {
                            probe.unexpected = true;
                            throw new Error('Unexpected panel read');
                        }
                        probe.calls.push('GET ' + url);
                        if (url === '/api/screen-panel/config') {
                            if (mode === 'failure') throw new Error(raw);
                            return { success: true, data: { revision: 7, config, application,
                                capabilities: { pixelArt: true, photo: true, photoWidth: 120 } } };
                        }
                        if (url === '/api/screen-panel/state') return { success: true, data: { items: {}, application } };
                        if (url === '/api/screen-panel/choices') return { success: true, data: { items: [], hasMore: false } };
                        if (url === '/api/peripherals') return { success: true, data: [] };
                        return { success: false };
                    };
                    return !!(await AppState.loadScreenPanelPage({ noCache: true, preserveDraft: false }));
                }, { mode, raw, screenPaths });
                assert.equal(loaded, mode !== 'failure', 'screen load ' + mode);
                const status = '#sp-runtime-badge';
                if (mode === 'pending') {
                    await label('restart', status, /^待重启$/, /^restart pending$/i);
                    assert.equal(await page.locator('#sp-apply-summary').textContent(), raw);
                    assert.ok((await page.locator('.sp-page-tab[data-page-id="home"]').textContent()).includes(raw));
                    assert.equal(await page.locator('.sp-page-tab b, #sp-apply-summary b').count(), 0);
                } else if (mode === 'memory') {
                    await label('lowMemory', status, /内存不足/, /insufficient memory/i);
                    assert.equal(await page.locator('#sp-apply-summary').textContent(), 'SCREEN_INTERNAL_RAM_LOW');
                    await shot('screen-memory');
                    const editor = 'js/modules/screen-panel-style.js';
                    assert.ok(!hashes[editor], 'preview must not load the color editor');
                    // This fixture mounts the panel without invoking the site router.
                    const previous = await page.evaluate(() => {
                        const old = AppState.currentPage;
                        AppState.currentPage = 'screen-panel';
                        return old;
                    });
                    await page.locator('#sp-mobile-properties').click();
                    await label('colors', '#sp-colors summary', /^配色与图片$/, /^Colors and images$/);
                    await page.locator('#sp-colors summary').click();
                    await page.locator('#sp-photo').waitFor({ state: 'visible' });
                    assert.ok(hashes[editor], 'the palette must use the published lazy module');
                    await label('palette', '#sp-palette-template option:first-child', /^选择配色模板$/, /^Select palette$/);
                    await label('photo', 'label:has(> #sp-photo)', /彩色背景.*120×72/, /Color background.*120×72/);
                    await fit('screen-palette', '#sp-palette-template');
                    await fit('screen-photo', '#sp-photo');
                    await shot('screen-photo');
                    await page.locator('#sp-colors summary').click();
                    await page.locator('#sp-properties-close').click();
                    await page.evaluate(old => { AppState.currentPage = old; }, previous);
                } else {
                    await label('screenFailure', '#sp-page-message.is-error', /读取配置失败/, /cannot read settings/i);
                    assert.ok(ui.screenFailure.endsWith(raw), 'screen diagnostic changed');
                    assert.equal(await page.locator('#sp-page-message b').count(), 0);
                    await fit('screen-alert', '#sp-page-message');
                    await fit('screen-reload', '#sp-refresh-btn');
                    await shot('screen-error');
                }
            }
        }
        const trace = await page.evaluate(value => ({
            calls: probe.calls, unexpected: probe.unexpected,
            leaked: JSON.stringify([localStorage, sessionStorage]).includes(value) || document.body.innerText.includes(value)
        }), secret);
        assert.equal(trace.unexpected, false);
        assert.equal(trace.leaked, false);
        const expected = ['POST /api/auth/login', 'POST /api/auth/login',
            ...Array(3).fill(['GET /api/system/info', 'GET /api/network/status']).flat(),
            'GET /api/periph-exec/events/categories'];
        if (panel) for (let i = 0; i < 3; i++) expected.push(...screenPaths.map(url => 'GET ' + url));
        assert.deepEqual(trace.calls, expected);
        assert.deepEqual(violations, []);
        return { calls: trace.calls, fieldDigest: hash(JSON.stringify(fields)), hashes, ui, checks, review };
    } finally {
        await context.close();
    }
}

(async () => {
    assert.ok(zh && en, 'node scripts/test-web-locale-dynamic.cjs <zh-www> <en-www> [new-screenshot-dir]');
    const a = json(zh), b = json(en);
    assert.deepEqual([a.locale, b.locale], ['zh-CN', 'en']);
    assert.equal(a.environment, b.environment);
    assert.equal(a.capabilityFingerprint, b.capabilityFingerprint);
    assert.deepEqual(a.compiledCapabilities, b.compiledCapabilities);
    assert.deepEqual(a.resources, b.resources);
    for (const file of ['pages/screen-panel.html', 'css/screen-panel.css', 'js/modules/screen-panel-model.js',
        'js/modules/screen-panel-geometry.js', 'js/modules/screen-panel.js', 'js/modules/screen-panel-style.js']) {
        assert.equal(a.resources.includes(file), a.compiledCapabilities.screenPanel, file);
    }
    if (shots) fs.mkdirSync(shots);
    const browser = await chromium.launch({ args: ['--host-resolver-rules=MAP * ~NOTFOUND'] });
    try {
        const left = await exercise(browser, zh, a.locale, a.resources);
        const right = await exercise(browser, en, b.locale, b.resources);
        assert.deepEqual(left.calls, right.calls);
        assert.equal(left.fieldDigest, right.fieldDigest, 'different rule values, IDs or input states');
        console.log(JSON.stringify({ dynamic: 'PASS', width: 320, mode: 'offline-mock', device: 'NOT_RUN',
            environment: a.environment, browser: browser.version(), screen: a.compiledCapabilities.screenPanel ? 'PASS' : 'NOT_COMPILED',
            layout: left.review.length || right.review.length ? 'REVIEW' : 'PASS', zh: left, en: right }));
    } finally {
        await browser.close();
    }
})().catch(error => {
    console.error(error.stack || error.message);
    process.exitCode = 1;
});
