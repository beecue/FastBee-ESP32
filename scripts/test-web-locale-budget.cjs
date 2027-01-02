'use strict';

// node scripts/test-web-locale-budget.cjs <A-www> <B-www> <C-www>
// All HTTP traffic stays on the loopback interface. No device addresses.
const fs = require('node:fs');
const path = require('node:path');
const { gunzipSync } = require('node:zlib');
const { createHash } = require('node:crypto');
const http = require('node:http');
const assert = require('node:assert/strict');
const { once } = require('node:events');
const { countStaticHtmlNodes, resolveWebAssetBudgets } = require('./web-quality-gate');
const paths = [];
for (let d = __dirname; path.dirname(d) !== d; d = path.dirname(d)) paths.push(path.join(d, 'test/browser'));
const { chromium } = require(require.resolve('playwright', { paths }));
const digest = bytes => createHash('sha256').update(bytes).digest('hex');
const boot = ['index.html', 'css/main.css', 'js/chunk-1-core.js', 'js/chunk-2-app.js',
    'js/chunk-3-state.js', 'assets/logo.png', 'assets/favicon.ico'];
const types = { '.js': 'application/javascript', '.css': 'text/css', '.html': 'text/html; charset=utf-8',
    '.png': 'image/png', '.ico': 'image/x-icon' };
const session = Buffer.from(JSON.stringify({ success: true, data: { sessionValid: false } }));
const problems = [];

function analyze(dir, variant) {
    const manifest = JSON.parse(fs.readFileSync(path.join(dir, 'web-resource-manifest.json')));
    const budgets = resolveWebAssetBudgets(manifest);
    const files = {}, html = {}, raw = {};
    let total = 0;
    for (const rel of fs.readdirSync(dir, { recursive: true }).sort()) {
        const full = path.join(dir, rel);
        if (!fs.statSync(full).isFile()) continue;
        const file = rel.replace(/\\/g, '/').replace(/\.gz$/, '');
        const bytes = fs.readFileSync(full);
        const body = rel.endsWith('.gz') ? gunzipSync(bytes) : bytes;
        files[file] = { bytes: bytes.length, sha256: digest(bytes), decoded: body.length };
        raw[file] = { bytes, body };
        total += bytes.length;
        if (file.endsWith('.html')) html[file] = countStaticHtmlNodes(body.toString());
    }
    const group = names => names.reduce((sum, name) => sum + files[name].bytes, 0);
    const reserved = budgets.capabilityAllocations.map(item => ({
        name: item.capability, actual: group(item.assets), limit: item.lazyGzip
    }));
    const shared = total - reserved.reduce((a, x) => a + x.actual, 0);
    const sharedLimit = budgets.totalGzip - reserved.reduce((a, x) => a + x.limit, 0);
    const data = { environment: manifest.environment, fingerprint: manifest.capabilityFingerprint,
        variant, locale: manifest.locale, files, html, reserved, total, limit: budgets.totalGzip, shared, sharedLimit,
        boot6: group(boot.slice(0, 6)), boot7: group(boot), samples: [] };
    if (variant !== 'A') {
        assert.equal(data.locale, variant === 'B' ? 'zh-CN' : 'en');
        if (shared > sharedLimit || reserved.some(item => item.actual > item.limit)) problems.push(variant + ': capacity');
        if (data.environment === 'esp32c3-F4R0' && (data.boot6 > 56716 || data.boot7 > 58191))
            problems.push(variant + ': C3 startup budget');
    }
    return { data, raw };
}

