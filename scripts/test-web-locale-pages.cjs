'use strict';

// Compare the real gzip documents and fragments without executing actions.
// node scripts/test-web-locale-pages.cjs <zh-www> <en-www> <new-screenshot-dir>
const fs = require('node:fs');
const path = require('node:path');
const { gunzipSync } = require('node:zlib');
const { createHash } = require('node:crypto');
const assert = require('node:assert/strict');
const acorn = require('acorn');
const paths = [];
for (let d = __dirname; path.dirname(d) !== d; d = path.dirname(d)) paths.push(path.join(d, 'test/browser'));
const { chromium } = require(require.resolve('playwright', { paths }));
const hash = value => createHash('sha256').update(JSON.stringify(value)).digest('hex');
const read = (dir, asset) => gunzipSync(fs.readFileSync(path.join(dir, asset + '.gz'))).toString();
const manifest = dir => JSON.parse(fs.readFileSync(path.join(dir, 'web-resource-manifest.json')));
const [zh, en, shots] = process.argv.slice(2);
const report = { pages: [], scripts: [], errors: [], review: [] };

function inspectPage() {
    const elements = [...document.querySelectorAll('*')];
    const visible = el => el.getBoundingClientRect().width && el.getBoundingClientRect().height;
    const controls = elements.filter(el => el.matches('button,input,select,textarea,a') && visible(el));
    const names = controls.filter(el => el.matches('button,a') && el.clientWidth &&
        el.scrollWidth > el.clientWidth + 2 && getComputedStyle(el).overflowX !== 'visible')
        .map(el => el.id || el.className || el.tagName);
    const han = /[\u3400-\u9fff]/;
    const residual = elements.filter(el => !['SCRIPT', 'STYLE'].includes(el.tagName) &&
        ([...el.childNodes].some(x => x.nodeType === 3 && han.test(x.textContent)) ||
        [...el.attributes].some(a => han.test(a.value)))).map(el => el.id || el.tagName);
    const fields = elements.map(el => [
        el.tagName, el.id, el.getAttribute('name'), el.getAttribute('type'), el.getAttribute('value'),
        el.getAttribute('data-action'), el.getAttribute('data-page'), el.getAttribute('data-change-action'),
        el.tagName === 'OPTION' ? el.value : null, el.hasAttribute('disabled'), el.hasAttribute('required')
    ]);
    const outside = elements.filter(el => el.getBoundingClientRect().right > innerWidth + 1 && visible(el))
        .slice(0, 8).map(el => el.id || el.className || el.tagName);
    return { fields, residual, controls: controls.length, clipped: names, outside,
        overflow: document.documentElement.scrollWidth > innerWidth + 1 };
}

async function run() {
    const a = manifest(zh), b = manifest(en);
    assert.equal(a.capabilityFingerprint, b.capabilityFingerprint);
    assert.deepEqual(a.resources, b.resources);
    assert.deepEqual([a.locale, b.locale], ['zh-CN', 'en']);
    assert.ok(!a.resources.some(x => /i18n|locales?\/|chunk-[4-9]/.test(x)));
    fs.mkdirSync(shots);
    const browser = await chromium.launch({ args: ['--host-resolver-rules=MAP * ~NOTFOUND'] });
    try {
        for (const file of a.resources.filter(f => f.endsWith('.js'))) {
            const scripts = [zh, en].map(dir => read(dir, file));
            const signatures = scripts.map(code => {
                acorn.parse(code, { ecmaVersion: 'latest' });
                return [...code.matchAll(/\/api\/[\w./-]+/g)].map(m => m[0]).sort();
            });
            assert.deepEqual(signatures[0], signatures[1], file);
            if (file.endsWith('/periph-exec-form.js')) {
                for (const key of ['数据源', 'Modbus子设备', '按键']) {
                    assert.ok(scripts[1].includes(key), 'Event catalog key translated: ' + key);
                }
            }
            report.scripts.push({ file, endpoints: signatures[0].length });
        }
        const context = await browser.newContext({ serviceWorkers: 'block' });
        context.setDefaultTimeout(6000);
        await context.route('**/*', route => route.abort());
        const page = await context.newPage();
        for (const file of a.resources.filter(f => f.endsWith('.html'))) {
            for (const width of [320, 1280]) {
                await page.setViewportSize({ width, height: 820 });
                const signatures = [];
                for (const [lang, dir] of [['zh-CN', zh], ['en', en]]) {
                    const css = a.resources.filter(name => name === 'css/main.css' ||
                        file.endsWith('screen-panel.html') && name === 'css/screen-panel.css');
                    const html = read(dir, file);
                    // Keep script nodes for structural comparison but never run page actions.
                    await page.setContent(html.replace(/<script\b/gi, '<script type="text/plain"'),
                        { waitUntil: 'domcontentloaded', timeout: 6000 });
                    for (const name of css) await page.addStyleTag({ content: read(dir, name) });
                    await page.evaluate(() => {
                        for (const el of document.querySelectorAll('.page')) el.classList.add('active');
                    });
                    const { fields, residual, ...data } = await page.evaluate(inspectPage);
                    const id = [file.replace(/[\\/]/g, '-'), lang, width].join('-');
                    if (lang === 'en' && residual.length) report.errors.push([id, 'Untranslated', residual]);
                    const signature = hash(fields);
                    signatures.push(signature);
                    report.pages.push({ id, nodes: fields.length, signature, ...data });
                    if (data.overflow || data.clipped.length) report.review.push(id);
                    await page.screenshot({ path: path.join(shots, id + '.png'), animations: 'disabled', timeout: 6000 });
                }
                if (signatures[0] !== signatures[1]) report.errors.push([file, 'Field or option mismatch']);
            }
        }
        if (report.errors.length) process.exitCode = 1;
    } finally {
        console.log(JSON.stringify(report));
        await browser.close();
    }
}

run().catch(error => { console.error(error); process.exitCode = 1; });
