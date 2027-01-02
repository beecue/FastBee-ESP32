import { test, expect } from '../fixtures/base.fixture';
import { uiScreenshotPath } from '../evidence-paths';
import type { Page, Request, Route } from '@playwright/test';

const DEVICE_CONTROL_APIS = [
  '/api/device/config',
  '/api/periph-exec/controls',
  '/api/modbus/status',
  '/api/protocol/config',
];

async function waitForFeatureState(page: Page) {
  await page.waitForFunction(() => (window as any).AppState?._featureActive !== null);
  await page.waitForFunction(() => {
    const state = (window as any).apiGetGovernorState?.();
    return !state || (state.inflight === 0 && state.queueLength === 0);
  });
}

async function enableDeviceControlForFixture(page: Page) {
  await page.evaluate(() => {
    const state = (window as any).AppState;
    state._featureActive = { ...(state._featureActive || {}), deviceControl: true };
    const menu = document.querySelector<HTMLElement>('.menu-item[data-page="device-control"]');
    if (menu) {
      menu.style.display = '';
      menu.setAttribute('aria-hidden', 'false');
    }
    localStorage.setItem('dc_zoom_level', '1');
  });
}

function isDeviceControlApi(request: Request) {
  const pathname = new URL(request.url()).pathname;
  return DEVICE_CONTROL_APIS.includes(pathname);
}

