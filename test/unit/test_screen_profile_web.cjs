'use strict';
// Offline only. Exercise the real peripheral form up to the existing preflight boundary.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');
const { chromium } = require('../browser/node_modules/playwright');
const { createPrivateRuntimeMinifier, MAPPING } = require('../../scripts/web-private-properties');
const read = file => fs.readFileSync('web-src/' + file, 'utf8');
const spi = { backend: 'spi_tft', driver: 'st7796', minWidth: 320, maxWidth: 320,
    minHeight: 480, maxHeight: 480, spiFrequencyMax: 12000000, touchSpiFrequencyMin: 8000000 };
const rgb = { backend: 'rgb', driver: 'rgb565', minWidth: 800, maxWidth: 800, minHeight: 480, maxHeight: 480,
    requiresPsram: true, requiresCommandBus: false, rgbInitProfile: 'rgb_800x480', verificationStatus: 'UNVERIFIED' };
const descriptor = {
    value: 56, driverOptions: [
        { backend: 'spi_tft', driver: 'st7789', minWidth: 128, minHeight: 128, maxWidth: 320, maxHeight: 320 },
        spi, { backend: 'rgb', driver: 'st7701', minWidth: 480, maxWidth: 480, minHeight: 480,
            maxHeight: 480, rgbInitProfile: 'st7701_type1' }, rgb
    ],
    touchOptions: [{ backend: 'none' }, { backend: 'gt911' },
        { backend: 'cst816d', displayBackend: 'spi_tft', touchSpiFrequencyMin: 4000000 }],
    configLimits: { spiFrequencyMax: 80000000, i2cFrequencies: [100000, 400000] }
};

function checkMcp() {
    function load(module, method) {
        const scope = { window: { addEventListener() {} }, TextEncoder, URL, AbortController, document: { addEventListener() {} } };
        const source = read('modules/ai/ai-mcp-' + module + '.js');
        vm.runInNewContext(source.replace(/\}\)\(\);\s*$/, 'window.test = ' + method + '; })();'), scope);
        return scope.window.test;
    }
    const catalog = load('connector', '_buildCapabilities')({}, { data: { devices: [descriptor] } });
    const drivers = catalog.peripheralCatalog.data.devices[0].driverOptions;
    assert.equal(drivers[1].spiFrequencyMax, 12000000);
    assert.equal(drivers[1].touchSpiFrequencyMin, 8000000);
    assert.equal(catalog.peripheralCatalog.data.devices[0].touchOptions[2].touchSpiFrequencyMin, 4000000);
    assert.equal(drivers[3].verificationStatus, 'UNVERIFIED');
    assert.equal(drivers[3].requiresCommandBus, false);
    const check = load('tools', 'validateModelCall');
    const validate = params => check({ name: 'upsert_peripheral', toolCallId: 'test', arguments: {
        draftId: 'screen', expectedVersion: 1, peripheral: { name: 'screen', type: 56, pins: [], params }
    } });
    const panel = { backend: 'spi_tft', driver: 'st7796', width: 320, height: 480, spiFrequency: 12000000,
        touchBackend: 'cst816d', pins: { mosi: 1, sclk: 2, cs: 3, dc: 4, touchSda: 5, touchScl: 6, touchRst: 7 } };
    validate(panel);
    validate({ ...panel, spiFrequency: 8000000 });
    validate({ ...panel, spiFrequency: 1000000, touchBackend: 'none', pins: { mosi: 1, sclk: 2, cs: 3, dc: 4 } });
    for (const touchBackend of ['gt911', 'cst816d'])
        assert.throws(() => validate({ ...panel, touchBackend, spiFrequency: 7999999 }));
    const small = { ...panel, driver: 'st7789', width: 240, height: 320 };
    validate({ ...small, spiFrequency: 4000000 });
    const legacy = { ...small };
    delete legacy.spiFrequency;
    validate(legacy);
    validate({ ...small, touchBackend: 'gt911', spiFrequency: 1000000 });
    assert.throws(() => validate({ ...small, spiFrequency: 3999999 }));
    for (const change of [{ width: 480 }, { spiFrequency: 12000001 }, { driver: 'st7789' },
        { touchBackend: 'cst816s' }, { i2cFrequency: 10000 }]) assert.throws(() => validate({ ...panel, ...change }));
    const direct = { backend: 'rgb', driver: 'rgb565', width: 800, height: 480, rgbInitProfile: 'rgb_800x480', rgbFrequency: 18000000,
        pins: { mosi: -1, sclk: -1, cs: -1, dc: -1, rgbDataPins: Array.from({ length: 16 }, (_, i) => i),
            rgbDe: 16, rgbHsync: 17, rgbVsync: 18, rgbPclk: 38 } };
    validate(direct);
    for (const change of [{ width: 480 }, { rgbFrequency: 16000000 }, { rgbInitProfile: 'st7701_type1' }, { touchBackend: 'cst816d' },
        { pins: { ...direct.pins, sclk: 25 } }]) assert.throws(() => validate({ ...direct, ...change }));
}

