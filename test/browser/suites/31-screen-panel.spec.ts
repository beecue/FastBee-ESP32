import { env, expect, ensureNavigationOpen, test as baseTest } from '../fixtures/base.fixture';
import { readFileSync } from 'node:fs';
import path from 'node:path';
import type { Page } from '@playwright/test';

const test = baseTest.extend<{ offlinePanelGuard: void }>({
  offlinePanelGuard: [async ({ baseURL }, use) => {
    const target = new URL(baseURL || env.baseURL);
    expect(['127.0.0.1', '127.0.0.2', 'localhost', '[::1]'], 'Panel fixtures must not mutate a real device').toContain(target.hostname);
    expect(new URL(env.baseURL).origin).toBe(target.origin);
    await use();
  }, { auto: true }],
});

async function resetPanel(page: Page): Promise<void> {
  expect(['127.0.0.1', '127.0.0.2', 'localhost', '[::1]']).toContain(new URL(page.url()).hostname);
  const response = await page.request.post('/api/test/smart-panel-reset');
  expect(response.ok()).toBeTruthy();
}

async function openPanel(page: Page): Promise<void> {
  if (process.env.FASTBEE_PANEL_SOURCE === '1') {
    const root = path.resolve(__dirname, '../../..');
    const assets = {
      'pages/screen-panel.html': 'web-src/pages/screen-panel.html',
      'css/screen-panel.css': 'web-src/css/screen-panel.css',
      'js/modules/screen-panel.js': 'web-src/modules/runtime/screen-panel.js',
      'js/modules/screen-panel-model.js': 'web-src/modules/runtime/screen-panel-model.js',
      'js/modules/screen-panel-geometry.js': 'web-src/modules/runtime/screen-panel-geometry.js',
      'js/modules/screen-panel-style.js': 'web-src/modules/runtime/screen-panel-style.js',
    };
    for (const [url, file] of Object.entries(assets)) await page.route('**/' + url + '*', route => route.fulfill({ body: readFileSync(path.join(root, file)), contentType: file.endsWith('.js') ? 'application/javascript' : file.endsWith('.css') ? 'text/css' : 'text/html' }));
  }
  await page.evaluate(() => { Object.keys(localStorage).filter(key => key.startsWith('fastbee.screenPanel.draft.')).forEach(key => localStorage.removeItem(key)); });
  await page.waitForFunction(() => Boolean((window as unknown as { AppState?: unknown }).AppState));
  await page.waitForFunction(() => (window as unknown as {
    AppState?: { _featureStatusReady?: boolean };
  }).AppState?._featureStatusReady === true);
  await ensureNavigationOpen(page);
  await expect(page.locator('.menu-item[data-page="screen-panel"]')).toBeVisible();
  await page.evaluate(async () => {
    await (window as unknown as {
      AppState: { changePage: (name: string) => Promise<void> };
    }).AppState.changePage('screen-panel');
  });
  await page.locator('#screen-panel-page.active').waitFor({ state: 'visible' });
  await page.waitForFunction(() => (window as unknown as {
    AppState?: { _spModel?: { loaded?: boolean } };
  }).AppState?._spModel?.loaded === true);
}

async function openEditor(page: Page): Promise<void> {
  await expect(page.locator('#sp-preview, #sp-tab-config, #sp-tab-preview')).toHaveCount(0);
  await expect(page.locator('#sp-editor-canvas')).toBeVisible();
}

async function smartState(page: Page): Promise<Record<string, any>> {
  const response = await page.request.get('/api/test/smart-panel-state', { maxRetries: 1 });
  expect(response.ok()).toBeTruthy();
  return (await response.json()).data;
}

async function changeSavedPanel(page: Page): Promise<void> {
  const state = await smartState(page);
  const config = structuredClone(state.screenPanelConfig);
  config.pages[0].title = 'Changed on device';
  const response = await page.request.post('/api/screen-panel/config', {
    data: { expectedRevision: state.screenPanelRevision, config },
  });
  expect(response.ok()).toBeTruthy();
}

async function generateThreeScreens(page: Page): Promise<void> {
  await openEditor(page);
  await page.locator('#sp-generate-three-screen').click();
  await expect(page.locator('#sp-page-tabs .sp-page-tab')).toHaveCount(5);
}


async function savePanel(page: Page): Promise<void> {
  await page.locator('#sp-save-config').click();
  await expect(page.locator('#sp-dirty-state')).toHaveText('已保存');
}
async function selectComponent(page: Page, pageId: string, kind: string): Promise<void> {
  await openEditor(page);
  await page.locator(`#sp-page-tabs [data-page-id="${pageId}"]`).click();
  await page.locator(`#sp-editor-canvas [data-kind="${kind}"]`).first().click();
}

async function expectDraftOnly(page: Page): Promise<void> {
  const counts = (await smartState(page)).requestCounts;
  const mutations = Object.keys(counts).filter(key => /^(POST|PUT|PATCH|DELETE) /.test(key)
    && key !== 'POST /api/batch' && !key.startsWith('POST /api/auth/') && !key.startsWith('POST /api/test/') && counts[key] > 0);
  expect(mutations, 'Editor interactions must not save or actuate without an explicit command').toEqual([]);
}