async function measure(browser, item, observe) {
    const records = [];
    const server = http.createServer((req, res) => {
        const { pathname } = new URL(req.url, 'http://loopback.invalid');
        const name = pathname === '/' ? 'index.html' : pathname.slice(1);
        const api = name === 'api/auth/session';
        if (req.method !== 'GET' || (!api && !boot.includes(name))) {
            problems.push('Unexpected request ' + name);
            return res.writeHead(404).end();
        }
        const bytes = api ? session : item.raw[name].bytes;
        const headers = { 'Content-Type': api ? 'application/json' : types[path.extname(name)],
            'Content-Length': bytes.length, 'Cache-Control': 'no-store' };
        if (!api && /\.(html|css|js)$/.test(name)) headers['Content-Encoding'] = 'gzip';
        res.writeHead(200, headers).end(bytes);
    });
    server.listen(0, '127.0.0.2');
    await once(server, 'listening');
    const origin = 'http://127.0.0.2:' + server.address().port;
    const ctx = await browser.newContext({ serviceWorkers: 'block', locale: 'zh-CN', viewport: { width: 320, height: 740 } });
    try {
        const page = await ctx.newPage(), pending = [];
        page.on('pageerror', () => problems.push('page error'));
        page.on('requestfailed', () => problems.push('request failed'));
        page.on('response', res => {
            const url = new URL(res.url());
            // The logo is rendered with a local Blob URL after its HTTP download.
            if (url.protocol === 'blob:' && url.origin === origin) return;
            if (url.origin !== origin) return problems.push('foreign response');
            const name = url.pathname === '/' ? 'index.html' : url.pathname.slice(1);
            pending.push((async () => {
                assert.equal(res.status(), 200);
                assert.equal(await res.finished(), null);
                const body = await res.body(), timing = res.request().timing();
                const api = name === 'api/auth/session';
                assert.ok(body.equals(api ? session : item.raw[name].body), name);
                records.push({ name, start: timing.startTime, firstByteMs: timing.responseStart,
                    endMs: timing.responseEnd, wire: Number(res.headers()['content-length']), decoded: body.length });
            })().catch(() => problems.push('Incomplete response ' + name)));
        });
        await page.goto(origin + '/', { waitUntil: 'commit' });
        await page.waitForFunction(() => {
            const form = ['login-button', 'username', 'password'].map(id => document.getElementById(id));
            if (!window.formMs && form.every(el => el && el.offsetWidth && !el.disabled)) window.formMs = performance.now();
            if (window.__fastbeeBootReady && !window.bootMs) window.bootMs = performance.now();
            return window.bootMs && window.formMs && document.getElementById('login-logo').complete;
        }, null, { timeout: 12000 });
        await page.waitForTimeout(observe ? 5100 : 300);
        await Promise.all(pending);
        const result = await page.evaluate(() => ({ bootMs: window.bootMs, formMs: window.formMs,
            usableMs: Math.max(window.formMs, window.bootMs), overflow: document.documentElement.scrollWidth > innerWidth }));
        if (result.overflow) problems.push('Login overflows at 320px');
        const zero = Math.min(...records.map(r => r.start));
        let active = 0, peak = 0;
        const events = [];
        for (const r of records) {
            r.start -= zero;
            events.push([r.start, 1], [r.start + r.endMs, -1]);
        }
        events.sort((a, b) => a[0] - b[0] || a[1] - b[1]).forEach(([, delta]) => {
            active += delta;
            peak = Math.max(active, peak);
        });
        assert.deepEqual(records.map(r => r.name).sort(), [...boot, 'api/auth/session'].sort());
        item.data.samples.push({ ...result, observedMs: observe ? 5100 : 300, peak, records });
    } finally {
        await ctx.close();
        server.close();
    }
}

(async () => {
    assert.equal(process.argv.length, 5);
    const items = process.argv.slice(2).map((dir, i) => analyze(dir, 'ABC'[i]));
    const a = items[0].data;
    for (const { data } of items.slice(1)) {
        assert.equal(data.fingerprint, a.fingerprint);
        assert.deepEqual(Object.keys(data.files), Object.keys(a.files));
        if (data.boot7 > a.boot7 || data.boot6 > a.boot6) problems.push(data.variant + ': startup growth');
    }
    const browser = await chromium.launch({ args: ['--no-proxy-server', '--host-resolver-rules=MAP * ~NOTFOUND, EXCLUDE 127.0.0.2'] });
    try {
        for (let n = 0; n < 3; n++) {
            for (let i = 0; i < 3; i++) await measure(browser, items[(n + i) % 3], !n);
        }
        const peak = data => Math.max(...data.samples.map(s => s.peak));
        if (items.slice(1).some(item => peak(item.data) > peak(a))) problems.push('Higher peak concurrency');
    } finally {
        await browser.close();
        console.log(JSON.stringify({ engine: browser.version(), results: items.map(i => i.data), problems }));
    }
    if (problems.length) process.exitCode = 1;
})().catch(error => { console.error(error); process.exitCode = 1; });