async function exercise(browser, content, map, width) {
    const page = await browser.newPage({ viewport: { width, height: 844 } });
    await page.setContent(read('pages/peripheral-modals.html'));
    await page.evaluate(() => {
        window.AppState = { registerModule(_, api) { Object.assign(this, api); } };
        window.escapeHtml = String;
        window.fetch = () => { throw Error('offline only'); };
        window.t = (_, fallback) => fallback;
    });
    for (const script of content) await page.addScriptTag({ content: script });
    const result = await page.evaluate(async ({ map, descriptor }) => {
        const key = name => map[name] || name;
        const el = name => document.getElementById('display-' + name);
        const type = document.getElementById('peripheral-type-input');
        type.add(new Option('display', '56'));
        type.value = '56';
        document.getElementById('peripheral-name-input').value = 'test';
        const a = AppState;
        a[key('_periphFormSession')] = {};
        a.currentPage = 'peripheral';
        a.guardDeveloperModeAction = a[key('_isPeripheralTypeAvailable')] = () => true;
        a[key('_periphTypeCatalog')] = [descriptor];
        const availability = a[key('_updatePeripheralTypeAvailability')];
        a.clearInlineError = a[key('_updatePeripheralTypeAvailability')] = () => {};
        a[key('_bindPeripheralModalEvents')]();
        const change = (name, value, event = 'change') => {
            el(name).value = value;
            el(name).dispatchEvent(new Event(event, { bubbles: true }));
        };
        const preflight = a[key('_runPeripheralPreflight')];
        let request, error;
        a.showInlineError = (_, text) => { error = text; };
        a[key('_runPeripheralPreflight')] = async data => { request = data; return false; };
        const render = params => a[key('_prepareDisplay')](params);
        const save = async () => {
            request = error = null;
            await a.savePeripheralConfig();
            if (!request && !error) throw Error('form did not submit or reject');
            return request || error;
        };
        render({ backend: 'spi_tft', driver: 'st7789', touchBackend: 'cst816d', width: 240, height: 320 });
        const small = await save();
        const speed = el('spi-frequency');
        const floors = [speed.min];
        speed.value = 3999999;
        const slowSmall = await save();
        speed.value = 40000000;
        el('driver').value = 'st7796';
        render();
        floors.push(speed.min);
        const large = await save();
        speed.value = 7999999;
        const slowLarge = await save();
        el('touch-backend').value = 'none';
        render();
        floors.push(speed.min);
        speed.value = 1000000;
        const noTouch = await save();
        el('touch-backend').value = 'cst816d';
        render();
        el('spi-frequency').value = 12000001;
        const badSpeed = await save();
        el('spi-frequency').value = 12000000;
        el('width').value = 480;
        const badWidth = await save();
        speed.value = '';
        el('backend').value = 'rgb';
        render();
        const noCst = !el('touch-backend').querySelector('[value=cst816d]');
        el('driver').value = 'rgb565';
        render();
        const noCommands = speed.disabled && el('mosi').disabled && el('sclk').disabled && el('cs').disabled && el('dc').disabled;
        const missing = await save();
        const pins = { rgbDataPins: Array.from({ length: 16 }, (_, i) => i), rgbDe: 16, rgbVsync: 17,
            rgbHsync: 18, rgbPclk: 38, touchSda: 39, touchScl: 40 };
        render({ backend: 'rgb', driver: 'rgb565', touchBackend: 'gt911', rotation: 3, pins });
        const direct = await save();
        const invalid = [];
        for (const name of ['rgbData0', 'rgbData15', 'rgbDe', 'rgbVsync', 'rgbHsync', 'rgbPclk']) {
            const node = el(name), parent = node.parentNode, next = node.nextSibling;
            node.remove();
            invalid.push(await save());
            parent.insertBefore(node, next);
        }
        for (const value of ['', '-1', '1.5', '64', '0', '16']) {
            el('rgbPclk').value = value;
            invalid.push(await save());
        }
        el('rgbPclk').value = '38';
        const repaired = await save();
        speed.value = 80000001;
        const staleSpeed = await save();
        speed.value = 10000000;
        const savedSpeed = await save();
        speed.value = '';
        el('driver').value = 'st7701';
        render();
        const restored = [el('width').value, el('rgbInitProfile').value, el('rgbFrequency').value, el('mosi').disabled];
        const commandSpeed = await save();
        render({ backend: 'spi_tft', driver: 'st7796', touchBackend: 'cst816d' });
        const spiAgain = [speed.disabled, await save()];
        change('spi-frequency', '12000001', 'input');
        change('touch-backend', 'none');
        change('backlight', '', 'input');
        const explicitSpeed = await save();
        const st = { backend: 'rgb', driver: 'st7701', rgbInitProfile: 'st7701_type1',
            touchBackend: 'gt911', spiFrequency: 10000000, rgbFrequency: 14000000, hsyncBackPorch: 51,
            controlBackend: 'ch32v003', controlBuzzerMask: 64, touchBuzzerDurationMs: 73,
            pins: { ...pins, mosi: 21, sclk: 22, cs: 23, dc: -1, controlSda: 24, controlScl: 25 } };
        document.getElementById('peripheral-original-id').value = 'same-panel';
        render(st);
        const duration = el('touchBuzzerDurationMs');
        change('hsyncBackPorch', '52', 'input');
        change('backlight', '26', 'input');
        const active = !el('backlight-channel').disabled;
        change('backlight', '', 'input');
        const hidden = el('backlight-channel').disabled;
        change('backlight', '26', 'input');
        change('touch-backend', 'none');
        const muted = await save();
        change('touch-backend', 'gt911');
        const kept = await save();
        const local = active && hidden && duration === el('touchBuzzerDurationMs');
        change('driver', 'rgb565');
        const reset = [el('controlBackend').value, el('controlBuzzerMask').value, el('rgbData0').value,
            el('rgbFrequency').value, speed.disabled];
        change('backend', 'spi_tft');
        change('driver', 'st7796');
        const spiReset = [el('width').value, speed.disabled, speed.max, el('rgbData0').disabled];
        change('backend', 'rgb');
        const back = [el('rgbInitProfile').value, el('hsyncBackPorch').value, el('touchBuzzerDurationMs').value];
        render({ ...st, rgbInitProfile: 'unknown_init' });
        const mismatch = await save();
        render({ ...st, touchBackend: 'cst816d' });
        const badTouch = await save();
        document.getElementById('peripheral-form').reset();
        type.value = '56';
        document.getElementById('peripheral-name-input').value = 'new';
        a[key('_periphFormSession')] = {};
        render({ ...st, touchBuzzerDurationMs: undefined });
        const nextDuration = el('touchBuzzerDurationMs').value;
        const asyncChecks = await checkSessions();
        async function checkSessions() {
            let writes = 0, updates = 0, finish;
            a[key('_runPeripheralPreflight')] = preflight;
            a[key('_renderPeripheralPreflight')] = () => { updates++; };
            window.apiPost = async () => { writes++; return { success: false }; };
            for (const status of [200, 404]) {
                window.apiPostSilent = () => new Promise((resolve, reject) => {
                    finish = () => status === 200 ? resolve({ success: true, data: { allowed: true } }) : reject({ status });
                });
                const pending = a.savePeripheralConfig();
                change('backlight', status === 200 ? '27' : '28', 'input');
                finish();
                finish = null;
                await pending;
            }
            // The modal reuses its DOM. A new session resets the label, but the old request still owns the lock.
            const button = document.getElementById('save-peripheral-btn');
            const reopen = loading => {
                a[key('_periphFormSession')] = { loading };
                a[key('_resetPeripheralPreflight')]();
                a[key('_updatePeripheralTypeAvailability')](56);
                if (!button.disabled || button.textContent !== '保存') throw Error('stale form state on reopen');
            };
            const stub = a[key('_updatePeripheralTypeAvailability')];
            a[key('_updatePeripheralTypeAvailability')] = availability;
            for (const status of [200, 404]) {
                window.apiPostSilent = () => new Promise((resolve, reject) => {
                    finish = () => status === 200 ? resolve({ success: true, data: { allowed: true } }) : reject({ status });
                });
                const pending = a.savePeripheralConfig();
                reopen(false);
                let retries = 0;
                window.apiPostSilent = async () => { retries++; return { success: true, data: { allowed: false } }; };
                await a.savePeripheralConfig();
                if (retries) throw Error('second preflight during reopen');
                finish();
                await pending;
                if (button.disabled || button.textContent !== '保存') throw Error('preflight did not release the new form');
            }
            let posts = 0;
            a[key('_runPeripheralPreflight')] = async () => true;
            window.apiPost = () => new Promise(resolve => { posts++; finish = () => resolve({ success: false }); });
            const saving = a.savePeripheralConfig();
            await Promise.resolve();
            if (posts !== 1) throw Error('expected one pending write');
            reopen(true);
            button.textContent = 'loading';
            finish();
            await saving;
            if (!button.disabled || button.textContent !== 'loading') throw Error('late write changed the loading form');
            a[key('_periphFormSession')].loading = false;
            availability.call(a, 56);
            if (button.disabled) throw Error('form stayed locked');
            a[key('_updatePeripheralTypeAvailability')] = stub;
            a[key('_resetPeripheralPreflight')]();
            const callbacks = [], saveConfig = a.savePeripheralConfig;
            window.ModuleLoader = { loadModule(_, fn) { callbacks.push(fn); } };
            a.savePeripheralConfig = null;
            a[key('_updateDisplayFields')]({ ...st, touchBuzzerDurationMs: 150 });
            a[key('_savePeripheralConfigWithModule')](button);
            a[key('_periphFormSession')] = {};
            a[key('_savePeripheralConfigWithModule')](button);
            change('backlight', '29', 'input');
            a.savePeripheralConfig = () => { writes++; };
            callbacks.forEach(fn => fn());
            a.savePeripheralConfig = saveConfig;
            const unchanged = el('touchBuzzerDurationMs').value === '30';
            const loads = [], expired = [], tick = () => new Promise(resolve => setTimeout(resolve, 0));
            window.apiGet = () => new Promise(resolve => loads.push(resolve));
            window.apiInvalidateCache = url => expired.push(url);
            const catalog = item => ({ success: true, hardware: {}, data: { types: [item] } });
            a[key('_loadPeripheralHardwareCapabilities')]();
            a[key('_periphFormSession')] = {};
            a[key('_periphFormConfig')] = { type: 56, params: st };
            loads[0](catalog({ value: 56, driverOptions: [descriptor.driverOptions[1]] }));
            await tick();
            const ignored = !a[key('_periphTypeCatalog')] && el('touchBuzzerDurationMs').value === '30';
            loads[1](catalog(descriptor));
            await tick();
            const restored = el('touchBuzzerDurationMs').value === '73' && el('driver').value === 'st7701';
            a[key('_loadPeripheralHardwareCapabilities')]();
            a[key('_periphFormSession')] = null;
            loads[2](catalog(descriptor));
            await tick();
            const closed = !a[key('_periphTypeCatalog')] && loads.length === 3 &&
                expired.length === 2 && expired.every(url => url === '/api/peripherals/types');
            a[key('_periphFormSession')] = {};
            a[key('_periphTypeCatalog')] = [descriptor];
            a[key('_runPeripheralPreflight')] = async data => { request = data; return false; };
            return { writes, updates, callbacks: callbacks.length, unchanged, ignored, restored, closed };
        }
        descriptor.driverOptions.pop();
        render({ backend: 'rgb', driver: 'rgb565', pins });
        const unavailable = await save();
        // A dedicated board can omit fixed controls. Only its advertised wiring may supply them.
        el('rgb-inputs').replaceChildren();
        descriptor.driverOptions = [{ ...descriptor.driverOptions[2], rgbInitProfile: 'osptek_395_st7701s' }];
        descriptor.touchOptions = [{ backend: 'none' }, { backend: 'ft6336u' }];
        render({ touchBackend: 'ft6336u', rgbFrequency: 16000000 });
        el('rgbData0').remove();
        el('rgbPclk').value = '0';
        const fixed = await save();
        render(st);
        const wrongBoard = await save();
        el('driver').remove();
        error = null;
        render({ touchBackend: 'ft6336u' });
        const missingDriver = [error, await save()];
        return { small, large, floors, slowSmall, slowLarge, noTouch, badSpeed, badWidth, invalid, repaired,
            explicitSpeed, local, muted, kept, reset, spiReset, back, mismatch, badTouch, nextDuration, asyncChecks, fixed, wrongBoard, missingDriver,
            noCst, noCommands, missing, direct, staleSpeed, savedSpeed, restored, commandSpeed, spiAgain, unavailable };
    }, { map, descriptor });
    await page.close();
    assert.equal(result.small.touchBackend, 'cst816d');
    assert.equal(result.small.touchSda, 7);
    assert.equal(result.small.touchScl, 8);
    assert.equal(result.large.width, 320);
    assert.equal(result.large.height, 480);
    assert.equal(result.large.spiFrequency, 10000000);
    assert.deepEqual(result.floors, ['4000000', '8000000', '1000000']);
    assert.match(result.slowSmall, /4000000/);
    assert.match(result.slowLarge, /8000000/);
    assert.equal(result.noTouch.spiFrequency, 1000000);
    assert.equal(result.noTouch.touchBackend, 'none');
    assert.match(result.badSpeed, /SPI/);
    assert.match(result.badWidth, /分辨率/);
    assert.ok(result.noCst && result.noCommands);
    assert.match(result.missing, /D0-D15/);
    assert.equal(result.invalid.length, 12);
    for (const reason of result.invalid) assert.match(reason, /D0-D15|RGB 参数无效/);
    assert.deepEqual(result.repaired, result.direct);
    assert.equal(result.direct.rgbData0, 0);
    assert.match(result.explicitSpeed, /SPI/);
    assert.ok(result.local);
    assert.deepEqual([result.muted.touchBackend, result.muted.touchSda, result.muted.touchBuzzerDurationMs], ['none', -1, 73]);
    const kept = result.kept;
    assert.deepEqual([kept.id, kept.touchBackend, kept.touchSda, kept.backlight, kept.touchBuzzerDurationMs,
        kept.rgbFrequency, kept.hsyncBackPorch, kept.controlBuzzerMask], ['same-panel', 'gt911', 39, 26, 73, 14000000, 52, 64]);
    assert.deepEqual(result.reset, ['none', '0', '-1', '18000000', true]);
    assert.deepEqual(result.spiReset, ['320', false, '12000000', true]);
    assert.deepEqual(result.back, ['st7701_type1', '50', '30']);
    assert.match(result.mismatch, /不支持/);
    assert.match(result.badTouch, /不支持/);
    assert.equal(result.nextDuration, '30');
    assert.deepEqual(result.asyncChecks, { writes: 0, updates: 0, callbacks: 3, unchanged: true,
        ignored: true, restored: true, closed: true });
    const d = result.direct;
    assert.equal(d.spiFrequency, 40000000);
    assert.equal(result.staleSpeed.spiFrequency, 40000000);
    assert.equal(result.savedSpeed.spiFrequency, 10000000);
    assert.deepEqual([d.width, d.height, d.rotation, d.touchBackend, d.touchSda, d.touchScl], [800, 480, 3, 'gt911', 39, 40]);
    assert.deepEqual([d.mosi, d.sclk, d.cs, d.dc, d.controlBackend, d.rgbInitProfile], [-1, -1, -1, -1, 'none', 'rgb_800x480']);
    assert.deepEqual([d.rgbFrequency, d.hsyncPulseWidth, d.hsyncBackPorch, d.hsyncFrontPorch,
        d.vsyncPulseWidth, d.vsyncBackPorch, d.vsyncFrontPorch, d.pclkActiveNeg], [18000000, 1, 40, 20, 1, 10, 5, true]);
    assert.deepEqual(result.restored, ['480', 'st7701_type1', '12000000', false]);
    assert.match(result.commandSpeed, /SPI/);
    assert.equal(result.spiAgain[0], false);
    assert.match(result.spiAgain[1], /SPI/);
    assert.match(result.unavailable, /不支持/);
    assert.deepEqual([result.fixed.rgbData0, result.fixed.rgbPclk, result.fixed.rgbFrequency, result.fixed.controlBackend],
        [0, 48, 16000000, 'pca9557']);
    assert.match(result.wrongBoard, /不支持/);
    for (const message of result.missingDriver) assert.match(message, /不支持/);
}

(async () => {
    checkMcp();
    const source = read('modules/runtime/peripheral-save.js');
    const minifier = createPrivateRuntimeMinifier();
    const render = flags => minifier.minify('peripheral-save.js', source, flags);
    for (const flags of [{}, { screenPanel: true }, { rgb800: true }])
        assert.doesNotMatch(render(flags), /rgb_800x480/);
    const full = render({ screenPanel: true, rgb800: true });
    assert.match(full, /rgb_800x480/);
    const browser = await chromium.launch();
    try {
        const modal = read('modules/runtime/peripherals.js');
        await exercise(browser, [modal, source], {}, 390);
        await exercise(browser, [minifier.minify('peripherals.js', modal, { screenPanel: true, rgb800: true }), full], MAPPING, 1440);
    } finally { await browser.close(); }
    console.log('Screen profiles OK (source, minified, trimmed and MCP)');
})().catch(error => { console.error(error); process.exitCode = 1; });
