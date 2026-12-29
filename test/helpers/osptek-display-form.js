/** Offline browser regression for the dedicated OSPTEK display form. */
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const { chromium } = require('../browser/node_modules/playwright');

async function main() {
    const browser = await chromium.launch({ headless: true });
    try {
        const page = await browser.newPage({ viewport: { width: 390, height: 844 } });
        const root = path.resolve(__dirname, '../../web-src');
        await page.setContent(fs.readFileSync(path.join(root, 'pages/peripheral-modals.html'), 'utf8'));
        await page.evaluate(() => {
            window.AppState = { registerModule(_, methods) { Object.assign(this, methods); } };
            window.escapeHtml = String;
        });
        for (const file of ['peripherals.js', 'peripheral-save.js']) {
            await page.addScriptTag({ path: path.join(root, 'modules/runtime', file) });
        }
        const saved = await page.evaluate(async () => {
            const app = window.AppState;
            const el = id => document.getElementById(id);
            const descriptor = {
                driverOptions: [{ backend: 'rgb', driver: 'st7701', rgbInitProfile: 'osptek_395_st7701s' }],
                touchOptions: [{ backend: 'none' }, { backend: 'ft6336u' }],
                configLimits: { i2cFrequencies: [100000] }
            };
            const records = [];
            Object.assign(app, {
                guardDeveloperModeAction: () => true,
                currentPage: 'peripheral',
                _periphFormSession: {},
                _getPeripheralTypeDescriptor: () => descriptor,
                _isPeripheralTypeAvailable: () => true,
                _updatePeripheralTypeAvailability() {},
                showInlineError(_, message) { throw new Error(message); },
                clearInlineError() {},
                _runPeripheralPreflight(data) { records.push(data); return false; }
            });
            el('peripheral-type-input').replaceChildren(new Option('Display', '56'));
            el('peripheral-name-input').value = 'Panel';
            app._updateDisplayFields();
            await app.savePeripheralConfig();
            el('display-rgbFrequency').value = '21000000';
            el('display-touch-backend').value = 'none';
            app._updateDisplayFields();
            await app.savePeripheralConfig();
            app._updateDisplayFields({ touchBackend: 'none', rotation: 2, rgbFrequency: 16000000 });
            el('display-touch-backend').value = 'ft6336u';
            app._updateDisplayFields();
            await app.savePeripheralConfig();
            return {
                records,
                locked: ['rgbData0', 'controlCsMask', 'controlBackend', 'mosi', 'i2c-frequency']
                    .every(key => el('display-' + key).disabled),
                options: Array.from(el('display-touch-backend').options, opt => opt.value)
            };
        });
        assert.equal(saved.locked, true);
        assert.deepEqual(saved.options, ['none', 'ft6336u']);
        assert.deepEqual(saved.records.map(d => [d.touchBackend, d.touchSda, d.touchScl, d.rgbFrequency]), [
            ['ft6336u', 5, 4, 12000000], ['none', -1, -1, 21000000], ['ft6336u', 5, 4, 16000000]
        ]);
        assert.equal(saved.records[2].rotation, 2);
        for (const form of saved.records) {
            assert.deepEqual([form.displayBackend, form.displayDriver, form.rgbInitProfile, form.controlBackend],
                ['rgb', 'st7701', 'osptek_395_st7701s', 'pca9557']);
            assert.deepEqual([form.width, form.height, form.cs, form.controlAddress, form.controlCsMask,
                form.controlBacklightMask, form.controlSda, form.controlScl, form.i2cFrequency],
                [480, 480, -1, 25, 128, 64, 5, 4, 100000]);
            assert.deepEqual(Array.from({ length: 16 }, (_, i) => form['rgbData' + i]),
                [0, 12, 11, 10, 9, 46, 3, 20, 19, 8, 18, 17, 16, 15, 7, 6]);
        }
        console.log('PASS: OSPTEK preset, fixed wiring, touch off/on, clock and rotation');
        const xpt = await page.evaluate(async () => {
            const app = window.AppState, el = id => document.getElementById(id);
            const descriptor = {
                driverOptions: [{ backend: 'spi_tft', driver: 'ili9341' }],
                touchOptions: [{ backend: 'none' }, { backend: 'gt911' },
                    { backend: 'xpt2046', displayBackend: 'spi_tft', requiresCalibration: true }]
            };
            const records = [], errors = [];
            Object.assign(app, {
                _periphFormSession: {},
                _getPeripheralTypeDescriptor: () => descriptor,
                showInlineError(_, message) { errors.push(message); },
                _runPeripheralPreflight(data) { records.push(data); return false; }
            });
            const params = {
                backend: 'spi_tft', driver: 'ili9341', touchBackend: 'xpt2046',
                width: 240, height: 320, rotation: 1,
                pins: { mosi: 1, sclk: 2, cs: 3, dc: 4, rst: -1, backlight: -1,
                    touchCs: 5, touchMiso: 6, touchInt: 7 },
                touchSwapXY: 0, touchXMin: 3700, touchXMax: 250, touchYMin: 220, touchYMax: 3850
            };
            app._updateDisplayFields(params);
            if (el('display-xpt-fields').classList.contains('is-hidden') || !el('display-touch-sda').disabled)
                throw new Error('wrong transport controls');
            await app.savePeripheralConfig();
            for (const [key, invalid] of [['touchXMax', 3600], ['touchCs', 3], ['touchSwapXY', ''], ['touchMiso', '']]) {
                el('display-xpt-' + key).value = invalid;
                await app.savePeripheralConfig();
                app._updateDisplayFields(params);
            }
            el('display-touch-backend').value = 'none';
            app._updateDisplayFields();
            await app.savePeripheralConfig();
            app._periphFormSession = {};
            app._updateDisplayFields();
            el('display-touch-backend').value = 'xpt2046';
            app._updateDisplayFields();
            const blank = el('display-xpt-touchXMin').value;
            descriptor.touchOptions.pop();
            app._updateDisplayFields();
            return { blank, records, errors, disabled: !el('display-touch-backend').querySelector('[value="xpt2046"]') };
        });
        assert.equal(xpt.errors.length, 4);
        assert.equal(xpt.records.length, 2);
        assert.deepEqual(['touchBackend','touchCs','touchMiso','touchInt','touchSda','touchScl','touchSwapXY',
            'touchXMin','touchXMax','touchYMin','touchYMax'].map(key => xpt.records[0][key]),
            ['xpt2046', 5, 6, 7, -1, -1, 0, 3700, 250, 220, 3850]);
        assert.equal(xpt.records[1].touchCs, undefined);
        assert.equal(xpt.blank, '');
        assert.equal(xpt.disabled, true);
        console.log('PASS: XPT2046 calibration, incompatible pins, feature and session boundaries');
        await page.setContent(fs.readFileSync(path.join(root, 'pages/features.html'), 'utf8'));
        await page.evaluate(() => {
            window.AppState = {
                registerModule(_, methods) { Object.assign(this, methods); },
                isDeveloperModeEnabled: () => true,
                onPageHide(_, fn) { this.hide = fn; }
            };
        });
        await page.addScriptTag({ path: path.join(root, 'modules/runtime/feature-config.js') });
        const actions = await page.evaluate(async () => {
            const log = [], app = window.AppState;
            app.renderFeatureList = app.updateRamMonitor = () => {};
            const audio = {key: 'audio', compiled: false};
            window.apiGet = async () => ({success: true, data: {features: [audio]}});
            const panel = document.querySelector('#feature-audio');
            const message = panel.querySelector('#audio-message');
            const reply = {success: true, data: {volume: 40, state: 'idle', enabled: true}};
            let delayed;
            window.apiPost = async (url, data) => {
                if (url !== '/api/features/audio' || Object.keys(data).length !== 1) throw Error('route');
                log.push(data.command);
                if (data.command === 'tone') throw Error('offline');
                if (data.command === 'stop') return new Promise(resolve => { delayed = resolve; });
                return reply;
            };
            await app.loadFeatureStatus();
            if (!panel.classList.contains('fb-hidden') || log.length) throw Error('unexpected audio');
            audio.compiled = true;
            await app.loadFeatureStatus();
            const tick = () => new Promise(resolve => setTimeout(resolve, 0));
            await tick();
            if (panel.classList.contains('fb-hidden')) throw Error('missing audio');
            const volume = panel.querySelector('#audio-volume');
            if (volume.value !== '40') throw Error('volume');
            volume.value = 25;
            volume.dispatchEvent(new Event('change'));
            await tick();
            panel.querySelector('[data-audio=tone]').click();
            await tick();
            if (!message.textContent.includes('未确认')) throw Error('missing error');
            panel.querySelector('[data-audio=stop]').click();
            app.hide();
            message.textContent = 'left';
            delayed(reply);
            await tick();
            if (message.textContent !== 'left') throw Error('stale audio response');
            return log;
        });
        assert.deepEqual(actions, ['status', 'volume=25', 'tone', 'stop']);
        console.log('PASS: audio capability, volume, failure, stop and page exit');
    } finally {
        await browser.close();
    }
}
main().catch(error => { console.error(error); process.exitCode = 1; });
