import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { createRequire } from 'node:module';
import { test } from 'node:test';

const { chromium } = createRequire(new URL('../browser/package.json', import.meta.url))('@playwright/test');
const source = file => readFileSync(new URL('../../web-src/' + file, import.meta.url), 'utf8');

async function openSettings(t, name, moduleName = name) {
    const browser = await chromium.launch();
    t.after(() => browser.close());
    const page = await browser.newPage({ viewport: { width: 360, height: 800 }, hasTouch: true });
    const errors = [];
    page.on('pageerror', e => errors.push(e.message));
    t.after(() => assert.deepEqual(errors, []));
    page.setDefaultTimeout(4000);
    await page.route('**/*', route => route.abort());
    await page.setContent(source('pages/' + name + '.html'));
    await page.addStyleTag({ content: source('css/main.css') });
    await page.evaluate(pageName => {
        document.querySelector('.page')?.classList.add('active');
        window.calls = [];
        window.model = {
            currentPage: pageName,
            changePage(id) { calls.push(id); },
            _formatBytes: n => n + ' B',
            _setBar(id, value) { document.getElementById(id).style.width = value + '%'; },
            _setText(id, text) { document.getElementById(id).textContent = text; }
        };
        window.AppState = {
            registerModule(name, module) { Object.assign(model, module); },
            onPageHide() {}
        };
    }, name);
    if (moduleName) await page.addScriptTag({ content: source('modules/runtime/' + moduleName + '.js') });
    return page;
}

test('dashboard refreshes both resources once and offers setup only when disconnected', async t => {
    const page = await openSettings(t, 'dashboard');
    await page.evaluate(() => {
        window.apiBatchGetMany = window.apiBatchGetManyFresh = requests => {
            calls.push(...requests.map(request => request.url));
            return new Promise(resolve => { window.finish = resolve; });
        };
        model.setupDashboardEvents();
    });
    const refresh = page.locator('#monitor-refresh-btn');
    const setup = page.locator('#monitor-network-setup');
    assert.equal(await page.locator('#dashboard-page .fb-btn-refresh').count(), 1);
    assert.equal(await setup.isVisible(), false);
    await refresh.tap();
    assert.equal(await refresh.isDisabled(), true);
    await page.evaluate(async () => {
        const pending = model.loadSystemMonitor();
        finish([
            { success: true, data: { network: { connected: false }, flash: { used: 0 } } },
            { success: true, data: { status: 'disconnected', rssi: 0 } }
        ]);
        await pending;
    });
    assert.equal(await refresh.isEnabled(), true);
    assert.equal(await page.textContent('#monitor-flash-used'), '0 B');
    assert.equal(await page.textContent('#monitor-heap-percent'), '--');
    assert.equal(await page.locator('#ns-status').isVisible(), false);
    await page.locator('#monitor-network-details > summary').tap();
    assert.equal(await page.locator('#ns-status').isVisible(), true);
    assert.equal(await page.textContent('#ns-rssi'), '--');
    await setup.tap();
    assert.deepEqual(await page.evaluate(() => calls), ['/api/system/info', '/api/network/status', 'network']);
    await page.evaluate(() => model._renderDashboardConnectionStatus('monitor-network-status', true, '<b>LAN</b>'));
    assert.equal(await setup.isVisible(), false);
    assert.equal(await page.locator('#monitor-network-status b').count(), 0);
    await page.evaluate(() => model._renderDashboardConnectionStatus('monitor-network-status'));
    assert.equal(await page.textContent('#monitor-network-status'), '状态未知');
    assert.equal(await setup.isVisible(), false);
});

test('network setup precedes BLE and closing diagnostics discards readings in flight', async t => {
    const page = await openSettings(t, 'network');
    await page.evaluate(() => {
        window.apiGetSilentFresh = url => new Promise(resolve => { calls.push(url); window.release = resolve; });
        model.setupStatusRefresh();
    });
    assert.equal(await page.locator('#wifi-save-btn').isVisible(), true);
    assert.equal(await page.evaluate(() => !!(document.querySelector('#wifi-form').compareDocumentPosition(
        document.querySelector('#ble-provision-card')) & Node.DOCUMENT_POSITION_FOLLOWING)), true);
    const tools = page.locator('#wifi-diagnostics > summary');
    assert.equal(await page.locator('#wifi-measure').isVisible(), false);
    await tools.tap();
    assert.equal(await page.locator('#wifi-csi').isVisible(), true);
    await page.locator('#wifi-measure').tap();
    await page.waitForFunction(() => !!window.release);
    await tools.tap();
    await page.waitForFunction(() => document.querySelector('#wifi-measure').textContent === '测 A 点');
    await page.evaluate(() => release({ success: true, data: { rssi: -45 } }));
    assert.equal(await page.textContent('#wifi-analysis'), '');
    assert.deepEqual(await page.evaluate(() => calls), ['/api/network/status']);
});

test('maintenance keeps six groups and confirmation fields behind deliberate disclosure', async t => {
    const page = await openSettings(t, 'device', null);
    await page.evaluate(() => {
        document.querySelector('#dev-basic').classList.remove('active');
        document.querySelector('#dev-advanced').classList.add('active');
    });
    for (const [name, id] of Object.entries({
        backup: 'dev-config-import-btn', login: 'dev-sec-max-attempts', developer: 'dev-mode-password',
        cache: 'dev-cache-duration', restart: 'dev-restart-btn', reset: 'dev-factory-btn'
    })) {
        const control = page.locator('#' + id);
        assert.equal(await control.isVisible(), false, id);
        await page.locator('#dev-' + name + ' > summary').tap();
        assert.equal(await control.isVisible(), true, id);
    }
    assert.equal(await page.locator('#dev-reset #dev-factory-password').getAttribute('type'), 'password');
    assert.equal(await page.locator('#dev-reset #dev-factory-confirm').isVisible(), true);
    assert.equal(await page.locator('#dev-advanced .fb-btn-danger').count(), 1);
});

test('OTA prioritizes local uploads and never reports readiness before the device responds', async t => {
    const page = await openSettings(t, 'fragments/device-ota', 'device-ota');
    assert.equal(await page.textContent('#ota-status-badge'), '检测中');
    assert.equal(await page.locator('#ota-base-url').isVisible(), false);
    await page.evaluate(() => {
        model.currentPage = 'device';
        window.apiGet = async url => {
            calls.push(url);
            return { success: true, data: { ota: false, connected: false } };
        };
        model.setupDeviceOta();
    });
    assert.equal(await page.textContent('#ota-status-badge'), '不支持');
    assert.equal(await page.locator('#ota-upload-btn').isDisabled(), true);
    assert.equal(await page.locator('#ota-url-btn').isDisabled(), true);
    assert.equal(await page.evaluate(() => calls.includes('/api/ota/status')), false);
    await page.locator('#ota-platform > summary').tap();
    assert.equal(await page.locator('#ota-base-url').isVisible(), true);
});
