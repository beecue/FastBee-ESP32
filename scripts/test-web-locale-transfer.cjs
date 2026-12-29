'use strict';

// node scripts/test-web-locale-transfer.cjs <zh-www> <en-www>
// Exercise the published modules and real DOM/File/Blob operations. All device
// replies are synthetic and every browser request is intercepted locally.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const { createHash } = require('node:crypto');
const { gunzipSync } = require('node:zlib');
const paths = [];
for (let dir = __dirname; dir !== path.dirname(dir); dir = path.dirname(dir)) {
    paths.push(path.join(dir, 'test/browser'));
}
if (process.env.FASTBEE_DEPENDENCY_ROOT) paths.unshift(path.join(process.env.FASTBEE_DEPENDENCY_ROOT, 'test/browser'));
const { chromium } = require(require.resolve('playwright', { paths }));
const hash = bytes => createHash('sha256').update(bytes).digest('hex');

function installHarness(lang) {
    const check = (ok, label) => { if (!ok) throw Error(lang + ' ' + label); };
    const byId = id => document.getElementById(id);
    const localized = (text, zh, en) => check(lang === 'en'
        ? en.test(text) && !/[\u3400-\u9fff]/.test(text) : text.includes(zh), 'copy: ' + zh);
    const size = text => new TextEncoder().encode(text).length;
    const id = 'test_out_09';
    const name = '泵站 <测试> & 主输出';
    const files = {
        'peripherals.json': { peripherals: [{ id, name, enabled: true, type: 12, pins: [4],
            params: { initialState: 1, invertLogic: false, ioSource: 0, passive: false } }] },
        'periph_exec.json': { rules: [{ id: 'rule_off_03', name: '自动停止', enabled: true,
            actions: [{ actionType: 1, targetPeriphId: id, actionValue: 'off' }] }] },
        'device.json': { deviceName: '测试泵站', location: '第二层', description: '中🌱'.repeat(520),
            enableNTP: false, timezone: 8, developerMode: true, chipType: 'source' }
    };
    const target = { deviceName: '原名称', developerMode: false, chipType: 'target', keep: 17 };
    const expected = { ...files, 'device.json': { ...target, ...files['device.json'], developerMode: false, chipType: 'target' } };
    const entries = Object.entries(files).map(([key, data]) => ({ name: key, content: JSON.stringify(data) }));
    const ok = data => ({ success: true, data });
    const fixture = { lang, check, byId, localized, size, entries, files, expected, ok, id, name, errors: [] };
    fixture.cancelText = lang === 'en' ? 'Canceled' : '用户取消';
    fixture.checkDeviceError = url => {
        check(fixture.reads.length === 1 && fixture.reads[0] === url && !fixture.trace.length &&
            !fixture.receipt && !fixture.prompts.length && !fixture.ready && !fixture.errors.length &&
            fixture.alerts.length === 1 && fixture.alerts[0].level === 'error' &&
            fixture.alerts[0].text === fixture.cancelText, 'device error interpreted as user cancellation');
    };
    window.fixture = fixture;
    fixture.reset = () => Object.assign(fixture, { trace: [], staged: {}, alerts: [], prompts: [],
        receipt: null, listed: entries, mode: '', ready: false, reads: [] });
    fixture.reset();
    // Fail assertions even if a production handler catches a mock exception.
    fixture.guard = (value, label) => {
        if (!value) fixture.errors.push(label);
        check(value, label);
    };
    const guard = fixture.guard;
    const blobs = new Map();
    URL.createObjectURL = blob => { blobs.set('blob:fixture', blob); return 'blob:fixture'; };
    URL.revokeObjectURL = () => {};
    HTMLAnchorElement.prototype.click = function() {
        guard(!fixture.receipt && blobs.has(this.href), 'unexpected download');
        fixture.receipt = { file: this.download, blob: blobs.get(this.href) };
    };
    window.Notification = Object.fromEntries(['error', 'warning', 'success'].map(level =>
        [level, text => fixture.alerts.push({ level, text })]));
    window.PageLoader = { _cacheModalTemplates(html) {
        const host = document.createElement('div');
        host.innerHTML = html;
        document.body.append(host);
    } };
    window.AppState = {
        registerModule(key, methods) { Object.assign(this, methods); this.setupDeviceConfigEvents = () => {}; },
        async _ensureModalForAction(key) { return byId(key); },
        showModal(key) { guard(key === 'config-transfer-modal', 'unexpected dialog'); fixture.ready = true; },
        hideModal() { fixture.ready = false; }
    };
    window.apiPost = async () => guard(false, 'export tried to write');
    window.apiGetFresh = async url => {
        fixture.reads.push(url);
        if (fixture.mode === 'same-text') throw new Error(fixture.cancelText);
        if (url === '/api/config/transfer/list') return ok({ files: fixture.listed.map(item =>
            ({ name: item.name, size: size(item.content) })) });
        if (url === '/api/config/migration') return ok({ phase: 'empty' });
        if (url === '/api/boards/profiles') return ok({ activeProfileId: 'fixture', compiledChip: 'esp32c3',
            activeProfileSupported: true, profiles: [{ id: 'fixture', active: true, version: '1' }] });
        guard(false, 'unexpected GET');
    };
    window.fetch = async (url, options) => {
        const request = new URL(url, location.origin);
        const key = request.searchParams.get('name');
        guard(request.origin === location.origin && request.pathname === '/api/config/transfer/export' &&
            request.search === '?name=' + key && Object.hasOwn(files, key) && options.method === 'GET' &&
            options.credentials === 'include' && options.cache === 'no-store' && !options.headers, 'export contract');
        fixture.reads.push(request.pathname + request.search);
        return new Response(JSON.stringify(fixture.importing && key === 'device.json' ? target : files[key]));
    };
    fixture.modal = async () => {
        for (let i = 0; !fixture.ready && i < 100; i++) await new Promise(done => setTimeout(done, 10));
        check(fixture.ready, 'transfer dialog not mounted');
    };
}