test.describe('Suite-26: deviceControl lifecycle', () => {
  test('WEB-PANEL-SENSOR: paired snapshot, bounded trends and stale data', async ({ authPage: page }, info) => {
    test.skip(info.project.name !== 'offline-ui', '仅在离线发布资源上模拟传感器');
    await waitForFeatureState(page);
    await enableDeviceControlForFixture(page);
    const pair = (id: string) => ['temperature', 'humidity'].map((field, i) => ({
      key: id + '_' + field, periphId: id, unit: i ? '%RH' : '°C', valid: true,
      quality: 'good', value: i ? '50' : '25', ageMs: 10, maxAgeMs: 30000, sampledAtMs: 1000,
    }));
    const off = pair('offset');
    off[1].sampledAtMs++;
    const wet = pair('wet');
    wet[0].value = '-10';
    wet[1].value = '100';
    const invalid = ['', 'invalid', '0x19'].flatMap((value, i) => {
      const samples = pair('invalid' + i);
      samples[0].value = value;
      return samples;
    });
    const sensors = [...pair('room'), ...off, ...wet, pair('solo')[0], ...invalid];
    let reads = 0;
    await page.route('**/api/periph-exec/controls*', route => {
      reads++;
      return route.fulfill({ json: { success: true, data: { sensor: [{ id: 'read', sensors }] } } });
    });
    await page.route('**/api/modbus/status*', route => route.fulfill({ json: { success: true, data: { tasks: [] } } }));
    await page.route('**/api/protocol/config*', route => route.fulfill({ json: {
      success: true, data: { modbusRtu: { master: { devices: [] } } },
    } }));
    await page.evaluate(() => (window as any).AppState.changePage('device-control'));
    const panel = page.locator('.dc-header-card details');
    const dew = panel.locator('output');
    await expect(page.locator('#dc-refresh-btn')).toBeVisible();
    const manifest = await (await page.request.get('/web-resource-manifest.json')).json();
    const compiled = manifest.compiledCapabilities.sensorTrends;
    expect(typeof compiled).toBe('boolean');
    if (process.env.FASTBEE_EXPECT_SENSOR_TRENDS !== undefined)
      expect(compiled).toBe(process.env.FASTBEE_EXPECT_SENSOR_TRENDS === '1');
    expect(await page.evaluate(() => typeof (window as any).AppState._dcBindTrends === 'function')).toBe(compiled);
    if (!compiled) {
      await expect(panel).toHaveCount(0);
      return;
    }
    await panel.locator('summary').click();
    await expect(dew).toContainText('露点 --');
    const before = reads;
    await page.locator('#dc-refresh-btn').click();
    await expect(dew).toHaveText('快照露点 13.9 °C');
    const select = panel.locator('select');
    const csv = panel.getByRole('button', { name: '导出波形 CSV' });
    const exportRows = async (click = () => csv.click()) => {
      const pending = page.waitForEvent('download');
      await click();
      const file = await pending;
      expect(file.suggestedFilename()).toBe('sensor-trends.csv');
      let text = '';
      for await (const chunk of await file.createReadStream()) text += chunk.toString();
      const [header, ...rows] = text.split('\r\n');
      expect(header).toBe('sample_ms,temperature_C,humidity_pct');
      return rows;
    };
    for (const id of ['offset', 'invalid0', 'invalid1', 'invalid2', 'solo']) {
      await select.selectOption(id);
      await expect(dew).toContainText('露点 --');
      if (id === 'offset') expect(await exportRows()).toEqual(['1000,25,', '1001,,50']);
      if (id === 'invalid0') expect(await exportRows()).toEqual(['1000,,50']);
    }
    await expect(dew).toContainText('需温湿度双通道');
    expect(await exportRows()).toEqual(['1000,25,']);
    await select.selectOption('wet');
    await expect(dew).toHaveText('快照露点 -10.0 °C');
    await select.selectOption('room');
    await page.evaluate(([t, h]) => {
      const state = (window as any).AppState;
      for (let i = 1; i <= 125; i++) {
        const sampledAtMs = 1000 + 100 * i;
        state._handleSSESensorData({ ...t, sampledAtMs, value: Math.round(22 + 4 * Math.sin(i / 9)) });
        state._handleSSESensorData({ ...h, sampledAtMs, value: Math.round(50 + 8 * Math.cos(i / 14)) });
      }
    }, pair('room'));
    await expect(dew).toContainText('露点 --');
    await expect(panel.locator('polyline')).toHaveCount(2);
    expect(await panel.locator('polyline').evaluateAll(paths => paths.map(p => p.getAttribute('points')?.split(' ').length)))
      .toEqual([120, 120]);
    await page.setViewportSize({ width: 390, height: 844 });
    expect(await panel.evaluate(el => el.scrollWidth <= el.clientWidth + 1)).toBe(true);
    const rows = await exportRows();
    expect(rows).toHaveLength(120);
    expect(rows.every((row, i) => /^\d+,\d+,\d+$/.test(row) && row.startsWith(String(1600 + i * 100) + ','))).toBe(true);
    await panel.screenshot({ path: uiScreenshotPath('WEB-PANEL-SENSOR-mobile.png') });
    await page.evaluate(([t, h]) => {
      const state = (window as any).AppState;
      state._handleSSESensorData({ ...t, sampledAtMs: 14000, value: null });
      state._handleSSESensorData({ ...h, sampledAtMs: 14000, ageMs: 50000 });
    }, pair('room'));
    await expect(panel.locator('polyline')).toHaveCount(0);
    await expect(csv).toBeDisabled();
    await page.evaluate(([t, h]) => {
      const state = (window as any).AppState;
      for (const s of [t, h]) state._handleSSESensorData({ ...s, sampledAtMs: 15000 });
    }, pair('room'));
    await expect(panel.locator('polyline')).toHaveCount(2);
    expect(await exportRows()).toEqual(['15000,25,50']);
    // Advance the browser clock only during the synchronous export. The
    // production bundle renames private AppState methods.
    await page.evaluate(t => {
      (window as any).AppState._handleSSESensorData({ ...t, sampledAtMs: 16000, ageMs: 15000 });
    }, pair('room')[0]);
    const expireAtClick = (ms: number) => csv.evaluate((button, delta) => {
      const previous = Object.getOwnPropertyDescriptor(performance, 'now');
      const atExport = performance.now() + delta;
      Object.defineProperty(performance, 'now', { configurable: true, value: () => atExport });
      try {
        (button as HTMLButtonElement).click();
      } finally {
        if (previous) Object.defineProperty(performance, 'now', previous);
        else Reflect.deleteProperty(performance, 'now');
      }
    }, ms);
    expect(await exportRows(() => expireAtClick(16000))).toEqual(['15000,,50']);
    await expect(panel).toContainText('已忽略过期通道');
    await expireAtClick(31000);
    await expect(panel).toContainText('无有效样本');
    await expect(csv).toBeDisabled();
    await page.evaluate(() => document.dispatchEvent(new Event('visibilitychange')));
    await expect(panel.locator('select')).toBeHidden();
    await panel.locator('summary').click();
    await expect(panel.locator('polyline')).toHaveCount(0);
    await expect(csv).toBeDisabled();
    await expect(dew).toContainText('露点 --');
    expect(reads - before).toBe(1);
    await page.evaluate(() => (window as any).AppState.changePage('dashboard'));
    await page.waitForFunction(() => (window as any).AppState._dcTrend == null);
  });

  test('UI-027A: disabled direct navigation stays lightweight', async ({ authPage }) => {
    await waitForFeatureState(authPage);
    await authPage.waitForTimeout(150);

    const requests: string[] = [];
    const recordRequest = (request: Request) => {
      if (isDeviceControlApi(request)) requests.push(new URL(request.url()).pathname);
    };
    authPage.on('request', recordRequest);

    await authPage.evaluate(() => (window as any).AppState.changePage('device-control'));
    await expect(authPage.locator('#device-control-page')).toBeVisible();
    await expect(authPage.locator('[data-page-fallback="feature-disabled"]'))
      .toContainText('该功能当前未启用');
    await authPage.waitForTimeout(250);
    authPage.off('request', recordRequest);

    expect(requests, 'disabled direct navigation must not call device-control data APIs').toEqual([]);
    const state = await authPage.evaluate(() => ({
      page: (window as any).AppState.currentPage,
      runtimeLoaded: (window as any).ModuleLoader?.isLoaded?.('device-control') === true,
      controlData: (window as any).AppState._controlData,
    }));
    expect(state).toEqual({ page: 'device-control', runtimeLoaded: false, controlData: undefined });
  });

  test('UI-027B: page exit cancels stale load and releases runtime state', async ({ authPage }) => {
    await waitForFeatureState(authPage);
    await enableDeviceControlForFixture(authPage);

    let releaseFirst!: () => void;
    let markFirstSeen!: () => void;
    const firstHeld = new Promise<void>((resolve) => { releaseFirst = resolve; });
    const firstSeen = new Promise<void>((resolve) => { markFirstSeen = resolve; });
    let controlsAttempt = 0;
    const controlsPayload = {
      success: true,
      data: {
        gpio: [{ id: 'offline-control', name: 'Offline control', actionType: 0 }],
        modbus: [], system: [], script: [], sensor: [], other: [],
      },
    };

    await authPage.route('**/api/periph-exec/controls*', async (route: Route) => {
      controlsAttempt += 1;
      if (controlsAttempt === 1) {
        markFirstSeen();
        await firstHeld;
      }
      await route.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify(controlsPayload) })
        .catch(() => {});
    });

    await authPage.evaluate(() => (window as any).AppState.changePage('device-control'));
    await Promise.race([
      firstSeen,
      new Promise((_, reject) => setTimeout(() => reject(new Error('controls request did not start')), 15_000)),
    ]);

    await authPage.evaluate(() => {
      const state = (window as any).AppState;
      state._controlData = { retained: true };
      state._modbusStatus = { tasks: [{ retained: true }] };
      state._modbusConfiguredDevices = [{ retained: true }];
      state._modbusDevices = [{ retained: true }];
      state._dcCoilStates = { 0: [true] };
      state._dcPwmStates = { 0: [42] };
      state._dcPidValues = { 0: { pv: 12 } };
      state._dcDeviceOnline = { 0: true };
      state._dcAutoRefreshTimers.contract = setInterval(() => {}, 10_000);
      state._dcDragEl = document.getElementById('dc-content');
      state._dcResizeEl = document.getElementById('dc-content');
    });

    await authPage.evaluate(() => (window as any).AppState.changePage('dashboard'));
    releaseFirst();
    await authPage.waitForTimeout(350);

    const released = await authPage.evaluate(() => {
      const state = (window as any).AppState;
      return {
        page: state.currentPage,
        controlData: state._controlData,
        modbusStatus: state._modbusStatus,
        modbusConfiguredDevices: state._modbusConfiguredDevices,
        modbusDevices: state._modbusDevices,
        coilKeys: Object.keys(state._dcCoilStates || {}),
        pwmKeys: Object.keys(state._dcPwmStates || {}),
        pidKeys: Object.keys(state._dcPidValues || {}),
        onlineKeys: Object.keys(state._dcDeviceOnline || {}),
        timerKeys: Object.keys(state._dcAutoRefreshTimers || {}),
        pendingDelays: (state._dcPendingDelays || []).length,
        pageLoadPending: state._dcPageLoadPromise !== null,
        sseHandlers: Boolean(state._sseModbusHandler || state._sseSensorHandler),
        layoutRefs: Boolean(state._dcDragEl || state._dcResizeEl || state._dcDragOffset || state._dcResizeStart),
      };
    });
    expect(released).toEqual({
      page: 'dashboard',
      controlData: null,
      modbusStatus: null,
      modbusConfiguredDevices: [],
      modbusDevices: [],
      coilKeys: [], pwmKeys: [], pidKeys: [], onlineKeys: [], timerKeys: [],
      pendingDelays: 0,
      pageLoadPending: false,
      sseHandlers: false,
      layoutRefs: false,
    });

    await authPage.evaluate(() => (window as any).AppState.changePage('device-control'));
    await authPage.waitForFunction(() => {
      const state = (window as any).AppState;
      return state.currentPage === 'device-control' && state._dcPageLoadPromise === null && !!state._controlData;
    });
    await expect(authPage.locator('#dc-zoom-in-btn')).toBeVisible();
    await authPage.locator('#dc-zoom-in-btn').click();
    await expect(authPage.locator('.dc-zoom-wrapper')).toHaveCSS('transform', /matrix\(1\.1,/);

    await authPage.setViewportSize({ width: 390, height: 844 });
    await authPage.waitForTimeout(100);
    const mobileToolbar = await authPage.evaluate(() => {
      const card = document.querySelector('.dc-header-card')?.getBoundingClientRect();
      const actions = document.querySelector('.dc-header-group')?.getBoundingClientRect();
      const labelElement = document.querySelector('.dc-sid-toggle');
      const label = labelElement?.getBoundingClientRect();
      if (!card || !actions || !label || !labelElement) return null;
      const within = (child: DOMRect, parent: DOMRect) =>
        child.left >= parent.left - 1 && child.right <= parent.right + 1 &&
        child.top >= parent.top - 1 && child.bottom <= parent.bottom + 1;
      const textNode = Array.from(labelElement.childNodes)
        .find((node) => node.nodeType === Node.TEXT_NODE);
      const textRange = document.createRange();
      if (textNode) textRange.selectNodeContents(textNode);
      const textLines = new Set(Array.from(textRange.getClientRects())
        .map((rect) => Math.round(rect.top)));
      return {
        actionsInsideCard: within(actions, card),
        labelInsideCard: within(label, card),
        labelTextLines: textLines.size,
      };
    });
    expect(mobileToolbar).toEqual({
      actionsInsideCard: true,
      labelInsideCard: true,
      labelTextLines: 1,
    });

    await authPage.evaluate(() => (window as any).AppState.changePage('dashboard'));
    await expect(authPage.locator('#dashboard-page')).toBeVisible();
    await authPage.unroute('**/api/periph-exec/controls*');
  });

  test('UI-027C: configured disabled Modbus devices stay visible without polling', async ({ authPage }) => {
    await waitForFeatureState(authPage);
    await enableDeviceControlForFixture(authPage);

    const protocolPayload = {
      success: true,
      data: {
        modbusRtu: {
          enabled: true,
          master: {
            devices: [
              { name: '温湿度', sensorId: 'modbus_th', deviceType: 'sensor', slaveAddress: 1, channelCount: 2, enabled: false },
              { name: '继电器', sensorId: 'modbus_relay', deviceType: 'relay', slaveAddress: 5, channelCount: 2, enabled: false },
            ],
          },
        },
      },
    };
    const controlsPayload = {
      success: true,
      data: { gpio: [], modbus: [], system: [], script: [], sensor: [], other: [] },
    };
    const controlRequests: string[] = [];
    const recordRequest = (request: Request) => {
      const pathname = new URL(request.url()).pathname;
      if (pathname.startsWith('/api/modbus/') && pathname !== '/api/modbus/status') controlRequests.push(pathname);
    };
    authPage.on('request', recordRequest);
    await authPage.route('**/api/periph-exec/controls*', (route: Route) => route.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify(controlsPayload) }));
    await authPage.route('**/api/modbus/status*', (route: Route) => route.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify({ success: true, data: { tasks: [] } }) }));
    await authPage.route('**/api/protocol/config*', (route: Route) => route.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify(protocolPayload) }));

    await authPage.evaluate(() => (window as any).AppState.changePage('device-control'));
    await expect(authPage.locator('.dc-modbus-device-inventory')).toBeVisible();
    await expect(authPage.locator('.dc-modbus-inventory-row')).toHaveCount(2);
    await expect(authPage.locator('.dc-modbus-inventory-state.is-disabled')).toHaveCount(2);
    await expect(authPage.locator('.dc-modbus-device-panel')).toHaveCount(0);
    for (const width of [1280, 390]) {
      await authPage.setViewportSize({ width, height: 900 });
      const inventory = authPage.locator('.dc-modbus-device-inventory');
      const overflow = await inventory.evaluate((element) =>
        element.scrollWidth > element.clientWidth + 1
      );
      expect(overflow, `${width}px Modbus 子设备清单不应横向溢出`).toBeFalsy();
      await authPage.screenshot({
        path: uiScreenshotPath(`UI-027C-modbus-inventory-${width}.png`),
        fullPage: true,
      });
    }
    await authPage.waitForTimeout(1800);
    expect(controlRequests).toEqual([]);

    authPage.off('request', recordRequest);
    await authPage.unroute('**/api/periph-exec/controls*');
    await authPage.unroute('**/api/modbus/status*');
    await authPage.unroute('**/api/protocol/config*');
  });
  test('WEB-PANEL-PID: preserve register zero, integer precision and unknown readings', async ({ authPage: page }, info) => {
    test.skip(info.project.name !== 'offline-ui', '仅在离线发布资源上模拟 PID 读写');
    await waitForFeatureState(page);
    await enableDeviceControlForFixture(page);
    const writes: Record<string, string>[] = [];
    let values = [0, 3, 25, 4, 9, 10];
    let reads = 0;
    await page.route('**/api/periph-exec/controls*', route => route.fulfill({ json: { success: true, data: {} } }));
    await page.route('**/api/protocol/config*', route => route.fulfill({ json: {
      success: true, data: { modbusRtu: { enabled: true, master: { devices: [
        { name: '测试 PID', sensorId: 'loop', deviceType: 'pid', enabled: true, slaveAddress: 7,
          pidAddrs: [5, 0, 2, 3, 1, 4], pidDecimals: 0 },
      ] } } },
    } }));
    await page.route('**/api/modbus/**', route => {
      const req = route.request();
      const url = new URL(req.url());
      if (url.pathname === '/api/modbus/status') return route.fulfill({ json: { success: true, data: { tasks: [] } } });
      if (url.pathname === '/api/modbus/register/read' && req.method() === 'GET') {
        reads++;
        expect(url.searchParams.get('startAddress')).toBe('0');
        expect(url.searchParams.get('quantity')).toBe('6');
        return route.fulfill({ json: { success: true, data: { values } } });
      }
      if (url.pathname === '/api/modbus/register/write' && req.method() === 'POST') {
        writes.push(Object.fromEntries(new URLSearchParams(req.postData() || '')));
        return route.fulfill({ json: { success: true } });
      }
      return route.abort();
    });
    await page.evaluate(() => (window as any).AppState.changePage('device-control'));
    const grid = page.locator('#dc-pid-grid-0');
    const readings = grid.locator('.dc-pid-value');
    const sv = grid.locator('.dc-pid-input[data-param="sv"]');
    await expect(readings).toHaveText(['25%', '10', '0', '4', '3', '9']);
    await expect(sv).toHaveAttribute('step', '1');
    await sv.fill('7');
    await grid.locator('.dc-pid-set[data-param="sv"]').click();
    await expect(readings.nth(2)).toHaveText('7');
    expect(writes).toEqual([{ slaveAddress: '7', registerAddress: '0', value: '7' }]);
    await page.evaluate(() => (window as any).AppState._handleSSEModbusData([
      { sensorId: 'loop_ch3', value: '15' }, { sensorId: 'loop_ch2', value: 0 },
      { sensorId: 'loop_ch1', value: 0, valid: false }, { sensorId: 'loop_ch4', value: null },
    ]));
    await expect(readings).toHaveText(['0%', '10', '--', '15', '--', '9']);
    await expect(sv).toHaveValue('');
    values = [0]; // Incomplete readback cannot replace missing or stale registers with zero.
    await page.locator('.dc-pid-refresh').click();
    await expect(readings).toHaveText(Array(6).fill('--'));
    await expect(sv).toHaveValue('');
    await page.evaluate(() => {
      const app = (window as any).AppState;
      app._modbusDevices[0].pidAddrs[0] = 32;
      app._handleSSEModbusData([{ sensorId: 'loop_ch3', value: '15' }]);
    });
    await expect(readings.nth(3)).toHaveText('15');
    const before = reads;
    await page.locator('.dc-pid-refresh').click();
    await expect(readings.nth(3)).toHaveText('--');
    expect(reads).toBe(before);
  });

  test('WEB-PANEL-FULLSCREEN: CSS fallback exits on the second click and ignores a late rejection', async ({ authPage: page }, info) => {
    test.skip(info.project.name !== 'offline-ui', '模拟浏览器全屏权限');
    await waitForFeatureState(page);
    await enableDeviceControlForFixture(page);
    await page.route('**/api/periph-exec/controls*', route => route.fulfill({ json: { success: true, data: {} } }));
    await page.route('**/api/protocol/config*', route => route.fulfill({ json: { success: true, data: { modbusRtu: { enabled: true,
      master: { devices: [{ name: '测试卡片', deviceType: 'relay', slaveAddress: 5, channelCount: 2, enabled: false }] },
    } } } }));
    await page.route('**/api/modbus/**', route => route.fulfill({ json: { success: true, data: { tasks: [] } } }));
    await page.evaluate(() => (window as any).AppState.changePage('device-control'));
    const app = page.locator('#app-container');
    const button = page.locator('#dc-fullscreen-btn');
    for (const mode of ['absent', 'rejected', 'throws']) {
      await app.evaluate((el, mode) => {
        Object.assign(el, {
          webkitRequestFullscreen: undefined,
          requestFullscreen: mode === 'absent' ? undefined : () => {
            if (mode === 'throws') throw new Error('disabled');
            return Promise.reject(new Error('disabled'));
          }
        });
      }, mode);
      await button.click();
      await expect(app).toHaveClass(/fullscreen-mode/);
      await expect(button).toHaveText('退出全屏');
      await button.click();
      await expect(app).not.toHaveClass(/fullscreen-mode/);
      await expect(button).toHaveText('全屏');
    }
    await app.evaluate(el => {
      el.requestFullscreen = () => new Promise<void>((_, reject) => { (window as any).denyFullscreen = reject; });
    });
    await button.click();
    await page.evaluate(async () => {
      await (window as any).AppState.changePage('dashboard');
      (window as any).denyFullscreen(new Error('disabled'));
    });
    await expect(app).not.toHaveClass(/fullscreen-mode/);
  });

  test('WEB-PANEL-MOTOR: one click submits once after remount and dirty parameters require setting', async ({ authPage }) => {
    await waitForFeatureState(authPage);
    await enableDeviceControlForFixture(authPage);
    const actions: string[] = [];
    const protocol = { success: true, data: { modbusRtu: { enabled: true, master: { devices: [
      { name: '测试电机', sensorId: 'motor', deviceType: 'motor', enabled: true, slaveAddress: 1,
        motorRegs: [0, 1, 2, 5, 7], motorDecimals: 0 },
    ] } } } };
    await authPage.route('**/api/protocol/config*', route => route.fulfill({ json: protocol }));
    await authPage.route('**/api/periph-exec/controls*', route => route.fulfill({ json: {
      success: true, data: { gpio: [], modbus: [], system: [], script: [], sensor: [], other: [] },
    } }));
    await authPage.route('**/api/modbus/motor/control', async route => {
      const params = new URLSearchParams(route.request().postData() || '');
      const action = params.get('action') || '';
      actions.push(action);
      await route.fulfill({ json: { success: true, data: { pending: false, success: true,
        motionKnown: false, speed: 50, pulse: 1600 } } });
    });
    for (let index = 0; index < 3; index++) {
      await authPage.evaluate(() => (window as any).AppState.changePage('device-control'));
      const forward = authPage.locator('.dc-motor-action[data-action="forward"]');
      await expect(forward).toBeVisible();
      await forward.click();
      await expect.poll(() => actions.filter(action => action === 'forward').length).toBe(index + 1);
      // A command acknowledgement is not physical motion feedback. Keep the
      // shared motor widget's explicit unconfirmed label and neutral state.
      await expect(authPage.locator('#dc-motor-run-0')).toHaveText('运动未确认');
      await expect(authPage.locator('#dc-motor-run-0')).toHaveClass('motor-run-badge motor-run-idle');
      if (index < 2) await authPage.evaluate(() => (window as any).AppState.changePage('dashboard'));
    }
    await authPage.locator('#dc-motor-speed-in-0').fill('25');
    await authPage.locator('.dc-motor-action[data-action="reverse"]').click();
    await expect(authPage.locator('body')).toContainText('请先设置修改后的速度和脉冲');
    expect(actions.filter(action => action === 'reverse')).toHaveLength(0);
    await authPage.locator('.dc-motor-set[data-param="speed"]').click();
    await expect.poll(() => actions.filter(action => action === 'setSpeed').length).toBe(1);
    await expect(authPage.locator('#dc-motor-speed-in-0')).toHaveAttribute('data-dirty', 'false');
    await authPage.locator('.dc-motor-action[data-action="reverse"]').click();
    await expect.poll(() => actions.filter(action => action === 'reverse').length).toBe(1);
    expect(actions.filter(action => action === 'forward')).toHaveLength(3);
  });

});
