// Run independently of firmware builds and the normal device Playwright configuration.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { test } from 'node:test';
import { chromium } from 'playwright';
import { simulatedTransport } from '../unit/device_scheme_simulator.mjs';

const origin = 'https://scheme.invalid';
const files = new Map(['scripts/device-scheme.mjs', 'scripts/device-scheme-session.mjs',
    'scripts/device-scheme-review.mjs', 'web-src/modules/ai/ai-mcp-tools.js'].map(file =>
    [origin + '/' + file, readFileSync(new URL('../../' + file, import.meta.url), 'utf8')]));

for (const width of [1280, 390]) {
    test('paired review, cancellation and receipt at ' + width, async t => {
        const browser = await chromium.launch();
        t.after(() => browser.close());
        const page = await browser.newPage({ viewport: { width, height: 800 }, serviceWorkers: 'block' });
        page.setDefaultTimeout(5000);
        const { mock, window: transport } = simulatedTransport();
        const errors = [];
        page.on('pageerror', error => errors.push(error.name));
        await page.route('**/*', async route => {
            const request = route.request();
            const url = request.url();
            if (url === origin + '/') return route.fulfill({ contentType: 'text/html',
                body: '<meta charset="utf-8"><main></main><script src="/web-src/modules/ai/ai-mcp-tools.js"></script>' });
            if (files.has(url)) return route.fulfill({ contentType: 'text/javascript', body: files.get(url) });
            if (url !== origin + '/mcp' || request.method() !== 'POST') return route.abort();
            const result = await transport.fetch(url, { body: request.postData() });
            return route.fulfill({ status: result.status, headers: Object.fromEntries(result.headers),
                body: await result.text() });
        });
        await page.goto(origin + '/');
        await page.evaluate(async ({ target, scheme, scope }) => {
            const { mountSchemeReview } = await import('/scripts/device-scheme-review.mjs');
            const root = document.querySelector('main');
            const tools = window.FastBeeAiMcpTools;
            const options = {
                target, scheme, access: () => scope,
                bind(handler) {
                    tools.configure({ cloudBase: location.origin, deviceId: target.id, oauthToken: crypto.randomUUID(),
                        getBaseRevision: () => target.revision, confirm: handler });
                    return tools;
                }
            };
            const old = structuredClone(target);
            delete old.mcp;
            if (mountSchemeReview(root, { ...options, target: old }) || root.childElementCount) throw Error('legacy');
            const partial = structuredClone(target);
            delete partial.inventory;
            if (mountSchemeReview(root, { ...options, target: partial }) || root.childElementCount) {
                throw Error('missing inventory');
            }
            if (mountSchemeReview(root, { ...options, access: () => ({ ...scope, active: 'yes' }) }) ||
                root.childElementCount) throw Error('invalid host authorization');
            if (mountSchemeReview(root, { ...options, access: () => ({ ...scope, kind: 'enterprise' }) })) {
                throw Error('unexpected enterprise review');
            }
            window.closeReview = mountSchemeReview(root, { ...options, scheme: {
                schemaVersion: 1, version: 1, targets: ['edge'], review: {}
            } });
            window.showOriginal = () => {
                window.closeReview();
                window.closeReview = mountSchemeReview(root, options);
            };
        }, { target: mock.target, scheme: mock.doc, scope: mock.scope });
        const click = name => page.getByRole('button', { name, exact: true }).click();
        await click('预检本机方案');
        await page.getByText(/请升级适配器/).waitFor();
        assert.deepEqual(mock.calls, []);
        assert.equal(mock.saves, 0);
        await page.evaluate(() => window.showOriginal());
        await click('预检本机方案');
        await click('复核变更');
        await click('已核对本机绑定');
        await page.getByRole('button', { name: '确认保存到此设备' }).waitFor();
        assert.equal(mock.saves, 0);
        assert.match(await page.locator('main').innerText(), /local_bus.*69/);
        assert.equal(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth), true);
        await page.evaluate(() => [...document.querySelectorAll('button')].at(-1).click());
        assert.equal(mock.saves, 0);
        if (width === 390) {
            await click('取消');
            await page.getByText(/复核已停止/).waitFor();
            assert.equal(mock.saves, 0);
        } else {
            await click('确认保存到此设备');
            await page.getByText(/两项停用配置均已保存并回读/).waitFor();
            assert.equal(mock.saves, 1);
            assert.equal(mock.reads, 1);
            assert.equal(mock.stored.periphExec.rules[0].enabled, false);
            assert.match(await page.locator('main').innerText(), /cloud-1/);
        }
        await page.evaluate(() => window.closeReview());
        assert.equal(await page.locator('main > *').count(), 0);
        assert.deepEqual(errors, []);
    });
}