async function exportFiles() {
    const f = window.fixture;
    const { check, byId, localized, entries } = f;
    for (const mode of ['same-text', 'cancel', 'single', 'plan', 'bundle']) {
        f.reset();
        f.mode = mode;
        if (mode === 'single') f.listed = entries.slice(0, 1);
        window.FBConfirm = async options => {
            f.guard(mode === 'plan' && options.danger && options.requireCheck, 'public plan review');
            f.prompts.push(options);
            return true;
        };
        const done = AppState.exportDeviceConfigBundle(mode === 'plan');
        if (mode === 'same-text') {
            await done;
            f.checkDeviceError('/api/config/transfer/list');
            continue;
        }
        await f.modal();
        const confirm = byId('config-transfer-confirm-btn');
        localized(confirm.textContent, '导出', /export/i);
        check(!confirm.disabled && byId('config-transfer-preview').classList.contains('is-hidden'), 'export controls');
        byId('config-transfer-' + (mode === 'cancel' ? 'cancel' : 'confirm') + '-btn').click();
        await done;
        check(!f.errors.length && !f.trace.length && !f.ready, 'export side effect');
        if (mode === 'cancel') {
            check(!f.receipt && !f.alerts.length && f.reads.length === 1, 'export cancellation');
            continue;
        }
        check(f.receipt?.blob.type === 'application/json' && f.alerts.length === 1 &&
            f.alerts[0].level === 'success', 'export failed: ' + mode);
        const content = await f.receipt.blob.text();
        if (mode === 'single') {
            check(f.receipt.file === entries[0].name && content === entries[0].content, 'raw file changed');
            continue;
        }
        const bundle = JSON.parse(content);
        check(bundle.type === 'fastbee-config-bundle' && bundle.version === 1, 'bundle header');
        if (mode === 'plan') {
            const data = bundle.files.map(file => JSON.parse(file.content));
            check(f.prompts.length === 1 && bundle.sanitized && bundle.scope === 'reusable-plan' &&
                bundle.requirements.targetPreflightRequired && bundle.requirements.wiringRemapRequired &&
                data.length === 2 && data[0].peripherals[0].name === f.name && data[0].peripherals[0].enabled === false &&
                data[1].rules[0].enabled === false && data[1].rules[0].actions[0].targetPeriphId === f.id, 'plan semantics');
            continue;
        }
        check(/^fastbee-config-.*\.json$/.test(f.receipt.file) && Number.isFinite(Date.parse(bundle.exportedAt)) &&
            bundle.scope === 'selected' && JSON.stringify(bundle.files) === JSON.stringify(entries), 'bundle content');
        return content;
    }
}

