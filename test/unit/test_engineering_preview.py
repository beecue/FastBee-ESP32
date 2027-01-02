"""Exercise the actual current-loop panel offline, without connecting a board."""
from pathlib import Path
import subprocess
import unittest


ROOT = Path(__file__).resolve().parents[2]
PROBE = r"""
const assert = require('node:assert/strict');
const {chromium} = require('./test/browser/node_modules/playwright');
(async () => {
    const browser = await chromium.launch({headless:true});
    try {
        const page = await browser.newPage({viewport:{width:360,height:740}});
        const errors = [];
        page.on('pageerror', error => errors.push(String(error)));
        page.on('request', request => errors.push(request.method()));
        await page.route('**/*', route => route.abort());
        await page.setContent('<main></main>');
        await page.evaluate(() => {
            window.escapeHtml = String;
            window.AppState = {
                registerModule(name, methods) { Object.assign(this, methods); },
                _getPeriphExecBlock() { return document.querySelector('main'); },
                _hiddenClass(show) { return show ? '' : ' is-hidden'; },
                _setSectionVisible(el, visible) { if (el) el.hidden = !visible; }
            };
        });
        await page.addScriptTag({path:'web-src/modules/runtime/periph-exec-sensor.js'});
        await page.evaluate(() => {
            const block = AppState._getPeriphExecBlock();
            const actionValue = JSON.stringify({sensorCategory:'current_loop', decimalPlaces:1});
            block.innerHTML = AppState._buildPeriphExecSensorPanel({actionValue});
            const category = block.querySelector('.pe-sensor-category');
            category.onchange = () => AppState.onSensorCategoryChange(category, 0, true);
            category.onchange();
            window.collect = () => {
                const action = {};
                AppState._collectPeriphExecSensorAction(block, action);
                return action.actionValue;
            };
        });
        const preview = page.locator('.pe-engineering-preview');
        const sample = page.locator('.pe-engineering-sample');
        const fill = (field, value) => page.fill('.pe-sensor-' + field, value);
        assert.match(await preview.textContent(), /12 mA → 12\.0 mA/);
        await page.check('.pe-sensor-loop-map');
        await fill('unit', 'kPa');
        assert.match(await preview.textContent(), /4 mA → 0\.0 kPa · 12 mA → 50\.0 kPa · 20 mA → 100\.0 kPa/);
        const saved = await page.evaluate(() => collect());
        await sample.fill('3');
        assert.match(await preview.textContent(), /3 mA → 0\.0 kPa（限幅）/);
        await sample.fill('21.1');
        assert.match(await preview.textContent(), /超出容差/);
        await sample.fill('21.000002');
        assert.match(await preview.textContent(), /21\.000002 mA → 超出容差/);
        await sample.fill('bad');
        assert.match(await preview.textContent(), /试算电流无效/);
        assert.equal(await page.evaluate(() => collect()), saved);
        await sample.fill('');
        await fill('loop-eng-min', '200');
        await fill('scale', '2');
        await fill('offset', '-1');
        await fill('loop-min', '0');
        assert.match(await preview.textContent(), /0 mA → 399\.0 kPa · 10 mA → 299\.0 kPa · 20 mA → 199\.0 kPa/);
        for (const [name, bad, good] of [['loop-max','0','20'], ['loop-eng-min','100','200'],
                                        ['loop-gain','0','1'], ['scale','','2'], ['decimals','7','1']]) {
            await fill(name, bad);
            assert.doesNotMatch(await preview.textContent(), /→|NaN|Infinity/);
            await fill(name, good);
        }
        await fill('extra-json', '{"scaleFactor":3}');
        assert.match(await preview.textContent(), /暂不预览/);
        await fill('extra-json', '');
        await fill('unit', '<b>X</b>');
        assert.equal(await preview.locator('b').count(), 0);
        await page.selectOption('.pe-sensor-category', 'analog');
        assert.equal(await preview.isVisible(), false);
        await page.selectOption('.pe-sensor-category', 'current_loop');
        assert.match(await preview.textContent(), /299\.0 <b>X<\/b>/);
        assert.deepEqual(errors, []);
    } finally { await browser.close(); }
})().catch(error => { console.error(error); process.exitCode = 1; });
"""


class EngineeringPreviewTests(unittest.TestCase):
    def test_current_loop_preview_and_unchanged_serialization(self):
        result = subprocess.run(['node', '-e', PROBE], cwd=ROOT, capture_output=True,
                                text=True, encoding='utf-8', timeout=60)
        self.assertEqual(0, result.returncode, result.stdout + result.stderr)


if __name__ == '__main__':
    unittest.main()
