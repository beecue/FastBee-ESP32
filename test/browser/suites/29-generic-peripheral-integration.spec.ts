import { test, expect } from '../fixtures/base.fixture';
import type { Page } from '@playwright/test';
import { enableOptionalUiFeatures } from '../fixtures/optional-features.fixture';
const { MAPPING: privateNames } = require('../../../scripts/web-private-properties');

async function holdPeripheralSaveModule(page: Page) {
  // Cache both modal packages first, since scripts use the same static asset queue.
  await page.evaluate(async () => {
    await (window as any).AppState._loadModals();
    await (window as any).PageLoader.loadPeripheralModals();
  });
  let release!: () => void;
  const ready = new Promise<void>(resolve => { release = resolve; });
  let requests = 0;
  await page.route('**/js/modules/peripheral-save.js*', async route => {
    requests++;
    await ready;
    await route.continue();
  });
  return { release, requests: () => requests };
}

// This suite loads published gzip assets through PageLoader/ModuleLoader and
// the offline API. Suite 28 separately exercises source-level failure cases.
test.describe('Generic peripheral published Web integration', () => {
  test('WEB-GENERIC-006: a delayed save cannot validate a reopened form', async ({ authPage, navigateTo }) => {
    await navigateTo('peripheral');
    const pending = await holdPeripheralSaveModule(authPage);
    const modal = authPage.locator('#peripheral-modal');
    const type = modal.locator('#peripheral-type-input');
    const save = modal.locator('#save-peripheral-btn');
    try {
      await authPage.locator('#add-peripheral-btn').click();
      await type.selectOption('12');
      await save.click();
      await expect(save).toContainText('加载校验');
      await modal.locator('#cancel-peripheral-btn').click();
      await expect(modal).toHaveCount(0);
      await authPage.locator('#add-peripheral-btn').click();
      await type.selectOption('12');
      await expect(save).toBeEnabled();
    } finally {
      pending.release();
    }
    await authPage.waitForFunction(() => typeof (window as any).AppState.savePeripheralConfig === 'function');
    expect(pending.requests()).toBe(1);
    const error = modal.locator('#peripheral-error');
    await expect(error).toBeHidden();
    await save.click();
    await expect(error).toContainText('请填写外设名称');
  });

  test('WEB-GENERIC-005: an incomplete edit cannot become a new peripheral', async ({ authPage, navigateTo }) => {
    await navigateTo('peripheral');
    let release!: () => void;
    const ready = new Promise<void>(resolve => { release = resolve; });
    const writes: string[] = [];
    await authPage.route('**/api/peripherals**', async route => {
      const url = new URL(route.request().url());
      if (route.request().method() !== 'GET') {
        writes.push(url.pathname);
        return route.fulfill({ json: { success: false } });
      }
      if (url.searchParams.get('id') !== 'offline_ina') return route.continue();
      await ready;
      await route.fulfill({ json: { success: false } });
    });
    const modal = authPage.locator('#peripheral-modal');
    const save = modal.locator('#save-peripheral-btn');
    const type = modal.locator('#peripheral-type-input');
    try {
      await authPage.locator('#peripheral-table-body [data-peripheral-action="edit"][data-id="offline_ina"]').click();
      await expect(modal).toBeVisible();
      // Let the catalog finish first. Availability alone cannot unlock an edit.
      await expect(type.locator('option[value="12"]')).toHaveAttribute('data-implemented', 'true');
      await expect(save).toBeDisabled();
      await expect(modal.locator('#peripheral-name-input')).toBeDisabled();
    } finally {
      release();
    }
    await expect(modal.locator('#peripheral-error')).toContainText('外设详情加载失败');
    await expect(save).toBeDisabled();
    await modal.locator('#cancel-peripheral-btn').click();
    await authPage.locator('#add-peripheral-btn').click();
    await type.selectOption('12');
    await expect(save).toBeEnabled();
    await save.click();
    await expect(modal.locator('#peripheral-error')).toContainText('请填写外设名称');
    await modal.locator('#peripheral-name-input').fill('继电器');
    await save.click();
    await expect(modal.locator('#peripheral-error')).toContainText('请填写外设引脚');
    expect(writes).toEqual([]);
  });

  test('WEB-GENERIC-004: screen panel lazy modules preserve the saved rectangular layout', async ({ authPage, navigateTo }, info) => {
    const errors: string[] = [];
    const modules: string[] = [];
    authPage.on('pageerror', error => errors.push(error.message));
    authPage.on('request', request => {
      const pathname = new URL(request.url()).pathname;
      if (/\/js\/modules\/screen-panel(?:-model|-geometry)?\.js$/.test(pathname)) modules.push(pathname);
    });
    await enableOptionalUiFeatures(authPage, ['screenPanel']);
    await authPage.route('**/api/screen-panel/*', async route => {
      const pathname = new URL(route.request().url()).pathname;
      expect(route.request().method()).toBe('GET');
      const data = pathname.endsWith('/config') ? {
        revision: 1, application: { status: 'running' }, capabilities: {},
        config: { schemaVersion: 1, displayRef: null,
          settings: { homePageId: 'home', background: { presetId: 'solid' } },
          pages: [{ id: 'home', title: '横屏', layoutId: 'mixed-grid',
            logicalWidth: 320, logicalHeight: 240, cards: [] }] },
      } : pathname.endsWith('/choices') ? { items: [], total: 0 }
        : { items: {}, application: { status: 'running' } };
      await route.fulfill({ json: { success: true, data } });
    });
    expect(modules).toEqual([]);
    await navigateTo('screen-panel');
    await expect(authPage.locator('#sp-runtime-badge')).toHaveText('运行中');
    await expect(authPage.locator('#sp-canvas-size')).toHaveText('逻辑尺寸 320 × 240');
    await expect(authPage.locator('.page-feature-fallback')).toHaveCount(0);
    expect(modules).toEqual(['/js/modules/screen-panel-model.js', '/js/modules/screen-panel-geometry.js', '/js/modules/screen-panel.js']);
    await expect(authPage.locator('#sp-config')).toBeVisible();
    await expect(authPage.locator('#sp-save-config')).toBeVisible();
    await expect(authPage.locator('#sp-editor-canvas')).toHaveAttribute('data-output-width', '320');
    await expect(authPage.locator('#sp-editor-canvas')).toHaveAttribute('data-output-height', '240');
    for (const width of [1280, 390]) {
      await authPage.setViewportSize({ width, height: 844 });
      await expect(authPage.locator('#sp-editor-frame')).toBeVisible();
      const aspect = await authPage.locator('#sp-editor-canvas').evaluate(node => {
        const rect = node.getBoundingClientRect(); return rect.width / rect.height;
      });
      expect(aspect).toBeCloseTo(320 / 240, 1);
      await expect(authPage.locator('#sp-editor-canvas')).toBeVisible();
      await expect(authPage.locator('#sp-editor-canvas')).toHaveAttribute('data-output-width', '320');
      await expect(authPage.locator('#sp-editor-canvas')).toHaveAttribute('data-output-height', '240');
      await expect(authPage.locator('#sp-save-config')).toBeVisible();
      await authPage.screenshot({ path: info.outputPath(`published-panel-${width}.png`) });
    }
    await navigateTo('dashboard');
    await navigateTo('screen-panel');
    expect(modules).toHaveLength(3);
    expect(errors).toEqual([]);
  });

  test('WEB-GENERIC-003: pin validation waits for the lazy save module and sends one request', async ({ authPage, navigateTo }) => {
    const errors: string[] = [];
    authPage.on('pageerror', error => errors.push(error.message));
    await navigateTo('peripheral');
    const pending = await holdPeripheralSaveModule(authPage);
    let validationRequests = 0;
    await authPage.route('**/api/peripherals/validate-pins*', async route => {
      validationRequests++;
      expect(new URL(route.request().url()).searchParams.get('pins')).toBe('4');
      await route.fulfill({ json: { success: true, allValid: false, pins: [{ pin: 4, error: '引脚冲突测试' }] } });
    });
    try {
      await authPage.locator('#add-peripheral-btn').click();
      const modal = authPage.locator('#peripheral-modal');
      await expect(modal).toBeVisible();
      const typeSelect = modal.locator('#peripheral-type-input');
      await expect(typeSelect).toBeEnabled();
      await expect(typeSelect.locator('option[value="12"]')).toHaveCount(1);
      await typeSelect.selectOption('12');
      await modal.locator('#peripheral-pins-input').fill('4');
      await modal.locator('#peripheral-name-input').focus();
      expect(validationRequests).toBe(0);
      const save = modal.locator('#save-peripheral-btn');
      await save.click();
      await expect(save).toContainText('加载校验');
      pending.release();
      await expect(modal.locator('#peripheral-pins-validation-hint')).toHaveText('GPIO4: 引脚冲突测试');
      await expect(modal.locator('#peripheral-error')).toContainText('请填写外设名称');
      await expect(save).toBeEnabled();
      await expect(save).toHaveText('保存');
      expect(pending.requests()).toBe(1);
      expect(validationRequests).toBe(1);
      expect(errors).toEqual([]);
    } finally {
      pending.release();
    }
  });

  test('WEB-GENERIC-001: INA226 configuration survives modal destruction at desktop and mobile', async ({ authPage, navigateTo }, info) => {
    const errors: string[] = [];
    authPage.on('pageerror', error => errors.push(error.message));
    await navigateTo('peripheral');
    for (const width of [1280, 390]) {
      await authPage.setViewportSize({ width, height: 844 });
      await authPage.locator('#add-peripheral-btn').click();
      const modal = authPage.locator('#peripheral-modal');
      await expect(modal).toBeVisible();
      const typeSelect = modal.locator('#peripheral-type-input');
      await expect(typeSelect).toBeEnabled();
      await expect(typeSelect.locator('option[value="38"]')).toHaveCount(1);
      await typeSelect.selectOption('38');
      await modal.locator('#peripheral-id-input').fill(`ui_ina_${width}`);
      await modal.locator('#peripheral-name-input').fill(`INA226 ${width}`);
      await modal.locator('#generic-sensor-driver').selectOption('ina226');
      await expect(modal.locator('#generic-sensor-driver option')).toHaveCount(8);
      await modal.locator('#generic-sensor-bus-id').selectOption('offline_i2c');
      await modal.locator('#generic-sensor-channel').selectOption('power');
      await expect(modal.locator('label[for="generic-driver-shuntResistance"]')).toContainText('分流电阻');
      await expect(modal.locator('label[for="generic-driver-maxCurrent"]')).toContainText('预期最大电流');
      await modal.locator('#generic-driver-shuntResistance').fill('0.02');
      await modal.locator('#generic-driver-maxCurrent').fill('5');
      await modal.locator('#save-peripheral-btn').click();
      await expect(modal.locator('#peripheral-error')).toContainText('分流压降超过');
      await modal.locator('#generic-driver-maxCurrent').fill('3');
      await modal.locator('#generic-driver-averaging').selectOption('4');
      expect(await modal.locator('.modal-content').evaluate(el => el.scrollWidth <= el.clientWidth + 1)).toBe(true);
      await authPage.screenshot({ path: info.outputPath(`published-ina-${width}.png`) });
      await modal.locator('#save-peripheral-btn').click();
      await expect(modal).toHaveCount(0);
      await authPage.evaluate(id => (window as any).AppState.openPeripheralModal(true, id), `ui_ina_${width}`);
      await expect(modal.locator('#generic-sensor-driver')).toHaveValue('ina226');
      await expect(modal.locator('#generic-driver-shuntResistance')).toHaveValue('0.02');
      await expect(modal.locator('#generic-driver-maxCurrent')).toHaveValue('3');
      await expect(modal.locator('#generic-driver-averaging')).toHaveValue('4');
      await expect(modal.locator('#generic-sensor-channel')).toHaveValue('voltage');
      await expect(modal.locator('#generic-sensor-bus-id')).toHaveValue('offline_i2c');
      await modal.locator('#cancel-peripheral-btn').click();
      await expect(modal).toHaveCount(0);
    }
    expect(errors).toEqual([]);
  });

  test('WEB-GENERIC-002: execution editor loads configured sensor metadata without visiting peripherals', async ({ authPage, navigateTo }, info) => {
    const errors: string[] = [];
    authPage.on('pageerror', error => errors.push(error.message));
    await navigateTo('periph-exec');
    await authPage.locator('#periph-exec-page-add-btn').click();
    const modal = authPage.locator('#periph-exec-modal');
    await expect(modal).toBeVisible();
    const block = modal.locator('#periph-exec-actions .periph-exec-config-item').first();
    await expect(block).toBeVisible();
    await block.locator('.pe-action-type').selectOption('19');
    await expect(block.locator('.pe-sensor-category')).toBeVisible();
    await block.locator('.pe-sensor-category').selectOption('configured');
    await block.locator('.pe-target-periph').selectOption('offline_ina');
    await expect(block.locator('.pe-sensor-channel-field option')).toHaveCount(3);
    for (const [channel, unit] of [['current', 'A'], ['power', 'W'], ['voltage', 'V']]) {
      await block.locator('.pe-sensor-channel-field').selectOption(channel);
      await expect(block.locator('.pe-sensor-unit')).toHaveValue(unit);
    }
    await block.locator('.pe-sensor-channel-field').selectOption('current');
    await block.locator('.pe-sensor-property').fill('loadCurrent');
    await expect(block.locator('.pe-sensor-unit')).toHaveValue('A');
    const payload = await authPage.evaluate(names => {
      const app = (window as any).AppState;
      const key = names._collectPeriphExecActions in app ? names._collectPeriphExecActions : '_collectPeriphExecActions';
      return JSON.parse(app[key]()[0].actionValue);
    }, privateNames);
    expect(payload).toMatchObject({ periphId: 'offline_ina', sensorCategory: 'INA226', channelField: 'current', dataField: 'loadCurrent', unit: 'A', scaleFactor: 1, offset: 0 });
    for (const width of [1280, 390]) {
      await authPage.setViewportSize({ width, height: 844 });
      expect(await modal.locator('.modal-content').evaluate(el => el.scrollWidth <= el.clientWidth + 1)).toBe(true);
      await authPage.screenshot({ path: info.outputPath(`published-execution-${width}.png`) });
    }
    expect(errors).toEqual([]);
  });
});