async function importFiles(otherLocaleBundle) {
    const f = window.fixture;
    const { check, guard, localized, byId, entries, expected, size, ok } = f;
    const session = '1'.repeat(32), revision = 'a'.repeat(64);
    const issue = { ownerId: 'test_out_09', code: 'PIN_STRAPPING_ACK_REQUIRED',
        message: '接线待现场核验', severity: 'warning-requires-confirmation' };
    const results = [];
    f.importing = true;
    window.apiPost = async (url, fields, timeout) => {
        const step = url.slice('/api/config/migration/'.length);
        f.trace.push({ step, fields });
        guard(url === '/api/config/migration/' + step && timeout === 30000, 'unexpected API');
        if (step === 'begin') {
            const wanted = entries.map(({ name }) => ({ name, size: size(JSON.stringify(expected[name])) }));
            guard(JSON.stringify(JSON.parse(fields.files)) === JSON.stringify(wanted), 'file order or byte lengths');
            return ok({ phase: 'receiving', session });
        }
        guard(fields.session === session, 'session changed');
        if (step === 'chunk') {
            const prior = f.staged[fields.name] || '';
            guard(Object.hasOwn(expected, fields.name) && fields.offset === String(size(prior)) &&
                size(fields.content) <= 4096 && !/[\uD800-\uDBFF]$/.test(fields.content), 'chunk metadata');
            f.staged[fields.name] = prior + fields.content;
            return ok({ session, name: fields.name, received: size(f.staged[fields.name]) });
        }
        if (step === 'preview') {
            for (const { name } of entries) guard(f.staged[name] === JSON.stringify(expected[name]), 'staged fields');
            return ok({ session, revision, phase: 'reviewed', activation: 'next_boot', valid: f.mode !== 'reject',
                requiresConfirmation: true, issues: [issue], error: f.mode === 'reject' ? 'MIGRATION_RULE_REFERENCE' : '' });
        }
        guard(step === 'prepare' && f.mode === 'prepare' && f.prompts.length === 3 &&
            fields.confirm === 'PREPARE' && fields.revision === revision && fields.acknowledgements === '1',
        'unauthorized prepare or other write');
        return ok({ session, revision, phase: 'prepared', applied: false, restartRequired: true });
    };
    window.FBConfirm = async prompt => {
        f.prompts.push(prompt);
        guard(prompt.danger === true, 'risk confirmation absent');
        return f.mode !== 'refuse-risk' && !(f.mode === 'refuse-final' && f.prompts.length === 3);
    };
    const modes = ['malformed', 'unsupported', 'duplicate', 'missing', 'cancel', 'same-text',
        'reject', 'refuse-risk', 'refuse-final', 'prepare'];
    for (const mode of modes) {
        f.reset();
        f.mode = mode;
        const bundle = JSON.parse(otherLocaleBundle);
        if (mode === 'unsupported') bundle.files.push({ name: 'network.json', content: '{"mode":"ap"}' });
        if (mode === 'duplicate') bundle.files.push(entries[0]);
        if (mode === 'missing') bundle.files[0].content = '{"peripherals":[]}';
        const selected = new DataTransfer();
        selected.items.add(new File([mode === 'malformed' ? '{' : JSON.stringify(bundle)], 'offline.json'));
        byId('dev-config-import-file').files = selected.files;
        const done = AppState.importDeviceConfigBundle(mode === 'same-text');
        if (mode !== 'malformed') {
            await f.modal();
            const confirm = byId('config-transfer-confirm-btn');
            const ack = byId('config-transfer-ack');
            const preview = byId('config-transfer-preview').textContent;
            localized(confirm.textContent, '导入', /import/i);
            localized(preview, '下次重启', /next (restart|boot)/i);
            localized(preview, '自动执行', /automatically/i);
            localized(preview, 'MCP23017须禁用导入', /MCP23017.*disabled/i);
            check(![f.id, f.name, '测试泵站', '自动停止'].some(value => preview.includes(value)), 'preview disclosed configuration');
            check(confirm.disabled && !ack.checked, 'import without acknowledgement');
            ack.click();
            const blocked = ['unsupported', 'duplicate', 'missing'].includes(mode);
            check(confirm.disabled === blocked, 'dependency gate: ' + mode);
            if (mode === 'cancel') {
                byId('config-transfer-select-all').click();
                check(confirm.disabled && !ack.checked, 'selection change retained acknowledgement');
            }
            if (blocked) confirm.click();
            byId('config-transfer-' + (blocked || mode === 'cancel' ? 'cancel' : 'confirm') + '-btn').click();
        }
        await done;
        check(!f.errors.length && !f.ready && !byId('dev-config-import-btn').disabled, 'import lifecycle: ' + mode);
        const status = byId('dev-config-transfer-status').textContent;
        if (mode === 'same-text') {
            f.checkDeviceError('/api/boards/profiles');
        } else if (['unsupported', 'duplicate', 'missing', 'cancel', 'malformed'].includes(mode)) {
            check(!f.reads.length && !f.trace.length && !f.prompts.length, 'local refusal touched API');
            check(mode === 'malformed' ? f.alerts[0]?.level === 'error' : !f.alerts.length && status === '--', 'cancel or parse result');
        } else {
            const steps = f.trace.map(call => call.step);
            check(/^begin chunk( chunk)+ preview( prepare)?$/.test(steps.join(' ')), 'unbounded staging or retry');
            check(f.prompts.length === ({ reject: 0, 'refuse-risk': 1, 'refuse-final': 3, prepare: 3 })[mode], 'risk sequence');
            if (mode === 'reject') check(status.includes('MIGRATION_RULE_REFERENCE') && status.includes(issue.code), 'rejection evidence');
            else check(f.prompts[0].message.includes(issue.message), 'device warning altered');
            if (mode === 'prepare') {
                check(steps.at(-1) === 'prepare' && f.alerts[0]?.level === 'success', 'prepare result');
                localized(status, '等待下次重启', /next (restart|boot)/i);
                localized(f.prompts[2].message, '不会自动重启', /no automatic restart/i);
            } else check(!steps.includes('prepare') && f.alerts[0]?.level === 'error', 'refusal prepared migration');
        }
        results.push({ mode, reads: f.reads, prompts: f.prompts.length, trace: f.trace });
    }
    return results;
}

