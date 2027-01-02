import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { createRequire } from 'node:module';
import { test } from 'node:test';

const { chromium } = createRequire(new URL('../browser/package.json', import.meta.url))('@playwright/test');
const source = file => readFileSync(new URL('../../web-src/' + file, import.meta.url), 'utf8');

async function offlinePage(t, file) {
    const browser = await chromium.launch();
    t.after(() => browser.close());
    const page = await browser.newPage({ viewport: { width: 360, height: 640 }, hasTouch: true });
    page.setDefaultTimeout(4000);
    const errors = [];
    page.on('pageerror', err => errors.push(err.message));
    t.after(() => assert.deepEqual(errors, []));
    // Load the real markup and CSS without starting the device boot sequence.
    await page.route('**/*', route => {
        const path = new URL(route.request().url()).pathname;
        if (path === '/css/main.css') return route.fulfill({ contentType: 'text/css', body: source('css/main.css') });
        if (path !== '/') return route.abort();
        let body = source(file);
        if (file === 'index.html') body = body.replace(/<script>[\s\S]*?<\/script>/g, '');
        return route.fulfill({ contentType: 'text/html; charset=utf-8', body });
    });
    await page.goto('http://ui.invalid/');
    return page;
}

test('grouped navigation preserves feature gates, focus, desktop preference and mobile dismissal', async t => {
    const page = await offlinePage(t, 'index.html');
    await page.addStyleTag({ content: source('css/main.css') });
    assert.equal(await page.textContent('#remember-label'), '记住用户名');
    for (const file of ['js/state.js', 'js/state-ui.js']) await page.addScriptTag({ content: source(file) });
    await page.evaluate(() => {
        document.querySelector('#login-page').style.display = 'none';
        document.querySelector('#app-container').classList.remove('fb-hidden');
        AppState.loadPage = id => {
            const root = document.createElement('div');
            root.id = id;
            document.querySelector('#content-area').replaceChildren(root);
        };
        AppState._getPageLoaders = () => ({});
        AppState.setupUserDropdown();
        AppState.setupSidebarToggle();
        AppState.setupEventListeners();
    });
    const button = page.locator('#sidebar-toggle');
    const sidebar = page.locator('#sidebar');
    async function expanded(open) {
        assert.equal(await button.getAttribute('aria-expanded'), String(open));
        assert.equal(await sidebar.isVisible(), open);
        assert.equal(await sidebar.evaluate(el => el.inert), !open);
    }
    await expanded(false);
    await button.tap();
    await expanded(true);
    assert.deepEqual(await page.locator('.nav-caption').allTextContents(), ['日常使用', '设备配置', '连接与系统', '扩展应用']);
    assert.equal(await page.locator('.menu-item').count(), 14);
    for (const id of ['device-control', 'screen-panel', 'rule-script', 'logs', 'users']) {
        assert.equal(await page.locator('#menu-' + id).isVisible(), false);
    }
    assert.equal(await page.evaluate(() => document.activeElement.dataset.page), 'dashboard');
    await page.keyboard.press('Escape');
    await expanded(false);
    assert.equal(await page.evaluate(() => document.activeElement.id), 'sidebar-toggle');
    await button.tap();
    await page.locator('#user-dropdown-btn').evaluate(el => el.click());
    await expanded(false);
    assert.equal(await page.getAttribute('#user-dropdown-btn', 'aria-expanded'), 'false');
    await button.tap();
    assert.equal(await page.locator('#content-area').evaluate(el => el.inert), true);
    await page.locator('#menu-network').tap();
    await expanded(false);
    assert.equal(await page.locator('#content-area').evaluate(el => el.inert), false);
    assert.equal(await page.textContent('#page-title'), '网络设置');
    assert.equal(await page.getAttribute('.menu-item[aria-current="page"]', 'data-page'), 'network');
    await button.tap();
    await page.evaluate(() => window.dispatchEvent(new Event('pagehide')));
    await expanded(false);
    assert.equal(await page.evaluate(() => localStorage.getItem('sidebarCollapsed')), null);

    async function resize(width, open) {
        await page.setViewportSize({ width, height: 720 });
        await page.waitForFunction(expected => document.querySelector('#sidebar').inert === !expected, open);
        await expanded(open);
    }
    await resize(1024, true);
    await page.locator('.nav-extensions .menu-item').evaluateAll(items => items.forEach(item => item.remove()));
    assert.equal(await page.locator('.nav-extensions').isVisible(), false);
    await button.click();
    await expanded(false);
    assert.equal(await page.evaluate(() => localStorage.getItem('sidebarCollapsed')), 'true');
    await resize(768, false);
    await button.tap();
    await expanded(true);
    await resize(1024, false);
    await button.click();
    await expanded(true);
    assert.equal(await page.locator('#sidebar-toggle .fb-icon-menu').count(), 1);
});