test.describe('Device screen offline workflow', () => {
  test('WEB-PANEL-ORDER-006: compact footer pins pages, reorders independently and retains the desktop on save', async ({ authPage: page }) => {
    await page.setViewportSize({ width: 1440, height: 960 });
    await resetPanel(page);
    const ids = ['apps', 'health', 'display', 'media', 'voice'];
    const photo = 'A'.repeat(8448);
    const icons = ids.slice(1).map((pageId, i) => ({
      id: 'link-' + pageId, title: pageId, kind: 'page-link', visualType: 'navigation', pageId,
      rect: { x: 16 + 232 * (i % 2), y: 16 + 192 * Math.floor(i / 2), w: 208, h: 160 },
    }));
    const config = { schemaVersion: 1, settings: { homePageId: 'apps', bottomNavPageIds: ids },
      pages: ids.map((id, i) => ({ id, title: id, layoutMode: 'canvas', cards: i ? [] : icons, ...(i ? {} : { photo }) })) };
    const initial = await smartState(page);
    const seeded = await page.request.post('/api/screen-panel/config', {
      data: { expectedRevision: initial.screenPanelRevision, config },
    });
    expect(seeded.ok()).toBeTruthy();
    await page.route('**/api/screen-panel/state*', async route => {
      const response = await route.fetch(), body = await response.json();
      body.data.capabilities = { ...body.data.capabilities, compactNavigation: true, palette: true, photo: true, photoWidth: 144 };
      await route.fulfill({ response, json: body });
    });
    await openPanel(page);
    const canvas = page.locator('#sp-editor-canvas'), footer = canvas.locator('.sp-device-footer');
    const nav = footer.locator('button');
    const tab = (id: string) => page.locator('#sp-page-tabs [data-page-id="' + id + '"]');
    const pin = (id: string) => footer.locator('[data-sp-pin="' + id + '"]');
    const fixed = page.locator('#sp-bottom-nav');
    await expect(nav).toHaveText(ids);
    await expect(canvas.locator('canvas.sp-photo')).toHaveAttribute('width', '144');
    await page.locator('#sp-global-settings').click();
    await page.locator('#sp-nav-compact').click();
    await expect(nav).toHaveText(['apps', '更多']);
    await expect(fixed.locator('option:checked')).toHaveText(['apps']);
    await expect(canvas.locator('[data-kind="page-link"]')).toHaveCount(4);
    await page.locator('#sp-undo').click();
    await expect(nav).toHaveText(ids);
    await page.locator('#sp-redo').click();
    await tab('media').dragTo(nav.last());
    await expect(nav).toHaveText(['apps', 'media', '更多']);
    await tab('voice').dragTo(nav.last());
    await pin('voice').dragTo(pin('media'));
    await expect(nav).toHaveText(['apps', 'voice', 'media', '更多']);
    await expect(tab('apps')).toHaveClass(/is-active/);
    await tab('display').dragTo(tab('health'));
    await expect(nav).toHaveText(['apps', 'voice', 'media', '更多']);
    await expect(fixed.locator('[value="apps"]')).toBeDisabled();
    await fixed.selectOption(['health', 'voice', 'media']);
    await pin('health').dragTo(pin('media'));
    await expect(nav).toHaveText(['apps', 'voice', 'health', 'media', '更多']);
    await fixed.selectOption(['voice', 'media']);
    await expect(nav).toHaveText(['apps', 'voice', 'media', '更多']);
    expect((await smartState(page)).screenPanelRevision).toBe(initial.screenPanelRevision + 1);
    await savePanel(page);
    const saved = (await smartState(page)).screenPanelConfig;
    expect(saved.settings).toMatchObject({ compactNavigation: true, bottomNavPageIds: ['apps', 'voice', 'media'] });
    expect(saved.pages.map((p: any) => p.id)).toEqual(['apps', 'display', 'health', 'media', 'voice']);
    expect(saved.pages[0].cards.map((c: any) => c.pageId)).toEqual(ids.slice(1));
    expect(saved.pages[0].photo).toBe(photo);
    await page.reload();
    await openPanel(page);
    await expect(nav).toHaveText(['apps', 'voice', 'media', '更多']);
    await nav.last().click();
    await expect(canvas.locator('.sp-nav-more button')).toHaveCount(5);
    await canvas.locator('.sp-nav-more [data-sp-editor-page="health"]').click();
    await expect(nav.last()).toHaveAttribute('aria-current', 'page');
    await page.locator('#sp-global-settings').click();
    await page.getByRole('button', { name: '恢复自动', exact: true }).click();
    await expect(page.locator('#sp-bottom-nav')).toBeVisible();
    await expect(nav).toHaveCount(5);
    await savePanel(page);
    const state = await smartState(page);
    expect(state.screenPanelConfig.settings).not.toHaveProperty('compactNavigation');
    expect(state.requestCounts['POST /api/screen-panel/execute'] || 0).toBe(0);
  });

  test('WEB-PANEL-ORDER-001: page drag keeps home and selection, supports undo and persists', async ({ authPage: page }, testInfo) => {
    await resetPanel(page); await openPanel(page); await generateThreeScreens(page);
    const before = await page.evaluate(() => {
      const m = (window as any).AppState._spModel;
      return { ids: m.config.pages.map((p: any) => p.id), home: m.config.settings.homePageId,
        selected: document.querySelector('#sp-page-tabs .is-active')?.getAttribute('data-page-id') };
    });
    const source = page.locator('#sp-page-tabs [data-page-id="' + before.ids[0] + '"]');
    const target = page.locator('#sp-page-tabs [data-page-id="' + before.ids[2] + '"]');
    await source.dragTo(target);
    const expected = before.ids.slice(); expected.splice(2, 0, expected.splice(0, 1)[0]);
    await expect.poll(() => page.evaluate(() => (window as any).AppState._spModel.config.pages.map((p: any) => p.id))).toEqual(expected);
    await expectDraftOnly(page);
    await page.locator('#sp-undo').click();
    await expect.poll(() => page.evaluate(() => (window as any).AppState._spModel.config.pages.map((p: any) => p.id))).toEqual(before.ids);
    await page.locator('#sp-redo').click();
    await expect(page.locator('#sp-page-tabs .is-active')).toHaveAttribute('data-page-id', before.selected!);
    await savePanel(page);
    const saved = (await smartState(page)).screenPanelConfig;
    expect(saved.pages.map((p: any) => p.id)).toEqual(expected);
    expect(saved.settings.homePageId).toBe(before.home);
    await page.reload(); await openPanel(page);
    expect(await page.locator('#sp-page-tabs .sp-page-tab').evaluateAll(nodes => nodes.map(n => (n as HTMLElement).dataset.pageId))).toEqual(expected);
    expect((await smartState(page)).requestCounts['POST /api/screen-panel/execute'] || 0).toBe(0);
    await page.screenshot({ path: testInfo.outputPath('page-order-desktop.png') });
  });

  test('WEB-PANEL-ORDER-002: template component drag repacks without changing bindings or executing', async ({ authPage: page }) => {
    await resetPanel(page); await openPanel(page); await generateThreeScreens(page);
    await page.locator('#sp-page-tabs [data-page-id="system"]').click();
    const original = await page.evaluate(() => structuredClone((window as any).AppState._spModel.config.pages.find((p: any) => p.id === 'system').cards));
    const from = original[original.length - 1].id, to = original[0].id;
    await page.locator('#sp-editor-canvas [data-card-id="' + from + '"]').dragTo(
      page.locator('#sp-editor-canvas [data-card-id="' + to + '"]'),
      { sourcePosition: { x: 12, y: 12 }, targetPosition: { x: 12, y: 12 } });
    const expected = original.map((c: any) => c.id); expected.unshift(expected.pop());
    await expect.poll(() => page.evaluate(() => (window as any).AppState._spModel.config.pages.find((p: any) => p.id === 'system').cards.map((c: any) => c.id))).toEqual(expected);
    await expect(page.locator('#sp-layout-error')).toBeHidden();
    await expectDraftOnly(page);
    const after = await page.evaluate(() => (window as any).AppState._spModel.config.pages.find((p: any) => p.id === 'system').cards);
    const bindings = (cards: any[]) => cards.map(({ rect, ...rest }) => rest).sort((a, b) => a.id.localeCompare(b.id));
    expect(bindings(after)).toEqual(bindings(original));
    await page.locator('#sp-undo').click();
    expect(await page.evaluate(() => (window as any).AppState._spModel.config.pages.find((p: any) => p.id === 'system').cards)).toEqual(original);
    await page.locator('#sp-redo').click(); await savePanel(page);
    await page.reload(); await openPanel(page);
    await page.locator('#sp-page-tabs [data-page-id="system"]').click();
    expect(await page.evaluate(() => (window as any).AppState._spModel.config.pages.find((p: any) => p.id === 'system').cards.map((c: any) => c.id))).toEqual(expected);
    expect((await smartState(page)).requestCounts['POST /api/screen-panel/execute'] || 0).toBe(0);
  });

  test('WEB-PANEL-ORDER-003: escape and outside drop cancel without a new undo entry', async ({ authPage: page }) => {
    await resetPanel(page); await openPanel(page);
    const initial = await page.evaluate(() => structuredClone((window as any).AppState._spModel.config));
    await generateThreeScreens(page);
    const before = await page.evaluate(() => structuredClone((window as any).AppState._spModel.config));
    const a = await page.locator('#sp-page-tabs .sp-page-tab').first().boundingBox();
    const b = await page.locator('#sp-page-tabs .sp-page-tab').nth(2).boundingBox();
    expect(a && b).toBeTruthy();
    for (const cancel of ['escape', 'outside']) {
      await page.mouse.move(a!.x + 12, a!.y + 12); await page.mouse.down();
      await page.mouse.move(b!.x + 12, b!.y + 12, { steps: 6 });
      if (cancel === 'escape') await page.keyboard.press('Escape');
      else await page.mouse.move(2, 2, { steps: 4 });
      await page.mouse.up();
      expect(await page.evaluate(() => (window as any).AppState._spModel.config)).toEqual(before);
      await expect(page.locator('.is-sorting, .is-sort-target')).toHaveCount(0);
    }
    await page.locator('#sp-undo').click();
    expect(await page.evaluate(() => (window as any).AppState._spModel.config)).toEqual(initial);
    await expectDraftOnly(page);
  });

  test('WEB-PANEL-ORDER-004: mobile touch handle changes page order without scrolling the canvas', async ({ authPage: page }) => {
    await page.setViewportSize({ width: 390, height: 844 });
    await resetPanel(page); await openPanel(page); await generateThreeScreens(page);
    await page.locator('[data-sp-section="sp-page-tools"]').click();
    await page.locator('#sp-page-tabs').scrollIntoViewIfNeeded();
    await expect(page.locator('#sp-page-tabs .sp-sort-handle').first()).toBeInViewport();
    await expect(page.locator('#sp-page-tabs .sp-sort-handle').nth(2)).toBeInViewport();
    const before = await page.evaluate(() => (window as any).AppState._spModel.config.pages.map((p: any) => p.id));
    const a = await page.locator('#sp-page-tabs .sp-sort-handle').first().boundingBox();
    const b = await page.locator('#sp-page-tabs .sp-sort-handle').nth(2).boundingBox();
    expect(a && b).toBeTruthy();
    const cdp = await page.context().newCDPSession(page);
    await cdp.send('Emulation.setTouchEmulationEnabled', { enabled: true, maxTouchPoints: 1 });
    await cdp.send('Input.dispatchTouchEvent', { type: 'touchStart', touchPoints: [{ x: a!.x + 8, y: a!.y + 8 }] });
    for (let step = 1; step <= 8; step++) await cdp.send('Input.dispatchTouchEvent', { type: 'touchMove', touchPoints: [{ x: a!.x + 8 + (b!.x - a!.x) * step / 8, y: a!.y + 8 + (b!.y - a!.y) * step / 8 }] });
    await cdp.send('Input.dispatchTouchEvent', { type: 'touchEnd', touchPoints: [] });
    const expected = before.slice(); expected.splice(2, 0, expected.splice(0, 1)[0]);
    await expect.poll(() => page.evaluate(() => (window as any).AppState._spModel.config.pages.map((p: any) => p.id))).toEqual(expected);
    await cdp.detach(); await expectDraftOnly(page);
  });

  test('WEB-PANEL-ORDER-005: vertical touch reorders template cards without scrolling or pointercancel', async ({ authPage: page }) => {
    await page.setViewportSize({ width: 390, height: 844 });
    await resetPanel(page); await openPanel(page); await generateThreeScreens(page);
    await page.locator('#sp-page-tabs [data-page-id="system"]').click();
    const canvas = page.locator('#sp-editor-canvas'), cards = canvas.locator('[data-card-id]');
    await expect(page.locator('[data-sp-layout-mode="template"]')).toHaveClass(/is-active/);
    const order = () => cards.evaluateAll(nodes => nodes.map(node => node.getAttribute('data-card-id')));
    const original = await order();
    expect(original.length).toBeGreaterThan(1);
    await canvas.evaluate(el => {
      el.scrollIntoView({ block: 'center' });
      el.addEventListener('pointercancel', () => el.setAttribute('data-cancelled', 'true'), true);
    });
    await expect(canvas).toBeInViewport({ ratio: 0.99 });
    const cdp = await page.context().newCDPSession(page);
    try {
      await cdp.send('Emulation.setTouchEmulationEnabled', { enabled: true, maxTouchPoints: 1 });
      for (const upward of [true, false]) {
        const from = (await (upward ? cards.last() : cards.first()).boundingBox())!;
        const to = (await (upward ? cards.first() : cards.last()).boundingBox())!;
        const x = from.x + from.width / 2, y = from.y + from.height / 2;
        const delta = to.y + to.height / 2 - y;
        expect(Math.abs(delta)).toBeGreaterThan(60);
        const top = (await canvas.boundingBox())!.y;
        await cdp.send('Input.dispatchTouchEvent', { type: 'touchStart', touchPoints: [{ x, y }] });
        for (let step = 1; step <= 8; step++) {
          await cdp.send('Input.dispatchTouchEvent', { type: 'touchMove', touchPoints: [{ x, y: y + delta * step / 8 }] });
        }
        await cdp.send('Input.dispatchTouchEvent', { type: 'touchEnd', touchPoints: [] });
        await expect(canvas).not.toHaveAttribute('data-cancelled', 'true');
        await expect.poll(order).toEqual(upward ? original.slice(-1).concat(original.slice(0, -1)) : original);
        expect((await canvas.boundingBox())!.y).toBeCloseTo(top, 0);
      }
    } finally {
      await cdp.detach();
    }
    await expectDraftOnly(page);
  });

  test('WEB-PANEL-SLEEP-001: explicit switch persists off, restores delay and never executes sleep', async ({ authPage: page }, testInfo) => {
    await resetPanel(page); await openPanel(page);
    await page.locator('#sp-global-settings').click();
    await expect(page.locator('#sp-auto-sleep-enabled')).toBeChecked();
    await page.locator('#sp-idle-sleep').selectOption('300');
    await page.locator('#sp-auto-sleep-enabled').uncheck();
    await expect(page.locator('#sp-idle-sleep')).toBeDisabled();
    await page.locator('#sp-auto-sleep-enabled').check();
    await expect(page.locator('#sp-idle-sleep')).toHaveValue('300');
    await page.locator('#sp-auto-sleep-enabled').uncheck();
    await expectDraftOnly(page); await savePanel(page);
    expect((await smartState(page)).screenPanelConfig.settings.idleSleepSeconds).toBe(0);
    await page.reload(); await openPanel(page); await page.locator('#sp-global-settings').click();
    await expect(page.locator('#sp-auto-sleep-enabled')).not.toBeChecked();
    await expect(page.locator('#sp-idle-sleep')).toBeDisabled();
    await page.setViewportSize({ width: 390, height: 844 });
    await page.locator('#sp-properties-close').click();
    await page.locator('#sp-global-settings').click();
    await expect(page.locator('#sp-auto-sleep-enabled')).toBeVisible();
    await page.screenshot({ path: testInfo.outputPath('auto-sleep-mobile.png') });
    expect((await smartState(page)).requestCounts['POST /api/screen-panel/execute'] || 0).toBe(0);
  });

  for (const kind of ['data', 'status', 'gauge', 'bar', 'line', 'clock', 'weather', 'page-link', 'motor',
      'control', 'execute', 'brightness', 'volume', 'sleep-time', 'sleep', 'buzzer', 'touch-beep', 'confirm-idle', 'restart']) {
    test('WEB-PANEL-033: ' + kind + ' drag configure save reload without actuation', async ({ authPage: page }) => {
      await resetPanel(page);
      if (kind === 'volume') {
        await page.route('**/api/screen-panel/state*', async route => {
          const response = await route.fetch(), body = await response.json();
          body.data.capabilities = { ...body.data.capabilities, touchReady: true, systemActions: ['volume'] };
          await route.fulfill({ response, json: body });
        });
      }
      await openPanel(page);
      const errors: string[] = []; page.on('pageerror', error => errors.push(error.message));
      if (kind === 'restart') {
        await page.locator('#sp-global-settings').click(); await page.locator('#sp-allow-restart').check();
      }
      const button = page.locator('[data-sp-add="' + kind + '"]');
      await button.scrollIntoViewIfNeeded(); await expect(button).toBeEnabled();
      await button.dragTo(page.locator('#sp-editor-canvas'), { targetPosition: { x: 100, y: 100 } });
      await expect(page.locator('#sp-editor-canvas .sp-panel-card')).toHaveCount(1);
      await page.locator('#sp-card-title').fill('Configured ' + kind);
      if (['data', 'status', 'gauge', 'bar', 'line'].includes(kind)) {
        await page.locator('#sp-card-source').selectOption('modbus.boiler.temperature');
      }
      if (['gauge', 'bar'].includes(kind)) {
        await page.locator('#sp-card-min').fill('-12.5'); await page.locator('#sp-card-max').fill('82.5');
      }
      if (kind === 'control' || kind === 'execute') {
        await page.locator('#sp-card-control').selectOption(kind === 'control' ? 'rule.living-light' : 'rule.away-scene');
        await page.locator('#sp-card-confirm').uncheck();
      }
      if (kind === 'motor') {
        await expect(page.locator('#sp-card-control')).toHaveValue('');
        await page.locator('#sp-card-control').selectOption('motor.1.12345678');
      }
      await expectDraftOnly(page); await savePanel(page);
      const saved = (await smartState(page)).screenPanelConfig.pages[0].cards[0];
      expect(saved.title).toBe('Configured ' + kind);
      if (kind === 'volume') {
        expect(saved).toMatchObject({kind: 'system', systemActionId: 'volume', visualType: 'slider'});
        expect(saved).not.toHaveProperty('actionValue');
      }
      if (['gauge', 'bar'].includes(kind)) expect(saved).toMatchObject({rangeMin: -12.5, rangeMax: 82.5});
      await page.evaluate(async () => (window as any).AppState.loadScreenPanelPage({ noCache: true, preserveDraft: false }));
      await page.locator('#sp-editor-canvas .sp-panel-card').click();
      await expect(page.locator('#sp-card-title')).toHaveValue('Configured ' + kind);
      if (['gauge', 'bar'].includes(kind)) {
        await expect(page.locator('#sp-card-min')).toHaveValue('-12.5'); await expect(page.locator('#sp-card-max')).toHaveValue('82.5');
      }
      if (kind === 'control' || kind === 'execute') await expect(page.locator('#sp-card-confirm')).not.toBeChecked();
      const counts = (await smartState(page)).requestCounts;
      expect(Object.keys(counts).filter(key => key.startsWith('POST ') && /\/run|\/action|\/command|\/execute/.test(key) && counts[key])).toEqual([]);
      expect(errors).toEqual([]);
    });
  }

  test('WEB-PANEL-034: reload offers a draft after a device setting revision change and preserves its baseline', async ({ authPage: page }) => {
    await resetPanel(page); await openPanel(page);
    await page.locator('[data-sp-add="clock"]').click(); await page.locator('#sp-card-title').fill('Recover across revision');
    await expect.poll(() => page.evaluate(() => Object.keys(localStorage).filter(k => k.startsWith('fastbee.screenPanel.draft.')).length)).toBe(1);
    const state = await smartState(page), remote = structuredClone(state.screenPanelConfig);
    remote.settings.brightnessPercent = 52;
    expect((await page.request.post('/api/screen-panel/config', {data:{expectedRevision:state.screenPanelRevision,config:remote}})).ok()).toBeTruthy();
    await page.reload();
    await page.waitForFunction(() => Boolean((window as any).AppState?._featureStatusReady));
    await page.evaluate(async () => (window as any).AppState.changePage('screen-panel'));
    await expect(page.locator('#sp-draft-recovery')).toBeVisible();
    await page.locator('#sp-draft-restore').click();
    await expect(page.locator('#sp-editor-canvas')).toContainText('Recover across revision');
    await savePanel(page);
    const saved = (await smartState(page)).screenPanelConfig;
    expect(saved.settings.brightnessPercent).toBe(52);
    expect(saved.pages[0].cards[0].title).toBe('Recover across revision');
  });

  test('WEB-PANEL-037: reload before draft debounce preserves the latest edit', async ({ authPage: page }) => {
    await resetPanel(page); await openPanel(page);
    await page.locator('[data-sp-add="clock"]').click(); await savePanel(page);
    // Hold only the editor debounce, leaving UI/network timers operational.
    await page.evaluate(() => {
      const original = window.setTimeout.bind(window);
      window.setTimeout = ((handler: TimerHandler, delay?: number, ...args: any[]) =>
        original(handler, delay === 160 ? 60000 : delay, ...args)) as typeof window.setTimeout;
    });
    await page.locator('#sp-card-title').fill('Pending departure edit');
    await expect(page.locator('#sp-dirty-state')).toHaveText('有未保存修改');
    expect(await page.evaluate(() => Object.keys(localStorage)
      .filter(key => key.startsWith('fastbee.screenPanel.draft.'))
      .some(key => (localStorage.getItem(key) || '').includes('Pending departure edit')))).toBeFalsy();
    await page.reload();
    await page.waitForFunction(() => Boolean((window as any).AppState?._featureStatusReady));
    await page.evaluate(async () => (window as any).AppState.changePage('screen-panel'));
    await expect(page.locator('#sp-draft-recovery')).toBeVisible();
    await page.locator('#sp-draft-restore').click();
    await expect(page.locator('#sp-editor-canvas')).toContainText('Pending departure edit');
    await savePanel(page);
    expect((await smartState(page)).screenPanelConfig.pages[0].cards[0].title).toBe('Pending departure edit');
  });

  test('WEB-PANEL-031: concurrent device settings merge while a genuine layout conflict preserves the draft', async ({ authPage: page }) => {
    await resetPanel(page); await openPanel(page);
    await page.locator('[data-sp-add="clock"]').click();
    await savePanel(page);
    await page.locator('#sp-card-title').fill('Local clock');
    const state = await smartState(page);
    const remote = structuredClone(state.screenPanelConfig);
    remote.settings.brightnessPercent = 52;
    const result = await page.request.post('/api/screen-panel/config', { data: { expectedRevision: state.screenPanelRevision, config: remote } });
    expect(result.ok()).toBeTruthy();
    await savePanel(page);
    const merged = await smartState(page);
    expect(merged.screenPanelConfig.settings.brightnessPercent).toBe(52);
    expect(merged.screenPanelConfig.pages[0].cards[0].title).toBe('Local clock');
    await page.locator('#sp-card-title').fill('Keep my draft');
    await expect.poll(() => page.evaluate(() => Object.keys(localStorage).some(key =>
      key.startsWith('fastbee.screenPanel.draft.') && localStorage.getItem(key)?.includes('Keep my draft')))).toBe(true);
    await changeSavedPanel(page);
    await page.locator('#sp-save-config').click();
    await expect(page.locator('#sp-page-message')).toContainText('设备配置已更新');
    await expect(page.locator('#sp-dirty-state')).toHaveText('有未保存修改');
    await page.locator('#sp-refresh-btn').click();
    await expect(page.locator('#sp-card-title')).toHaveValue('Keep my draft');
    await expect(page.locator('#sp-draft-recovery')).toBeHidden();
    await page.reload();
    await page.waitForFunction(() => Boolean((window as any).AppState?._featureStatusReady));
    await page.evaluate(async () => (window as any).AppState.changePage('screen-panel'));
    await page.locator('#sp-draft-restore').click();
    await expect(page.locator('#sp-editor-canvas')).toContainText('Keep my draft');
    await expect(page.locator('#sp-page-message')).toContainText('设备配置已更新');
    await page.locator('#sp-save-config').click();
    await expect(page.locator('#sp-page-message')).toContainText('设备配置已更新');
    expect((await smartState(page)).screenPanelConfig.pages[0].title).toBe('Changed on device');
  });

  test('WEB-PANEL-032: settings slider meets device minimum and custom size survives reload and text edits', async ({ authPage: page }, testInfo) => {
    await resetPanel(page); await openPanel(page); await generateThreeScreens(page);
    await selectComponent(page, 'system', 'brightness');
    // In a compressed build, disabled preview inputs must not intercept selection.
    const preview = page.locator('#sp-editor-canvas [data-kind="brightness"] input[type=range]');
    await expect(preview).toBeDisabled();
    await expect(preview).toHaveCSS('pointer-events', 'none');
    await expect(page.locator('#sp-component-properties')).toHaveAttribute('aria-pressed', 'true');
    await savePanel(page);
    const saved = (await smartState(page)).screenPanelConfig;
    const slider = saved.pages.flatMap((p: any) => p.cards).find((c: any) => c.visualType === 'slider');
    expect(slider.rect.w).toBeGreaterThanOrEqual(180);
    expect(slider.rect.h).toBeGreaterThanOrEqual(80);
    await page.locator('#sp-refresh-btn').click();
    await selectComponent(page, 'system', 'brightness');
    await expect(page.locator('#sp-component-properties')).toHaveAttribute('aria-pressed', 'true');
    await expect(page.locator('#sp-card-size')).toHaveValue('custom');
    const original = { w: await page.locator('#sp-card-w').inputValue(), h: await page.locator('#sp-card-h').inputValue() };
    await page.locator('#sp-card-title').fill('Display brightness');
    await expect(page.locator('#sp-card-w')).toHaveValue(original.w);
    await expect(page.locator('#sp-card-h')).toHaveValue(original.h);
    await savePanel(page);
    await page.screenshot({ path: testInfo.outputPath('settings-slider-size.png'), fullPage: true });
    expect((await smartState(page)).requestCounts['POST /api/screen-panel/execute'] || 0).toBe(0);
  });

  test('WEB-PANEL-027: nested toolbar icons perform one draft action with undo and redo', async ({ authPage: page }) => {
    await resetPanel(page); await openPanel(page);
    // Exercise event delegation with nested icon markup, not synthetic button clicks.
    for (const selector of ['[data-sp-add="clock"]', '#sp-undo', '#sp-redo', '#sp-page-add']) {
      await page.locator(selector).evaluate(button => {
        const icon = document.createElement('span');
        icon.setAttribute('data-test-icon', 'true');
        icon.textContent = button.textContent;
        button.replaceChildren(icon);
      });
    }
    await page.locator('[data-sp-add="clock"] [data-test-icon]').click();
    await expect(page.locator('#sp-editor-canvas [data-kind="clock"]')).toHaveCount(1);
    await page.locator('#sp-undo [data-test-icon]').click();
    await expect(page.locator('#sp-editor-canvas [data-kind="clock"]')).toHaveCount(0);
    await page.locator('#sp-redo [data-test-icon]').click();
    await expect(page.locator('#sp-editor-canvas [data-kind="clock"]')).toHaveCount(1);
    await page.locator('#sp-page-add [data-test-icon]').click();
    await expect(page.locator('#sp-page-tabs .sp-page-tab')).toHaveCount(2);
    await page.locator('#sp-undo [data-test-icon]').click();
    await expect(page.locator('#sp-page-tabs .sp-page-tab')).toHaveCount(1);
    await expectDraftOnly(page);
  });

  test('WEB-PANEL-028: mobile inline properties remain clickable and preserve live geometry', async ({ authPage: page }, testInfo) => {
    await resetPanel(page); await openPanel(page);
    await page.locator('[data-sp-add="clock"]').click();
    for (const width of [390, 360]) {
      await page.setViewportSize({ width, height: 844 });
      if (await page.locator('#sp-properties-close').isVisible()) await page.locator('#sp-properties-close').click();
      await page.locator('#sp-mobile-properties').click();
      await expect(page.locator('.sp-toolbox-content')).toBeHidden();
      await expect(page.locator('#sp-inspector')).toHaveCSS('position', 'static');
      await page.locator('#sp-card-w').fill('220');
      await page.locator('#sp-card-h').fill('152');
      const rect = await page.locator('#sp-editor-canvas [data-kind="clock"]').evaluate(el => {
        const canvas = el.parentElement as HTMLElement;
        const canvasBox = canvas.getBoundingClientRect();
        const footerHeight = canvas.querySelector('.sp-device-footer')!.getBoundingClientRect().height;
        return { width: el.getBoundingClientRect().width, height: el.getBoundingClientRect().height,
          scaleX: canvasBox.width / Number(canvas.dataset.outputWidth),
          scaleY: (canvasBox.height - footerHeight) / Number(canvas.dataset.outputHeight) };
      });
      expect(rect.width).toBeCloseTo(220 * rect.scaleX, 1);
      expect(rect.height).toBeCloseTo(152 * rect.scaleY, 1);
      const close = page.locator('#sp-properties-close');
      await close.scrollIntoViewIfNeeded();
      await expect.poll(() => close.evaluate(el => {
        const box = el.getBoundingClientRect();
        return el.contains(document.elementFromPoint(box.x + box.width / 2, box.y + box.height / 2));
      })).toBe(true);
      await page.screenshot({ path: testInfo.outputPath('mobile-properties-' + width + '.png'), fullPage: true });
      await close.click();
      await expect(page.locator('#sp-card-w')).toBeHidden();
      await page.locator('#sp-global-settings').click();
      await expect(page.locator('#sp-global-properties')).toBeVisible();
      await close.click();
      await page.locator('#sp-component-properties').click();
      await expect(page.locator('#sp-card-w')).toHaveValue('220');
      await expect(page.locator('#sp-card-h')).toHaveValue('152');
      await page.locator('[data-sp-section="sp-component-tools"]').click();
      await expect(page.locator('#sp-inspector')).toBeHidden();
      await expect(page.locator('[data-sp-section="sp-component-tools"]')).toHaveClass(/active/);
      await expect(page.locator('.sp-toolbox-content')).toBeVisible();
      await page.locator('#sp-save-config').scrollIntoViewIfNeeded();
      await expect(page.locator('#sp-save-config')).toBeInViewport();
      expect(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth + 1)).toBe(true);
      await expectDraftOnly(page);
    }
  });

  test('WEB-PANEL-029: rotated non-square canvas fits viewport without altering draft geometry', async ({ authPage: page }, testInfo) => {
    await resetPanel(page); await openPanel(page);
    const config = { schemaVersion: 1, displayRef: 'display_main', settings: { homePageId: 'home' }, pages: [{
      id: 'home', title: 'Rotated page', layoutMode: 'canvas', logicalWidth: 480, logicalHeight: 320, rotation: 90,
      cards: [{ id: 'clock', kind: 'clock', title: 'Clock', rect: { x: 24, y: 32, w: 160, h: 96 } }],
    }] };
    await page.locator('#sp-import-file').setInputFiles({ name: 'rotated.json', mimeType: 'application/json', buffer: Buffer.from(JSON.stringify({ config })) });
    const baseline = await page.evaluate(() => JSON.stringify((window as any).AppState._spModel.config));
    for (const width of [1440, 1024, 390, 360]) {
      await page.setViewportSize({ width, height: 900 });
      if (await page.locator('#sp-properties-close').isVisible()) await page.locator('#sp-properties-close').click();
      await expect(page.locator('#sp-editor-canvas')).toHaveAttribute('data-output-width', '320');
      await expect(page.locator('#sp-editor-canvas')).toHaveAttribute('data-output-height', '480');
      const bounds = await page.evaluate(() => {
        const frame = document.querySelector('#sp-editor-frame')!.getBoundingClientRect().toJSON();
        const stage = document.querySelector('.sp-canvas-stage')!.getBoundingClientRect().toJSON();
        const card = document.querySelector('#sp-editor-canvas [data-card-id="clock"]')!.getBoundingClientRect().toJSON();
        return { frame, stage, card, overflow: document.documentElement.scrollWidth > innerWidth + 1 };
      });
      expect(bounds.overflow).toBe(false);
      expect(bounds.frame.x).toBeGreaterThanOrEqual(bounds.stage.x - 1);
      expect(bounds.frame.right).toBeLessThanOrEqual(bounds.stage.right + 1);
      expect(bounds.frame.bottom).toBeLessThanOrEqual(bounds.stage.bottom + 1);
      expect(bounds.card.x).toBeGreaterThanOrEqual(bounds.frame.x);
      expect(bounds.card.right).toBeLessThanOrEqual(bounds.frame.right + 1);
      expect(bounds.card.bottom).toBeLessThanOrEqual(bounds.frame.bottom + 1);
      expect(await page.evaluate(() => JSON.stringify((window as any).AppState._spModel.config))).toBe(baseline);
      await page.screenshot({ path: testInfo.outputPath('rotated-' + width + '.png'), fullPage: true });
    }
    await expectDraftOnly(page);
  });

  test('WEB-PANEL-025: compact workspace fits desktop and mobile without changing layout', async ({ authPage: page }, testInfo) => {
    await resetPanel(page); await openPanel(page); await generateThreeScreens(page); await savePanel(page);
    await page.reload(); await openPanel(page);
    const config = await page.evaluate(() => JSON.stringify((window as any).AppState._spModel.config));
    for (const [width, height] of [[1866, 1000], [1440, 900], [1366, 768], [1024, 768], [390, 844], [360, 800]]) {
      await page.setViewportSize({ width, height });
      if (await page.locator('#sp-properties-close').isVisible()) await page.locator('#sp-properties-close').click();
      await page.locator('#sp-properties-toggle').click();
      if (width <= 1200) await page.locator('#sp-properties-close').click();
      const sizes = await page.evaluate(() => {
        const rect = (selector: string) => document.querySelector(selector)!.getBoundingClientRect().toJSON();
        return { canvas: rect('#sp-editor-frame'), stage: rect('.sp-canvas-stage'), save: rect('.sp-save-bar'),
          content: rect('.content'), layout: rect('.sp-editor-layout'), toolbox: rect('.sp-toolbox'),
          overflow: document.documentElement.scrollWidth > innerWidth + 1 };
      });
      expect(sizes.overflow).toBeFalsy();
      const groups = await page.locator('.sp-component-library').evaluateAll(libraries =>
        libraries.map(library => {
          const heading = library.querySelector('h3')!.getBoundingClientRect();
          const button = library.querySelector('button[data-sp-add]')!.getBoundingClientRect();
          return heading.width > button.width && heading.bottom <= button.top && library.scrollWidth <= library.clientWidth + 1;
        }));
      expect(groups).toEqual([true, true, true]);
      expect(sizes.canvas.width).toBeGreaterThan(190);
      expect(sizes.canvas.x).toBeGreaterThanOrEqual(sizes.stage.x);
      expect(sizes.canvas.right).toBeLessThanOrEqual(sizes.stage.right + 1);
      if (width > 760) {
        expect(sizes.canvas.bottom).toBeLessThanOrEqual(sizes.stage.bottom + 1);
        expect(sizes.save.bottom).toBeLessThanOrEqual(sizes.content.bottom + 1);
        expect(sizes.toolbox.bottom).toBeLessThanOrEqual(sizes.layout.bottom + 1);
      }
      await page.screenshot({ path: testInfo.outputPath(`editor-${width}.png`), fullPage: true });
      expect(await page.evaluate(() => JSON.stringify((window as any).AppState._spModel.config))).toBe(config);
    }
    await page.setViewportSize({ width: 1440, height: 900 });
    await page.locator('[data-sp-section="sp-component-tools"]').click();
    await expect(page.locator('[data-sp-add="data"]')).toBeInViewport();
    await page.locator('#sp-editor-canvas [data-kind="data"]').first().click();
    await expect(page.locator('#sp-card-source')).toBeVisible();
    await page.screenshot({ path: testInfo.outputPath('component-properties.png'), fullPage: true });
    await page.locator('[data-sp-section="sp-page-tools"]').click();
    await expect(page.locator('#sp-page-tabs')).toBeInViewport();
    await page.locator('#sp-properties-toggle').click();
    await page.locator('#sidebar-toggle').click();
    await page.screenshot({ path: testInfo.outputPath('editor-focused.png'), fullPage: true, animations: 'disabled' });
  });

  test('WEB-PANEL-026: more actions close after selection and preserve property switching', async ({ authPage: page }) => {
    await resetPanel(page); await openPanel(page);
    for (const width of [1440, 390]) {
      await page.setViewportSize({ width, height: 900 });
      if (await page.locator('#sp-properties-close').isVisible()) await page.locator('#sp-properties-close').click();
      await page.locator('.sp-more summary').click();
      await expect(page.locator('#sp-more-actions')).toBeVisible();
      await page.locator('#sp-weather-settings').click();
      await expect(page.locator('#sp-weather-properties')).toBeVisible();
      await expect(page.locator('#sp-more-actions')).toBeHidden();
      if (width <= 1200) await page.locator('#sp-properties-close').click();
      await page.locator('#sp-global-settings').click();
      await expect(page.locator('#sp-global-properties')).toBeVisible();
      if (width <= 1200) await page.locator('#sp-properties-close').click();
      await page.locator('.sp-more summary').click();
      await page.keyboard.press('Escape');
      await expect(page.locator('#sp-more-actions')).toBeHidden();
    }
  });

  test('WEB-PANEL-024: unavailable touch explains controls and recovery reenables them', async ({ authPage }, testInfo) => {
    await resetPanel(authPage); await openPanel(authPage);
    await authPage.locator('#sp-global-settings').click();
    await expect(authPage.locator('[data-sp-nav="features"]')).toHaveCount(0);
    await expect(authPage.locator('#sp-apply-summary')).not.toContainText('设备已应用版本');
    const before = await authPage.evaluate(() => JSON.stringify((window as any).AppState._spModel.config));
    let recovered = false;
    let audioReady = false;
    await authPage.route('**/api/screen-panel/state*', async route => {
      const response = await route.fetch(); const body = await response.json();
      body.data.capabilities = { brightnessContinuous: recovered, buzzer: recovered, sleep: recovered, systemRestart: recovered,
        systemActions: audioReady ? ['local-audio', 'voice-chat', 'volume'] : [],
        controlConfirmIdle: true, touchConfigured: true, touchReady: recovered,
        disabledReasons: recovered ? {} : { brightnessContinuous: '触摸控制器未就绪，正在重试', buzzer: '触摸控制器未就绪，正在重试', sleep: '触摸控制器未就绪，正在重试', systemRestart: '触摸控制器未就绪，正在重试' } };
      await route.fulfill({ response, json: body });
    });
    await authPage.locator('#sp-preview-refresh-btn').dispatchEvent('click');
    await expect(authPage.locator('[data-sp-add="buzzer"]')).toBeDisabled();
    await expect(authPage.locator('[data-sp-add="restart"]')).toBeDisabled();
    // The two reasons follow toolbox group order. Each must occur exactly once.
    await expect.poll(async () => (await authPage.locator('#sp-system-capabilities').innerText()).split('；').sort())
      .toEqual(['触摸控制器未就绪，正在重试', '请检查触屏和音频功能配置'].sort());
    for (const width of [1440, 390]) {
      await authPage.setViewportSize({ width, height: 900 });
      if (await authPage.locator('#sp-properties-close').isVisible()) {
        await authPage.locator('#sp-properties-close').click();
      }
      await authPage.locator('#sp-global-settings').click();
      await expect(authPage.locator('#sp-system-capabilities')).toBeVisible();
      await authPage.locator('#sp-system-capabilities').scrollIntoViewIfNeeded();
      expect(await authPage.evaluate(() => document.documentElement.scrollWidth <= window.innerWidth + 1)).toBeTruthy();
      await authPage.screenshot({ path: testInfo.outputPath(`global-properties-${width}.png`), fullPage: true });
    }
    recovered = true;
    await authPage.locator('#sp-preview-refresh-btn').dispatchEvent('click');
    await expect(authPage.locator('[data-sp-add="buzzer"]')).toBeEnabled();
    await expect(authPage.locator('[data-sp-add="restart"]')).toBeEnabled();
    await expect(authPage.locator('#sp-system-capabilities')).toHaveText('请检查触屏和音频功能配置');
    await expect(authPage.locator('[data-sp-add="voice-chat"]')).toBeDisabled();
    await expect(authPage.locator('#sp-voice-hint')).toContainText('AI 语音助手');
    await expect(authPage.locator('[data-sp-add="local-audio"]')).toBeDisabled();
    const volume = authPage.locator('[data-sp-add="volume"]');
    await expect(volume).toBeDisabled();
    await expect(volume).toBeHidden();
    audioReady = true;
    await authPage.locator('#sp-preview-refresh-btn').dispatchEvent('click');
    await expect(authPage.locator('[data-sp-add="voice-chat"]')).toBeEnabled();
    await expect(authPage.locator('#sp-voice-hint')).toContainText('拖入画布');
    await expect(authPage.locator('[data-sp-add="local-audio"]')).toBeEnabled();
    await expect(volume).toBeEnabled();
    await expect(volume).not.toHaveClass(/fb-hidden/);
    await expect(volume.locator('svg')).toHaveAttribute('aria-hidden', 'true');
    await expect(authPage.locator('#sp-system-capabilities')).toBeHidden();
    expect(await authPage.evaluate(() => JSON.stringify((window as any).AppState._spModel.config))).toBe(before);
  });

  for (const preset of ['voice', 'status']) {
    test('WEB-PANEL-FOUR-' + preset + ': board template previews, cancels, undoes and never binds an available motor', async ({ authPage: page }, info) => {
      await resetPanel(page);
      const titles = ['首页', preset === 'voice' ? '语音' : '状态', '电机', '设置'];
      await page.route('**/api/screen-panel/config*', async route => {
        if (new URL(route.request().url()).searchParams.get('preset') !== '1') return route.continue();
        const ids = ['overview', preset, 'motor', 'home'];
        const card = (id: string, title: string, kind: string, visualType: string, [x,y,w,h]: number[], extra = {}) =>
          ({ id, title, kind, visualType, rect: { x,y,w,h }, ...extra });
        const voice = preset === 'voice';
        const cards = [[
          card('overview-clock','本地时间','clock','clock',[16,16,216,320]),
          card('overview-weather','天气','weather','weather',[248,16,216,320],{ sourceRef:'weather.local' }),
          card('overview-network','网络状态','data','status',[16,352,216,112],{ sourceRef:'system.network' }),
          card('overview-rssi','无线信号','data','value',[248,352,216,112],{ sourceRef:'system.wifiRssi', unit:'dBm' }),
        ],voice ? [
          card('voice-chat','AI 语音','system','action',[8,8,464,464],{ systemActionId:'voice-chat' }),
        ] : [
          card('status-uptime','运行时间','data','value',[16,16,216,168],{ sourceRef:'system.uptime',unit:'s' }),
          card('status-memory','可用内存','data','value',[248,16,216,168],{ sourceRef:'system.freeHeap',unit:'B' }),
          card('status-trend','信号趋势','chart','line',[16,200,448,264],{ sourceRef:'system.wifiRssi',unit:'dBm',historyMode:'recent10' }),
        ],[
          card('motor-control','步进电机','control','motor',[8,8,464,464],{ controlRef:'motor.1.12345678' }),
        ],[
          ...(voice ? [
            card('local-audio','本地录放 · 不上传','system','action',[16,16,448,168],{ systemActionId:'local-audio' }),
            card('brightness','屏幕亮度','system','slider',[16,200,448,112],{ systemActionId:'brightness' }),
          ] : [
            card('brightness','屏幕亮度','system','slider',[16,16,448,144],{ systemActionId:'brightness' }),
            card('sleep-time','自动息屏','system','select',[16,176,448,136],{ systemActionId:'sleep-time' }),
          ]),
          card('touch-beep','触摸提示音','system','switch',[16,328,216,136],{ systemActionId:'touch-beep' }),
          card('sleep','轻触息屏','system','action',[248,328,216,136],{ systemActionId:'sleep' }),
        ]];
        const config = { schemaVersion: 1, settings: { homePageId:'overview', bottomNavPageIds:ids },
          pages:ids.map((id,index)=>({ id,title:titles[index],layoutMode:'canvas',cards:cards[index] })) };
        await route.fulfill({ json:{success:true,data:{ config }} });
      });
      await page.route('**/api/screen-panel/state*', async route => {
        const response = await route.fetch(), body = await response.json();
        body.data.capabilities = { fourPageTemplate: preset, motorControls: true, touchReady: true };
        await route.fulfill({ response, json: body });
      });
      await page.route('**/api/screen-panel/choices*', async route => {
        const response = await route.fetch(), body = await response.json();
        for (const ref of ['system.network', 'system.wifiRssi', 'system.uptime', 'system.freeHeap']) {
          body.data.items.push({ sourceRef: ref, label: ref, kind: 'data', type: ref === 'system.network' ? 'status' : 'number', available: true });
        }
        body.data.total = body.data.items.length;
        await route.fulfill({ response, json: body });
      });
      await page.setViewportSize({ width: 1440, height: 960 });
      await openPanel(page);
      await generateThreeScreens(page);
      await page.evaluate(() => (window as any).__fbHookObserver?.disconnect());
      const button = page.locator('#sp-generate-four-screen'), modal = page.locator('#fb-confirm-modal');
      const draft = () => page.evaluate(() => (window as any).AppState._spModel.config);
      const before = await draft();
      await button.click();
      await expect(modal).toContainText('替换当前布局草稿');
      await expect(modal).toContainText('电机需重新绑定');
      await modal.getByRole('button', { name: '取消' }).click();
      expect(await draft()).toEqual(before);
      await button.click();
      await modal.locator('#fb-confirm-ok').click();
      const canvas = page.locator('#sp-editor-canvas'), nav = canvas.locator('.sp-device-footer button');
      await expect(nav).toHaveText(titles);
      const generated = await draft();
      expect(generated.displayRef).toBe('display_main');
      expect(generated.pages[0].cards[1]).toMatchObject({ title: '天气', sourceRef: 'weather.main' });
      expect(generated.pages[2].cards[0]).toMatchObject({ kind: 'motor', controlRef: '', confirm: true });
      expect(generated.pages.every((item: any) => item.layoutMode === 'canvas')).toBe(true);
      await page.locator('#sp-undo').click();
      expect(await draft()).toEqual(before);
      await page.locator('#sp-redo').click();
      await expect(nav).toHaveText(titles);
      for (const width of [1440, 390]) {
        await page.setViewportSize({ width, height: 960 });
        for (const [index, title] of titles.entries()) {
          await nav.nth(index).click();
          await expect(page.locator('#sp-editor-title')).toHaveText(title);
          await expect(canvas.locator('.sp-motor-actions button:enabled, .sp-system-preview button:enabled')).toHaveCount(0);
          await canvas.screenshot({ path: info.outputPath('preset-' + preset + '-' + index + '-' + width + '.png') });
        }
      }
      await expectDraftOnly(page);
    });
  }

  test('WEB-PANEL-OSPTEK-001: firmware starter layout preserves all four pages without binding or enabling history', async ({ authPage: page }, info) => {
    await resetPanel(page);
    // Simulate the wire response, including a real choice that must stay unbound.
    const ids = ['overview', 'voice', 'motor', 'home'];
    const titles = ['设备概览', '语音对话', '步进电机', '本地录放'];
    const card = (id: string, title: string, kind: string, visualType: string, [x, y, w, h]: number[], extra = {}) => ({
      id, title, kind, visualType, rect: { x, y, w, h }, precision: 0, historyMode: 'none', requireConfirmation: false, ...extra,
    });
    const signal = { sourceRef: 'system.wifiRssi', unit: 'dBm' };
    const cards = [[
      card('overview-clock', '本地时间', 'clock', 'clock', [16,16,248,160]),
      card('overview-rssi', '无线信号', 'data', 'value', [280,16,184,160], signal),
      card('overview-trend', '信号趋势', 'chart', 'line', [16,192,448,184], { ...signal, historyMode: 'recent10' }),
      card('overview-network', '网络状态', 'data', 'status', [16,392,448,72], { sourceRef: 'system.network' }),
    ], [
      card('voice-chat', 'AI 语音', 'system', 'action', [8,8,464,464], { systemActionId: 'voice-chat' }),
    ], [
      card('motor-control', '步进电机', 'control', 'motor', [8,8,464,464], { controlRef: '', requireConfirmation: true,
        motorSpeed: 10, motorPulse: 100, motorSpeedStep: 1, motorPulseStep: 100 }),
    ], [
      card('local-audio', '本地录放 · 不上传', 'system', 'action', [10,10,460,180], { systemActionId: 'local-audio' }),
      card('touch-beep', '触摸提示音', 'system', 'switch', [10,200,225,148], { systemActionId: 'touch-beep' }),
      card('sleep', '轻触息屏', 'system', 'action', [245,200,225,148], { systemActionId: 'sleep' }),
    ]];
    let config = { schemaVersion: 1, displayRef: null, settings: { homePageId: 'overview', bottomNavPageIds: ids, themeId: 'dark' },
      pages: ids.map((id, i) => ({ id, title: titles[i], cards: cards[i], layoutId: 'mixed-grid',
        layoutMode: 'canvas', logicalWidth: 480, logicalHeight: 480, rotation: 0 })) };
    let saves = 0, sample = 1;
    const historyRequests: string[] = [];
    page.on('request', req => {
      const path = new URL(req.url()).pathname;
      if (path === '/api/periph-exec/history' || (path === '/api/periph-exec/history/config' && req.method() !== 'GET')) historyRequests.push(path);
    });
    await page.route('**/api/screen-panel/config*', async route => {
      if (route.request().method() === 'POST') {
        config = route.request().postDataJSON().config;
        saves++;
      }
      await route.fulfill({ json: { success: true, data: { config, revision: 1 + saves, persisted: saves > 0 } } });
    });
    await page.route('**/api/screen-panel/choices*', route => route.fulfill({ json: { success: true, data: { items: [
      { ...signal, label: 'Wi-Fi RSSI', type: 'number', kind: 'data', group: 'system', available: true },
      { sourceRef: 'system.network', label: 'Network status', type: 'status', kind: 'data', group: 'system', available: true },
      { controlRef: 'motor.1.12345678', type: 'motor', kind: 'control', label: '已配置电机', available: true },
    ] } } }));
    await page.route('**/api/screen-panel/state*', route => route.fulfill({ json: { success: true, data: {
      capabilities: { motorControls: true, touchReady: true, systemActions: ['voice-chat', 'local-audio', 'touch-beep', 'sleep'] },
      clock: { valid: true, time: '09:41', date: '2026-12-16' }, items: {
        'system.wifiRssi': { quality: sample ? 'good' : 'offline', updatedMs: sample * 8000, value: sample ? String(-55 + sample) : '' },
        'system.network': { quality: 'good', value: sample ? 'connected' : 'disconnected' },
      },
    } } }));
    await page.setViewportSize({ width: 1440, height: 960 });
    await openPanel(page);
    const canvas = page.locator('#sp-editor-canvas'), nav = canvas.locator('.sp-device-footer button');
    await expect(page.locator('#sp-dirty-state')).toHaveText('默认布局');
    await expect(page.locator('#sp-display-ref')).toHaveValue('');
    await expect(nav).toHaveText(titles);
    await expect(canvas.locator('[data-kind="status"]')).toContainText('已连接');
    await expect(canvas.locator('[data-card-id="overview-trend"] .sp-card-meta').last()).toHaveText('无线信号 · 不写入历史');
    await expect(canvas.locator('.sp-line-chart circle')).toHaveCount(1);
    for (sample = 2; sample <= 4; sample++) {
      await page.locator('#sp-preview-refresh-btn').click();
      await expect(canvas.locator('.sp-line-chart circle')).toHaveCount(sample);
    }
    for (const width of [1440, 390]) {
      await page.setViewportSize({ width, height: 960 });
      for (const [index, id] of ids.entries()) {
        await nav.nth(index).click();
        await expect(nav.nth(index)).toHaveAttribute('aria-current', 'page');
        await expect(page.locator('#sp-editor-title')).toHaveText(titles[index]);
        await expect(canvas.locator('.sp-panel-card')).toHaveCount(cards[index].length);
        if (id === 'overview') {
          const note = canvas.locator('[data-kind="line"] .sp-card-meta').last();
          expect(await note.evaluate(el => el.clientHeight >= el.scrollHeight - 1)).toBe(true);
          const networkIcons = await canvas.locator('[data-kind="data"] .sp-card-title path, [data-kind="status"] .sp-card-title path')
            .evaluateAll(paths => paths.map(path => path.getAttribute('d')));
          expect(networkIcons).toHaveLength(2);
          expect(networkIcons[0]).toEqual(networkIcons[1]);
        }
        if (id === 'home') {
          await expect(canvas.locator('.sp-card-title svg')).toHaveCount(3);
          for (const button of await canvas.locator('.sp-system-preview button').all()) {
            expect(await button.evaluate(el => {
              const card = el.closest('.sp-panel-card')!.getBoundingClientRect();
              const title = el.closest('.sp-panel-card')!.querySelector('.sp-card-title')!.getBoundingClientRect();
              const rect = el.getBoundingClientRect();
              return rect.top >= title.bottom && rect.bottom < card.bottom && rect.right < card.right &&
                rect.left > card.left && el.scrollWidth <= el.clientWidth + 1;
            })).toBe(true);
          }
        }
        await expect(canvas.locator('.sp-motor-actions button:enabled, .sp-system-preview button:enabled')).toHaveCount(0);
        await canvas.screenshot({ path: info.outputPath('four-pages-' + id + '-' + width + '.png') });
      }
    }
    await page.setViewportSize({ width: 1440, height: 960 });
    await nav.first().click();
    sample = 0;
    await page.locator('#sp-preview-refresh-btn').click();
    await expect(canvas.locator('[data-kind="status"]')).toContainText('未连接');
    await expect(canvas.locator('[data-kind="data"] .sp-card-value')).toHaveText('--');
    await expect(canvas.locator('.sp-line-chart circle')).toHaveCount(0);
    await nav.nth(2).click();
    await canvas.locator('[data-kind="motor"]').click();
    await expect(page.locator('#sp-card-control')).toHaveValue('');
    await expect(page.locator('#sp-card-control option[value="motor.1.12345678"]')).toHaveCount(1);
    await page.locator('#sp-motor-speed').fill('18');
    await expectDraftOnly(page); expect(saves).toBe(0);
    await savePanel(page);
    expect(saves).toBe(1);
    expect(config.displayRef).toBeNull();
    expect(config.settings.bottomNavPageIds).toEqual(ids);
    expect(config.pages[0].cards[2]).toMatchObject({ ...signal, historyMode: 'recent10' });
    expect(config.pages[2].cards[0]).toMatchObject({ motorSpeed: 18, requireConfirmation: true });
    expect((config.pages[2].cards[0] as any).controlRef || '').toBe('');
    await page.reload(); await openPanel(page);
    await expect(nav).toHaveText(titles);
    await expect(page.locator('#sp-display-ref')).toHaveValue('');
    await expect(page.locator('#sp-dirty-state')).toHaveText('已保存');
    await expectDraftOnly(page);
    expect(historyRequests).toEqual([]);
  });

  test('WEB-PANEL-DESIGN-001: common tools and device navigation share legible icons without changing the layout', async ({ authPage: page }, info) => {
    await resetPanel(page); await openPanel(page); await generateThreeScreens(page);
    const canvas = page.locator('#sp-editor-canvas'), library = page.locator('#sp-component-tools');
    const before = await page.evaluate(() => (window as any).AppState._spModel.config);
    const kinds = await library.locator('[data-sp-add]').evaluateAll(nodes => nodes.map(el => (el as HTMLElement).dataset.spAdd));
    const { compiledCapabilities } = await (await page.request.get('/web-resource-manifest.json')).json();
    const camera = process.env.FASTBEE_PANEL_SOURCE === '1' || compiledCapabilities.jcMonitor === true;
    expect(kinds).toEqual(['data', 'clock', 'line', 'status', 'voice-chat', 'motor', 'page-link',
      ...(camera ? ['jc-snapshot'] : []), 'local-audio']);
    // The generic offline display has no live camera action even with the JC editor installed.
    if (camera) {
      await expect(library.locator('[data-sp-add="jc-snapshot"]')).toBeDisabled();
      await expect(page.locator('#sp-monitor')).toBeHidden();
    }
    const nav = canvas.locator('.sp-device-footer button');
    await expect(nav).toHaveCount(5);
    for (const [id, kind] of [['motor', 'motor'], ['trend', 'line']]) {
      const path = await library.locator('[data-sp-add="' + kind + '"] path').getAttribute('d');
      expect(path).toBeTruthy();
      await expect(canvas.locator('[data-sp-editor-page="' + id + '"] path')).toHaveAttribute('d', path!);
      await expect(page.locator('#sp-page-tabs [data-page-id="' + id + '"] path')).toHaveAttribute('d', path!);
    }
    for (const width of [1440, 390, 320]) {
      await page.setViewportSize({ width, height: 900 });
      await page.locator('[data-sp-section="sp-component-tools"]').click();
      await expect(library.locator('[data-sp-add="voice-chat"]')).toBeInViewport();
      const readable = await page.locator('.sp-component-library [data-sp-add]').evaluateAll(nodes => nodes.every(el => {
        if (['volume', 'jc-snapshot'].includes(el.getAttribute('data-sp-add') || '')) {
          return el.hasAttribute('disabled') && getComputedStyle(el).display === 'none';
        }
        const icon = el.querySelector('svg');
        return icon && icon.getBoundingClientRect().width >= 18 && getComputedStyle(icon).stroke !== 'none' &&
          icon.getAttribute('aria-hidden') === 'true' && el.scrollWidth <= el.clientWidth + 1;
      }));
      expect(readable).toBe(true);
      expect(await nav.evaluateAll(nodes => nodes.every(el => {
        const icon = el.querySelector('svg')!.getBoundingClientRect();
        const label = el.querySelector('span')!.getBoundingClientRect();
        const rect = el.getBoundingClientRect();
        return icon.height >= 8 && icon.bottom <= label.top + 1 && label.bottom <= rect.bottom + 1;
      }))).toBe(true);
      await expect(canvas.locator('[data-kind="clock"] .sp-card-title svg')).toBeVisible();
      await page.locator('#sp-layout-editor').screenshot({ path: info.outputPath('common-tools-' + width + '.png') });
    }
    expect(await page.evaluate(() => (window as any).AppState._spModel.config)).toEqual(before);
    await expectDraftOnly(page);
  });

  test('WEB-PANEL-VOICE: drag, resize and move a 480px voice card, save and reload on mobile', async ({ authPage: page }, testInfo) => {
    await resetPanel(page);
    await page.setViewportSize({ width: 1440, height: 960 });
    await page.route('**/api/screen-panel/state*', async route => {
      const response = await route.fetch();
      const body = await response.json();
      body.data.capabilities = { ...body.data.capabilities, touchReady: true, systemActions: ['voice-chat', 'local-audio'] };
      await route.fulfill({ response, json: body });
    });
    await openPanel(page);
    const button = page.locator('[data-sp-add="voice-chat"]'), canvas = page.locator('#sp-editor-canvas');
    const card = canvas.locator('[data-kind="voice-chat"]');
    await page.locator('#sp-preview-refresh-btn').dispatchEvent('click');
    await expect(canvas).toHaveAttribute('data-output-width', '480');
    await expect(canvas).toHaveAttribute('data-output-height', '480');
    await expect(button).toBeEnabled();
    await button.dragTo(canvas, { targetPosition: { x: 100, y: 100 } });
    await expect(card).toHaveClass(/is-voice-dialog/);
    await expect(card.locator('.sp-card-title svg')).toBeVisible();
    await expect(canvas.locator('.sp-device-footer .is-active path')).toHaveAttribute('d',
      (await button.locator('path').getAttribute('d'))!);
    const { compiledCapabilities } = await (await page.request.get('/web-resource-manifest.json')).json();
    const compact = process.env.FASTBEE_PANEL_SOURCE !== '1' && compiledCapabilities.jcMonitor === true;
    // JC firmware draws the full dialog locally and ships an inert, compact Web preview.
    const checkCompact = async () => {
      await expect(card.locator('.sp-voice-preview')).toHaveCount(0);
      const action = card.locator('.sp-system-preview button');
      await expect(action).toBeDisabled();
      await expect(action).toHaveText('按住说话 · 松开上传');
    };
    if (compact) await checkCompact();
    else {
      await expect(card.locator('.sp-voice-preview b')).toHaveText('在触屏说话');
      await expect(card.locator('.sp-voice-preview small')).toHaveText('就绪示意');
    }
    await expect(card.locator('svg').last()).toBeVisible();
    await expect(card).toContainText('松开上传');
    await canvas.screenshot({ path: testInfo.outputPath('voice-dialog-desktop.png') });
    const rect = () => page.evaluate(() => (window as any).AppState._spModel.config.pages[0].cards[0].rect);
    const original = await rect();
    expect(original.w).toBeGreaterThan(400);
    const drag = async (x: number, y: number, dx: number, dy: number) => {
      await page.mouse.move(x, y); await page.mouse.down();
      await page.mouse.move(x + dx, y + dy, { steps: 5 }); await page.mouse.up();
    };
    const handle = (await card.locator('.sp-resize-handle').boundingBox())!;
    await drag(handle.x + 8, handle.y + 8, -90, -90);
    const resized = await rect();
    expect(resized.w).toBeLessThan(original.w); expect(resized.h).toBeLessThan(original.h);
    const box = (await card.boundingBox())!;
    await drag(box.x + 25, box.y + 30, 28, 28);
    const moved = await rect();
    expect(moved.x).toBeGreaterThan(resized.x); expect(moved.y).toBeGreaterThan(resized.y);
    await expectDraftOnly(page);
    await savePanel(page);
    const saved = (await smartState(page)).screenPanelConfig.pages[0];
    expect(saved.layoutMode).toBe('canvas');
    expect(saved.cards[0]).toMatchObject({ kind: 'system', systemActionId: 'voice-chat', visualType: 'action',
      requireConfirmation: false, rect: moved });
    await page.reload(); await openPanel(page);
    await page.setViewportSize({ width: 390, height: 844 });
    expect(await rect()).toEqual(moved);
    if (compact) await checkCompact();
    else {
      await expect(card.locator('.sp-voice-preview strong')).toHaveText('按住说话');
      expect(await card.evaluate(el => getComputedStyle(el.querySelector('.sp-voice-preview small')!).color
        === getComputedStyle(el.querySelector('.sp-card-title')!).color)).toBeTruthy();
    }
    expect(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth + 1)).toBeTruthy();
    await canvas.screenshot({ path: testInfo.outputPath('voice-dialog-390.png') });
    const mobile = (await card.boundingBox())!;
    const x = mobile.x + mobile.width / 2, y = mobile.y + mobile.height / 2;
    const cdp = await page.context().newCDPSession(page);
    try {
      await cdp.send('Emulation.setTouchEmulationEnabled', { enabled: true, maxTouchPoints: 1 });
      await cdp.send('Input.dispatchTouchEvent', { type: 'touchStart', touchPoints: [{ x, y }] });
      for (let step = 1; step <= 5; step++) {
        await cdp.send('Input.dispatchTouchEvent', { type: 'touchMove', touchPoints: [{ x: x - 4 * step, y }] });
      }
      await cdp.send('Input.dispatchTouchEvent', { type: 'touchEnd', touchPoints: [] });
    } finally {
      await cdp.detach();
    }
    expect((await rect()).x).toBeLessThan(moved.x);
    expect((await smartState(page)).screenPanelConfig.pages[0].cards[0].rect).toEqual(moved);
  });

  test('WEB-PANEL-020: live geometry, size presets and explicit property modes', async ({ authPage }) => {
    await resetPanel(authPage); await openPanel(authPage);
    await authPage.locator('[data-sp-add="clock"]').click();
    await authPage.locator('#sp-card-size').selectOption('small');
    const card = authPage.locator('#sp-editor-canvas [data-kind="clock"]');
    const small = await card.boundingBox();
    await authPage.locator('#sp-card-size').selectOption('wide');
    expect((await card.boundingBox())!.width).toBeGreaterThan(small!.width + 50);
    await authPage.locator('#sp-card-w').fill('280');
    await authPage.locator('#sp-card-h').fill('160');
    await authPage.locator('#sp-card-x').fill('40');
    const rect = Object.fromEntries(await Promise.all(['x', 'y', 'w', 'h'].map(async key => [key, Number(await authPage.locator('#sp-card-' + key).inputValue())])));
    expect(rect).toMatchObject({ x: 40, w: 280, h: 160 });
    const rendered = await card.evaluate(el => ({ width: el.getBoundingClientRect().width,
      canvasWidth: el.parentElement!.getBoundingClientRect().width, logicalWidth: Number((el.parentElement as HTMLElement).dataset.outputWidth) }));
    expect(rendered.width).toBeCloseTo(280 * rendered.canvasWidth / rendered.logicalWidth, 1);
    await authPage.locator('#sp-properties-toggle').click();
    await expect(authPage.locator('#sp-page-properties')).toBeVisible();
    await expect(authPage.locator('#sp-inspector-form')).toBeHidden();
    await authPage.locator('#sp-component-properties').click();
    await expect(authPage.locator('#sp-card-w')).toHaveValue('280');
    await savePanel(authPage);
    await authPage.reload(); await openPanel(authPage);
    expect((await smartState(authPage)).screenPanelConfig.pages[0].cards[0].rect).toMatchObject(rect);
  });

  test('WEB-PANEL-GEOMETRY-001: safety margin, minimums, alignment, lock and history stay local', async ({ authPage: page }, info) => {
    await page.setViewportSize({ width: 1440, height: 950 });
    await resetPanel(page); await openPanel(page);
    await page.locator('[data-sp-layout-mode="canvas"]').click();
    await page.locator('[data-sp-add="clock"]').click();
    const card = page.locator('#sp-editor-canvas [data-kind="clock"]');
    const rect = () => page.evaluate(() => (window as any).AppState._spModel.config.pages[0].cards[0].rect);
    await expect(page.locator('#sp-minimum')).toContainText('208 × 144');
    expect(await rect()).toEqual({ x: 8, y: 8, w: 208, h: 144 });
    for (const [index, x, y] of [[2,264,8], [5,264,328], [1,136,328], [4,136,168], [0,8,168], [3,8,8]]) {
      await page.locator('[data-sp-align="' + index + '"]').click();
      expect(await rect()).toMatchObject({ x, y });
    }
    for (const [key, value, clamped] of [['w','121','208'], ['h','81','144'], ['x','-5','8'], ['y','999','328']]) {
      const input = page.locator('#sp-card-' + key);
      await input.fill(value); await input.blur();
      await expect(input).toHaveValue(clamped);
    }
    const bottom = await rect();
    await page.locator('#sp-undo').click(); expect(await rect()).toMatchObject({ y: 8 });
    await page.locator('#sp-redo').click(); expect(await rect()).toEqual(bottom);
    await page.locator('#sp-lock-position').click();
    await expect(card).toHaveClass(/is-locked/);
    await expect(card.locator('.sp-resize-handle')).toHaveCount(0);
    for (const selector of ['#sp-card-delete', '#sp-card-x', '#sp-card-size', '[data-sp-align="1"]']) {
      await expect(page.locator(selector)).toBeDisabled();
    }
    await card.press('ArrowRight');
    await page.locator('[data-sp-layout-mode="template"]').click();
    await expect(page.locator('#sp-layout-error')).toHaveText('请先解锁位置');
    expect(await rect()).toEqual(bottom);
    await page.screenshot({ path: info.outputPath('geometry-locked.png'), fullPage: true });
    await page.locator('#sp-undo').click(); await expect(card).not.toHaveClass(/is-locked/);
    await page.locator('#sp-redo').click(); await expect(card).toHaveClass(/is-locked/);
    await page.locator('#sp-global-settings').click();
    await page.locator('#sp-display-ref').selectOption('');
    await page.locator('#sp-display-ref').selectOption('display_main');
    expect(await rect()).toEqual(bottom);
    await expect(card).toHaveClass(/is-locked/);
    await expectDraftOnly(page);
    await savePanel(page);
    const saved = (await smartState(page)).screenPanelConfig;
    expect(saved.pages[0].cards[0].rect).toEqual(bottom);
    expect(JSON.stringify(saved)).not.toMatch(/editorLocked|freePixels|preview/);
  });

  test('WEB-PANEL-GEOMETRY-002: rejected drops and collisions preserve valid geometry and redo history', async ({ authPage: page }) => {
    await page.setViewportSize({ width: 1440, height: 950 });
    await resetPanel(page); await openPanel(page);
    await page.locator('[data-sp-layout-mode="canvas"]').click();
    await page.locator('[data-sp-add="clock"]').click();
    const canvas = page.locator('#sp-editor-canvas'), clock = canvas.locator('[data-kind="clock"]');
    const config = () => page.evaluate(() => {
      const m = (window as any).AppState._spModel;
      return { rects: m.config.pages[0].cards.map((card: any) => card.rect),
        redo: !(document.getElementById('sp-redo') as HTMLButtonElement).disabled };
    });
    const initial = await config();
    const status = page.locator('[data-sp-add="status"]');
    await status.dragTo(clock);
    await expect(page.locator('#sp-layout-error')).toContainText('空间不足');
    await status.dragTo(canvas.locator('.sp-device-footer'));
    await expect(page.locator('#sp-layout-error')).toContainText('导航栏');
    expect(await config()).toEqual(initial);
    await status.click();
    const two = await config();
    expect(two.rects[1]).toEqual({ x: 224, y: 8, w: 176, h: 72 });
    await page.locator('[data-sp-align="5"]').click();
    await page.locator('#sp-undo').click();
    const before = await config(); expect(before.redo).toBe(true);
    await page.locator('[data-sp-align="0"]').click();
    await expect(page.locator('#sp-layout-error')).toContainText('间距');
    await page.locator('#sp-card-x').fill('223'); await page.locator('#sp-card-x').blur();
    await expect(page.locator('#sp-card-x')).toHaveValue('224');
    const box = (await clock.boundingBox())!;
    await page.mouse.move(box.x + 20, box.y + 20); await page.mouse.down();
    await page.mouse.move(box.x + 90, box.y + 20, { steps: 6 });
    await expect(clock).toHaveClass(/is-invalid/);
    await page.mouse.up();
    expect(await config()).toEqual(before);
    await page.locator('#sp-redo').click(); expect((await config()).rects[1].y).toBe(400);
    await expectDraftOnly(page);
  });

  test('WEB-PANEL-GEOMETRY-003: snap, keyboard nudging, drag cancellation and preview cannot execute', async ({ authPage: page }, info) => {
    await page.setViewportSize({ width: 1440, height: 950 });
    await resetPanel(page); await openPanel(page);
    await page.locator('[data-sp-layout-mode="canvas"]').click();
    await page.locator('[data-sp-add="clock"]').click();
    const canvas = page.locator('#sp-editor-canvas'), clock = canvas.locator('[data-kind="clock"]');
    const state = () => page.evaluate(() => (window as any).AppState._spModel.config);
    await expect(canvas).toHaveClass(/is-grid-snapped/);
    await clock.press('ArrowRight'); await expect(page.locator('#sp-card-x')).toHaveValue('16');
    await expect(page.locator('#sp-config button', { hasText: '8 px 吸附' })).toHaveCount(1);
    await page.locator('#sp-grid-snap').click();
    await expect(page.locator('#sp-grid-snap')).toHaveAttribute('aria-pressed', 'false');
    await clock.press('ArrowRight'); await expect(page.locator('#sp-card-x')).toHaveValue('17');
    await page.locator('#sp-grid-snap').click();
    await expect(page.locator('#sp-grid-snap')).toHaveAttribute('aria-pressed', 'true');
    await expect(canvas).toHaveClass(/is-grid-snapped/);
    const box = (await clock.boundingBox())!;
    const drag = async () => {
      await page.mouse.move(box.x + 30, box.y + 30); await page.mouse.down();
      await page.mouse.move(box.x + 90, box.y + 90, { steps: 5 });
    };
    const before = await state();
    await drag(); await expect(canvas).toHaveClass(/is-dragging/);
    await page.keyboard.press('Escape'); await page.mouse.up();
    await expect(canvas).not.toHaveClass(/is-dragging/);
    expect(await state()).toEqual(before);
    await drag(); await page.mouse.up();
    const moved = await state(), rect = moved.pages[0].cards[0].rect;
    expect(rect.x % 8).toBe(0); expect(rect.y % 8).toBe(0); expect(rect.x).toBeGreaterThan(17);
    await page.locator('#sp-undo').click(); expect(await state()).toEqual(before);
    await page.locator('#sp-redo').click(); expect(await state()).toEqual(moved);
    await page.locator('#sp-page-preset').selectOption('motor');
    await page.locator('#sp-page-add').click();
    await expect(canvas.locator('.sp-motor-actions button')).toHaveCount(3);
    const original = await state();
    await page.locator('#sp-preview-toggle').click();
    await expect(page.locator('#sp-preview-toggle')).toHaveAttribute('aria-pressed', 'true');
    await expect(page.locator('#sp-save-config')).toBeHidden();
    await expect(page.locator('#sp-inspector')).toBeHidden();
    await expect(page.locator('.sp-toolbox')).toBeHidden();
    await expect(canvas.locator('.sp-resize-handle')).toHaveCount(0);
    const actions = canvas.locator('.sp-motor-actions button');
    await expect(actions).toHaveCount(3);
    for (const button of await actions.all()) {
      await expect(button).toBeDisabled();
      const box = (await button.boundingBox())!;
      await page.mouse.click(box.x + box.width / 2, box.y + box.height / 2);
    }
    await page.locator('#sp-save-config').dispatchEvent('click');
    await canvas.press('Control+z');
    await canvas.locator('.sp-device-footer button').first().click();
    await expect(clock).toBeVisible();
    await expect(clock).not.toHaveAttribute('tabindex', '0');
    await page.screenshot({ path: info.outputPath('geometry-preview.png'), fullPage: true });
    await page.locator('#sp-preview-toggle').click();
    await clock.click();
    await expect(clock).toHaveClass(/is-selected/);
    await expect(clock.locator('.sp-resize-handle')).toBeVisible();
    expect(await state()).toEqual(original);
    await expectDraftOnly(page);
  });

  test('WEB-PANEL-021: free canvas additions preserve neighbors and cancelled drag rolls back', async ({ authPage }) => {
    await resetPanel(authPage); await openPanel(authPage);
    await authPage.locator('[data-sp-add="clock"]').click();
    await authPage.locator('#sp-card-size').selectOption('small');
    const first = authPage.locator('#sp-editor-canvas [data-kind="clock"]');
    const before = await first.getAttribute('style');
    await authPage.locator('[data-sp-add="status"]').click();
    expect(await first.getAttribute('style')).toEqual(before);
    await first.evaluate(el => { el.setAttribute('data-original-node', 'true'); el.addEventListener('pointerdown', e => { (window as any).testPointerId = (e as PointerEvent).pointerId; }, { once: true }); });
    const box = (await first.boundingBox())!;
    await authPage.mouse.move(box.x + 30, box.y + 30); await authPage.mouse.down();
    await authPage.mouse.move(box.x + 46, box.y + 54, { steps: 4 });
    await authPage.waitForTimeout(8500);
    await expect(first).toHaveAttribute('data-original-node', 'true');
    await authPage.evaluate(() => document.dispatchEvent(new PointerEvent('pointerup', { pointerId: 999 })));
    await expect(authPage.locator('#sp-editor-canvas')).toHaveClass(/is-dragging/);
    await authPage.evaluate(() => document.dispatchEvent(new PointerEvent('pointercancel', { pointerId: (window as any).testPointerId })));
    await authPage.mouse.up();
    expect(await first.getAttribute('style')).toEqual(before);
  });

  test('WEB-PANEL-022: chart connects interleaved sources and preserves actual time gaps', async ({ authPage }) => {
    await resetPanel(authPage); await openPanel(authPage);
    let points = [0, 1, 2, 3].map(i => ({ seq: 1 + i * 7, uptimeMs: 1000 + i * 1000, value: 10 + i, restored: false }));
    let release!: () => void;
    const delayed = new Promise<void>(resolve => { release = resolve; });
    await authPage.route('**/api/periph-exec/history?*', async route => {
      await delayed;
      await route.fulfill({ json: { success: true, data: { points } } });
    });
    await generateThreeScreens(authPage);
    const request = authPage.waitForRequest('**/api/periph-exec/history?*');
    await authPage.locator('#sp-page-tabs [data-page-id="trend"]').click();
    await request;
    await authPage.locator('[data-sp-layout-mode="canvas"]').click();
    await authPage.locator('#sp-preview-toggle').click();
    release();
    const chart = authPage.locator('#sp-editor-canvas .sp-line-chart').first();
    await expect(chart.locator('polyline')).toHaveCount(3);
    await expect(chart.locator('circle')).toHaveCount(4);
    await expect(authPage.locator('#sp-editor-canvas .sp-panel-card[tabindex], #sp-editor-canvas .sp-resize-handle')).toHaveCount(0);
    await authPage.locator('#sp-preview-toggle').click();
    await expect(authPage.locator('#sp-editor-canvas .sp-panel-card[tabindex]').first()).toBeVisible();
    points[2].uptimeMs = 100000; points[3].uptimeMs = 101000;
    await authPage.locator('#sp-preview-refresh-btn').click();
    await expect(chart.locator('polyline')).toHaveCount(2);
    points = points.slice(0, 1);
    await authPage.locator('#sp-preview-refresh-btn').click();
    await expect(chart.locator('polyline')).toHaveCount(0);
    await expect(chart.locator('circle')).toHaveCount(1);
  });

  test('WEB-PANEL-023: typed selectable sources preserve missing bindings during unrelated edits', async ({ authPage }) => {
    await resetPanel(authPage); await openPanel(authPage);
    await authPage.locator('[data-sp-add="gauge"]').click();
    const options = await authPage.locator('#sp-card-source option').evaluateAll(items => items.map(item => (item as HTMLOptionElement).value).filter(Boolean));
    expect(options.length).toBeGreaterThan(1);
    const choices = (await (await authPage.request.get('/api/screen-panel/choices?kind=all&pageSize=50')).json()).data.items;
    expect(options.every(ref => choices.some((c: any) => (c.ref || c.sourceRef || c.controlRef) === ref && (c.type || c.valueType) === 'number'))).toBe(true);
    await authPage.locator('#sp-card-source').selectOption(options[0]);
    await authPage.locator('#sp-card-source').selectOption(options[1]);
    await expect(authPage.locator('#sp-card-source')).toHaveValue(options[1]);
    const config = { schemaVersion: 1, displayRef: 'display_main', settings: { homePageId: 'home' }, pages: [{ id: 'home', title: '首页', layoutMode: 'canvas', logicalWidth: 480, logicalHeight: 480, cards: [{ id: 'missing', kind: 'data', visualType: 'gauge', sourceRef: 'missing.sensor', title: '未连接来源', rect: { x: 8, y: 8, w: 240, h: 140 } }] }] };
    await authPage.locator('#sp-import-file').setInputFiles({ name: 'missing.json', mimeType: 'application/json', buffer: Buffer.from(JSON.stringify({ config })) });
    await authPage.locator('#sp-editor-canvas [data-card-id="missing"]').click();
    await authPage.locator('#sp-card-title').fill('保留离线绑定');
    await expect(authPage.locator('#sp-card-source')).toHaveValue('missing.sensor');
    await authPage.locator('#sp-save-config').click();
    await expect(authPage.locator('#sp-page-message')).toContainText('“首页 / 保留离线绑定”数据来源不可用');
    await expect(authPage.locator('#sp-card-source')).toHaveValue('missing.sensor');
    await expectDraftOnly(authPage);
  });

  test('WEB-PANEL-015: one workspace previews live drafts with one save', async ({ authPage }) => {
    await resetPanel(authPage); await openPanel(authPage);
    await expect(authPage.locator('.sp-top-tabs')).toHaveCount(0);
    await expect(authPage.locator('.sp-property-tabs > button')).toHaveText(['页面属性', '组件属性', '全局属性']);
    await expect(authPage.locator('#sp-save-config')).toBeVisible();
    await expect(authPage.locator('#sp-preview-source, #sp-preview-pagination, #sp-card-apply, #sp-history-save')).toHaveCount(0);
    await generateThreeScreens(authPage);
    await expect(authPage.locator('#sp-editor-canvas')).toBeVisible();
    await expect(authPage.locator('#sp-layout-editor > summary')).toHaveCount(0);
    await expect(authPage.locator('#sp-editor-canvas .sp-weather-main')).toBeVisible();
    expect((await smartState(authPage)).screenPanelConfig.pages[0].cards).toHaveLength(0);
    await openEditor(authPage); await savePanel(authPage);
    await expect(authPage.locator('#sp-editor-canvas .sp-weather-main')).toBeVisible();
    await expect(authPage.locator('#sp-save-config')).toBeVisible();
  });

  test('WEB-PANEL-016: five footer entries and more menu reach every saved page', async ({ authPage }) => {
    await resetPanel(authPage); await openPanel(authPage); await generateThreeScreens(authPage); await savePanel(authPage);
    const footer = authPage.locator('#sp-editor-canvas .sp-device-footer button');
    await expect(footer).toHaveCount(5);
    for (const id of ['home', 'trend', 'motor', 'controls', 'system']) {
      await authPage.locator(`#sp-editor-canvas [data-sp-editor-page="${id}"]`).click();
      await expect(authPage.locator(`#sp-editor-canvas [data-sp-editor-page="${id}"]`)).toHaveClass(/is-active/);
    }
    await openEditor(authPage); await authPage.locator('#sp-page-add').click(); await savePanel(authPage);
    await authPage.locator('#sp-editor-canvas [data-sp-editor-page="__more__"]').click();
    await expect(authPage.locator('#sp-editor-canvas .sp-nav-more button')).toHaveCount(6);
    await authPage.locator('#sp-editor-canvas .sp-nav-more button').last().click();
    await expect(authPage.locator('#sp-editor-canvas .sp-empty-surface')).toBeVisible();
    const counts = (await smartState(authPage)).requestCounts;
    expect(counts['POST /api/screen-panel/execute'] || 0).toBe(0);
  });

  test('WEB-PANEL-019: custom one and two page layouts survive save reload and home deletion', async ({ authPage }) => {
    await resetPanel(authPage); await openPanel(authPage); await openEditor(authPage);
    await expect(authPage.locator('#sp-page-tabs .sp-page-tab')).toHaveCount(1);
    await authPage.locator('[data-sp-add="clock"]').click();
    await authPage.locator('#sp-card-title').fill('自定义时钟');
    await savePanel(authPage);
    const originalId = (await smartState(authPage)).screenPanelConfig.pages[0].id;
    await authPage.reload(); await openPanel(authPage);
    await expect(authPage.locator('#sp-editor-canvas .sp-device-footer button')).toHaveCount(1);
    await expect(authPage.locator('#sp-editor-canvas .sp-card-title')).toContainText('自定义时钟');
    await openEditor(authPage);
    await authPage.locator('#sp-page-preset').selectOption('blank');
    await authPage.locator('#sp-page-add').click();
    await expect(authPage.locator('#sp-page-tabs .sp-page-tab')).toHaveCount(2);
    await authPage.locator('#sp-page-home').click();
    await savePanel(authPage);
    const twoPages = (await smartState(authPage)).screenPanelConfig;
    const customId = twoPages.pages[1].id;
    expect(twoPages.pages.map((item: any) => item.id)).toEqual([originalId, customId]);
    expect(twoPages.settings.homePageId).toBe(customId);
    await authPage.reload(); await openPanel(authPage);
    await expect(authPage.locator('#sp-editor-canvas .sp-device-footer button')).toHaveCount(2);
    await expect(authPage.locator(`#sp-editor-canvas [data-sp-editor-page="${customId}"]`)).toHaveClass(/is-active/);
    await authPage.locator(`#sp-editor-canvas [data-sp-editor-page="${originalId}"]`).click();
    await expect(authPage.locator('#sp-editor-canvas .sp-card-title')).toContainText('自定义时钟');
    await openEditor(authPage);
    await authPage.locator(`#sp-page-tabs [data-page-id="${customId}"]`).click();
    await authPage.locator('#sp-page-delete').click();
    await savePanel(authPage);
    const singlePage = (await smartState(authPage)).screenPanelConfig;
    expect(singlePage.pages.map((item: any) => item.id)).toEqual([originalId]);
    expect(singlePage.settings.homePageId).toBe(originalId);
    expect(singlePage.settings.bottomNavPageIds).toEqual([originalId]);
    await authPage.reload(); await openPanel(authPage);
    await expect(authPage.locator('#sp-editor-canvas .sp-device-footer button')).toHaveCount(1);
    await expect(authPage.locator(`#sp-editor-canvas [data-sp-editor-page="${originalId}"]`)).toHaveClass(/is-active/);
    await openEditor(authPage); await authPage.locator('#sp-page-delete').click();
    await expect(authPage.locator('#sp-page-message')).toHaveText('至少保留一个页面');
    await expect(authPage.locator('#sp-page-tabs .sp-page-tab')).toHaveCount(1);
    expect((await smartState(authPage)).requestCounts['POST /api/screen-panel/execute'] || 0).toBe(0);
  });

  test('WEB-PANEL-013: inherited appearance and logical zero brightness save together', async ({ authPage }) => {
    await resetPanel(authPage); await openPanel(authPage); await generateThreeScreens(authPage);
    await authPage.locator('#sp-global-settings').click();
    await authPage.locator('#sp-theme-id').selectOption('light');
    await expect(authPage.locator('#sp-editor-canvas')).toHaveAttribute('data-theme', 'light');
    await expect(authPage.locator('#sp-editor-canvas .sp-device-footer .is-active .sp-icon')).toHaveCSS('stroke', 'rgb(0, 122, 116)');
    const brightness = authPage.locator('#sp-brightness');
    const before = await brightness.inputValue();
    await brightness.evaluate((input: HTMLInputElement) => {
      for (const value of ['50', '23', '0']) {
        input.value = value;
        input.dispatchEvent(new Event('input', { bubbles: true }));
      }
      input.dispatchEvent(new Event('change', { bubbles: true }));
    });
    await expect(authPage.locator('#sp-brightness-output')).toHaveText('最低亮度');
    await authPage.locator('#sp-undo').click();
    await expect(brightness).toHaveValue(before);
    await expect(authPage.locator('#sp-brightness-output')).toHaveText(before + '%');
    await expect(authPage.locator('#sp-theme-id')).toHaveValue('light');
    await authPage.locator('#sp-redo').click();
    await expect(brightness).toHaveValue('0');
    await authPage.locator('#sp-touch-beep').uncheck();
    await authPage.locator('#sp-confirm-idle').fill('120'); await authPage.locator('#sp-confirm-idle').dispatchEvent('change');
    await authPage.locator('#sp-idle-sleep').selectOption('0');
    await authPage.locator('#sp-properties-toggle').click();
    await authPage.locator('#sp-page-theme').selectOption('dark');
    await expect(authPage.locator('#sp-editor-canvas')).toHaveAttribute('data-theme', 'dark');
    await authPage.locator('#sp-page-theme').selectOption('');
    await savePanel(authPage);
    expect((await smartState(authPage)).screenPanelConfig.settings).toMatchObject({brightnessPercent:0,touchBeepEnabled:false,controlConfirmIdleSeconds:120,idleSleepSeconds:0,themeId:'light'});
  });

  test('WEB-PANEL-008: library drag and immediate properties edit only the draft', async ({ authPage }) => {
    await resetPanel(authPage); await openPanel(authPage); await openEditor(authPage);
    await authPage.locator('[data-sp-add="clock"]').scrollIntoViewIfNeeded();
    await authPage.locator('[data-sp-add="clock"]').dragTo(authPage.locator('#sp-editor-canvas'), { targetPosition: { x: 80, y: 80 } });
    await expect(authPage.locator('#sp-editor-canvas [data-kind="clock"]')).toHaveCount(1);
    await authPage.locator('#sp-card-title').fill('现场时钟');
    await expect(authPage.locator('#sp-editor-canvas')).toContainText('现场时钟');
    expect((await smartState(authPage)).requestCounts['POST /api/screen-panel/config'] || 0).toBe(0);
    await savePanel(authPage);
    expect((await smartState(authPage)).screenPanelConfig.pages[0].cards[0].title).toBe('现场时钟');
  });

  test('WEB-PANEL-002: rotated canvas inverse drag preserves safe wire data', async ({ authPage }) => {
    await resetPanel(authPage); await openPanel(authPage); await openEditor(authPage);
    const config = {schemaVersion:1,displayRef:'display_main',settings:{homePageId:'home'},pages:[{id:'home',title:'旋转页',layoutId:'detail',layoutMode:'canvas',logicalWidth:480,logicalHeight:320,rotation:90,cards:[{id:'temp',kind:'data',visualType:'value',title:'温度',sourceRef:'modbus.boiler.temperature',iconId:'custom-icon',rect:{x:24,y:32,w:160,h:96}}]}]};
    await authPage.locator('#sp-import-file').setInputFiles({name:'layout.json',mimeType:'application/json',buffer:Buffer.from(JSON.stringify({config}))});
    await openEditor(authPage);
    const canvas = authPage.locator('#sp-editor-canvas');
    await expect(canvas).toHaveAttribute('data-output-width','320');
    await expect(canvas).toHaveAttribute('data-output-height','480');
    const card = canvas.locator('.sp-panel-card'); const box = await card.boundingBox();
    await authPage.mouse.move(box!.x+box!.width/2,box!.y+box!.height/2); await authPage.mouse.down();
    await authPage.mouse.move(box!.x+box!.width/2+48,box!.y+box!.height/2,{steps:6}); await authPage.mouse.up();
    await savePanel(authPage);
    const wire = (await smartState(authPage)).screenPanelConfig;
    expect(wire.pages[0]).toMatchObject({logicalWidth:480,logicalHeight:320,rotation:90});
    expect(wire.pages[0].cards[0].rect.y).toBeLessThan(32);
    expect(JSON.stringify(wire)).not.toMatch(/apiKey|password|secret/);
  });

  test('WEB-PANEL-003: shared history saves revisions and conflicts preserve the live draft', async ({ authPage }) => {
    await resetPanel(authPage); await openPanel(authPage); await generateThreeScreens(authPage);
    await selectComponent(authPage,'trend','line');
    const unavailable = authPage.locator('#sp-history-sources option[value="legacy.missing"]');
    // Check the option itself. Its parent select must remain usable for other sources.
    await expect(unavailable).toHaveJSProperty('disabled', true);
    await expect(authPage.locator('#sp-history-sources')).toBeEnabled();
    await expect(unavailable).toHaveJSProperty('selected', true);
    await expect(unavailable).toContainText('不可用，保留');
    await authPage.locator('#sp-history-sources').selectOption(['modbus.boiler.temperature','can.motor.rpm']);
    const post = authPage.waitForRequest(r=>r.method()==='POST' && new URL(r.url()).pathname==='/api/periph-exec/history/config');
    await savePanel(authPage); expect((await post).postDataJSON()).toMatchObject({expectedRevision:0,enabled:true});
    expect((await smartState(authPage)).historyConfig.sourceAllowlist).toEqual(expect.arrayContaining(['modbus.boiler.temperature','can.motor.rpm','legacy.missing']));
    await authPage.locator('#sp-card-title').fill('保留这个草稿');
    await changeSavedPanel(authPage); await authPage.locator('#sp-save-config').click();
    await expect(authPage.locator('#sp-page-message')).toContainText('设备配置已更新');
    await expect(authPage.locator('#sp-dirty-state')).toHaveText('有未保存修改');
    await authPage.evaluate(()=>{Object.keys(localStorage).filter(key=>key.startsWith('fastbee.screenPanel.draft.')).forEach(key=>localStorage.removeItem(key));});
    await authPage.locator('#sp-refresh-btn').click();
    await expect(authPage.locator('#sp-page-tabs [data-page-id="trend"]')).toHaveClass(/is-active/);
    await expect(authPage.locator('#sp-card-title')).toHaveValue('保留这个草稿');
    await expect(authPage.locator('#sp-editor-canvas')).toContainText('保留这个草稿');
  });

  test('WEB-PANEL-004: one contextual Seniverse form preserves stored key and never stores draft secrets', async ({ authPage }) => {
    await resetPanel(authPage); await openPanel(authPage); await generateThreeScreens(authPage);
    await selectComponent(authPage,'home','weather');
    await expect(authPage.locator('#sp-weather-key')).toHaveCount(1);
    await expect(authPage.locator('#sp-source-field')).toBeHidden();
    await expect(authPage.locator('#sp-weather-key')).toHaveAttribute('placeholder','已设置，留空保留');
    await authPage.locator('#sp-weather-location').fill('beijing');
    const post=authPage.waitForRequest(r=>r.method()==='POST'&&new URL(r.url()).pathname==='/api/screen-panel/weather');
    await savePanel(authPage); expect((await post).postDataJSON()).toMatchObject({apiKey:'',location:'beijing',expectedRevision:1});
    await authPage.locator('#sp-weather-key').fill('never-persist-this-key');
    await authPage.locator('#sp-card-title').fill('新天气名称'); await authPage.waitForTimeout(220);
    expect(await authPage.evaluate(()=>JSON.stringify(localStorage))).not.toContain('never-persist-this-key');
    await authPage.locator('#sp-refresh-btn').click();
    await selectComponent(authPage,'home','weather');
    await expect(authPage.locator('#sp-weather-key')).toHaveValue('never-persist-this-key');
  });

  test('WEB-PANEL-WEATHER-001: keyless city and explicit save fit a narrow inspector and retain the disabled weather binding', async ({ authPage: page }, info) => {
    await resetPanel(page);
    expect((await page.request.post('/api/test/smart-panel-reset?weather=open-meteo')).ok()).toBeTruthy();
    const remote: string[] = [];
    page.on('request', request => {
      if (/open-meteo\.com|geonames\.org|creativecommons\.org/.test(new URL(request.url()).hostname)) remote.push(request.url());
    });
    await openPanel(page);
    await expect(page.locator('#sp-generate-four-screen')).toBeHidden();
    await generateThreeScreens(page);
    await page.setViewportSize({ width: 360, height: 820 });
    await selectComponent(page, 'home', 'weather');
    await expect(page.locator('#sp-card-title')).toHaveValue('天气');
    await expect(page.locator('#sp-weather-enabled')).toBeChecked();
    await expect(page.locator('#sp-weather-key')).toBeHidden();
    await expect(page.locator('#sp-weather-interval')).toBeHidden();
    await expect(page.locator('#sp-weather-provider')).toHaveValue('open-meteo');
    await expect(page.locator('#sp-weather-interval')).toHaveValue('1800');
    await expect(page.locator('#sp-weather-credits a')).toHaveText(['Open-Meteo', 'GeoNames', 'CC BY 4.0']);
    await page.locator('#sp-weather-location').fill('杭州');
    const write = page.waitForRequest(r => r.method() === 'POST' && new URL(r.url()).pathname === '/api/screen-panel/weather');
    await page.locator('#sp-weather-save').click();
    const payload = (await write).postDataJSON();
    expect(payload).toMatchObject({ location: '杭州', enabled: true, provider: 'open-meteo', intervalSeconds: 1800 });
    expect(payload).not.toHaveProperty('apiKey');
    expect(payload).not.toHaveProperty('clearApiKey');
    await expect(page.locator('#sp-weather-status')).toContainText('杭州');
    await expect(page.locator('#sp-dirty-state')).toHaveText('已保存');
    expect((await smartState(page)).requestCounts['POST /api/screen-panel/config']).toBe(1);
    await page.locator('#sp-weather-credits').scrollIntoViewIfNeeded();
    expect(await page.locator('#sp-weather-properties').evaluate(node => node.scrollWidth <= node.clientWidth + 1)).toBe(true);
    await page.screenshot({ path: info.outputPath('weather-360.png') });
    await page.locator('#sp-weather-enabled').uncheck();
    await page.locator('#sp-weather-save').click();
    await expect(page.locator('#sp-weather-status')).toHaveText('天气已停用');
    await expect(page.locator('#sp-weather-refresh')).toBeDisabled();
    await expect(page.locator('#sp-editor-canvas [data-kind="weather"]')).toContainText('天气未开启');
    expect((await smartState(page)).screenPanelConfig.pages[0].cards.find((card: any) => card.kind === 'weather').sourceRef).toBe('weather.local');
    expect(remote).toEqual([]);
  });

  test('WEB-PANEL-WEATHER-002: switching providers keeps the stored key, drops unsaved credentials and preserves English cities', async ({ authPage: page }) => {
    await resetPanel(page); await openPanel(page); await generateThreeScreens(page);
    await selectComponent(page, 'home', 'weather');
    await page.locator('#sp-weather-key').fill('must-not-be-forwarded');
    await page.locator('#sp-weather-options summary').click();
    await page.locator('#sp-weather-provider').selectOption('open-meteo');
    await expect(page.locator('#sp-weather-key')).toHaveValue('');
    await expect(page.locator('#sp-weather-key')).toBeHidden();
    await page.locator('#sp-weather-location').fill('New York');
    const write = page.waitForRequest(r => r.method() === 'POST' && new URL(r.url()).pathname === '/api/screen-panel/weather');
    await page.locator('#sp-weather-save').click();
    const payload = (await write).postDataJSON();
    expect(payload).not.toHaveProperty('apiKey');
    expect(payload).not.toHaveProperty('clearApiKey');
    await expect(page.locator('#sp-weather-status')).toContainText('New York');
    expect((await smartState(page)).screenWeather).toMatchObject({ provider: 'open-meteo', hasApiKey: true });
    await page.locator('#sp-weather-provider').selectOption('seniverse');
    await expect(page.locator('#sp-weather-key')).toHaveAttribute('placeholder', '已设置，留空保留');
    await page.locator('#sp-weather-location').fill('beijing');
    await page.locator('#sp-weather-save').click();
    await expect(page.locator('#sp-weather-status')).toContainText('beijing');
    expect((await smartState(page)).screenWeather).toMatchObject({ provider: 'seniverse', hasApiKey: true, location: 'beijing' });
  });

  test('WEB-PANEL-WEATHER-003: a saved city starts idle and the inspector and home card catch up without triggering another weather job', async ({ authPage: page }) => {
    await resetPanel(page);
    expect((await page.request.post('/api/test/smart-panel-reset?weather=open-meteo')).ok()).toBeTruthy();
    await openPanel(page);
    await generateThreeScreens(page);
    await savePanel(page);
    await selectComponent(page, 'home', 'weather');
    const before = (await smartState(page)).requestCounts['POST /api/screen-panel/config'];
    const reading = { city: '曲靖市', description: '雾', temperature: 7.9, condition: 'fog' };
    let saved = false, reads = 0, writes = 0;
    await page.route('**/api/screen-panel/weather*', async route => {
      const response = await route.fetch();
      const body = await response.json();
      if (route.request().method() === 'POST') {
        expect(route.request().postDataJSON()).toMatchObject({ location: 'qujing', provider: 'open-meteo' });
        writes++;
        body.data.status = { status: 'idle', pending: false, preview: {} };
        saved = true;
      } else if (saved) {
        reads++;
        body.data.status = { status: 'ready', preview: reading, automaticRetryAfterMs: 1800000 };
      }
      await route.fulfill({ response, json: body });
    });
    await page.route('**/api/screen-panel/state*', async route => {
      const response = await route.fetch();
      const body = await response.json();
      if (saved) body.data.items['weather.local'] = { ...reading, value: 7.9, unit: '°C', quality: 'good' };
      await route.fulfill({ response, json: body });
    });
    await page.locator('#sp-weather-location').fill('qujing');
    await page.locator('#sp-weather-save').click();
    await expect(page.locator('#sp-dirty-state')).toHaveText('已保存');
    await expect(page.locator('#sp-weather-status')).toContainText('曲靖市 · 雾 · 7.9℃', { timeout: 20000 });
    await expect(page.locator('#sp-editor-canvas [data-kind="weather"]')).toContainText('雾');
    await expect(page.locator('#sp-weather-location')).toHaveValue('qujing');
    expect(reads).toBe(1);
    expect(writes).toBe(1);
    const state = await smartState(page);
    expect(state.requestCounts['POST /api/screen-panel/weather/refresh'] || 0).toBe(0);
    expect(state.requestCounts['POST /api/screen-panel/config']).toBe(before);
  });

  test('WEB-PANEL-WEATHER-004: picture brightness and a speaker touch tone do not require a hardware buzzer', async ({ authPage: page }) => {
    await resetPanel(page); await openPanel(page);
    await page.locator('#sp-global-settings').click();
    await page.route('**/api/screen-panel/state*', async route => {
      const response = await route.fetch();
      const body = await response.json();
      body.data.capabilities = { brightnessContinuous: true, brightnessSoftware: true, touchBeep: true, buzzer: false, touchReady: true };
      await route.fulfill({ response, json: body });
    });
    await page.locator('#sp-preview-refresh-btn').dispatchEvent('click');
    await expect(page.locator('#sp-brightness-output')).toContainText('画面');
    await expect(page.locator('#sp-brightness')).toBeEnabled();
    await expect(page.locator('#sp-touch-beep')).toBeEnabled();
    await expect(page.locator('[data-sp-add="touch-beep"]')).toBeEnabled();
    await expect(page.locator('[data-sp-add="buzzer"]')).toBeDisabled();
    await expect(page.locator('[data-sp-add="buzzer"]')).toHaveText('蜂鸣器');
  });

  test('WEB-PANEL-010: weather update completes before a city edit blocks further requests', async ({ authPage }) => {
    await resetPanel(authPage); await openPanel(authPage); await generateThreeScreens(authPage); await selectComponent(authPage,'home','weather');
    // The initial preview already shows 26.5°C. Wait for the current job's readback.
    const readback = authPage.waitForResponse(response =>
      response.request().method() === 'GET' && new URL(response.url()).pathname === '/api/screen-panel/weather/refresh');
    await authPage.locator('#sp-weather-refresh').click();
    expect((await readback).ok()).toBeTruthy();
    await expect(authPage.locator('#sp-weather-refresh')).toBeEnabled();
    await expect(authPage.locator('#sp-weather-status')).toContainText('26.5℃');
    await authPage.locator('#sp-weather-location').fill('beijing');
    await authPage.locator('#sp-weather-refresh').click();
    await expect(authPage.locator('#sp-page-message')).toContainText('请先保存天气配置');
    expect((await smartState(authPage)).requestCounts['POST /api/screen-panel/weather/refresh']).toBe(1);
  });

  test('WEB-PANEL-010A: manual cooldown keeps the latest weather visible and blocks duplicate refreshes', async ({ authPage: page }) => {
    await resetPanel(page); await openPanel(page); await generateThreeScreens(page); await selectComponent(page,'home','weather');
    await page.route('**/api/screen-panel/weather/refresh*', async route => {
      if (route.request().method() !== 'GET') return route.continue();
      const response = await route.fetch();
      const body = await response.json();
      body.data.preview.temperature = 12.3;
      body.data.manualRetryAfterMs = 300000;
      body.data.automaticRetryAfterMs = 1800000;
      await route.fulfill({ response, json: body });
    });
    const button = page.locator('#sp-weather-refresh');
    await button.click();
    await expect(page.locator('#sp-weather-status')).toContainText('12.3℃');
    await expect(button).toBeDisabled();
    await button.evaluate((element: HTMLButtonElement) => element.click());
    const state = await smartState(page);
    expect(state.requestCounts['POST /api/screen-panel/weather/refresh']).toBe(1);
    expect(state.requestCounts['GET /api/screen-panel/weather/refresh']).toBe(1);
  });

  test('WEB-PANEL-STEPPER-EMPTY: stepper preset saves without a controller and stays unbound when one appears', async ({ authPage: page }, testInfo) => {
    await resetPanel(page);
    const choices = '**/api/screen-panel/choices*';
    await page.route(choices, async route => {
      const response = await route.fetch();
      const body = await response.json();
      body.data.items = body.data.items.filter((item: any) => item.type !== 'motor');
      body.data.total = body.data.items.length;
      await route.fulfill({ response, json: body });
    });
    await openPanel(page);
    const button = page.locator('#sp-page-add');
    await expect(button).toBeVisible();
    await page.locator('#sp-page-preset').selectOption({ label: '步进电机' });
    await button.click();
    const card = page.locator('#sp-editor-canvas [data-kind="motor"]');
    await expect(card).toContainText('未绑定');
    await expect(page.locator('#sp-card-control option')).toHaveText(['请先配置 Modbus 电机']);
    await expect(card.locator('.sp-motor-preview button:enabled')).toHaveCount(0);
    await expectDraftOnly(page);
    await savePanel(page);
    const saved = (await smartState(page)).screenPanelConfig;
    expect(saved.settings.homePageId).toBe('home');
    expect(saved.pages[1].cards[0]).toMatchObject({ kind: 'control', visualType: 'motor', requireConfirmation: true });
    expect(saved.pages[1].cards[0]).not.toHaveProperty('controlRef');
    await page.unroute(choices);
    await page.reload(); await openPanel(page);
    await page.setViewportSize({ width: 390, height: 844 });
    await expect(button).toBeVisible();
    await page.locator('#sp-editor-canvas .sp-device-footer button').filter({ hasText: '步进电机' }).click();
    await expect(card).toContainText('未绑定');
    await page.screenshot({ path: testInfo.outputPath('stepper-unbound-390.png'), fullPage: true });
    await card.click();
    await expect(page.locator('#sp-card-control')).toHaveValue('');
    await expect(page.locator('#sp-card-control option[value="motor.1.12345678"]')).toHaveCount(1);
    expect(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth + 1)).toBeTruthy();
    const counts = (await smartState(page)).requestCounts;
    expect(Object.keys(counts).filter(key => key.startsWith('POST ') && /\/run|\/action|\/command|\/execute/.test(key) && counts[key])).toEqual([]);
  });

  test('WEB-PANEL-STEPPER: append draggable stepper tab, bind explicitly, save and reload without commands', async ({ authPage: page }, testInfo) => {
    await resetPanel(page);
    await page.setViewportSize({ width: 1440, height: 960 });
    await openPanel(page);
    await page.locator('[data-sp-add="clock"]').click();
    await page.locator('#sp-card-title').fill('保留首页');
    await page.locator('#sp-page-preset').selectOption({ label: '步进电机' });
    await page.locator('#sp-page-add').click();
    const canvas = page.locator('#sp-editor-canvas');
    const card = canvas.locator('[data-kind="motor"]');
    await expect(card).toHaveCount(1);
    await expect(card.locator('.sp-motor-actions button')).toHaveText(['正转', '停止', '反转']);
    await expect(card.locator('.sp-motor-preview button:enabled')).toHaveCount(0);
    // The management page's light theme must not override the simulated panel.
    await expect(card.locator('.sp-motor-preview small').first()).toHaveCSS('color', 'rgb(157, 180, 198)');
    await expect(page.locator('#sp-card-control')).toHaveValue('');
    await expect(page.locator('#sp-card-confirm')).toBeChecked();
    await expect(card).toContainText('未绑定');
    await page.locator('#sp-card-control').selectOption('motor.1.12345678');
    const rect = () => page.evaluate(() => (window as any).AppState._spModel.config.pages[1].cards[0].rect);
    const initial = await rect();
    const handle = (await card.locator('.sp-resize-handle').boundingBox())!;
    await page.mouse.move(handle.x + 8, handle.y + 8);
    await page.mouse.down();
    await page.mouse.move(handle.x - 32, handle.y - 16, { steps: 5 });
    await page.mouse.up();
    const resized = await rect();
    expect(resized.w).toBeLessThan(initial.w);
    expect(resized.h).toBeLessThan(initial.h);
    await canvas.screenshot({ path: testInfo.outputPath('stepper-tab.png') });
    await expectDraftOnly(page);
    await savePanel(page);
    const saved = (await smartState(page)).screenPanelConfig;
    expect(saved.settings.homePageId).toBe('home');
    expect(saved.pages[0].cards[0].title).toBe('保留首页');
    expect(saved.pages[1]).toMatchObject({ title: '步进电机', layoutMode: 'canvas' });
    expect(saved.pages[1].cards[0]).toMatchObject({ kind: 'control', visualType: 'motor', controlRef: 'motor.1.12345678',
      requireConfirmation: true, motorSpeed: 10, motorPulse: 100, motorSpeedStep: 1, motorPulseStep: 100, rect: resized });
    await page.reload(); await openPanel(page);
    await page.setViewportSize({ width: 390, height: 844 });
    await canvas.locator('.sp-device-footer button').filter({ hasText: '步进电机' }).click();
    await expect(card).toBeVisible();
    expect(await rect()).toEqual(resized);
    expect(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth + 1)).toBeTruthy();
    await canvas.screenshot({ path: testInfo.outputPath('stepper-tab-390.png') });
    const counts = (await smartState(page)).requestCounts;
    expect(Object.keys(counts).filter(key => key.startsWith('POST ') && /\/run|\/action|\/command|\/execute/.test(key) && counts[key])).toEqual([]);
  });

  test('WEB-PANEL-MOTOR-ROW: forward stop reverse share one row without executing commands', async ({ authPage }, testInfo) => {
    await resetPanel(authPage); await openPanel(authPage); await generateThreeScreens(authPage);
    await selectComponent(authPage, 'motor', 'motor');
    for (const width of [1440, 390, 360]) {
      await authPage.setViewportSize({ width, height: 900 });
      if (await authPage.locator('#sp-properties-close').isVisible()) await authPage.locator('#sp-properties-close').click();
      const row = authPage.locator('#sp-editor-canvas .sp-motor-actions');
      const buttons = row.locator('button');
      await expect(buttons).toHaveText(['正转', '停止', '反转']);
      for (let index = 0; index < 3; index++) await expect(buttons.nth(index)).toBeDisabled();
      await expect(buttons.nth(0)).toHaveClass('sp-motor-forward');
      await expect(buttons.nth(1)).toHaveClass('sp-motor-stop');
      await expect(buttons.nth(2)).toHaveClass('sp-motor-reverse');
      const colors = await buttons.evaluateAll(elements => elements.map((element, index) => {
        const swatch = document.createElement('span');
        swatch.style.color = ['var(--success)', 'var(--danger)', 'var(--sp-accent)'][index];
        element.appendChild(swatch);
        const expected = getComputedStyle(swatch).color;
        swatch.remove();
        const style = getComputedStyle(element);
        return { color: style.color, border: style.borderTopColor, background: style.backgroundColor, expected };
      }));
      for (const item of colors) {
        expect(item.color).toBe(item.expected);
        expect(item.border).toBe(item.expected);
      }
      expect(new Set(colors.map(item => item.color)).size).toBe(3);
      expect(new Set(colors.map(item => item.background)).size).toBe(3);
      const boxes = await buttons.evaluateAll(elements => elements.map(element => {
        const box = element.getBoundingClientRect();
        return { x: box.x, y: box.y, width: box.width, height: box.height, fits: element.scrollWidth <= element.clientWidth && element.scrollHeight <= element.clientHeight };
      }));
      expect(boxes.every(box => box.fits && box.width > 0 && box.height >= 31.5)).toBe(true);
      const parameterBox = await authPage.locator('#sp-editor-canvas .sp-motor-param').last().boundingBox();
      expect(parameterBox).not.toBeNull();
      expect(boxes[0].y).toBeGreaterThanOrEqual(parameterBox!.y + parameterBox!.height);
      for (let index = 1; index < boxes.length; index++) {
        expect(Math.abs(boxes[index].y - boxes[0].y)).toBeLessThan(1);
        expect(Math.abs(boxes[index].width - boxes[0].width)).toBeLessThan(1);
        expect(boxes[index].x).toBeGreaterThan(boxes[index-1].x + boxes[index-1].width);
      }
      await authPage.locator('#sp-editor-frame').screenshot({ path: testInfo.outputPath(`motor-row-${width}.png`) });
    }
    expect((await smartState(authPage)).requestCounts['POST /api/screen-panel/execute'] || 0).toBe(0);
  });

  test('WEB-PANEL-012: motor draft survives partial save and responsive editor keeps one action surface', async ({ authPage }, testInfo) => {
    await resetPanel(authPage); await openPanel(authPage); await generateThreeScreens(authPage);
    await selectComponent(authPage,'motor','motor'); await authPage.locator('#sp-motor-speed').fill('0'); await authPage.locator('#sp-motor-pulse').fill('999');
    await selectComponent(authPage,'home','weather'); await authPage.locator('#sp-weather-location').fill('beijing');
    await changeSavedPanel(authPage); await authPage.locator('#sp-save-config').click();
    await expect(authPage.locator('#sp-page-message')).toContainText(/天气.*已保存/);
    await expect(authPage.locator('#sp-dirty-state')).toHaveText('有未保存修改');
    await selectComponent(authPage,'motor','motor'); await expect(authPage.locator('#sp-motor-speed')).toHaveValue('0');
    await expect(authPage.locator('#sp-motor-pulse')).toHaveValue('999');
    for(const width of [1440,390,360]) {
      await authPage.setViewportSize({width,height:900});
      if(width<1050) {if(await authPage.locator('#sp-properties-close').isVisible()) await authPage.locator('#sp-properties-close').click();await authPage.locator('#sp-global-settings').click();await expect(authPage.locator('#sp-global-properties')).toBeVisible();await authPage.locator('#sp-properties-close').click();}
      expect(await authPage.evaluate(()=>document.documentElement.scrollWidth<=innerWidth+1)).toBe(true);
      await authPage.screenshot({path:testInfo.outputPath(`editor-${width}.png`),fullPage:true});
    }
    expect((await smartState(authPage)).requestCounts['POST /api/screen-panel/execute']||0).toBe(0);
  });
  test('WEB-PANEL-018: draft recovery requires matching device identity and revision', async ({ authPage }) => {
    await resetPanel(authPage); await openPanel(authPage); await openEditor(authPage);
    await authPage.locator('[data-sp-add="clock"]').click();
    await authPage.locator('#sp-card-title').fill('仅属于设备甲');
    await expect.poll(()=>authPage.evaluate(()=>Object.keys(localStorage).filter(key=>key.startsWith('fastbee.screenPanel.draft.')).length)).toBe(1);
    const record=await authPage.evaluate(()=>{const key=Object.keys(localStorage).find(key=>key.startsWith('fastbee.screenPanel.draft.'))!;return {key,payload:JSON.parse(localStorage.getItem(key)!)};});
    expect(record.key).toContain('02:00:00:00:00:01');
    expect(record.payload.deviceMac).toBe('02:00:00:00:00:01');
    let mac='02:00:00:00:00:02';
    await authPage.route('**/api/network/status*',route=>route.fulfill({json:{success:true,data:{macAddress:mac}}}));
    await authPage.locator('#sp-refresh-btn').click();
    await expect(authPage.locator('#sp-editor-canvas .sp-empty-surface')).toBeVisible();
    await expect(authPage.locator('#sp-draft-recovery')).toBeHidden();
    expect(await authPage.evaluate(key=>Boolean(localStorage.getItem(key)),record.key)).toBe(true);
    mac='02:00:00:00:00:01';
    await authPage.locator('#sp-refresh-btn').click();
    await expect(authPage.locator('#sp-draft-recovery')).toBeVisible();
    await expect(authPage.locator('#sp-editor-canvas .sp-empty-surface')).toBeVisible();
    await authPage.locator('#sp-draft-restore').click();
    await expect(authPage.locator('#sp-editor-canvas')).toContainText('仅属于设备甲');
    // An older host-only key is retained but never offered for recovery.
    await authPage.evaluate(record=>{localStorage.removeItem(record.key);const legacy={...record.payload};delete legacy.deviceMac;localStorage.setItem(record.key.replace('.02:00:00:00:00:01',''),JSON.stringify(legacy));},record);
    mac=''; await authPage.locator('#sp-refresh-btn').click();
    await expect(authPage.locator('#sp-editor-canvas .sp-empty-surface')).toBeVisible();
    await expect(authPage.locator('#sp-draft-recovery')).toBeHidden();
    mac='02:00:00:00:00:01'; await authPage.locator('#sp-refresh-btn').click();
    await expect(authPage.locator('#sp-draft-recovery')).toBeHidden();
    await expect(authPage.locator('#sp-editor-canvas .sp-empty-surface')).toBeVisible();
  });

  test('WEB-PANEL-017: unified editor has no toolbar overlap', async ({ authPage }, testInfo) => {
    await resetPanel(authPage); await openPanel(authPage); await generateThreeScreens(authPage); await savePanel(authPage);
    for(const width of [1440,1280,1201,1024,768,390,360,320]) {
      await authPage.setViewportSize({width,height:900}); await openEditor(authPage);
      const bounds = await authPage.evaluate(() => {
        const canvas = document.getElementById('sp-editor-frame')!.getBoundingClientRect();
        const save = document.querySelector('.sp-save-bar')!.getBoundingClientRect();
        const controls = [...document.querySelectorAll<HTMLElement>(
          '.sp-save-bar button,.sp-canvas-toolbar button,.sp-toolbox-nav button,#sp-canvas-size'
        )].filter(el => el.getBoundingClientRect().width);
        const issues: string[] = [];
        controls.forEach((el, i) => {
          const rect = el.getBoundingClientRect();
          const parent = el.closest('.sp-save-bar,.sp-canvas-toolbar,.sp-toolbox-nav')!.getBoundingClientRect();
          const label = el.id || el.innerText;
          if (rect.left < Math.max(0, parent.left) - 1 || rect.right > Math.min(innerWidth, parent.right) + 1 ||
            rect.top < parent.top - 1 || rect.bottom > parent.bottom + 1 ||
            el.scrollWidth > el.clientWidth + 1 || el.scrollHeight > el.clientHeight + 1) issues.push(label);
          for (const sibling of controls.slice(0, i)) {
            const other = sibling.getBoundingClientRect();
            if (Math.min(rect.right, other.right) - Math.max(rect.left, other.left) > 1 &&
              Math.min(rect.bottom, other.bottom) - Math.max(rect.top, other.top) > 1) {
              issues.push(label + ' overlaps ' + sibling.id);
            }
          }
        });
        return { canvasTop: canvas.top, saveBottom: save.bottom, issues };
      });
      await expect(authPage.locator('.sp-save-bar')).toBeVisible();
      expect(bounds.saveBottom).toBeLessThanOrEqual(bounds.canvasTop);
      expect(bounds.issues, `toolbar at ${width}px`).toEqual([]);
      await authPage.locator('#sp-runtime-badge').scrollIntoViewIfNeeded();
      await expect(authPage.locator('#sp-save-config')).toBeVisible();
      if (![1440, 1280, 390, 320].includes(width)) continue;
      await authPage.screenshot({path:testInfo.outputPath(`normal-editor-${width}.png`),fullPage:true});
      await authPage.locator('#sp-preview-toggle').click();
      await expect(authPage.locator('#sp-save-config')).toBeHidden();
      await authPage.screenshot({path:testInfo.outputPath(`normal-preview-${width}.png`),fullPage:true});
      await authPage.locator('#sp-preview-toggle').click();
    }
    // Verify that editor chrome follows a changed host palette, independently
    // of the configured display theme inside the device preview.
    await authPage.locator('#screen-panel-page').evaluate(el => {
      el.style.setProperty('--primary', '#00815b');
      el.style.setProperty('--primary-light', '#e6fff7');
    });
    await expect(authPage.locator('#sp-grid-snap')).toHaveCSS('color', 'rgb(0, 129, 91)');
    await expect(authPage.locator('#sp-grid-snap')).toHaveCSS('background-color', 'rgb(230, 255, 247)');
  });

  test('WEB-PANEL-006: production DISPLAY descriptors support SPI selection and RGB roundtrip', async ({ authPage, navigateTo }) => {
    await navigateTo('peripheral');
    await authPage.locator('#add-peripheral-btn').click();
    const modal = authPage.locator('#peripheral-modal');
    await modal.locator('#peripheral-type-input').selectOption('56');
    await expect(modal.locator('#display-driver')).toHaveValue('st7789');
    await modal.locator('#display-driver').selectOption('ili9341');
    await modal.locator('#display-touch-backend').selectOption('gt911');
    await expect(modal.locator('#display-driver')).toHaveValue('ili9341');
    await expect(modal.locator('#display-touch-fields')).toBeVisible();
    await modal.locator('#display-backend').selectOption('rgb');
    await expect(modal.locator('#display-driver')).toHaveValue('st7701');
    await expect(modal.locator('#display-width')).toHaveValue('480');
    await expect(modal.locator('#display-height')).toHaveValue('480');
    await modal.locator('#display-rgb-fields > summary').click();
    await modal.locator('#peripheral-id-input').fill('ui_rgb_contract');
    await modal.locator('#peripheral-name-input').fill('RGB contract');
    const fields = { mosi: 1, sclk: 2, cs: 42, dc: -1, rgbDe: 40, rgbVsync: 39, rgbHsync: 38, rgbPclk: 41,
      controlSda: 15, controlScl: 7, controlAddress: 36, controlResetMask: 10, controlEnableMask: 32,
      controlBuzzerMask: 64, controlInactiveMask: 32, controlTouchIntMask: 4 };
    for (const [key, value] of Object.entries(fields)) await modal.locator('#display-' + key).fill(String(value));
    for (const [index, pin] of [5, 45, 48, 47, 21, 14, 13, 12, 11, 10, 9, 46, 3, 8, 18, 17].entries()) {
      await modal.locator('#display-rgbData' + index).fill(String(pin));
    }
    await modal.locator('#display-controlBackend').selectOption('tca9554');
    await modal.locator('#save-peripheral-btn').click();
    await expect(modal.locator('#peripheral-error')).toContainText('掩码必须互不重叠');
    await modal.locator('#display-controlInactiveMask').fill('0');
    await modal.locator('#save-peripheral-btn').click();
    await expect(modal.locator('#peripheral-error')).toContainText('蜂鸣器掩码仅支持 CH32V003');
    await modal.locator('#display-controlBackend').selectOption('ch32v003');
    const saved = authPage.waitForRequest(request => request.method() === 'POST' && new URL(request.url()).pathname === '/api/peripherals');
    await modal.locator('#save-peripheral-btn').click();
    const request = await saved;
    const payload = Object.fromEntries(new URLSearchParams(request.postData() || ''));
    expect(payload).toMatchObject({ displayBackend: 'rgb', displayDriver: 'st7701', width: '480', rgbData15: '17', controlBackend: 'ch32v003',
      controlBuzzerMask: '64', controlInactiveMask: '0', controlTouchIntMask: '4', dc: '-1' });
    await expect(modal).toHaveCount(0);
    await authPage.evaluate(() => (window as any).AppState.openPeripheralModal(true, 'ui_rgb_contract'));
    await expect(modal.locator('#display-backend')).toHaveValue('rgb');
    await expect(modal.locator('#display-controlBackend')).toHaveValue('ch32v003');
    await expect(modal.locator('#display-rgbData15')).toHaveValue('17');
    await expect(modal.locator('#display-controlResetMask')).toHaveValue('10');
    await expect(modal.locator('#display-controlBuzzerMask')).toHaveValue('64');
    await expect(modal.locator('#display-controlInactiveMask')).toHaveValue('0');
    await expect(modal.locator('#display-controlTouchIntMask')).toHaveValue('4');
    await modal.locator('#cancel-peripheral-btn').click();
  });

});
