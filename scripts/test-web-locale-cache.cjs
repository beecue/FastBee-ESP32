'use strict';

// node scripts/test-web-locale-cache.cjs <zh-www> <en-www>
// Use one loopback origin for both releases. Playwright routing would disable the HTTP cache.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const http = require('node:http');
const zlib = require('node:zlib');
const { createHash } = require('node:crypto');
const { once } = require('node:events');
const paths = [];
for (let dir = __dirname; path.dirname(dir) !== dir; dir = path.dirname(dir)) {
    paths.push(path.join(dir, 'test/browser'));
}
const { chromium } = require(require.resolve('playwright', { paths }));
const digest = bytes => createHash('sha256').update(bytes).digest('hex');
const boot = ['/', '/css/main.css', '/js/chunk-1-core.js', '/js/chunk-2-app.js',
    '/js/chunk-3-state.js', '/assets/logo.png', '/assets/favicon.ico'];
const mime = { '.js': 'application/javascript', '.css': 'text/css', '.html': 'text/html; charset=utf-8',
    '.png': 'image/png', '.ico': 'image/x-icon' };

function load(dir, lang) {
    const assets = {};
    for (const uri of [...boot, '/sw.js']) {
        const name = uri === '/' ? 'index.html' : uri.slice(1);
        const gz = /\.(html|css|js)$/.test(name);
        const file = fs.readFileSync(path.join(dir, name + (gz ? '.gz' : '')));
        const body = gz ? zlib.gunzipSync(file) : file;
        assets[uri] = { file, body, sha256: digest(body), gz, type: mime[path.extname(name)] };
    }
    const html = assets['/'].body.toString();
    const version = html.match(/window\.__fastbeeAssetVersion\s*=\s*['"]([\w.-]+)['"]/)[1];
    const cache = 'fastbee-static-v' + version;
    assert.match(html, new RegExp('<html[^>]*lang="' + lang + '"'));
    assert.ok(assets['/sw.js'].body.includes(version), 'SW version mismatch');
    return { assets, version, cache, lang, login: lang === 'en' ? 'Sign in' : '登录系统' };
}

async function run(browser, first, next, sw) {
    let live = first;
    const wire = [], violations = [], passes = [];
    const server = http.createServer((req, res) => {
        const { pathname, search } = new URL(req.url, 'http://localhost');
        const request = { path: pathname, search, locale: live.lang };
        wire.push(request);
        const asset = live.assets[pathname];
        if (req.method !== 'GET' || (!asset && !['/seed', '/api/auth/session'].includes(pathname))) {
            violations.push(req.method + ' ' + pathname);
            res.writeHead(404).end();
        } else if (pathname === '/seed') {
            res.writeHead(200, { 'Content-Type': 'text/html' }).end('<link rel="icon" href="data:,">');
        } else if (pathname === '/api/auth/session') {
            res.writeHead(200, { 'Content-Type': 'application/json', 'Cache-Control': 'no-store' })
                .end(JSON.stringify({ success: true, data: { sessionValid: false } }));
        } else {
            const entry = pathname === '/' || pathname === '/sw.js';
            if (!entry && search !== '?v=' + live.version) violations.push('Unversioned or stale ' + pathname + search);
            const headers = { 'Content-Type': asset.type, 'Content-Length': asset.file.length,
                // Force revalidation in the browser cache in the SW cases so an
                // HTTP memory-cache hit cannot hide a stale worker.
                'Cache-Control': entry || sw ? 'no-cache' : 'public, max-age=7200' };
            if (asset.gz) headers['Content-Encoding'] = 'gzip';
            res.writeHead(200, headers).end(asset.file);
        }
    });
    server.listen(0, '127.0.0.2');
    await once(server, 'listening');
    const origin = 'http://127.0.0.2:' + server.address().port;
    const context = await browser.newContext({ serviceWorkers: sw ? 'allow' : 'block' });
    context.on('request', req => {
        const url = new URL(req.url());
        if (url.protocol !== 'data:' && (url.origin !== origin || req.method() !== 'GET')) {
            violations.push('Unexpected request');
        }
    });
    context.on('weberror', error => violations.push(error.error().message));
    try {
        const oldPage = await context.newPage();
        // Install the real published SW explicitly to model an existing installation.
        // A fresh management page must never need to register one.
        if (sw) {
            await oldPage.goto(origin + '/seed');
            await oldPage.evaluate(async version => {
                await navigator.serviceWorker.register('/sw.js?v=' + version);
                await navigator.serviceWorker.ready;
            }, first.version);
            await oldPage.waitForFunction(() => Boolean(navigator.serviceWorker.controller));
            assert.deepEqual(wire.map(r => r.path), ['/seed', '/sw.js'], 'SW installation prefetched files');
        }

        async function visit(page, step) {
            const expected = live;
            const errors = [], seen = [], pending = [];
            const start = wire.length;
            const listener = response => {
                const url = new URL(response.url());
                if (url.protocol === 'blob:' || url.protocol === 'data:') return;
                if (url.pathname === '/api/auth/session' || url.pathname === '/sw.js') return;
                const uri = url.pathname;
                if (!boot.includes(uri)) {
                    errors.push('Unexpected asset ' + uri);
                    return;
                }
                pending.push(response.body().then(bytes => {
                    assert.equal(response.status(), 200);
                    assert.equal(url.search, uri === '/' ? '' : '?v=' + expected.version);
                    assert.equal(digest(bytes), expected.assets[uri].sha256, 'Wrong body ' + uri);
                    seen.push({ uri, sw: response.fromServiceWorker() });
                }).catch(err => errors.push(err.message)));
            };
            page.on('response', listener);
            if (step === 'old-tab-reload') await page.reload();
            else await page.goto(origin + '/');
            await page.waitForFunction(() => window.__fastbeeBootReady && document.querySelector('#login-logo').complete);
            await page.locator('#login-button').waitFor({ state: 'visible' });
            assert.equal((await page.locator('#login-button').innerText()).trim(), expected.login);
            assert.deepEqual(await page.evaluate(() => [document.documentElement.lang, window.__fastbeeAssetVersion]),
                [expected.lang, expected.version]);
            await page.evaluate(() => window.__fastbeeStaticAssetChain);
            await Promise.all(pending);
            page.off('response', listener);
            assert.deepEqual(errors, []);
            assert.deepEqual(seen.map(r => r.uri).sort(), [...boot].sort(), 'Missing or duplicated launch asset');
            const fetched = wire.slice(start).map(r => r.path);
            for (const item of seen) {
                item.source = item.sw ? (fetched.includes(item.uri) ? 'SW/network' : 'SW/cache')
                    : fetched.includes(item.uri) ? 'network' : 'HTTP cache';
            }
            if (step === 'warm') {
                const keys = sw ? await page.evaluate(async () => {
                    const names = await caches.keys();
                    return Promise.all(names.map(async name => [name,
                        (await (await caches.open(name)).keys()).map(req => new URL(req.url).pathname)]));
                }) : [];
                assert.ok(seen.some(r => r.source === (sw ? 'SW/cache' : 'HTTP cache')),
                    'No cache hit ' + JSON.stringify({ sw, locale: expected.lang, keys, seen, fetched }));
            }
            assert.equal(await page.locator('dialog[open]').count(), 0);
            passes.push({ step, locale: expected.lang, assets: seen });
        }

        await visit(oldPage, 'cold');
        await visit(oldPage, 'warm');
        const fresh = await context.newPage();
        live = next;
        await visit(fresh, 'switched');
        const prompt = oldPage.locator('dialog[open]');
        await prompt.waitFor({ state: 'visible', timeout: 5000 });
        assert.match(await prompt.innerText(), /刷新|refresh/i);
        await oldPage.keyboard.press('Escape');
        assert.ok(await prompt.isVisible(), 'Stale tab became interactive');
        assert.equal(await oldPage.evaluate(() => window.__fastbeeQueueStaticAsset(() => true).catch(() => false)), false);
        if (sw) {
            // Await the actual CacheStorage result on every poll. An unresolved
            // promise must never be taken as evidence that activation finished.
            const deadline = Date.now() + 15000;
            for (;;) {
                const active = await fresh.evaluate(async () =>
                    (await caches.keys()).filter(k => k.startsWith('fastbee-static-')));
                if (active.length === 1 && active[0] === next.cache) break;
                assert.ok(Date.now() < deadline, 'SW did not change version ' +
                    JSON.stringify({ active, expected: next.cache, scripts: wire.filter(r => r.path === '/sw.js') }));
                await fresh.waitForTimeout(120);
            }
        }
        await visit(oldPage, 'old-tab-reload');
        // A reload may bypass the HTTP cache. Under SW, activation and
        // clients.claim() finish independently of opening the new cache.
        if (sw) await visit(fresh, 'post-activation');
        await visit(fresh, 'warm');
        if (sw) {
            const urls = await fresh.evaluate(async name => (await (await caches.open(name)).keys()).map(r => r.url),
                next.cache);
            assert.ok(urls.some(u => u.includes('/js/chunk-1-core.js')));
            for (const u of urls) {
                const url = new URL(u);
                assert.ok(boot.includes(url.pathname));
                if (url.pathname !== '/') assert.equal(url.search, '?v=' + next.version);
            }
        } else {
            assert.ok(!wire.some(r => r.path === '/sw.js'));
        }
        assert.deepEqual(violations, []);
        return { from: first.lang, to: next.lang, sw, passes, wire };
    } finally {
        await context.close();
        server.close();
        server.closeAllConnections();
    }
}

(async () => {
    const zh = load(process.argv[2], 'zh-CN');
    const en = load(process.argv[3], 'en');
    assert.notEqual(zh.version, en.version, 'Identical asset versions');
    const browser = await chromium.launch({ headless: true, args: ['--no-proxy-server', '--host-resolver-rules=MAP * ~NOTFOUND, EXCLUDE 127.0.0.2'] });
    try {
        const report = { chromium: browser.version(), versions: [zh.version, en.version], cases: [] };
        for (const sw of [false, true]) {
            for (const [from, to] of [[zh, en], [en, zh]]) {
                report.cases.push(await run(browser, from, to, sw));
            }
        }
        console.log(JSON.stringify(report));
    } finally {
        await browser.close();
    }
})().catch(error => { console.error(error); process.exitCode = 1; });
