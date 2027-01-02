'use strict';

// node scripts/test-web-locale-entries.cjs <zh-www> <en-www>
// Every request is intercepted. No device, external server or stored account is used.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const zlib = require('node:zlib');
const { randomUUID } = require('node:crypto');
const paths = [];
for (let dir = __dirname; path.dirname(dir) !== dir; dir = path.dirname(dir)) {
    paths.push(path.join(dir, 'test/browser'));
}
const { chromium } = require(require.resolve('playwright', { paths }));
const origin = 'http://entry.invalid';
const ssid = 'Lab "<img src=x>" & 测试';
const langs = ['zh-CN', 'en'];
const copies = {
    'zh-CN': ['用户名', '登录系统', 'FastBee WiFi 配网', '扫描 WiFi 网络', '连接', '未发现 WiFi 网络',
        '扫描失败', '正在连接 WiFi...', '连接失败', '已连接', '输入 WiFi 密码'],
    en: ['Username', 'Sign in', 'FastBee WiFi Setup', 'Scan WiFi Networks', 'Connect', 'No WiFi networks found',
        'Scan failed', 'Connecting to WiFi...', 'Connection failed', 'Connected', 'Enter WiFi password']
};

function installProbe({ old, secret }) {
    window.__fbi = 35;
    window.__fbt = 3000;
    const storage = window.localStorage;
    const session = window.sessionStorage;
    const get = storage.getItem.bind(storage);
    if (old !== null && old !== 'blocked') storage.setItem('language', old);
    let touched = false;
    for (const method of ['getItem', 'setItem', 'removeItem', 'clear']) {
        const fn = Storage.prototype[method];
        Storage.prototype[method] = function(...args) {
            if (method === 'clear' || args[0] === 'language') touched = true;
            return fn.apply(this, args);
        };
    }
    if (old === 'blocked') {
        for (const name of ['localStorage', 'sessionStorage']) {
            Object.defineProperty(window, name, { get() { throw new DOMException('Disabled', 'SecurityError'); } });
        }
    }
    window.entryProbe = () => !touched && get('language') === (old === 'blocked' ? null : old) &&
        !JSON.stringify([storage, session]).includes(secret);
    document.addEventListener('DOMContentLoaded', () => {
        window.firstCopy = [document.documentElement.lang,
            document.querySelector('#login-button, #connectBtn')?.textContent.trim()];
    }, { once: true });
}

function assetResponse(dir, url) {
    const name = url === '/' ? 'index.html' : url.slice(1);
    const file = path.resolve(dir, name);
    if (!file.startsWith(dir + path.sep)) throw Error('Unexpected resource path');
    const contentType = { '.html': 'text/html; charset=utf-8', '.js': 'application/javascript; charset=utf-8',
        '.css': 'text/css', '.ico': 'image/x-icon', '.png': 'image/png' }[path.extname(name)];
    if (!contentType) throw Error('Unexpected resource type');
    const body = fs.existsSync(file + '.gz') ? zlib.gunzipSync(fs.readFileSync(file + '.gz')) : fs.readFileSync(file);
    return { contentType, body };
}

