import {test} from 'node:test';
import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {screenSource} from '../../scripts/export-screen-editor.mjs';

const fixture = JSON.parse(readFileSync(new URL('../fixtures/screen/ai-design-v1.json', import.meta.url)));
test('shared greenhouse model round trips without a device page',async () => {
    const src = screenSource();
    const {panelRuntime} = await import('data:text/javascript;base64,' + Buffer.from(src).toString('base64'));
    const a = panelRuntime({}, {}, String), b = panelRuntime({}, {}, String);
    const h = a._screenPanelModelHelpers;
    assert.notEqual(h,b._screenPanelModelHelpers);
    const wire = h.sanitizeConfig(h.normalizeConfig(fixture.existing),fixture.choices);
    assert.equal(wire.pages[0].cards[1].pageId, 'detail');
    assert.equal(wire.pages[1].cards[0].bindingFingerprint,'AABBCCDD');
    assert.equal(wire.pages[0].cards[0].highAt,30);
    assert.deepEqual(h.sanitizeConfig(h.normalizeConfig(wire),fixture.choices),wire);
    assert.doesNotMatch(src, /apiPost|apiGet|localStorage|fetch\(|\/api\//);
});

test('embedded page ordering preserves a compact dock independently of page order', async () => {
    const {screenPackage} = await import('../../scripts/export-screen-editor.mjs');
    const assets = screenPackage();
    const url = code => 'data:text/javascript;base64,' + Buffer.from(code).toString('base64');
    const {designScreen} = await import(url(assets['embedded.mjs'].replace('./runtime.mjs', url(assets['runtime.mjs']))));
    const {existing, choices, capabilities, display} = structuredClone(fixture);
    capabilities.compactNavigation = true;
    const order = existing.pages.map(page => page.id).reverse();
    const target = existing.settings.homePageId;
    existing.settings.compactNavigation = true;
    existing.settings.bottomNavPageIds = [target];
    const next = designScreen({choices, capabilities, displays:[display]}, existing,
        {page:target, locked:[], cards:[]}, 'screen', {action:'reorder', order});
    assert.deepEqual(next.pages.map(page => page.id), order);
    assert.deepEqual(next.settings.bottomNavPageIds, [target]);
    assert.equal(next.settings.compactNavigation, true);
});

test('embedded assets are static and contain no hardware credentials or local storage', async () => {
    const {screenPackage} = await import('../../scripts/export-screen-editor.mjs');
    for(const src of Object.values(screenPackage())) {
        assert.ok(!/apiPost|apiGet|localStorage|fetch\(|\/api\/|type="password"|<script|<link/.test(src));
    }
});

test('layout and color ids come from the editor catalog', async () => {
    const {panelRuntime} = await import('data:text/javascript;base64,'+Buffer.from(screenSource()).toString('base64'));
    const {layouts,swatches} = panelRuntime({}, {}, String)._screenPanelModelHelpers.designCatalog;
    assert.deepEqual(Object.keys(layouts),['ocean','home','forest']);
    assert.equal(Object.keys(swatches).length,7);
    assert.equal(swatches.ocean[0],'深蓝科技');
});
