import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { createRequire } from 'node:module';
import { test } from 'node:test';

const { chromium } = createRequire(new URL('../browser/package.json', import.meta.url))('@playwright/test');
const source = name => readFileSync(new URL('../../web-src/' + name, import.meta.url), 'utf8');

test('editors lead with type and rule flow and keep optional fields available', () => {
    for (const [file, ids] of [
        ['peripheral-modals', ['peripheral-type-input', 'peripheral-name-input', 'peripheral-id-input']],
        ['modals', ['periph-exec-name', 'periph-exec-triggers', 'periph-exec-actions', 'pe-data-options', 'periph-exec-report']],
        ['fragments/protocol-mqtt', ['mqtt-broker', 'mqtt-port', 'mqtt-auth-type', 'mqtt-username', 'mqtt-password']],
        ['fragments/protocol-modbus-rtu', ['master-risk-badge', 'rtu-peripheral-id', 'all-devices-body', 'mb-template-open']]
    ]) {
        const html = source('pages/' + file + '.html');
        let previous = -1;
        for (const id of ids) {
            const position = html.indexOf('id="' + id + '"');
            assert.ok(position > previous, id);
            previous = position;
        }
    }
});

test('list menus preserve permissions, callbacks, keyboard navigation and confirmation', async t => {
    const browser = await chromium.launch();
    t.after(() => browser.close());
    const page = await browser.newPage({ viewport: { width: 1240, height: 720 } });
    page.setDefaultTimeout(4000);
    const errors = [];
    page.on('pageerror', error => errors.push(error.message));
    await page.route('**/*', route => route.abort());
    await page.setContent(source('pages/admin.html') + source('pages/peripheral.html') +
        source('pages/rule-script.html') + source('pages/fragments/protocol-modbus-rtu.html'));
    await page.addStyleTag({ content: source('css/main.css') + '.page {display:block!important}' });
    await page.evaluate(() => {
        window.escapeHtml = String;
        window.calls = [];
        window.FBConfirm = async options => { calls.push([options.title, options.requireCheck]); return false; };
        window.apiDelete = () => { calls.push('unexpected write'); };
        window.AppState = {
            registerModule(name, methods) { Object.assign(this, methods); },
            isDeveloperModeEnabled: () => false,
            guardDeveloperModeAction: () => false,
            getDeveloperModeDisabledText: () => '只读'
        };
    });
    for (const file of ['js/ui-components', 'modules/admin/users', 'modules/admin/rule-script',
        'modules/runtime/periph-exec', 'modules/runtime/protocol/modbus-config']) {
        await page.addScriptTag({ content: source(file + '.js') });
    }
    await page.evaluate(() => {
        const app = window.AppState;
        app.runPeriphExecOnce = (...args) => calls.push(args);
        app._renderUsers([{ username: 'admin', enabled: true }, { username: 'reader', enabled: true },
            { username: 'locked', isLocked: true, enabled: false }]);
        document.getElementById('periph-exec-table-body').innerHTML =
            '<tr><td>读数</td><td></td><td></td><td></td><td>' + app._renderPeriphExecRuleActions('r1', true, true, '读数') + '</td></tr>';
        document.getElementById('rule-script-table-body').innerHTML = app._renderRuleScriptRow({ id: 's1' }, {}, {});
        document.getElementById('all-devices-body').innerHTML =
            app._renderAllDeviceSensorRow({ name: 'RTU' }, 2, {}, {}) + app._renderAllDeviceControlRow({ name: 'Relay' }, 7, {});
        FB.ui.enhanceResponsiveTables(document);
        FB.ui.enhanceResponsiveTables(document);
    });
    const users = page.locator('#users-table-body tr');
    const more = '.fb-table-action-menu-toggle';
    const panel = '.fb-table-action-menu-panel';
    assert.equal(await users.first().locator('button').count(), 1);
    assert.equal(await users.first().locator(more).count(), 0);
    assert.equal(await users.last().locator('[data-row-primary]').innerText(), '解锁');
    assert.equal(await page.locator('#rule-script-table-body [data-row-primary]').isDisabled(), true);
    assert.equal(await page.locator('[data-protocol-action="open-control-modal"]').isEnabled(), true);
    assert.equal(await page.locator('[data-protocol-action="open-mapping"]').isDisabled(), true);
    assert.equal(await page.locator(panel + ' [data-protocol-action="delete-device"]').count(), 2);
    const row = users.nth(1);
    for (const width of [1240, 360]) {
        await page.setViewportSize({ width, height: 720 });
        await row.locator(more).scrollIntoViewIfNeeded();
        assert.equal(await row.locator('[data-row-primary]').isVisible(), true);
        assert.equal(await row.locator(panel).isVisible(), false);
        await row.locator(more).press('ArrowDown');
        assert.equal(await row.locator(':focus').innerText(), '禁用');
        await page.keyboard.press('ArrowUp');
        assert.equal(await row.locator(':focus').innerText(), '删除');
        const box = await row.locator(panel).boundingBox();
        assert.ok(box.x >= 0 && box.x + box.width <= width && box.y >= 0 && box.y + box.height <= 720);
        await page.keyboard.press('Escape');
        assert.equal(await row.locator(more + ':focus').count(), 1);
        assert.equal(await row.locator(more).getAttribute('aria-expanded'), 'false');
    }
    await row.locator(more).click();
    await row.locator(panel + ' .fb-btn-danger').click();
    assert.equal(await row.locator(panel).isVisible(), false);
    const rule = page.locator('#periph-exec-table-body');
    assert.equal(await rule.locator('[data-pe-action="edit"]').isDisabled(), true);
    await rule.locator(more).click();
    assert.equal(await rule.locator('[data-pe-action="delete"]').isDisabled(), true);
    await rule.locator('[data-pe-action="run"]').click();
    assert.deepEqual(await page.evaluate(() => calls), [['删除用户', true], ['r1', true, '读数']]);
    const deletion = await page.evaluate(async () => {
        const app = window.AppState;
        const dialogs = [];
        app._masterTasks = [{ label: '温度', slaveAddress: 3 }];
        app._modbusDevices = [{ name: '照明', slaveAddress: 5 }];
        app.guardDeveloperModeAction = () => true;
        window.FBConfirm = async options => {
            dialogs.push([options.message, options.confirmText, options.danger]);
            return false;
        };
        await app._deleteDevice('sensor', 0);
        await app._deleteDevice('control', 0);
        window.FBConfirm = async () => { app._modbusDevices = [{ name: '风机' }]; return true; };
        const stale = await app._deleteDevice('control', 0);
        return [dialogs, app._masterTasks.length, app._modbusDevices[0].name, stale];
    });
    assert.deepEqual(deletion, [[
        ['确定要删除此设备并保存配置？\nModbus #3 · 温度', '删除', true],
        ['确定要删除此设备并保存配置？\nModbus #5 · 照明', '删除', true]
    ], 1, '风机', false]);
    assert.deepEqual(errors, []);
});