async function exercise(browser, dir, lang, locale, old, full) {
    const context = await browser.newContext({ locale, serviceWorkers: 'block', viewport: { width: 375, height: 780 } });
    const secret = randomUUID();
    const [user, login, title, scan, connect, empty, scanError, busy, failed, yes, placeholder] = copies[lang];
    const state = { scan: 0, posts: 0, statuses: 0, session: false, signedIn: 0, signedOut: 0, mode: 'ok' };
    let violation = false;
    const apRequests = [];
    let setup = false;
    let release;
    try {
        const page = await context.newPage();
        page.setDefaultTimeout(10000);
        await page.addInitScript(installProbe, { old, secret });
        page.on('pageerror', () => { violation = true; });
        page.on('console', msg => { if (msg.text().includes(secret)) violation = true; });
        await context.route('**/*', async route => {
            const req = route.request();
            const url = new URL(req.url());
            const p = url.pathname;
            if (url.origin !== origin || url.href.includes(secret) || /i18n|locale|language/i.test(p)) {
                violation = true;
                return route.abort();
            }
            if (setup) apRequests.push(p);
            if (!p.startsWith('/api/')) {
                try { return await route.fulfill(assetResponse(dir, p)); }
                catch { if (!page.isClosed()) violation = true; return route.abort(); }
            }
            const reply = data => route.fulfill({ json: { success: true, data } });
            if (p === '/api/auth/session') return reply({ sessionValid: state.session, username: 'offline' });
            if (p === '/api/auth/login') { state.signedIn++; state.session = true; return reply({ username: 'offline' }); }
            if (p === '/api/auth/logout') { state.signedOut++; state.session = false; return reply({}); }
            if (p === '/api/wifi/scan') {
                if (req.method() !== 'GET') violation = true;
                state.scan++;
                if (state.scan === 2) return route.fulfill({ status: 503 });
                return route.fulfill({ json: { networks: state.scan === 1 ? [] : [{ ssid, encrypted: true, rssi: -48 }] } });
            }
            if (p === '/api/wifi/connect') {
                const body = req.postDataBuffer();
                if (req.method() !== 'POST' || !body?.includes(secret) || !body.includes(ssid)) violation = true;
                state.posts++;
                state.statuses = 0;
                return reply({ provisioning: true });
            }
            if (p === '/api/wifi/status') {
                if (req.method() !== 'GET' || !state.posts) violation = true;
                state.statuses++;
                if (state.mode === 'fail') return reply({ provisioningState: 'failed', provisioningError: 'auth_failed' });
                if (state.mode === 'late') await new Promise(resolve => { release = resolve; });
                const ipAddress = state.mode === 'late' ? '10.0.0.2' :
                    ['', '0.0.0.0', '192.168.4.1', 'bad.ip', '10.0.0.2'][Math.min(4, state.statuses - 1)];
                return reply({ connected: state.mode !== 'timeout', ipAddress });
            }
            return reply({});
        });
        const check = async button => {
            assert.deepEqual(await page.evaluate(() => window.firstCopy), [lang, button]);
            assert.equal(await page.locator('html').getAttribute('lang'), lang);
            assert.equal(await page.locator('#language-select,#login-language-select').count(), 0);
            assert.ok(await page.evaluate(() => window.entryProbe()), 'Storage contract failed');
            assert.ok(!violation, 'Network, script or privacy contract failed');
        };
        const ready = async () => {
            await page.waitForFunction(() => window.__fastbeeBootReady === true);
            await page.locator('#login-page').waitFor();
            assert.equal((await page.locator('#username-label').innerText()).trim(), user);
            assert.equal((await page.locator('#login-button').innerText()).trim(), login);
            assert.ok(await page.locator('#login-button').isEnabled());
            await check(login);
        };
        await page.goto(origin + '/');
        await ready();
        if (full) {
            await page.reload();
            await ready();
            await page.locator('#username').fill('offline');
            await page.evaluate(value => { document.querySelector('#password').value = value; }, secret);
            await page.locator('#login-button').click();
            await page.locator('#dashboard-page.active').waitFor();
            assert.equal(state.signedIn, 1);
            await check(login);
            await page.evaluate(() => { document.getElementById('logout-btn').click(); });
            const signedOut = page.waitForResponse('**/api/auth/logout');
            await page.locator('#fb-confirm-ok').click();
            await signedOut;
            await ready();
            await page.waitForFunction(() => !document.querySelector('#login-button').disabled);
            assert.equal(state.signedOut, 1);
            state.session = true;
            await page.reload();
            await page.locator('#dashboard-page.active').waitFor();
            state.session = false;
            await page.evaluate(() => window.app.refreshPage());
            await ready();
        }
        setup = true;
        await page.goto(origin + '/setup.html');
        await check(connect);
        assert.equal(await page.title(), title);
        assert.equal(await page.locator('#scanBtn').innerText(), scan);
        assert.equal(await page.locator('#password').getAttribute('placeholder'), placeholder);
        const message = async text => page.waitForFunction(value => {
            const msg = document.querySelector('#message');
            return !msg.classList.contains('fb-hidden') && msg.textContent.includes(value);
        }, text);
        for (const text of [empty, scanError]) {
            await page.click('#scanBtn');
            await message(text);
        }
        await page.click('#scanBtn');
        await page.click('.wifi-item');
        assert.equal(await page.inputValue('#ssid'), ssid);
        assert.equal(await page.locator('#networkList img').count(), 0);
        await page.evaluate(value => { document.querySelector('#password').value = value; }, secret);
        const submit = async mode => {
            state.mode = mode;
            const posted = page.waitForRequest('**/api/wifi/connect');
            await page.click('#connectBtn');
            await posted;
            await message(busy);
            assert.ok(await page.isDisabled('#connectBtn'));
        };
        const settled = async () => {
            const n = state.statuses;
            await page.waitForTimeout(125);
            assert.equal(state.statuses, n);
            await check(connect);
        };
        if (full) {
            await submit('fail');
            await message('auth_failed');
            await message(failed);
            assert.ok(await page.isEnabled('#connectBtn'));
            await settled();
            await submit('timeout');
            await message('timeout');
            await message(failed);
            assert.ok(await page.isEnabled('#connectBtn'));
            await settled();
            await submit('late');
            for (let i = 0; !release && i < 150; i++) await page.waitForTimeout(10);
            assert.ok(release, 'Missing delayed status');
            await page.evaluate(() => window.dispatchEvent(new Event('pagehide')));
            release();
            await settled();
            assert.ok(await page.isEnabled('#connectBtn'));
            assert.equal(await page.innerText('#connStatus'), '-');
        }
        await submit('ok');
        await message('http://10.0.0.2');
        assert.equal(state.statuses, 5);
        assert.equal(state.posts, full ? 4 : 1);
        assert.equal(await page.innerText('#connStatus'), yes);
        assert.ok(apRequests.every(p => ['/setup.html', '/css/main.css', '/favicon.ico', '/api/wifi/scan',
            '/api/wifi/connect', '/api/wifi/status'].includes(p)), 'Unexpected AP dependency');
        await settled();
        if (full) {
            setup = false;
            await page.goBack();
            await ready();
        }
    } finally {
        if (release) release();
        await context.close();
    }
}

(async () => {
    const dirs = process.argv.slice(2).map(arg => path.resolve(arg));
    assert.equal(dirs.length, 2, 'Expected zh-CN and en www directories');
    const browser = await chromium.launch({ headless: true });
    let count = 0;
    try {
        for (const [i, lang] of langs.entries()) {
            for (const locale of langs) {
                for (const old of [null, 'zh-CN', 'en', 'invalid', 'blocked']) {
                    console.log('UI-016 / AP', lang, locale, old);
                    await exercise(browser, dirs[i], lang, locale, old, locale !== lang && old === 'blocked');
                    count++;
                }
            }
        }
        console.log(JSON.stringify({ browser: browser.version(), login: count, setup: count, full: 2 }));
    } finally { await browser.close(); }
})().catch(error => {
    console.error(error.name, error.message.split('\n')[0], error.stack.split('\n').filter(s => s.includes(__filename)));
    process.exitCode = 1;
});