async function open(browser, dir, lang) {
    const manifest = JSON.parse(fs.readFileSync(path.join(dir, 'web-resource-manifest.json'), 'utf8'));
    assert.equal(manifest.locale, lang);
    const hashes = {};
    const read = name => {
        const bytes = fs.readFileSync(path.join(dir, name + '.gz'));
        hashes[name] = hash(bytes);
        return gunzipSync(bytes, { maxOutputLength: 4 * 1024 * 1024 }).toString('utf8');
    };
    const context = await browser.newContext({ serviceWorkers: 'block', acceptDownloads: false });
    const page = await context.newPage();
    let unexpected = 0;
    await context.route('**/*', route => {
        if (route.request().url() === 'http://transfer.invalid/' && route.request().isNavigationRequest()) {
            return route.fulfill({ contentType: 'text/html; charset=utf-8', body: read('pages/device.html') });
        }
        unexpected++;
        return route.abort();
    });
    page.on('websocket', () => unexpected++);
    page.on('pageerror', () => unexpected++);
    await page.goto('http://transfer.invalid/');
    await page.evaluate(installHarness, lang);
    for (const name of ['device-config', 'device-config-transfer']) {
        await page.addScriptTag({ content: read('js/modules/' + name + '.js') });
    }
    const bundle = await page.evaluate(exportFiles);
    return { page, bundle, manifest, hashes, check: () => assert.equal(unexpected, 0, 'unexpected network or script error') };
}

(async () => {
    assert.equal(process.argv.length, 4, 'expected <zh-www> <en-www>');
    const browser = await chromium.launch({ args: ['--host-resolver-rules=MAP * ~NOTFOUND'] });
    const timer = setTimeout(() => browser.close(), 30000);
    try {
        const zh = await open(browser, process.argv[2], 'zh-CN');
        const en = await open(browser, process.argv[3], 'en');
        assert.equal(zh.manifest.capabilityFingerprint, en.manifest.capabilityFingerprint);
        const a = await zh.page.evaluate(importFiles, en.bundle);
        const b = await en.page.evaluate(importFiles, zh.bundle);
        zh.check();
        en.check();
        const trace = hash(JSON.stringify(a));
        assert.equal(trace, hash(JSON.stringify(b)), 'API fields or migration sequence changed across languages');
        console.log(JSON.stringify({ localeTransfer: 'PASS', mode: 'offline-mock', device: 'NOT_RUN',
            environment: zh.manifest.environment, browser: browser.version(), trace,
            exports: ['same-text', 'cancel', 'single', 'plan', 'bundle'], imports: a.map(item => item.mode),
            assets: { zh: zh.hashes, en: en.hashes } }));
    } finally {
        clearTimeout(timer);
        await browser.close();
    }
})().catch(error => {
    console.error(error.message.split('\n')[0]);
    process.exitCode = 1;
});