test('WiFi picker ranks networks, safely renders names and supports keyboard selection', async t => {
    const page = await offlinePage(t, 'setup.html');
    const ssid = 'Lab <img src=x>';
    await page.route('**/api/wifi/scan', route => route.fulfill({
        json: { networks: [{ ssid: 'Other', rssi: -85 }, { ssid, rssi: -40, encrypted: true }] }
    }));
    assert.equal(await page.locator('#connection').isVisible(), false);
    await page.fill('#ssid', 'Other');
    await page.fill('#password', 'example');
    await page.click('#scanBtn');
    await page.locator('button.wifi-item').first().press('Enter');
    assert.equal(await page.inputValue('#ssid'), ssid);
    assert.equal(await page.inputValue('#password'), '');
    assert.equal(await page.locator('#networkList img').count(), 0);
    assert.equal(await page.locator('#networkList').isVisible(), false);
    assert.equal(await page.evaluate(() => document.activeElement.id), 'password');
});

test('one refresh updates both logs, preserves the selected file and ignores stale navigation', async t => {
    const page = await offlinePage(t, 'pages/logs.html');
    await page.evaluate(() => {
        document.getElementById('logs-page').classList.add('active');
        window.requests = [];
        window.AppState = {
            currentPage: 'logs',
            registerModule(name, api) { Object.assign(this, api); },
            onPageHide(name, handler) { this.hide = handler; }
        };
        window.apiGetFresh = async (path, opts) => {
            requests.push(opts?.file || path);
            if (opts) return { success: true, data: { content: opts.file } };
            if (window.slow) await new Promise(resolve => { window.resume = resolve; });
            return { success: true, data: [{ name: 'system.log' }, { name: 'older.log' }] };
        };
        window.apiGet = window.apiGetFresh;
        window.FBConfirm = async () => false;
        window.apiPost = () => { throw Error('Cancelled clear must never write'); };
    });
    await page.addScriptTag({ content: source('modules/admin/logs.js') });
    await page.evaluate(() => AppState.loadLogsPage());
    await page.selectOption('#log-file-select', 'older.log');
    await page.click('#refresh-logs-btn');
    assert.equal(await page.textContent('#log-content'), 'older.log');
    assert.deepEqual(await page.evaluate(() => requests.slice(-2)), ['/api/logs/list', 'older.log']);
    await page.click('#clear-logs-btn');
    await page.evaluate(() => { window.slow = true; });
    await page.click('#refresh-logs-btn');
    assert.ok(await page.isDisabled('#refresh-logs-btn'));
    await page.evaluate(() => {
        AppState.hide();
        AppState.currentPage = 'dashboard';
        window.resume();
    });
    assert.equal(await page.evaluate(() => requests.at(-1)), '/api/logs/list');
    await page.evaluate(() => {
        window.slow = false;
        AppState.currentPage = 'logs';
        return AppState.loadLogsPage();
    });
    assert.ok(await page.isEnabled('#refresh-logs-btn'));
});
