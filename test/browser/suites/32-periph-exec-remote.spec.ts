import { test, expect } from '../fixtures/base.fixture';
import { uiScreenshotPath } from '../evidence-paths';
const { MAPPING: privateNames } = require('../../../scripts/web-private-properties');

test.describe('PeriphExec weather and retired remote actions', () => {
  test('WEB-PANEL-005: new rules offer only current weather and serialize action 34', async ({ authPage, navigateTo }) => {
    expect((await authPage.request.post('/api/test/smart-panel-reset')).ok()).toBeTruthy();
    await navigateTo('periph-exec');
    await authPage.locator('#periph-exec-page-add-btn').click();
    const modal = authPage.locator('#periph-exec-modal');
    await expect(modal).toBeVisible();
    await modal.locator('#periph-exec-name').fill('未保存的采集规则');
    await expect(modal.locator('#periph-exec-enabled')).toBeChecked();
    await modal.locator('#pe-data-options summary').click();
    await expect(modal.locator('#periph-exec-report')).toBeChecked();
    await expect(modal.locator('#periph-exec-panel-control')).not.toBeChecked();
    await expect(modal.locator('#periph-exec-record-history')).not.toBeChecked();
    for (const width of [1280, 390]) {
      await authPage.setViewportSize({ width, height: 844 });
      expect(await modal.evaluate(node => node.scrollWidth <= node.clientWidth + 1)).toBeTruthy();
      await modal.screenshot({ path: uiScreenshotPath(`periph-rule-options-${width}.png`) });
    }
    await authPage.evaluate(names => {
      const app = (window as any).AppState;
      const key = names._updatePeriphExecPanelOptions in app ? names._updatePeriphExecPanelOptions : '_updatePeriphExecPanelOptions';
      app._featureActive.screenPanel = true; app[key]();
    }, privateNames);
    const popupPromise = authPage.waitForEvent('popup');
    await modal.locator('#periph-exec-history-settings-link').click();
    const popup = await popupPromise;
    await popup.waitForLoadState('domcontentloaded');
    await expect(modal).toBeVisible();
    await expect(modal.locator('#periph-exec-name')).toHaveValue('未保存的采集规则');
    await popup.close();
    const block = modal.locator('#periph-exec-actions .periph-exec-config-item').first();
    const actionType = block.locator('.pe-action-type');
    await expect(actionType.locator('option[value="7"], option[value="9"], option[value="20"]')).toHaveCount(0);
    await expect(actionType.locator('option[value="33"]')).toHaveCount(0);
    await expect(actionType.locator('option[value="34"]')).toBeAttached();
    await actionType.selectOption('34');
    const target = block.locator('.pe-target-periph');
    await expect(target.locator('option[value="main"]')).toContainText('心知天气');
    await expect(target.locator('option[value="backup"]')).toHaveCount(0);
    await target.selectOption('main');
    await expect(block.locator('.pe-remote-value-group')).toBeHidden();
    await modal.locator('#periph-exec-name').fill('Current weather contract');
    const savedResponse = authPage.waitForResponse(response => response.url().endsWith('/api/periph-exec') && response.request().method() === 'POST');
    await modal.locator('#save-periph-exec-btn').click();
    expect((await savedResponse).ok()).toBeTruthy();
    const savedRules = await (await authPage.request.get('/api/periph-exec')).json();
    expect(savedRules.data.find((rule: any) => rule.name === 'Current weather contract').actions).toEqual([
      expect.objectContaining({ actionType: 34, targetPeriphId: 'main', actionValue: '', useReceivedValue: false }),
    ]);
  });

  test('WEB-PANEL-006: retired channel rules stay visible but cannot be saved as active actions', async ({ authPage, navigateTo }) => {
    expect((await authPage.request.post('/api/test/smart-panel-reset')).ok()).toBeTruthy();
    await navigateTo('periph-exec');
    await authPage.locator('#periph-exec-page-add-btn').click();
    const modal = authPage.locator('#periph-exec-modal');
    await expect(modal).toBeVisible();
    await expect(modal.locator('#periph-exec-actions')).toBeVisible();
    await authPage.evaluate(names => {
      const app = (window as any).AppState;
      const key = names._createPeriphExecActionElement in app ? names._createPeriphExecActionElement : '_createPeriphExecActionElement';
      document.getElementById('periph-exec-actions')!.innerHTML = '';
      app[key]({ actionType: 33, targetPeriphId: 'old-channel', actionValue: 'on' }, 0);
    }, privateNames);
    const block = modal.locator('#periph-exec-actions .periph-exec-config-item').first();
    await expect(block.locator('.pe-action-type option[value="33"]')).toBeDisabled();
    await expect(block.locator('.pe-action-type')).toContainText('远程通道已停用');
    await modal.locator('#periph-exec-name').fill('Retired action');
    await modal.locator('#save-periph-exec-btn').click();
    await expect(modal.locator('#periph-exec-error')).toContainText('远程通道已停用');
    // Unsupported saved actions must never turn into GPIO HIGH or Modbus polling.
    for (const actionType of [7, 9, 20]) {
      await authPage.evaluate(({names, actionType}) => {
        const app = (window as any).AppState;
        const key = names._createPeriphExecActionElement in app ? names._createPeriphExecActionElement : '_createPeriphExecActionElement';
        document.getElementById('periph-exec-actions')!.innerHTML = '';
        app[key]({ actionType, targetPeriphId: 'modbus:1' }, 0);
      }, { names: privateNames, actionType });
      await expect(block.locator('.pe-action-type')).toHaveValue(String(actionType));
      await expect(block.locator('.pe-action-type option:checked')).toBeDisabled();
      await modal.locator('#save-periph-exec-btn').click();
      await expect(modal.locator('#periph-exec-error')).toContainText('删除或替换');
    }
    const state = await (await authPage.request.get('/api/test/smart-panel-state')).json();
    expect(state.data.requestCounts['POST /api/periph-exec'] || 0).toBe(0);
  });

  test('WEB-PANEL-PE-010: rule filter groups duplicate target names and distinguishes errors from no matches', async ({ authPage, navigateTo }) => {
    await navigateTo('periph-exec');
    const filter = authPage.locator('#periph-exec-filter-periph');
    await expect(filter.locator('option[value="trigger:6"]')).toContainText('执行完成');
    // PageLoader can mount the static select before ModuleLoader registers the list methods.
    await expect.poll(() => authPage.evaluate(names => {
      const app = (window as any).AppState;
      return typeof (app[names._populatePeriphExecFilter] || app._populatePeriphExecFilter);
    }, privateNames)).toBe('function');
    const result = await authPage.evaluate(async names => {
      const w = window as any, app = w.AppState;
      const key = names._populatePeriphExecFilter in app ? names._populatePeriphExecFilter : '_populatePeriphExecFilter';
      const select = document.getElementById('periph-exec-filter-periph') as HTMLSelectElement;
      const body = document.getElementById('periph-exec-table-body')!;
      const name = 'relay <A> & "B"';
      const get = w.apiGet;
      let calls = 0, filterParam = '', success = true;
      try {
        w.apiGet = async (path: string, ...args: any[]) => {
          if (path === '/api/peripherals') {
            calls++;
            return { success: true, data: [{name, id:'a'}, {name, id:'b'}] };
          }
          if (path.startsWith('/api/periph-exec?')) {
            filterParam = new URL(path, location.href).searchParams.get('filter') || '';
            return { success, total:0, data:[] };
          }
          return get(path, ...args);
        };
        await Promise.all([app[key](), app[key]()]);
        select.value = name;
        await app.loadPeriphExecPage();
        const empty = body.textContent;
        success = false;
        await app.loadPeriphExecPage();
        return { calls, filterParam, count: Array.from(select.options).filter(o => o.text === name).length,
          empty, failed:body.textContent };
      } finally { w.apiGet = get; }
    }, privateNames);
    expect(result).toEqual({ calls:1, filterParam:'relay <A> & "B"', count:1,
      empty:expect.stringContaining('没有符合筛选条件'), failed:expect.stringContaining('加载失败') });
  });

  test('WEB-PANEL-PE-011: learned keys preserve saved values on failure and ignore stale results', async ({ authPage, navigateTo }) => {
    await navigateTo('periph-exec');
    await authPage.locator('#periph-exec-page-add-btn').click();
    await expect(authPage.locator('#periph-exec-actions .pe-action-type').first()).toBeVisible();
    const result = await authPage.evaluate(async names => {
      const w = window as any, app = w.AppState;
      const block = document.createElement('div');
      block.innerHTML = '<select class="pe-ir-key"><option value="">任意</option></select>' +
        '<select class="pe-rf-key"><option value="">任意</option></select>';
      document.body.appendChild(block);
      const fresh = w.apiGetFresh;
      const pending: Array<(value: any) => void> = [];
      const paths: string[] = [];
      try {
        w.apiGetFresh = (path: string, ...args: any[]) => {
          if (!['/api/ir/keys', '/api/rf/keys'].includes(path)) return fresh(path, ...args);
          paths.push(path);
          return new Promise(resolve => pending.push(resolve));
        };
        const ir = names._populateIrKeySelect in app ? names._populateIrKeySelect : '_populateIrKeySelect';
        const rf = names._populateRfKeySelect in app ? names._populateRfKeySelect : '_populateRfKeySelect';
        app[ir](block, 'key:old');
        app[ir](block, 'key:current');
        app[rf](block, 'key:missing');
        pending[1]({success:true,data:{keys:[{name:'current'}, {name:'other'}]}});
        await Promise.resolve();
        pending[0]({success:true,data:{keys:[{name:'old'}]}});
        pending[2]({success:false});
        await Promise.resolve();
        const [first, second] = Array.from(block.querySelectorAll('select'));
        return { paths, ir:first.value, rf:second.value, keys:Array.from(first.options).map(o => o.value) };
      } finally { w.apiGetFresh = fresh; block.remove(); }
    }, privateNames);
    expect(result).toEqual({ paths:['/api/ir/keys', '/api/ir/keys', '/api/rf/keys'],
      ir:'key:current', rf:'key:missing', keys:['', 'key:current', 'key:other'] });
  });

  test('WEB-PANEL-PE-012: editing a completion trigger retains its disabled source and ignores stale catalogs', async ({ authPage, navigateTo }) => {
    await navigateTo('periph-exec');
    await authPage.locator('#periph-exec-page-add-btn').click();
    const modal = authPage.locator('#periph-exec-modal');
    await expect(modal.locator('.pe-action-type').first()).toBeVisible();
    await modal.locator('#periph-exec-name').fill('编辑联动');
    const result = await authPage.evaluate(async names => {
      const app = (window as any).AppState;
      const member = (name: string) => names[name] in app ? names[name] : name;
      const container = document.getElementById('periph-exec-triggers')!;
      container.replaceChildren();
      const id = 'disabled_source';
      const pending: Array<(events: any[]) => void> = [];
      const dynamic = member('_getPeriphExecDynamicEvents');
      const events = member('_getPeriphExecStaticEvents');
      const categories = member('_getPeriphExecEventCategories');
      const originals = [app[dynamic], app[events], app[categories]];
      try {
        app[events] = async () => [{ id:'system_ready', name:'系统就绪', category:'系统' }];
        app[categories] = async () => [{ name:'系统' }];
        app[dynamic] = () => new Promise<any[]>(resolve => pending.push(resolve));
        app[member('_createPeriphExecTriggerElement')]({triggerType:4, eventId:id}, 0);
        const block = container.firstElementChild!;
        const select = block.querySelector('.pe-event') as HTMLSelectElement;
        const save = document.getElementById('save-periph-exec-btn')!;
        save.click();
        const loadingError = document.getElementById('periph-exec-error')!.textContent;
        const tick = () => new Promise(resolve => setTimeout(resolve, 0));
        pending.shift()!([]);
        await tick();
        pending.shift()!([]);
        await tick();
        const saved = app[member('_collectPeriphExecTriggers')]()[0].eventId;
        const disabled = select.selectedOptions[0]?.disabled;
        const populate = member('_populateEventSelectInBlock');
        app[populate](block, '', id);
        app[populate](block, '系统', 'system_ready');
        pending[1]([]);
        await tick();
        pending[0]([]);
        await tick();
        const changed = select.value;
        app[dynamic] = async () => { throw new Error('offline catalog'); };
        app[populate](block, '', id);
        await tick();
        save.click();
        return { loadingError, saved, disabled, changed, failed:select.value,
          failedError:document.getElementById('periph-exec-error')!.textContent };
      } finally { [app[dynamic], app[events], app[categories]] = originals; }
    }, privateNames);
    expect(result).toEqual({ loadingError:expect.stringContaining('事件尚未加载成功'),
      saved:'disabled_source', disabled:true, changed:'system_ready', failed:'disabled_source',
      failedError:expect.stringContaining('事件尚未加载成功') });
  });

  test('WEB-PANEL-007: disabled AI rule uses the real enable action without replaying output', async ({ authPage, navigateTo }) => {
    expect((await authPage.request.post('/api/test/smart-panel-reset')).ok()).toBeTruthy();
    const rule = {
      id: 'sample_dht11_1', name: 'sample_dht11_1', enabled: false, execMode: 0,
      reportAfterExec: true, protocolType: 0, scriptContent: '',
      triggers: [{ triggerType: 5, intervalSec: 10, lastTriggerTime: 12000, triggerCount: 2 }],
      actions: [
        { targetPeriphId: 'dht11_1', actionType: 19, actionValue: '{"dataField":"temperature"}', useReceivedValue: false, execMode: 0, syncDelayMs: 0 },
        { targetPeriphId: 'oled', actionType: 27, actionValue: 'T: ${dht11_1.temperature}°C\nH: ${dht11_1.humidity}%RH', useReceivedValue: false, execMode: 0, syncDelayMs: 0 },
      ],
    };
    expect((await authPage.request.post('/api/periph-exec', { data: rule })).ok()).toBeTruthy();
    let runRequests = 0;
    authPage.on('request', request => {
      if (request.method() === 'POST' && new URL(request.url()).pathname === '/api/periph-exec/run') runRequests += 1;
    });
    await navigateTo('periph-exec');
    const toggle = authPage.locator('[data-pe-action="toggle"][data-id="sample_dht11_1"]');
    await authPage.locator('#periph-exec-table-body tr').filter({ has: toggle }).locator('.fb-table-action-menu-toggle').click();
    await expect(toggle).toHaveText('启用');
    const enabledResponse = authPage.waitForResponse(response =>
      response.request().method() === 'POST' && new URL(response.url()).pathname === '/api/periph-exec/enable');
    await toggle.click();
    expect((await enabledResponse).ok()).toBeTruthy();
    await expect(toggle).toHaveText('禁用');
    expect(runRequests).toBe(0);
    const detailResponse = await authPage.request.get('/api/periph-exec?id=sample_dht11_1');
    expect(detailResponse.ok()).toBeTruthy();
    const detail = await detailResponse.json();
    expect(detail.data.enabled).toBe(true);
    expect(detail.data.triggers[0]).toEqual(expect.objectContaining({
      intervalSec: 10, lastTriggerTime: 12000, triggerCount: 2,
    }));
    expect(detail.data.actions.map((action: any) => action.targetPeriphId)).toEqual(['dht11_1', 'oled']);
  });

  test('WEB-PANEL-PE-008: editing on firmware without remote resources never requests weather', async ({ authPage, navigateTo }) => {
    expect((await authPage.request.post('/api/test/smart-panel-reset')).ok()).toBeTruthy();
    const rule = {
      id: 'sample_dht11_1', name: 'sample_dht11_1', enabled: false, execMode: 0,
      reportAfterExec: true, protocolType: 0, scriptContent: '',
      triggers: [{ triggerType: 5, intervalSec: 10, lastTriggerTime: 12000, triggerCount: 2 }],
      actions: [
        { targetPeriphId: 'dht11_1', actionType: 19, actionValue: '{"dataField":"temperature"}', useReceivedValue: false, execMode: 0, syncDelayMs: 0 },
      ],
    };
    expect((await authPage.request.post('/api/periph-exec', { data: rule })).ok()).toBeTruthy();
    await authPage.route('**/api/system/capabilities*', async route => {
      const response = await route.fetch();
      const payload = await response.json();
      payload.data.remoteResources = false;
      payload.data.screenPanel = false;
      await route.fulfill({ response, json: payload });
    });
    const weatherRequests: string[] = [];
    authPage.on('request', request => {
      if (new URL(request.url()).pathname === '/api/screen-panel/weather') weatherRequests.push(request.url());
    });

    await navigateTo('periph-exec');
    const row = authPage.locator('#periph-exec-table-body tr').filter({ hasText: 'sample_dht11_1' });
    await expect(row.locator('.fb-table-action-menu-toggle')).toHaveAttribute('aria-expanded', 'false');
    await row.locator('button[data-pe-action="edit"][data-id="sample_dht11_1"]').click();
    const modal = authPage.locator('#periph-exec-modal');
    await expect(modal).toBeVisible();
    await expect(modal.locator('#periph-exec-name')).not.toHaveValue('');
    await expect(modal.locator('#periph-exec-actions .periph-exec-config-item').first()).toBeVisible();
    expect(weatherRequests).toEqual([]);
  });

  test('WEB-PANEL-PE-009: execution options and guidance share one compact card', async ({ authPage, navigateTo }) => {
    expect((await authPage.request.post('/api/test/smart-panel-reset')).ok()).toBeTruthy();
    await navigateTo('periph-exec');
    await authPage.locator('#periph-exec-page-add-btn').click();
    const modal = authPage.locator('#periph-exec-modal');
    await expect(modal).toBeVisible();
    const options = modal.locator('.pe-rule-options');
    await expect(options).toBeHidden();
    await modal.locator('#pe-data-options summary').click();
    await expect(options.locator('.fb-checkbox')).toHaveCount(3);
    await expect(options.locator('.pe-rule-options-footer .u-help')).toContainText('记录用于数值趋势');
    await expect(options.locator('.pe-rule-options-footer #periph-exec-history-settings-link')).toBeVisible();
    for (const width of [1126, 390]) {
      await authPage.setViewportSize({ width, height: 844 });
      expect(await modal.evaluate(node => node.scrollWidth <= node.clientWidth + 1)).toBeTruthy();
      expect(await options.evaluate(node => node.scrollWidth <= node.clientWidth + 1)).toBeTruthy();
    }
  });
});