test('MCP channel preview keeps explicit selection and can be cancelled on a phone', async t => {
    const browser = await chromium.launch();
    t.after(() => browser.close());
    const page = await browser.newPage({ viewport: { width: 360, height: 680 }, hasTouch: true });
    page.setDefaultTimeout(4000);
    await page.addStyleTag({ content: source('css/main.css') });
    await page.evaluate(() => {
        window.AppState = { registerModule: (_, methods) => Object.assign(window.AppState, methods) };
    });
    await page.addScriptTag({ content: source('modules/runtime/peripheral-io.js') });
    await page.evaluate(() => {
        const preview = {
            id: 'ext', groupToken: '0'.repeat(48), provider: { enabled: false, params: { address: 32 }, pins: [1, 2] },
            reset: { id: 'reset', enabled: true, pins: [3], params: { nativeControlEligible: true } },
            channels: [0, 7, 15].map(channel => ({
                id: 'ch' + channel, type: 12, enabled: false,
                params: { channel, providerId: 'ext', invertLogic: false, initialState: 0 }
            }))
        };
        window.result = AppState._selectMcpGroupChannelsLoaded('ext', async () => ({ success: true, data: preview }));
    });
    const box = page.getByRole('dialog', { name: '选择 MCP23017 整组通道' });
    const rect = await box.boundingBox();
    assert.ok(rect.x > 0 && rect.x + rect.width < 360 && rect.y > 0 && rect.y + rect.height < 680);
    assert.equal(await box.locator('input:checked').count(), 0);
    await box.locator('button[type=submit]').tap();
    assert.match(await box.getByRole('alert').textContent(), /A7、B7/);
    await box.getByRole('button', { name: '取消' }).tap();
    assert.equal(await page.evaluate(() => window.result), null);
    assert.equal(await box.count(), 0);
});

test('zoomed controls stay scrollable without moving the toolbar or page', async t => {
    const browser = await chromium.launch();
    t.after(() => browser.close());
    const page = await browser.newPage({ viewport: { width: 360, height: 700 } });
    const view = source('modules/runtime/device-control/render.js');
    const start = view.match(/<div class="dc-viewport"><div class="dc-zoom-wrapper"><div class="dc-control-flow">/);
    assert.ok(start);
    await page.setContent('<button id="toolbar">100%</button>' + start[0] +
        '<button id="right" style="margin-left:auto">Right</button></div></div></div>');
    await page.addStyleTag({ content: source('css/main.css') +
        '.dc-zoom-wrapper{transition:none;transform-origin:0 0;transform:scale(1.5)}.dc-control-flow{display:flex}' });
    const position = await page.evaluate(() => {
        const region = document.querySelector('.dc-viewport');
        const before = document.getElementById('toolbar').getBoundingClientRect().left;
        region.scrollLeft = region.scrollWidth;
        return [document.documentElement.scrollWidth, region.scrollLeft, document.getElementById('right').getBoundingClientRect().right,
            before === document.getElementById('toolbar').getBoundingClientRect().left];
    });
    assert.equal(position[0], 360);
    assert.ok(position[1] > 0 && position[2] <= 361);
    assert.equal(position[3], true);
});
