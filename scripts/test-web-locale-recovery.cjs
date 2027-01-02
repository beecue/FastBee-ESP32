'use strict';

// Synthetic failure run. Keep retries separate from the normal boot samples.
const fs = require('node:fs');
const path = require('node:path');
const { gunzipSync } = require('node:zlib');
const assert = require('node:assert/strict');
const paths = [];
for (let d = __dirname; path.dirname(d) !== d; d = path.dirname(d)) paths.push(path.join(d, 'test/browser'));
const { chromium } = require(require.resolve('playwright', { paths }));
const origin = 'http://boot.invalid';
const [a, b, c] = process.argv.slice(2);
const types = { '.html': 'text/html', '.js': 'application/javascript', '.css': 'text/css',
    '.png': 'image/png', '.ico': 'image/x-icon' };

async function test(browser, dir, expected) {
    const ctx = await browser.newContext({ locale: 'en', serviceWorkers: 'block' });
    const page = await ctx.newPage();
    let attempts = 0, writes = 0;
    await page.addInitScript(mode => {
        if (mode === 'A') {
            // Seed only the login page. The same-origin setup page must inherit the untouched key.
            const storage = window.localStorage;
            const get = storage.getItem.bind(storage);
            if (location.pathname === '/') storage.setItem('language', 'en');
            let touched = false;
            for (const method of ['getItem', 'setItem', 'removeItem', 'clear']) {
                const original = Storage.prototype[method];
                Storage.prototype[method] = function(...args) {
                    if (this === storage && (method === 'clear' || args[0] === 'language')) touched = true;
                    return original.apply(this, args);
                };
            }
            window.legacyLanguageProbe = () => ({ stored: get('language'), touched });
        }
        else Object.defineProperty(window, 'localStorage', { get() { throw new DOMException('Blocked', 'SecurityError'); } });
    }, expected);
    await ctx.route('**/*', route => {
        const req = route.request();
        const u = new URL(req.url());
        if (u.origin !== origin) return route.abort();
        if (u.pathname === '/api/auth/session') return route.fulfill({ json: { success: true, data: { sessionValid: false } } });
        if (u.pathname === '/api/auth/login' && !u.search && req.method() === 'POST') {
            writes++;
            return route.fulfill({ status: 401, json: { success: false } });
        }
        if (expected !== 'A' && u.pathname === '/js/chunk-1-core.js') {
            attempts++;
            return route.fulfill({ status: 503, body: '' });
        }
        const name = u.pathname === '/' ? 'index.html' : u.pathname.slice(1);
        const full = path.join(dir, name);
        const type = types[path.extname(name)];
        if (!type || (!fs.existsSync(full) && !fs.existsSync(full + '.gz'))) return route.abort();
        const body = fs.existsSync(full) ? fs.readFileSync(full) : gunzipSync(fs.readFileSync(full + '.gz'));
        return route.fulfill({ body, contentType: type + (name.endsWith('.html') ? '; charset=utf-8' : '') });
    });
    try {
        await page.goto(origin + '/');
        if (expected === 'A') {
            await page.waitForFunction(() => window.__fastbeeBootReady);
            const checkChinese = async () => {
                assert.equal(await page.locator('html').getAttribute('lang'), 'zh-CN');
                const state = await page.evaluate(() => window.legacyLanguageProbe());
                assert.deepEqual(state, { stored: 'en', touched: false },
                    'The installed UI must ignore the legacy language key');
                return state.stored;
            };
            await page.locator('#login-page').waitFor();
            assert.equal((await page.locator('#login-button').innerText()).trim(), '登录系统');
            await checkChinese();
            await page.goto(origin + '/setup.html');
            const title = await page.locator('#pageTitle').innerText();
            assert.match(title, /配网/);
            const stored = await checkChinese();
            console.log(JSON.stringify({ variant: 'A', initial: 'en', stored, setupTitle: title }));
            return;
        }
        await page.locator('#username').fill('offline');
        await page.evaluate(() => { document.getElementById('password').value = String(Math.random()); });
        await page.locator('#login-button').click();
        await page.waitForFunction(() => window.__fastbeeChunkGaveUp &&
            !document.getElementById('login-button').disabled &&
            !!document.getElementById('login-feedback')?.textContent.trim(), null, { timeout: 22000 });
        const feedback = await page.locator('#login-feedback').innerText();
        assert.match(feedback, expected === 'zh-CN' ? /登录失败/ : /login failed/i);
        assert.ok(await page.locator('#login-button').isEnabled());
        assert.equal(attempts, 4);
        assert.equal(writes, 1);
        console.log(JSON.stringify({ expected, attempts, writes, feedback }));
    } finally { await ctx.close(); }
}

(async () => {
    const browser = await chromium.launch();
    try {
        await test(browser, a, 'A');
        await test(browser, b, 'zh-CN');
        await test(browser, c, 'en');
    } finally { await browser.close(); }
})().catch(error => { console.error(error.message.split('\n')[0]); process.exitCode = 1; });
