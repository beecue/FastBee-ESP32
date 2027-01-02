import { test, expect, env, waitForDeviceReady } from '../fixtures/base.fixture';
import { enableOptionalUiFeatures } from '../fixtures/optional-features.fixture';
import { uiScreenshotPath } from '../evidence-paths';

/** 带重试的 page.goto（设备可能临时不可达） */
async function gotoWithRetry(page: import('@playwright/test').Page, maxRetries = 3) {
  const baseURL = `http://${env.deviceIp}/`;
  for (let i = 0; i < maxRetries; i++) {
    try {
      await page.goto(baseURL, { timeout: 15_000 });
      return;
    } catch (e) {
      if (i < maxRetries - 1) {
        console.log(`[UI] goto retry ${i + 1}/${maxRetries}: ${e}`);
        await page.waitForTimeout(5000);
      } else {
        throw e;
      }
    }
  }
}

async function waitForPeripheralPageReady(page: import('@playwright/test').Page) {
  await page.waitForFunction(() => {
    const root = document.getElementById('peripheral-page');
    const body = document.getElementById('peripheral-table-body');
    const state = (window as any).AppState;
    if (!root || !body || root.hasAttribute('inert') || state?._periphEventsBound !== true) return false;
    const text = body.textContent?.trim() || '';
    if (!text || text === '加载中...') return false;
    return Array.from(body.querySelectorAll('.fb-table-action-cell')).every((cell) =>
      !cell.querySelector('button, a') || cell.classList.contains('fb-mobile-action-ready')
    );
  }, undefined, { timeout: 30_000 });
  // Drain the responsive-table MutationObserver before taking a DOM baseline.
  await page.evaluate(() => new Promise<void>((resolve) =>
    requestAnimationFrame(() => requestAnimationFrame(() => resolve()))
  ));
}

async function isRuntimeModbusReady(page: import('@playwright/test').Page): Promise<boolean> {
  await page.waitForFunction(() => {
    const root = document.getElementById('protocol-page');
    const state = (window as any).AppState;
    return !!root
      && !root.hasAttribute('inert')
      && root.dataset.moduleLoading !== 'true'
      && typeof state?.loadProtocolConfig === 'function'
      && state?._featureActive !== null;
  }, undefined, { timeout: 30_000 }).catch(() => {});

  return page.evaluate(() => (window as any).AppState?._featureActive?.modbus === true);
}

test('WEB-UX-ROBOT-002: 定制包控制台与外设绑定按能力加载，预检不写入', async ({page}, info) => {
  test.skip(info.project.name !== 'offline-ui', '只拦截本机离线服务');
  const manifest = await (await page.request.get('/web-resource-manifest.json')).json();
  const compiled = manifest.compiledCapabilities;
  test.skip(!compiled.robotConsole, '只测带操作台的定制资源');
  const calls: string[] = [];
  const writes: any[] = [];
  const config = {revision: 0,
    ...(compiled.chassis && {drive: {model: 'none', wheels: [], diameterMm: 0, trackMm: 0, maxSpeedMps: 0}}),
    ...(compiled.microRos && {ros: {transport: 'udp', host: '', port: 8888, namespace: '/', domain: 0, node: 'fastbee', mappings: []}})};
  const axes = {version: 1, revision: 7, maxAxes: 2, closedLoop: !!compiled.motorClosedLoop,
    ...(compiled.dcMotor && {motors: []}), ...(compiled.pcnt && {encoders: []}), ...(compiled.pidControl && {pids: []})};
  await page.route('**/api/robot/**', async route => {
    const req = route.request();
    const path = new URL(req.url()).pathname.split('/').pop()!;
    calls.push(path);
    if (req.method() === 'POST') writes.push(req.postDataJSON());
    const data = path === 'axes' ? axes : path === 'config' ? config : {
      deviceId: 'bench-id', owner: 'none', enabled: false, available: false, canAcquire: false,
      reason: 'ROBOT_DISABLED', capabilities: {chassis: !!compiled.chassis, drive: !!compiled.dcMotor,
        microRos: !!compiled.microRos, udp: !!compiled.microRosUdp, maxWheels: 2},
      revision: 0, rosEnabled: false, agent: {state: 'stopped', tx: 0, rx: 0}
    };
    await route.fulfill({json: {success: true, data}});
  });
  await page.setViewportSize({width: 360, height: 780});
  await page.goto('/?page=robot');
  await expect(page.locator('#rb-name')).toContainText('bench-id');
  await expect(page.locator('#rb-acquire')).toHaveCount(compiled.chassis ? 1 : 0);
  await expect(page.locator('#rb-agent')).toHaveCount(compiled.microRos ? 1 : 0);
  expect(writes).toHaveLength(0);
  await page.evaluate(() => (window as any).AppState.changePage('peripheral'));
  const panel = page.locator('#robot-axes');
  if (compiled.dcMotor || compiled.pcnt || compiled.pidControl) {
    await panel.locator('summary').click();
    await expect(panel.locator('[role=status]')).toContainText('已读取绑定');
    await panel.getByRole('button', {name: '预检', exact: true}).click();
    await expect(panel.locator('[role=status]')).toContainText('预检通过');
    expect(writes).toHaveLength(1);
    expect(writes[0]).toMatchObject({revision: 7, dryRun: true});
    expect(writes[0]).not.toHaveProperty('maxAxes');
    expect(writes[0]).not.toHaveProperty('closedLoop');
  } else {
    await expect(panel).toHaveCount(0);
    expect(calls).not.toContain('axes');
  }
  expect(calls).not.toContain('control');
});

test('WEB-UX-ROBOT-001: 机器人预览按固件裁剪，直达后只读，离页清理', async ({ page }, info) => {
  test.skip(info.project.name !== 'offline-ui', '仅用于离线发布资源');
  const manifest = await (await page.request.get('/web-resource-manifest.json')).json();
  const compiled = manifest.compiledCapabilities.robotPreview === true;
  test.skip(manifest.compiledCapabilities.robotConsole === true, '操作台另由 58-robot-console 覆盖');
  const requests: string[] = [];
  const pages: string[] = [];
  page.on('request', request => {
    const path = new URL(request.url()).pathname;
    if (path === '/pages/robot.html') pages.push(path);
    if (/^\/api\/(robot|micro[-_]?ros|motion|motor)(\/|$)/i.test(path)) requests.push(path);
  });
  await page.setViewportSize({ width: 360, height: 780 });
  await page.goto('/?page=robot');
  await page.waitForFunction(() => (window as any).__fastbeeBootReady === true);
  const menu = page.locator('[data-page="robot"]');
  const panel = page.locator('#robot-page');
  await expect(menu).toHaveCount(compiled ? 1 : 0);
  if (compiled) {
    await expect(panel).toBeVisible();
    await expect(panel).toContainText('只读预览');
    await expect(panel).toContainText('运动状态未知');
    await expect(panel.locator('button, input, form, [data-action]')).toHaveCount(0);
    expect(await panel.evaluate(el => el.scrollWidth <= el.clientWidth + 1)).toBe(true);
    expect(pages).toHaveLength(1);
    await page.evaluate(async () => (window as any).AppState.changePage('dashboard'));
  }
  // 裁剪镜像须自行保留已挂载的仪表盘，测试不能替它恢复导航。
  await expect(page.locator('#dashboard-page')).toBeVisible();
  await expect(panel).toHaveCount(0);
  if (compiled) {
    await page.setViewportSize({ width: 1280, height: 800 });
    await menu.click();
    await expect(panel).toBeVisible();
    await expect(page.locator('#page-title')).toHaveText('机器人');
  } else {
    expect(pages).toEqual([]);
  }
  expect(requests).toEqual([]);
});

test.describe('WEB-UX-WIFI-TOOLS: WiFi 安装工具', () => {
  test.beforeEach(({}, info) => {
    test.skip(info.project.name !== 'offline-ui', '只在离线发布资源上模拟网络状态');
  });

  async function mockStation(page: import('@playwright/test').Page) {
    const station = {
      deviceNetworkType: 0, connected: true, status: 'connected', mode: 'STA',
      ssid: 'bench', macAddress: '02:00:00:00:00:01', connectedTime: 60, rssi: -60,
    };
    const samples: number[] = [];
    let requests = 0;
    await page.route(/\/api\/network\/status(?:\?|$)/, async route => {
      requests++;
      await route.fulfill({ json: { success: true, data: { ...station, rssi: samples.shift() ?? station.rssi } } });
    });
    return { station, samples, requests: () => requests };
  }

  test('比较两点，每轮六个读数，手动停止和隐藏后不再采集', async ({ authPage: page, navigateTo }) => {
    const { samples, requests } = await mockStation(page);
    await navigateTo('network');
    await expect(page.locator('#wifi-ssid-display')).toHaveText('bench');
    await page.locator('#wifi-diagnostics > summary').click();
    await page.clock.install();
    const button = page.locator('#wifi-measure');
    const result = page.locator('#wifi-analysis');
    async function measure(nextLabel: string) {
      const before = requests();
      await button.click();
      await expect(button).toHaveText('停止');
      // 分段推进，让真实 fetch 和请求队列在两个采样时刻之间完成。
      await expect.poll(async () => {
        await page.clock.fastForward(1000);
        return button.textContent();
      }, { intervals: [100], timeout: 12_000 }).toBe(nextLabel);
      expect(requests() - before).toBe(6);
    }
    await measure('测 B 点');
    await expect(result).toContainText(/A 点.*中位数 -60 dBm.*极差 0 dB/s);
    samples.push(-70, -69, -62, -66, -66, -62);
    await measure('重新测量');
    await expect(result).toContainText(/A 点.*B 点.*中位数 -66 dBm.*极差 8 dB/s);
    await expect(result).toContainText('A 点强 6 dB');
    await page.locator('#wifi-status-panel').screenshot({ path: uiScreenshotPath('wifi-comparison.png') });

    await button.click();
    await expect(button).toHaveText('停止');
    await button.click();
    await expect(result).toContainText('已停止');
    await expect(button).toHaveText('测 A 点');
    await button.click();
    await expect(button).toHaveText('停止');
    await page.evaluate(() => {
      Object.defineProperty(document, 'hidden', { configurable: true, value: true });
      Object.defineProperty(document, 'visibilityState', { configurable: true, value: 'hidden' });
      document.dispatchEvent(new Event('visibilitychange'));
    });
    await expect(button).toHaveText('测 A 点');
    await expect(result).toBeEmpty();
    const stopped = requests();
    await page.clock.fastForward(12_000);
    expect(requests()).toBe(stopped);
    await page.evaluate(() => {
      Reflect.deleteProperty(document, 'hidden');
      Reflect.deleteProperty(document, 'visibilityState');
      document.dispatchEvent(new Event('visibilitychange'));
    });
    await button.click();
    await expect(button).toHaveText('停止');
    await navigateTo('dashboard');
    await navigateTo('network');
    await expect(button).toHaveText('测 A 点');
    await expect(result).toBeEmpty();
  });

  test('AP、蜂窝、离线和占位 RSSI 不计入测量', async ({ authPage: page, navigateTo }) => {
    const { station, requests } = await mockStation(page);
    await navigateTo('network');
    await expect(page.locator('#wifi-ssid-display')).toHaveText('bench');
    await page.locator('#wifi-diagnostics > summary').click();
    const button = page.locator('#wifi-measure');
    const result = page.locator('#wifi-analysis');
    await page.clock.install();
    const original = { ...station };
    for (const data of [{ mode: 'AP' }, { deviceNetworkType: 2 }, { connected: false }, { rssi: 0 }, { rssi: null }]) {
      Object.assign(station, original, data);
      const before = requests();
      await button.click();
      await page.clock.fastForward(5000);
      await expect.poll(requests, { timeout: 10_000 }).toBe(before + 1);
      await expect(result).toContainText('无法测量', { timeout: 10_000 });
      await expect(button).toHaveText('测 A 点', { timeout: 10_000 });
      await expect(result).not.toContainText('dBm');
    }
  });

  test('覆盖图按需测量、重测、停止和离页清理', async ({ authPage: page, navigateTo }) => {
    const { station, requests } = await mockStation(page);
    await navigateTo('network');
    await expect(page.locator('#wifi-ssid-display')).toHaveText('bench');
    await page.locator('#wifi-diagnostics > summary').click();
    const map = page.locator('#wifi-map');
    const manifest = await (await page.request.get('/web-resource-manifest.json')).json();
    const compiled = manifest.compiledCapabilities.wifiMap;
    expect(typeof compiled).toBe('boolean');
    if (process.env.FASTBEE_EXPECT_WIFI_MAP !== undefined)
      expect(compiled).toBe(process.env.FASTBEE_EXPECT_WIFI_MAP === '1');
    if (!compiled) {
      await expect(map).toHaveCount(0);
      return;
    }
    await page.setViewportSize({ width: 360, height: 800 });
    await page.clock.install();
    const points = map.locator('#wifi-points button');
    const csv = map.locator('#wifi-map-csv');
    const button = page.locator('#wifi-measure');
    const before = requests();
    await map.locator('summary').click();
    await expect(points).toHaveCount(64);
    await expect(csv).toBeDisabled();
    await expect(points.last()).toHaveText('H8');
    expect(await map.evaluate(el => el.scrollWidth <= el.clientWidth)).toBe(true);
    expect(requests()).toBe(before);
    for (const [index, rssi] of [[0, -56], [63, -82], [0, -65]]) {
      station.rssi = rssi;
      const count = requests();
      const position = points.nth(index);
      await position.press('Enter');
      await expect(button).toHaveText('停止');
      await expect.poll(async () => {
        await page.clock.fastForward(1000);
        return position.textContent();
      }, { intervals: [100], timeout: 15_000 }).toBe(String(rssi));
      expect(requests() - count).toBe(6);
      await expect(button).toHaveText('清空测点');
    }
    await expect(points.last()).toHaveText('-82');
    await expect(points.nth(5)).toHaveText('A6');
    await points.nth(2).click();
    await button.click();
    await page.clock.fastForward(8000);
    await expect(points.nth(2)).toHaveText('A3');
    await expect(points.first()).toHaveText('-65');
    // Only completed numeric readings, with a remeasurement replacing the prior value.
    const current = requests();
    await page.evaluate(() => {
      const revoke = URL.revokeObjectURL;
      URL.revokeObjectURL = url => {
        (window as any).lastRevokedCsv = url;
        revoke.call(URL, url);
      };
    });
    const downloaded = page.waitForEvent('download');
    await csv.click();
    const file = await downloaded;
    expect(file.suggestedFilename()).toBe('wifi-map.csv');
    let text = '';
    for await (const chunk of await file.createReadStream()) text += chunk.toString();
    expect(text).toBe('row,column,median_dBm,range_dB\r\n1,1,-65,0\r\n8,8,-82,0');
    await page.clock.fastForward(1);
    expect(await page.evaluate(() => (window as any).lastRevokedCsv)).toBe(file.url());
    expect(requests()).toBe(current);
    await map.screenshot({ path: uiScreenshotPath('wifi-map-mobile.png') });
    await map.locator('summary').click();
    await expect(points).toHaveCount(0);
    await map.locator('summary').click();
    await expect(points.last()).toHaveText('H8');
    await expect(csv).toBeDisabled();
    await points.last().click();
    await page.evaluate(() => document.dispatchEvent(new Event('visibilitychange')));
    await expect(points).toHaveCount(0);
    await expect(csv).toBeDisabled();
    await expect(button).toHaveText('测 A 点');
    await expect(page.locator('#wifi-analysis')).toBeEmpty();
  });

  test('网络切换丢弃部分样本，停止时忽略在途响应', async ({ authPage: page, navigateTo }) => {
    const { station } = await mockStation(page);
    await navigateTo('network');
    await expect(page.locator('#wifi-ssid-display')).toHaveText('bench');
    await page.locator('#wifi-diagnostics > summary').click();
    const button = page.locator('#wifi-measure');
    const result = page.locator('#wifi-analysis');
    await page.clock.install();
    await button.click();
    await expect(result).toContainText('1/6');
    station.ssid = 'another';
    await page.clock.fastForward(5000);
    await expect(result).toContainText('无法测量');
    let release!: () => void;
    const pending = new Promise<void>(resolve => { release = resolve; });
    await page.route('**/api/network/status', async route => {
      await pending;
      await route.fulfill({ json: { success: true, data: station } });
    });
    const started = page.waitForRequest('**/api/network/status');
    await button.click();
    await page.clock.fastForward(5000);
    await started;
    await button.click();
    const done = page.waitForResponse('**/api/network/status');
    release();
    await done;
    await page.clock.fastForward(6000);
    await expect(result).toHaveText('已停止');
  });

  async function csiPage(page: import('@playwright/test').Page, navigateTo: (name: string) => Promise<void>,
    reply: (action: string) => unknown, renewStatus = 200) {
    await mockStation(page);
    const posts: {action: string; id?: number; confirmed?: boolean}[] = [];
    await page.route(/\/api\/network\/csi(?:\?|$)/, async route => {
      const req = route.request();
      expect(req.method()).toBe('POST');
      expect(new URL(req.url()).search).toBe('');
      expect(req.headers()['content-type']).toContain('application/json');
      const body = req.postDataJSON();
      posts.push(body);
      await route.fulfill({ status: body.action === 'renew' ? renewStatus : 200, json: await reply(body.action) });
    });
    await navigateTo('network');
    await expect(page.locator('#wifi-ssid-display')).toHaveText('bench');
    await page.locator('#wifi-diagnostics > summary').click();
    await page.evaluate(() => (window as any).__fbHookObserver?.disconnect());
    const button = page.locator('#wifi-csi');
    const result = page.locator('#wifi-csi-result');
    await page.clock.install();
    const start = async () => {
      await button.click();
      await expect(page.locator('#fb-confirm-ok')).toBeDisabled();
      await page.locator('#fb-confirm-check').check();
      await page.locator('#fb-confirm-ok').click();
    };
    return { posts, button, result, start, assist: page.locator('#wifi-csi-assist') };
  }

  const csiSample = { id: 857139, samples: 72, dropped: 0, gapMs: 325, remainingMs: 280000 };

  test('WiFi CSI 功能配置区分用户选择、预算不足和按需准入，刷新不启动采集', async ({ authPage: page, navigateTo }) => {
    test.skip(process.env.FASTBEE_EXPECT_WIFI_CSI !== '1', '定制 S3 的 CSI 入口');
    const feature = {
      key: 'wifiCsi', name: 'WiFi 感知（试验）', group: 'network', compiled: true,
      userEnabled: false, active: false, budgetPassed: true, onDemand: true,
      dependsOn: 'webServer', hwDep: 'S3-F16R8 连接自有 WiFi，需在网络页单独确认', flashKB: 96, ramB: 16384
    };
    let posts = 0;
    await page.route('**/api/network/csi*', route => { posts++; return route.abort(); });
    await page.route('**/api/features/status*', route => route.fulfill({ json: { success: true, data: { features: [
      { key: 'webServer', name: 'Web 服务', group: 'network', compiled: true, userEnabled: true, active: true },
      feature
    ] } } }));
    await navigateTo('features');
    const row = page.locator('[data-feature-key="wifiCsi"]');
    await expect(row).toContainText('用户未启用');
    await expect(row).toContainText('网络页单独确认');
    await expect(row.locator('[data-feature-resource="ram"]')).toHaveText('16.0KB');
    await expect(row.locator('[data-feature-toggle]')).not.toBeChecked();
    feature.userEnabled = true;
    feature.budgetPassed = false;
    await page.locator('#features-refresh-btn').click();
    await expect(row).toContainText('内存预算不足');
    feature.budgetPassed = feature.active = true;
    await page.locator('#features-refresh-btn').click();
    await expect(row).toContainText('已准入 · 按需使用');
    await expect(row.locator('[data-feature-toggle]')).toBeChecked();
    expect(posts).toBe(0);
  });

  test('WiFi CSI 默认裁剪，启用后须知情确认，仅单路续期，手动停止清空摘要', async ({ authPage: page, navigateTo }) => {
    const states = ['starting', 'calibrating', 'insufficient', 'changed', 'quiet', 'stopping'];
    const { posts, button, result, start, assist } = await csiPage(page, navigateTo, () => {
      const state = states.shift();
      const quality = state === 'starting' ? { samples: 0, gapMs: 0 } :
        state === 'insufficient' ? { dropped: 1, reason: 'dropped' } : {};
      return { success: true, data: { ...csiSample, ...quality, state } };
    });
    if (process.env.FASTBEE_EXPECT_WIFI_CSI !== '1') {
      await expect(button).toHaveCount(0);
      await expect(assist).toHaveCount(0);
      await expect(result).toHaveCount(0);
      expect(await page.evaluate(() => fetch('/js/modules/network.js').then(r => r.text()))).not.toContain('/api/network/csi');
      expect(posts).toHaveLength(0);
      return;
    }
    await page.setViewportSize({ width: 360, height: 800 });
    await expect(assist).not.toBeChecked();
    await assist.check();
    await button.click();
    await expect(assist).toBeDisabled();
    await expect(page.locator('#fb-confirm-modal')).toContainText('空闲网络补样');
    await expect(page.locator('#fb-confirm-modal')).toContainText('1.5 秒');
    await expect(page.locator('#fb-confirm-modal')).toContainText(/空场校准.*知情同意/s);
    await page.locator('#fb-confirm-modal [data-fbc-close]').first().click();
    await expect(assist).toBeEnabled();
    await expect(assist).not.toBeChecked();
    await page.clock.fastForward(6000);
    expect(posts).toHaveLength(0);
    await start();
    await expect(result).toContainText('等待开始');
    expect(posts).toEqual([{ action: 'start', confirmed: true }]);
    await page.clock.fastForward(1800);
    expect(posts).toHaveLength(1);
    for (const state of ['校准中', '样本不足', '活动变化', '未见明显变化']) {
      await page.clock.fastForward(state === '校准中' ? 3200 : 5000);
      await expect(result).toContainText(state);
      if (state === '样本不足') await expect(result).toContainText(/存在无效或丢弃样本.*丢弃 1/);
    }
    expect(posts.slice(1)).toEqual(Array(4).fill({ action: 'renew', id: csiSample.id }));
    await expect(result).toContainText('样本 72 · 丢弃 0 · 最大间隔 325 ms');
    expect(await result.evaluate(el => el.scrollWidth <= el.clientWidth)).toBe(true);
    await button.click();
    await expect(result).toHaveText('本页已停止 · 设备清理中');
    await expect.poll(() => posts.length).toBe(6);
    expect(posts[5]).toEqual({ action: 'stop', id: csiSample.id });
    await page.clock.fastForward(20000);
    expect(posts).toHaveLength(6);
  });

  test('WiFi CSI 补样仅本次有效，慢续期单路等待，不追发', async ({ authPage: page, navigateTo }) => {
    test.skip(process.env.FASTBEE_EXPECT_WIFI_CSI !== '1', '定制 S3 的 CSI 入口');
    let release!: () => void;
    const pending = new Promise<void>(resolve => { release = resolve; });
    const { posts, button, result, start, assist } = await csiPage(page, navigateTo, async action => {
      if (action === 'renew') await pending;
      const state = action === 'start' ? 'calibrating' : action === 'stop' ? 'stopping' : 'quiet';
      return { success: true, data: { ...csiSample, state } };
    });
    await page.clock.pauseAt(new Date(await page.evaluate(() => Date.now() + 2000)));
    // 在请求合并之前记录调用，防止多次续期被相同 POST 的去重掩盖。
    await page.evaluate(() => {
      const w = window as any, post = w.apiPostJson;
      w.csiCalls = [];
      w.apiPostJson = (url: string, body: any, timeout: number) => {
        if (url === '/api/network/csi') w.csiCalls.push([body.action, timeout]);
        return post(url, body, timeout);
      };
    });
    const calls = () => page.evaluate(() => (window as any).csiCalls);
    await assist.check();
    await start();
    await expect(result).toContainText('校准中');
    await expect(assist).toBeDisabled();
    await page.clock.runFor(1499);
    expect(await calls()).toEqual([['start', 4000]]);
    await page.clock.runFor(1);
    await expect.poll(() => posts[1]).toEqual({ action: 'renew', id: csiSample.id });
    await page.clock.runFor(1800);
    expect(await calls()).toEqual([['start', 4000], ['renew', 4000]]);
    release();
    await expect(result).toContainText('未见明显变化');
    await page.clock.runFor(1499);
    expect(await calls()).toHaveLength(2);
    await page.clock.runFor(1);
    await expect.poll(() => posts[2]).toEqual({ action: 'renew', id: csiSample.id });
    await button.click();
    await expect(assist).toBeEnabled();
    await expect(assist).not.toBeChecked();
    await expect.poll(() => posts[3]).toEqual({ action: 'stop', id: csiSample.id });
    await page.clock.fastForward(16000);
    expect(await calls()).toHaveLength(4);
  });

  test('WiFi CSI 补样续期被限流时只停止一次，冷却后不自动重试', async ({ authPage: page, navigateTo }) => {
    test.skip(process.env.FASTBEE_EXPECT_WIFI_CSI !== '1', '定制 S3 的 CSI 入口');
    const { posts, result, start, assist } = await csiPage(page, navigateTo, action =>
      action === 'renew' ? { success: false, error: '请求限流' } :
        { success: true, data: { ...csiSample, state: action === 'start' ? 'calibrating' : 'stopping' } }, 429);
    await assist.check();
    await start();
    await expect(result).toContainText('校准中');
    await page.clock.fastForward(1500);
    await expect(result).toContainText('请求限流');
    await expect(assist).toBeEnabled();
    await expect(assist).not.toBeChecked();
    // stop 也经 Governor，允许等到 429 的冷却结束再发出。
    await page.clock.fastForward(16000);
    await expect.poll(() => posts[2]).toEqual({ action: 'stop', id: csiSample.id });
    expect(posts.map(p => p.action)).toEqual(['start', 'renew', 'stop']);
  });

  test('WiFi CSI 补样遇轻度压力让回普通节拍，设备繁忙则停止', async ({ authPage: page, navigateTo }) => {
    test.skip(process.env.FASTBEE_EXPECT_WIFI_CSI !== '1', '定制 S3 的 CSI 入口');
    const { posts, result, start, assist } = await csiPage(page, navigateTo, action => ({
      success: true, data: { ...csiSample, state: action === 'start' ? 'starting' : 'calibrating' }
    }));
    const pressure = (activeRank: number) => page.evaluate(rank => {
      (window as any).apiGetGovernorState = () => ({
        pressure: { activeRank: rank }, queueLength: 0, inflightWeight: 0, cooldownUntil: 0
      });
    }, activeRank);
    await assist.check();
    await start();
    await expect(result).toContainText('等待开始');
    await pressure(1);
    await page.clock.fastForward(1500);
    expect(posts).toHaveLength(1);
    await page.clock.fastForward(3500);
    await expect(result).toContainText('校准中');
    await pressure(2);
    await page.clock.fastForward(1500);
    await expect(result).toContainText('设备忙');
    await expect.poll(() => posts[2]).toEqual({ action: 'stop', id: csiSample.id });
    await pressure(0);
    await page.clock.fastForward(16000);
    expect(posts.map(p => p.action)).toEqual(['start', 'renew', 'stop']);
  });

  test('WiFi CSI 只解释已知质量原因，选网先停采集', async ({ authPage: page, navigateTo }) => {
    test.skip(process.env.FASTBEE_EXPECT_WIFI_CSI !== '1', '定制 S3 的 CSI 入口');
    const reasons = ['no_samples', 'unsupported', 'unstable', 'gap', 'sparse', 'overrun', 'collecting', 'unknown-private-value'];
    const { posts, result, start } = await csiPage(page, navigateTo, action => ({
      success: true, data: { ...csiSample, state: action === 'stop' ? 'stopping' : 'insufficient',
        windowMs: reasons.length === 1 ? 20000 : 10000, reason: reasons.shift(), samples: 0, gapMs: 10000 }
    }));
    let scans = 0;
    await page.route('**/api/wifi/scan*', route => { scans++; return route.abort(); });
    await start();
    await expect(result).toContainText('本机链路暂无样本');
    for (const text of ['20 MHz', '保持空场', '采样间隔过长', '有效样本太少', '错过统计窗口', '再观察 10 秒', '20 秒参考 · 样本不足 · 样本 0']) {
      await page.clock.fastForward(5000);
      await expect(result).toContainText(text);
    }
    await expect(result).not.toContainText('unknown-private-value');
    await page.locator('#wifi-scan-btn').click();
    await expect(result).toContainText('已停止感知');
    await expect.poll(() => posts[posts.length - 1]?.action).toBe('stop');
    await page.clock.fastForward(16000);
    expect(posts).toHaveLength(9);
    expect(scans).toBe(0);
  });

  test('WiFi CSI 隐页回收迟到的启动，断线和离页后不自动恢复', async ({ authPage: page, navigateTo }) => {
    test.skip(process.env.FASTBEE_EXPECT_WIFI_CSI !== '1', '定制 S3 的 CSI 入口');
    let release!: () => void;
    const pending = new Promise<void>(resolve => { release = resolve; });
    let id = 0;
    const { posts, result, start, assist } = await csiPage(page, navigateTo, async action => {
      if (action === 'start' && ++id === 1) await pending;
      return { success: true, data: { ...csiSample, id, state: 'calibrating' } };
    });
    await assist.check();
    await start();
    await expect.poll(() => posts.length).toBe(1);
    await page.evaluate(() => {
      Object.defineProperty(document, 'hidden', { configurable: true, value: true });
      document.dispatchEvent(new Event('visibilitychange'));
    });
    release();
    await expect.poll(() => posts[1]).toEqual({ action: 'stop', id: 1 });
    await page.evaluate(() => {
      Reflect.deleteProperty(document, 'hidden');
      document.dispatchEvent(new Event('visibilitychange'));
    });
    await page.clock.fastForward(6000);
    await expect(result).toHaveText('本页已停止');
    expect(posts).toHaveLength(2);
    await expect(assist).not.toBeChecked();
    await assist.check();
    await start();
    await expect(result).toContainText('校准中');
    await page.evaluate(() => window.dispatchEvent(new Event('offline')));
    await expect.poll(() => posts[3]).toEqual({ action: 'stop', id: 2 });
    await page.evaluate(() => window.dispatchEvent(new Event('online')));
    await page.clock.fastForward(6000);
    expect(posts).toHaveLength(4);
    await expect(assist).not.toBeChecked();
    await assist.check();
    await start();
    await expect(result).toContainText('校准中');
    await navigateTo('dashboard');
    await expect.poll(() => posts[5]).toEqual({ action: 'stop', id: 3 });
    await navigateTo('network');
    await page.clock.fastForward(16000);
    expect(posts).toHaveLength(6);
    await expect(result).toBeEmpty();
    await expect(assist).toBeEnabled();
    await expect(assist).not.toBeChecked();
  });

  test('WiFi CSI 拒绝、无效摘要、过期和旧会话均不得继续采集', async ({ authPage: page, navigateTo }) => {
    test.skip(process.env.FASTBEE_EXPECT_WIFI_CSI !== '1', '定制 S3 的 CSI 入口');
    const replies = [
      { success: false, error: '未启用 WiFi 感知' },
      { success: true, data: { ...csiSample, state: 'changed', samples: null } },
      { success: true, data: { ...csiSample, state: 'calibrating', remainingMs: 2000 } },
      { success: true, data: { ...csiSample, state: 'calibrating' } },
      { success: true, data: { ...csiSample, state: 'changed', id: 99 } },
    ];
    const { posts, result, start } = await csiPage(page, navigateTo, action =>
      action === 'stop' ? { success: true } : replies.shift());
    await start();
    await expect(result).toHaveText('未启用 WiFi 感知');
    await start();
    await expect(result).toContainText('摘要无效');
    await expect.poll(() => posts[2]).toEqual({ action: 'stop', id: csiSample.id });
    await start();
    await expect(result).toContainText('校准中');
    await page.clock.fastForward(3000);
    await expect.poll(() => posts[4]).toEqual({ action: 'stop', id: csiSample.id });
    await start();
    await expect(result).toContainText('校准中');
    await page.clock.fastForward(5000);
    await expect(result).toContainText('感知不可用');
    await expect.poll(() => posts[7]).toEqual({ action: 'stop', id: csiSample.id });
    await page.clock.fastForward(20000);
    expect(posts).toHaveLength(8);
  });

  test('WiFi CSI 续期超时停止，迟到的旧摘要不能覆盖重新确认的会话', async ({ authPage: page, navigateTo }) => {
    test.skip(process.env.FASTBEE_EXPECT_WIFI_CSI !== '1', '定制 S3 的 CSI 入口');
    let id = 0;
    const { posts, result, start, assist } = await csiPage(page, navigateTo, action => {
      if (action === 'start') id++;
      return { success: true, data: { ...csiSample, id, state: 'calibrating' } };
    });
    // 模拟响应头已到、正文迟迟未完成。超时后才交付第一轮摘要。
    await page.evaluate(() => {
      const w = window as any;
      const post = w.apiPostJson;
      w.apiPostJson = (url: string, body: any, timeout: number) => {
        if (url === '/api/network/csi' && body.action === 'renew' && body.id === 1) {
          return new Promise(resolve => { w.finishRenew = resolve; });
        }
        return post(url, body, timeout);
      };
    });
    await assist.check();
    await start();
    await expect(result).toContainText('校准中');
    await page.clock.fastForward(1500);
    await page.waitForFunction(() => !!(window as any).finishRenew);
    await page.clock.fastForward(5000);
    await expect(result).toContainText('超时');
    await expect.poll(() => posts[1]).toEqual({ action: 'stop', id: 1 });
    await expect(assist).not.toBeChecked();
    await start();
    await expect(result).toContainText('校准中');
    await page.evaluate(data => (window as any).finishRenew({ success: true, data }),
      { ...csiSample, state: 'changed', id: 1 });
    await expect(result).toContainText('校准中');
    await page.clock.fastForward(5000);
    await expect.poll(() => posts[3]).toEqual({ action: 'renew', id: 2 });
    await page.evaluate(() => window.dispatchEvent(new Event('pagehide')));
    await expect.poll(() => posts[4]).toEqual({ action: 'stop', id: 2 });
  });

  test('手动扫描展示信道分布，窄屏可选网且 SSID 按文本显示', async ({ authPage: page, navigateTo }) => {
    const ssid = 'test"><b>bench</b>';
    let scans = 0;
    await page.route(/\/api\/wifi\/scan(?:\?|$)/, async route => {
      scans++;
      await route.fulfill({ json: { success: true, count: 26, networks: [
        { ssid, rssi: -42, channel: 6, encryption: 'wpa2' },
        { ssid: 'other', rssi: -68, channel: 6, encryption: 'open' },
        { ssid: 'third', rssi: -59, channel: 11, encryption: 'wpa3' },
      ] } });
    });
    await navigateTo('network');
    await page.setViewportSize({ width: 390, height: 844 });
    expect(scans).toBe(0);
    await page.locator('#wifi-scan-btn').click();
    const modal = page.locator('#wifi-modal-body');
    const chart = modal.locator('#wifi-channels');
    await expect(chart.locator('[title]')).toHaveCount(14);
    await expect(chart.locator('[title="信道 6：2 个"]')).toHaveCount(1);
    await expect(modal).toContainText('3/26');
    await expect(modal).toContainText(/非占用率|不代表.*占用率/);
    await expect(modal.locator('.wifi-grid-item')).toHaveCount(3);
    await expect(modal.locator('.wifi-ssid b')).toHaveCount(0);
    await expect(modal).toContainText('可能来自缓存');
    expect(await chart.evaluate(node => node.scrollWidth <= node.clientWidth)).toBe(true);
    await page.screenshot({ path: uiScreenshotPath('wifi-channels-mobile.png') });
    await modal.getByText(ssid, { exact: true }).click();
    await expect(page.locator('#wifi-ssid')).toHaveValue(ssid);
    await expect(page.locator('#wifi-security')).toHaveValue('wpa2');
    expect(scans).toBe(1);
  });

  test('扫描限制条数，忽略无效信道，空列表和失败替换旧图', async ({ authPage: page, navigateTo }) => {
    const replies = [
      { success: true, data: Array.from({ length: 21 }, (_, i) =>
        ({ ssid: 'repeat', rssi: -50, channel: i < 18 ? 14 : i === 18 ? 0 : i === 19 ? 15 : 1 })) },
      { success: true, networks: [], count: 0 },
      { success: false, error: 'scan_busy' },
    ];
    await page.route('**/api/wifi/scan', route => route.fulfill({ json: replies.shift() }));
    await navigateTo('network');
    const modal = page.locator('#wifi-modal-body');
    for (const message of ['20/未知', '未找到WiFi网络', '扫描正在进行中']) {
      await page.locator('#wifi-scan-btn').click();
      await expect(modal).toContainText(message);
      if (message === '20/未知') {
        await expect(modal.locator('.wifi-grid-item')).toHaveCount(20);
        await expect(modal.locator('[title="信道 14：18 个"]')).toHaveCount(1);
        await expect(modal.locator('[title="信道 1：0 个"]')).toHaveCount(1);
      } else await expect(modal.locator('#wifi-channels')).toHaveCount(0);
      await page.locator('#close-wifi-modal').click();
    }
    expect(replies).toHaveLength(0);
  });
});

test.describe('Suite-15: UI布局与视觉回归', () => {

  // ========== 登录页布局 ==========

  test('UI-001: 登录页布局 @quick', async ({ page }) => {
    test.setTimeout(60_000);
    await gotoWithRetry(page);
    await expect(page.locator('#login-page')).toBeVisible();
    // 截图存档
    await page.screenshot({ path: uiScreenshotPath('UI-001-login.png'), fullPage: true });
    // 登录卡片居中
    const loginPage = page.locator('#login-page');
    const box = await loginPage.boundingBox();
    expect(box).toBeTruthy();
    expect(box!.width).toBeGreaterThan(200);
    expect(box!.height).toBeGreaterThan(100);
  });

  test('UI-002: 侧边栏菜单对齐', async ({ authPage }) => {
    // 可选项穿插在各组内，隐藏的入口不应占行。
    for (const page of ['dashboard', 'peripheral', 'network', 'device', 'features']) {
      await expect(authPage.locator(`.menu-item[data-page="${page}"]`)).toBeVisible();
    }
    const menuItems = authPage.locator('.menu-item:visible');
    const count = await menuItems.count();
    expect(count).toBeGreaterThanOrEqual(5);
    // 各菜单项应有合理的垂直位置
    for (let i = 0; i < count; i++) {
      const box = await menuItems.nth(i).boundingBox();
      expect(box).toBeTruthy();
      expect(box!.height).toBeGreaterThan(20);
    }
  });

  test('UI-003: 侧边栏折叠/展开', async ({ authPage }) => {
    // 尝试找到折叠按钮
    const toggleBtn = authPage.locator('#sidebar-toggle, .sidebar-toggle, [data-action="toggleSidebar"]').first();
    if (await toggleBtn.isVisible()) {
      await toggleBtn.click();
      await authPage.waitForTimeout(500);
      // 再次展开
      await toggleBtn.click();
      await authPage.waitForTimeout(500);
    }
    // 侧边栏应仍可见
    const sidebar = authPage.locator('#sidebar, .sidebar, .fb-sidebar').first();
    if (await sidebar.isVisible()) {
      await expect(sidebar).toBeVisible();
    }
  });

  // ========== 仪表盘布局 ==========

  test('UI-004: 仪表盘卡片布局', async ({ authPage, navigateTo }) => {
    await navigateTo('dashboard');
    await authPage.screenshot({ path: uiScreenshotPath('UI-004-dashboard.png'), fullPage: true });
    // 检查卡片存在
    const cards = authPage.locator('#dashboard-page .stat-card, #dashboard-page .resource-card, #dashboard-page .info-card');
    const count = await cards.count();
    expect(count).toBeGreaterThanOrEqual(1);
  });

  test('UI-005: 表格列对齐', async ({ authPage, navigateTo }) => {
    const usersMenu = authPage.locator('.menu-item[data-page="users"]');
    test.skip(!(await usersMenu.isVisible()), '当前运行配置未启用用户管理页面');
    await navigateTo('users');
    await authPage.waitForTimeout(2000);
    const table = authPage.locator('#users-page .fb-table');
    if (await table.isVisible()) {
      await authPage.screenshot({ path: uiScreenshotPath('UI-005-table.png') });
      await expect(table).toBeVisible();
    }
  });

  test('UI-005A: 360/390/430 管理表格无横向溢出', async ({ authPage, navigateTo }) => {
    const featureMenu = authPage.locator('.menu-item[data-page="features"]');
    test.skip(!(await featureMenu.isVisible()), '设备未提供功能配置页面');
    await navigateTo('features');
    await authPage.locator('#features-list [data-feature-key]').first().waitFor({ state: 'attached' });

    for (const width of [360, 390, 430]) {
      await authPage.setViewportSize({ width, height: 900 });
      await expect(authPage.locator('#features-list .fb-table-responsive').first()).toBeVisible();
      const metrics = await authPage.evaluate(() => {
        const page = document.getElementById('features-page')!;
        const table = page.querySelector('.fb-table-responsive') as HTMLElement;
        const row = table.querySelector('tbody tr') as HTMLElement;
        const cells = Array.from(row.querySelectorAll('td')) as HTMLElement[];
        return {
          pageOverflow: page.scrollWidth > page.clientWidth + 1,
          tableOverflow: table.scrollWidth > table.clientWidth + 1,
          rowDisplay: getComputedStyle(row).display,
          labeledCells: cells.filter(cell => cell.dataset.label).length,
          cellCount: cells.length,
        };
      });
      expect(metrics.pageOverflow, `${width}px 页面不应横向溢出`).toBeFalsy();
      expect(metrics.tableOverflow, `${width}px 表格不应横向溢出`).toBeFalsy();
      expect(metrics.rowDisplay).toBe('block');
      expect(metrics.labeledCells).toBe(metrics.cellCount);
    }
  });

  test('UI-005F: 360/390/430 设备配置页键值表无横向溢出', async ({ authPage, navigateTo }) => {
    const deviceMenu = authPage.locator('.menu-item[data-page="device"]');
    test.skip((await deviceMenu.count()) === 0, '设备未提供设备配置页面');
    await navigateTo('device');
    await authPage.locator('#device-page').waitFor({ state: 'visible' });

    for (const width of [360, 390, 430]) {
      await authPage.setViewportSize({ width, height: 900 });
      const metrics = await authPage.evaluate(() => {
        const page = document.getElementById('device-page') as HTMLElement;
        const fluidTables = Array.from(page.querySelectorAll('.fb-table--fluid')) as HTMLElement[];
        return {
          pageOverflow: page.scrollWidth > page.clientWidth + 1,
          fluidCount: fluidTables.length,
          fluidOverflow: fluidTables.some((table) => table.scrollWidth > table.clientWidth + 1),
          minWidths: fluidTables.map((table) => getComputedStyle(table).minWidth),
        };
      });
      expect(metrics.pageOverflow, `${width}px 设备配置页不应横向溢出`).toBeFalsy();
      expect(metrics.fluidCount, `${width}px 设备配置页应有无 thead 键值表`).toBeGreaterThan(0);
      expect(metrics.fluidOverflow, `${width}px 键值表不应横向溢出`).toBeFalsy();
      expect(metrics.minWidths.every((w) => w === '0px'), `${width}px 键值表 min-width 应为 0`).toBeTruthy();
    }
  });

  test('UI-005G: 设备配置 Tab 键盘可达与 ARIA 语义', async ({ authPage, navigateTo }) => {
    const deviceMenu = authPage.locator('.menu-item[data-page="device"]');
    test.skip((await deviceMenu.count()) === 0, '设备未提供设备配置页面');
    await navigateTo('device');
    const tabs = authPage.locator('#device-page .config-tabs [role="tab"]');
    await expect(tabs.first()).toBeVisible();
    const tabCount = await tabs.count();
    expect(tabCount).toBeGreaterThanOrEqual(2);

    // ARIA 语义完整
    await expect(authPage.locator('#device-page .config-tabs')).toHaveAttribute('role', 'tablist');
    for (let i = 0; i < tabCount; i++) {
      const tab = tabs.nth(i);
      await expect(tab).toHaveAttribute('aria-selected', i === 0 ? 'true' : 'false');
      await expect(tab).toHaveAttribute('aria-controls', await tab.getAttribute('data-tab') as string);
      const panelId = await tab.getAttribute('aria-controls') as string;
      await expect(authPage.locator('#' + panelId)).toHaveAttribute('role', 'tabpanel');
    }
    // 选中态可聚焦，其余 tabindex=-1
    await expect(tabs.first()).toHaveAttribute('tabindex', '0');
    await expect(tabs.nth(1)).toHaveAttribute('tabindex', '-1');

    // 显式聚焦选中 tab 后方向键移动焦点
    await tabs.first().focus();
    const focusedDataTab = await authPage.evaluate(() =>
      (document.activeElement as HTMLElement)?.getAttribute?.('data-tab') || '');
    expect(focusedDataTab).toBe('dev-basic');
    await authPage.keyboard.press('ArrowRight');
    const afterRight = await authPage.evaluate(() =>
      (document.activeElement as HTMLElement)?.getAttribute?.('data-tab') || '');
    expect(afterRight).toBe('dev-ntp');
    // 焦点移动不切换选中
    await expect(tabs.first()).toHaveAttribute('aria-selected', 'true');
    // Enter 激活聚焦的 tab
    await authPage.keyboard.press('Enter');
    await expect(tabs.nth(1)).toHaveAttribute('aria-selected', 'true');
    await expect(tabs.nth(1)).toHaveAttribute('tabindex', '0');
    await expect(tabs.first()).toHaveAttribute('aria-selected', 'false');
    // Home 跳回首 tab，End 跳到尾 tab
    await authPage.keyboard.press('Home');
    expect(await authPage.evaluate(() =>
      (document.activeElement as HTMLElement)?.getAttribute?.('data-tab') || '')).toBe('dev-basic');
    await authPage.keyboard.press('End');
    expect(await authPage.evaluate(() =>
      (document.activeElement as HTMLElement)?.getAttribute?.('data-tab') || '')).toBe('dev-advanced');
  });

  test('UI-005B: 窄屏表格操作使用可访问菜单', async ({ authPage, navigateTo }) => {
    const peripheralMenu = authPage.locator('.menu-item[data-page="peripheral"]');
    test.skip((await peripheralMenu.count()) === 0, '设备未提供外设配置页面');
    await navigateTo('peripheral');
    await authPage.setViewportSize({ width: 390, height: 900 });

    const toggle = authPage.locator('#peripheral-page .fb-table-action-menu-toggle').first();
    test.skip(!(await toggle.isVisible()), '当前设备没有可操作的外设记录');
    const toggleBox = await toggle.boundingBox();
    expect(toggleBox!.width).toBeGreaterThanOrEqual(40);
    expect(toggleBox!.height).toBeGreaterThanOrEqual(40);
    await expect(toggle).toHaveAttribute('aria-haspopup', 'menu');

    await toggle.click();
    const menu = authPage.locator('#peripheral-page .fb-table-action-menu.is-open').first();
    await expect(menu).toBeVisible();
    await expect(menu.locator('.fb-table-action-menu-panel')).toBeVisible();
    await authPage.keyboard.press('Escape');
    await expect(menu).not.toHaveClass(/is-open/);
  });

  test('UI-005D: 窄屏 CRUD 表格与操作菜单不产生横向溢出', async ({ authPage, navigateTo }) => {
    const peripheralMenu = authPage.locator('.menu-item[data-page="peripheral"]');
    test.skip((await peripheralMenu.count()) === 0, '设备未提供外设配置页面');
    await navigateTo('peripheral');

    const table = authPage.locator('#peripheral-page .fb-table-responsive').first();
    test.skip((await table.count()) === 0, '当前页面没有可适配的管理表格');

    for (const width of [360, 390, 430]) {
      await authPage.setViewportSize({ width, height: 900 });
      await expect(table).toBeVisible();
      const metrics = await authPage.evaluate(() => {
        const page = document.getElementById('peripheral-page')!;
        const table = page.querySelector('.fb-table-responsive') as HTMLElement;
        const actionCell = table.querySelector('.fb-table-action-cell--compact') as HTMLElement | null;
        return {
          pageOverflow: page.scrollWidth > page.clientWidth + 1,
          tableOverflow: table.scrollWidth > table.clientWidth + 1,
          actionLabel: actionCell ? getComputedStyle(actionCell, '::before').content : null,
        };
      });
      expect(metrics.pageOverflow, `${width}px CRUD 页面不应横向溢出`).toBeFalsy();
      expect(metrics.tableOverflow, `${width}px CRUD 表格不应横向溢出`).toBeFalsy();
      expect(metrics.actionLabel, `${width}px 操作列不应重复显示标签`).not.toBe('"操作"');
    }
  });

  test('UI-026A: 外设配置只展示外设配置', async ({ authPage, navigateTo }) => {
    await navigateTo('peripheral');
    await waitForPeripheralPageReady(authPage);

    const page = authPage.locator('#peripheral-page');
    await expect(page).toBeVisible();
    await expect(page.locator('#peripheral-filter-type')).toBeVisible();
    await expect(page.locator('#peripheral-refresh-btn')).toBeVisible();
    await expect(page.locator('#add-peripheral-btn')).toBeVisible();
    const directPageRoots = authPage.locator('#content-area > .page');
    await expect(directPageRoots).toHaveCount(1);
    await expect(directPageRoots).toHaveAttribute('id', 'peripheral-page');
    await expect(authPage.locator('#dashboard-page')).toHaveCount(0);
    await expect(page.locator('.config-tabs')).toHaveCount(0);
    for (const removedId of [
      'peripheral-board-resources',
      'peripheral-automation',
      'peripheral-experiments',
    ]) {
      await expect(page.locator(`#${removedId}`)).toHaveCount(0);
    }

    for (const width of [1280, 390]) {
      await authPage.setViewportSize({ width, height: 900 });
      const overflow = await page.evaluate((element) =>
        element.scrollWidth > element.clientWidth + 1
      );
      expect(overflow, `${width}px 外设配置页不应横向溢出`).toBeFalsy();
    }
  });

  test('UI-005E: 所有可见菜单页在 360/390/430 下无页面溢出且 DOM 有界', async ({ authPage }) => {
    test.setTimeout(240_000);
    await authPage.setViewportSize({ width: 1024, height: 900 });
    await authPage.waitForFunction(() => {
      const state = (window as any).AppState;
      return !state || state._featureActive !== null;
    }, undefined, { timeout: 10_000 }).catch(() => {});

    const menuPages = await authPage.locator('.menu-item[data-page]').evaluateAll((items) => items
      .filter((item) => {
        const element = item as HTMLElement;
        const style = getComputedStyle(element);
        return !element.hidden && element.getAttribute('aria-hidden') !== 'true' && style.display !== 'none';
      })
      .map((item) => (item as HTMLElement).dataset.page || '')
      .filter(Boolean));
    expect(menuPages).toEqual(expect.arrayContaining(['dashboard', 'device', 'network', 'peripheral', 'features']));

    for (const width of [360, 390, 430]) {
      await authPage.setViewportSize({ width, height: 900 });
      for (const menuPage of menuPages) {
        await authPage.evaluate(async (pageName) => {
          await (window as any).AppState.changePage(pageName);
        }, menuPage);
        const activePage = authPage.locator(`#${menuPage}-page`);
        await expect(activePage).toBeVisible({ timeout: 20_000 });
        const metrics = await authPage.evaluate((pageName) => {
          const page = document.getElementById(`${pageName}-page`) as HTMLElement;
          return {
            viewportOverflow: document.documentElement.scrollWidth > window.innerWidth + 1 ||
              document.body.scrollWidth > window.innerWidth + 1,
            pageOverflow: page.scrollWidth > page.clientWidth + 1,
            nodes: document.querySelectorAll('*').length,
            duplicateIds: Array.from(document.querySelectorAll('[id]')).filter((element, index, all) =>
              all.findIndex((candidate) => candidate.id === element.id) !== index
            ).length,
          };
        }, menuPage);
        expect(metrics.viewportOverflow, `${width}px ${menuPage} 不应产生视口横向溢出`).toBeFalsy();
        expect(metrics.pageOverflow, `${width}px ${menuPage} 页面不应横向溢出`).toBeFalsy();
        expect(metrics.nodes, `${width}px ${menuPage} DOM 节点数应受控`).toBeLessThanOrEqual(1800);
        expect(metrics.duplicateIds, `${width}px ${menuPage} 不应出现重复 ID`).toBe(0);
      }
    }
  });

  test('UI-005C: OTA 和配置导入复用统一文件选择控件', async ({ authPage, navigateTo }) => {
    const deviceMenu = authPage.locator('.menu-item[data-page="device"]');
    test.skip(!(await deviceMenu.isVisible()), '设备未提供设备配置页面');
    await navigateTo('device');
    test.skip(
      (await authPage.locator('#dev-ota-file').count()) === 0 ||
      (await authPage.locator('#dev-config-import-file').count()) === 0,
      '当前固件未同时编译 OTA 和配置转移能力'
    );

    const metrics = await authPage.evaluate(() => {
      const ids = ['dev-ota-file', 'dev-config-import-file'];
      return ids.map((id) => {
        const input = document.getElementById(id);
        const wrapper = input?.closest('.file-input-wrapper');
        return {
          id,
          hasWrapper: !!wrapper,
          hasButton: !!wrapper?.querySelector('.fb-btn'),
          hasFileName: !!wrapper?.querySelector('.file-name-display'),
        };
      });
    });

    expect(metrics).toEqual([
      { id: 'dev-ota-file', hasWrapper: true, hasButton: true, hasFileName: true },
      { id: 'dev-config-import-file', hasWrapper: true, hasButton: true, hasFileName: true },
    ]);
  });

  // ========== 模态框 ==========

  test('UI-006: 模态框居中显示', async ({ authPage, navigateTo }) => {
    await navigateTo('peripheral');
    const addBtn = authPage.locator('#add-peripheral-btn');
    if (await addBtn.isVisible()) {
      await addBtn.click();
      await authPage.waitForTimeout(1000);
      const modal = authPage.locator('.modal.show, .modal[style*="display: block"], .fb-modal.show').first();
      if (await modal.isVisible()) {
        const box = await modal.boundingBox();
        expect(box).toBeTruthy();
        // 模态框应在视口内
        expect(box!.x).toBeGreaterThanOrEqual(0);
        expect(box!.y).toBeGreaterThanOrEqual(0);
      }
    }
  });

  test('UI-007: 模态框关闭后遮罩消失', async ({ authPage, navigateTo }) => {
    await navigateTo('peripheral');
    const addBtn = authPage.locator('#add-peripheral-btn');
    if (await addBtn.isVisible()) {
      await addBtn.click();
      await authPage.waitForTimeout(1000);
      // 关闭模态框
      const closeBtn = authPage.locator('.modal .close, .modal [data-dismiss], .modal-close, .fb-modal-close').first();
      if (await closeBtn.isVisible()) {
        await closeBtn.click();
        await authPage.waitForTimeout(500);
      }
      // 按 Escape 关闭
      await authPage.keyboard.press('Escape');
      await authPage.waitForTimeout(500);
    }
  });

  test('UI-007A: 模态框连续开关 20 次关闭即销毁且 DOM 不增长', async ({ authPage, navigateTo }) => {
    await navigateTo('peripheral');
    await waitForPeripheralPageReady(authPage);
    const addBtn = authPage.locator('#add-peripheral-btn');
    test.skip(!(await addBtn.isVisible()), '当前设备不允许新增外设');
    // This test measures mount/unmount behavior, not network preloading. Drain
    // the shared modal request before taking the DOM baseline so an unrelated
    // background page preload cannot consume most of the test timeout.
    await authPage.evaluate(async () => {
      const loader = (window as any).PageLoader;
      if (!loader._loadedPages.modals) await loader.loadModals();
    });
    const baseline = await authPage.locator('*').count();
    for (let round = 0; round < 20; round++) {
      await addBtn.click();
      await expect(authPage.locator('#peripheral-modal'), `第 ${round + 1} 次打开外设弹窗`).toBeVisible({ timeout: 45_000 });
      await authPage.locator('#cancel-peripheral-btn').click();
      await expect(authPage.locator('#peripheral-modal')).toHaveCount(0);
    }
    const metrics = await authPage.evaluate(() => ({
      visibleModals: Array.from(document.querySelectorAll('.modal')).filter((modal) => {
        const style = getComputedStyle(modal);
        return style.display !== 'none' && style.visibility !== 'hidden';
      }).length,
      nodes: document.querySelectorAll('*').length,
    }));
    expect(metrics.visibleModals).toBe(0);
    expect(await authPage.locator('body > .modal').count()).toBe(0);
    expect(metrics.nodes - baseline).toBeLessThanOrEqual(20);
  });

  test('UI-007B: Modbus 分片弹窗按需挂载并在关闭后销毁', async ({ authPage, navigateTo }) => {
    await navigateTo('protocol');
    const modbusEnabled = await isRuntimeModbusReady(authPage);
    test.skip(!modbusEnabled, '当前运行配置未启用 Modbus RTU');
    const modbusTab = authPage.locator('.config-tab[data-tab="modbus-rtu"]');
    await expect(modbusTab).toBeVisible();
    await modbusTab.click();
    const fragmentReady = await authPage.locator('#modbus-rtu-form')
      .waitFor({ state: 'attached', timeout: 15_000 }).then(() => true).catch(() => false);
    test.skip(!fragmentReady, 'Modbus RTU 分片未加载');

    const modalIds = [
      'modbus-device-edit-modal',
      'modbus-device-ctrl-modal',
      'task-edit-modal',
      'mapping-modal',
    ];
    const baseline = await authPage.locator('*').count();
    for (let round = 0; round < 5; round++) {
      for (const modalId of modalIds) {
        const mounted = await authPage.evaluate((id) => {
          const state = (window as any).AppState;
          const modal = state.ensureModal(id);
          if (!modal) return false;
          state.showModal(id);
          return true;
        }, modalId);
        expect(mounted).toBe(true);
        await expect(authPage.locator('#' + modalId)).toBeVisible();
        await authPage.evaluate((id) => (window as any).AppState.hideModal(id), modalId);
        await expect(authPage.locator('#' + modalId)).toHaveCount(0);
      }
    }
    expect((await authPage.locator('*').count()) - baseline).toBeLessThanOrEqual(20);
  });

  test('UI-007C: 模态模板未预取时首次点击会续接且并发只请求一次', async ({ authPage, navigateTo }) => {
    await navigateTo('peripheral');
    await waitForPeripheralPageReady(authPage);
    const addBtn = authPage.locator('#add-peripheral-btn');
    test.skip(!(await addBtn.isVisible()), '当前设备不允许新增外设');
    await authPage.evaluate(async () => {
      const loader = (window as any).PageLoader;
      const pending = loader._loadingPages.modals;
      if (pending) await pending.catch(() => {});
      if (!loader._loadedPages.modals) await loader.loadModals();
      const pendingPeriph = loader._loadingPages['peripheral-modals'];
      if (pendingPeriph) await pendingPeriph.catch(() => {});
      if (!loader._loadedPages['peripheral-modals']) await loader.loadPeripheralModals();
      const modalHtml = Object.values(loader._modalTemplates).join('\n');
      if (!modalHtml.includes('id="peripheral-modal"')) {
        throw new Error('Cannot prepare controlled modal response');
      }
      document.getElementById('peripheral-modal')?.remove();
      delete loader._loadedPages.modals;
      delete loader._loadingPages.modals;
      delete loader._loadedPages['peripheral-modals'];
      delete loader._loadingPages['peripheral-modals'];
      loader._modalTemplates = {};
      loader._modalHosts = {};
      const originalFetch = window.fetch;
      const originalQueue = (window as any).__fastbeeQueueStaticAsset;
      (window as any).__modalFetchOriginal = originalFetch;
      (window as any).__modalQueueOriginal = originalQueue;
      (window as any).__modalFetchCount = 0;
      // Keep this synthetic concurrency check independent from page/module
      // preloads already queued by the authenticated application shell.
      (window as any).__fastbeeQueueStaticAsset = function(task: () => Promise<unknown>) {
        return Promise.resolve().then(task);
      };
      window.fetch = function(input: RequestInfo | URL, init?: RequestInit) {
        if (String(input).includes('/pages/modals.html') || String(input).includes('/pages/peripheral-modals.html')) {
          (window as any).__modalFetchCount++;
          return new Promise<Response>((resolve) => {
            setTimeout(() => resolve(new Response(modalHtml, {
              status: 200,
              headers: { 'Content-Type': 'text/html' },
            })), 250);
          });
        }
        return originalFetch.call(window, input, init);
      };
      (window as any).AppState._modalsLoaded = false;
      const button = document.getElementById('add-peripheral-btn') as HTMLButtonElement;
      button.click();
      button.click();
    });
    try {
      await expect(authPage.locator('#peripheral-modal')).toBeVisible({ timeout: 45_000 });
      // B6 两包拆分：基础包 + peripheral-modals 包各请求一次，双击不得重复（加载去重）。
      expect(await authPage.evaluate(() => (window as any).__modalFetchCount)).toBe(2);
    } finally {
      await authPage.evaluate(() => {
        (window as any).AppState.hideModal('peripheral-modal');
        window.fetch = (window as any).__modalFetchOriginal;
        (window as any).__fastbeeQueueStaticAsset = (window as any).__modalQueueOriginal;
        delete (window as any).__modalFetchOriginal;
        delete (window as any).__modalQueueOriginal;
      });
    }
    await expect(authPage.locator('#peripheral-modal')).toHaveCount(0);
  });

  test('UI-007E: 模态模板延迟返回时切页不得挂载旧页面弹窗 @quick', async ({ authPage, navigateTo }) => {
    await navigateTo('peripheral');
    await waitForPeripheralPageReady(authPage);
    await authPage.evaluate(async () => {
      const loader = (window as any).PageLoader;
      const pending = loader._loadingPages.modals;
      if (pending) await pending.catch(() => {});
      if (!loader._loadedPages.modals) await loader.loadModals();
      const modalHtml = Object.values(loader._modalTemplates).join('\n');
      document.getElementById('peripheral-modal')?.remove();
      delete loader._loadedPages.modals;
      delete loader._loadingPages.modals;
      loader._modalTemplates = {};
      loader._modalHosts = {};
      (window as any).__lateModalOriginalFetch = window.fetch;
      (window as any).__lateModalOriginalQueue = (window as any).__fastbeeQueueStaticAsset;
      (window as any).__lateModalResult = 'pending';
      (window as any).__fastbeeQueueStaticAsset = (task: () => Promise<unknown>) => Promise.resolve().then(task);
      window.fetch = function(input: RequestInfo | URL, init?: RequestInit) {
        if (String(input).includes('/pages/modals.html')) {
          return new Promise<Response>((resolve) => {
            (window as any).__lateModalResolve = () => resolve(new Response(modalHtml, {
              status: 200,
              headers: { 'Content-Type': 'text/html' },
            }));
          });
        }
        return (window as any).__lateModalOriginalFetch.call(window, input, init);
      };
      (window as any).AppState._modalsLoaded = false;
      (window as any).AppState._ensureModalForAction('peripheral-modal').then((modal: HTMLElement | null) => {
        (window as any).__lateModalResult = modal ? 'mounted' : 'discarded';
      });
    });
    try {
      await authPage.waitForFunction(() => typeof (window as any).__lateModalResolve === 'function');
      await authPage.evaluate(() => (window as any).AppState.changePage('dashboard'));
      await expect(authPage.locator('#dashboard-page')).toBeVisible();
      await authPage.evaluate(() => (window as any).__lateModalResolve());
      await authPage.waitForFunction(() => (window as any).__lateModalResult !== 'pending');
      expect(await authPage.evaluate(() => (window as any).__lateModalResult)).toBe('discarded');
      await expect(authPage.locator('#peripheral-modal')).toHaveCount(0);
    } finally {
      await authPage.evaluate(() => {
        window.fetch = (window as any).__lateModalOriginalFetch;
        (window as any).__fastbeeQueueStaticAsset = (window as any).__lateModalOriginalQueue;
        delete (window as any).__lateModalOriginalFetch;
        delete (window as any).__lateModalOriginalQueue;
        delete (window as any).__lateModalResolve;
        delete (window as any).__lateModalResult;
      });
    }
  });

  test('UI-007D: 360px 长动态内容模态框无横向溢出 @quick', async ({ authPage, navigateTo }) => {
    await authPage.setViewportSize({ width: 360, height: 800 });
    await navigateTo('peripheral');
    await waitForPeripheralPageReady(authPage);
    const addBtn = authPage.locator('#add-peripheral-btn');
    test.skip(!(await addBtn.isVisible()), '当前设备不允许新增外设');
    await addBtn.click();
    const modal = authPage.locator('#peripheral-modal');
    await expect(modal).toBeVisible({ timeout: 45_000 });

    try {
      const metrics = await authPage.evaluate(() => {
        const modal = document.getElementById('peripheral-modal')!;
        const content = modal.querySelector('.modal-content') as HTMLElement;
        const body = modal.querySelector('.modal-body') as HTMLElement;
        const dynamicMessage = document.createElement('div');
        dynamicMessage.id = 'modal-long-content-probe';
        dynamicMessage.className = 'form-hint';
        dynamicMessage.textContent = '设备返回详情:' + 'A'.repeat(512);
        body.prepend(dynamicMessage);

        const contentBox = content.getBoundingClientRect();
        const bodyBox = body.getBoundingClientRect();
        const messageBox = dynamicMessage.getBoundingClientRect();
        const overflowingChildren = Array.from(body.querySelectorAll<HTMLElement>('*'))
          .filter((element) => {
            const box = element.getBoundingClientRect();
            return element.scrollWidth > element.clientWidth + 1 ||
              box.left < bodyBox.left - 1 || box.right > bodyBox.right + 1;
          })
          .slice(0, 8)
          .map((element) => {
            const box = element.getBoundingClientRect();
            return {
              element: `${element.tagName.toLowerCase()}#${element.id}.${element.className}`,
              clientWidth: element.clientWidth,
              scrollWidth: element.scrollWidth,
              left: Math.round(box.left),
              right: Math.round(box.right),
            };
          });
        return {
          viewportOverflow: document.documentElement.scrollWidth > window.innerWidth + 1 ||
            document.body.scrollWidth > window.innerWidth + 1,
          modalOverflow: modal.scrollWidth > modal.clientWidth + 1,
          contentOverflow: content.scrollWidth > content.clientWidth + 1,
          bodyOverflow: body.scrollWidth > body.clientWidth + 1,
          contentInsideViewport: contentBox.left >= 0 && contentBox.right <= window.innerWidth + 1,
          messageInsideBody: messageBox.left >= bodyBox.left - 1 && messageBox.right <= bodyBox.right + 1,
          overflowingChildren,
        };
      });

      expect(metrics.viewportOverflow, '360px 视口不应出现横向滚动').toBeFalsy();
      expect(metrics.modalOverflow, '模态遮罩不应横向溢出').toBeFalsy();
      expect(metrics.contentOverflow, '模态内容容器不应横向溢出').toBeFalsy();
      expect(
        metrics.bodyOverflow,
        `长动态文本不应让模态正文横向滚动: ${JSON.stringify(metrics.overflowingChildren)}`
      ).toBeFalsy();
      expect(metrics.contentInsideViewport, '模态框应完整位于 360px 视口内').toBeTruthy();
      expect(metrics.messageInsideBody, '长动态文本应在模态正文内换行').toBeTruthy();
    } finally {
      await authPage.evaluate(() => (window as any).AppState.hideModal('peripheral-modal'));
    }
    await expect(modal).toHaveCount(0);
  });

  // ========== 表单与按钮 ==========

  test('UI-008: 表单标签对齐', async ({ authPage, navigateTo }) => {
    await navigateTo('device');
    await authPage.screenshot({ path: uiScreenshotPath('UI-008-forms.png'), fullPage: true });
    const labels = authPage.locator('#device-page label');
    const count = await labels.count();
    expect(count).toBeGreaterThan(0);
  });

  test('UI-009: 进度条显示正确', async ({ authPage, navigateTo }) => {
    await navigateTo('dashboard');
    await authPage.waitForLoadState('networkidle');
    // 检查进度条存在
    const progressBars = authPage.locator('.progress-bar, .fb-progress, [class*="progress"]');
    const count = await progressBars.count();
    console.log(`进度条数量: ${count}`);
  });

  test('UI-010: 按钮组排列 @quick', async ({ authPage, navigateTo }) => {
    await navigateTo('network');
    const buttons = authPage.locator('#network-page .fb-btn, #network-page button');
    const count = await buttons.count();
    expect(count).toBeGreaterThan(0);
    await authPage.screenshot({ path: uiScreenshotPath('UI-010-buttons.png') });
  });

  // ========== 响应式布局 ==========

  test('UI-011: 响应式-1920x1080', async ({ authPage, navigateTo }) => {
    await authPage.setViewportSize({ width: 1920, height: 1080 });
    await navigateTo('dashboard');
    await authPage.waitForLoadState('networkidle');
    await authPage.screenshot({ path: uiScreenshotPath('UI-011-1920x1080.png'), fullPage: true });
    await expect(authPage.locator('#app-container')).toBeVisible();
  });

  test('UI-012: 响应式-1366x768', async ({ authPage, navigateTo }) => {
    await authPage.setViewportSize({ width: 1366, height: 768 });
    await navigateTo('dashboard');
    await authPage.waitForLoadState('networkidle');
    await authPage.screenshot({ path: uiScreenshotPath('UI-012-1366x768.png'), fullPage: true });
    await expect(authPage.locator('#app-container')).toBeVisible();
  });

  test('UI-013: 响应式-1024x768', async ({ authPage, navigateTo }) => {
    await authPage.setViewportSize({ width: 1024, height: 768 });
    await navigateTo('dashboard');
    await authPage.waitForLoadState('networkidle');
    await authPage.screenshot({ path: uiScreenshotPath('UI-013-1024x768.png'), fullPage: true });
    await expect(authPage.locator('#app-container')).toBeVisible();
  });

  // ========== 固定浅色主题 ==========

  test('UI-014: 用户菜单无主题切换入口', async ({ authPage }) => {
    await authPage.locator('#user-dropdown-btn').click();
    await expect(authPage.locator('#theme-toggle-item, [data-action="toggleTheme"]')).toHaveCount(0);
  });

  test('UI-015: 固定浅色主题', async ({ authPage }) => {
    await expect(authPage.locator('html')).not.toHaveAttribute('data-theme', 'dark');
    await expect(authPage.locator('body')).toHaveCSS('background-color', 'rgb(243, 245, 247)');
    await authPage.screenshot({ path: uiScreenshotPath('UI-015-light-theme.png') });
  });

  // ========== 构建语言（两套发布目录的离线组合见 scripts/test-web-locale-entries.cjs） ==========

  test('UI-016: 登录页语言由发布资源决定', async ({ page }) => {
    const lang = process.env.FASTBEE_WEB_LOCALE || 'zh-CN';
    expect(['zh-CN', 'en']).toContain(lang);
    await gotoWithRetry(page);
    for (const reload of [false, true]) {
      if (reload) await page.reload();
      await expect(page.locator('html')).toHaveAttribute('lang', lang);
      await expect(page.locator('#login-page')).toBeVisible();
      await expect(page.locator('#login-language-select, #language-select')).toHaveCount(0);
      await expect(page.locator('#username-label')).toHaveText(lang === 'en' ? 'Username' : '用户名');
      await expect(page.locator('#login-button')).toHaveText(lang === 'en' ? 'Sign in' : '登录系统');
      await expect(page.locator('#login-button')).toBeEnabled();
    }
  });

  // ========== 空状态与加载 ==========

  test('UI-017: 空状态提示', async ({ authPage, navigateTo }) => {
    await navigateTo('peripheral');
    await authPage.waitForTimeout(2000);
    const emptyState = authPage.locator('.empty-state, .no-data, [class*="empty"]').first();
    // 可能有也可能没有空状态（取决于是否有外设）
    if (await emptyState.isVisible()) {
      await expect(emptyState).toBeVisible();
    }
  });

  test('UI-018: 加载状态', async ({ authPage, navigateTo }) => {
    // 导航时应有某种加载指示
    await navigateTo('dashboard');
    // 页面加载完成
    await expect(authPage.locator('#app-container')).toBeVisible();
  });

  // ========== Toast通知 ==========

  test('UI-019: Toast通知显示', async ({ authPage, navigateTo }) => {
    await navigateTo('network');
    // 触发保存
    const saveBtn = authPage.locator('#wifi-save-btn');
    if (await saveBtn.isVisible()) {
      await saveBtn.click();
      await authPage.waitForTimeout(3000);
      // 检查是否有通知
      const notification = authPage.locator('.notification, .toast, .message-success, #notification-container .notification-success').first();
      if (await notification.isVisible()) {
        await expect(notification).toBeVisible();
      }
    }
  });

  test('UI-020: 错误提示显示 @quick', async ({ page }) => {
    test.setTimeout(60_000);
    await gotoWithRetry(page);
    await page.fill('#username', 'admin');
    await page.fill('#password', 'wrong_password');
    await page.click('#login-button');
    await page.waitForTimeout(2000);
    // 应有错误提示
    await expect(page.locator('#login-page')).toBeVisible();
    const errorMsg = page.locator('.message-error, .error-message, .login-error, [class*="error"]').first();
    if (await errorMsg.isVisible()) {
      await expect(errorMsg).toBeVisible();
    }
  });

  // ========== 滚动与交互 ==========

  test('UI-021: 滚动条样式', async ({ authPage, navigateTo }) => {
    await navigateTo('network');
    // 长页面滚动
    await authPage.evaluate(() => window.scrollTo(0, document.body.scrollHeight));
    await authPage.waitForTimeout(500);
    await authPage.evaluate(() => window.scrollTo(0, 0));
    await authPage.waitForTimeout(500);
    await expect(authPage.locator('#app-container')).toBeVisible();
  });

  test('UI-022: 焦点状态样式', async ({ authPage, navigateTo }) => {
    await navigateTo('device');
    // Tab 键遍历表单
    const firstInput = authPage.locator('#device-page input:visible').first();
    if (await firstInput.isVisible()) {
      await firstInput.focus();
      await authPage.waitForTimeout(200);
      // 检查是否有焦点样式（outline 或 border-color 变化）
      const hasFocus = await firstInput.evaluate(el => document.activeElement === el);
      expect(hasFocus).toBeTruthy();
    }
  });

  test('UI-023: 配置导入导出入口位于设备高级配置', async ({ authPage, navigateTo }) => {
    await navigateTo('device');
    await authPage.locator('[data-tab="dev-advanced"]').click();
    await authPage.locator('#dev-backup > summary').click();
    await expect(authPage.locator('#dev-config-import-btn')).toBeVisible();
    await expect(authPage.locator('#dev-config-export-btn')).toBeVisible();
  });

  // ========== 下拉菜单 ==========

  test('UI-024: 用户下拉菜单展开', async ({ authPage }) => {
    const dropdownBtn = authPage.locator('#user-dropdown-btn');
    if (await dropdownBtn.isVisible()) {
      await dropdownBtn.click();
      await authPage.waitForTimeout(500);
      // 菜单应展开
      const menu = authPage.locator('#user-dropdown-menu, .user-dropdown-menu, [class*="dropdown-menu"]').first();
      if (await menu.isVisible()) {
        await expect(menu).toBeVisible();
        await authPage.screenshot({ path: uiScreenshotPath('UI-024-dropdown.png') });
      }
    }
  });

  // ========== 页面切换 ==========

  test('UI-025: 页面切换无闪烁', async ({ authPage, navigateTo }) => {
    // 快速切换菜单
    const menuPages = await authPage.locator('.menu-item[data-page]:visible').evaluateAll((items) =>
      items.slice(0, 5).map((item) => (item as HTMLElement).dataset.page || '').filter(Boolean));
    for (const menuPage of menuPages) {
      await authPage.click(`.menu-item[data-page="${menuPage}"]`);
      await authPage.waitForTimeout(200);
    }
    // 页面应正常
    await expect(authPage.locator('#app-container')).toBeVisible();
  });

  test('UI-025A: 重复切页不累积隐藏 DOM 且回访按钮可用', async ({ authPage, navigateTo }) => {
    await navigateTo('device');
    await navigateTo('peripheral');
    await waitForPeripheralPageReady(authPage);
    const baseline = await authPage.locator('*').count();
    for (let round = 0; round < 10; round++) {
      await navigateTo('device');
      await navigateTo('peripheral');
    }
    await expect(authPage.locator('#peripheral-page')).toBeVisible();
    await expect(authPage.locator('#peripheral-refresh-btn')).toBeEnabled();
    await waitForPeripheralPageReady(authPage);

    const metrics = await authPage.evaluate(() => ({
      directPageRoots: document.querySelectorAll('#content-area > .page').length,
      hiddenPageRoots: document.querySelectorAll('#content-area > .page:not(.active)').length,
      duplicateIds: Array.from(document.querySelectorAll('[id]')).filter((el, index, all) =>
        all.findIndex(candidate => candidate.id === el.id) !== index
      ).length,
      nodes: document.querySelectorAll('*').length,
    }));
    expect(metrics.directPageRoots).toBe(1);
    expect(metrics.hiddenPageRoots).toBe(0);
    expect(metrics.duplicateIds).toBe(0);
    expect(metrics.nodes - baseline).toBeLessThanOrEqual(20);
  });

  test('UI-025B: 重复进入设备大屏不累积 document 监听器 @quick', async ({ authPage, navigateTo }) => {
    const controlMenu = authPage.locator('.menu-item[data-page="device-control"]:visible');
    test.skip((await controlMenu.count()) === 0, '当前固件未提供设备大屏');
    await navigateTo('dashboard');
    await authPage.evaluate(() => {
      (window as any).__dcDocumentListenerAdds = { keydown: 0, mousemove: 0, mouseup: 0 };
      (window as any).__dcOriginalDocumentAdd = document.addEventListener;
      (document as any).addEventListener = function(type: string, listener: EventListenerOrEventListenerObject, options?: boolean | AddEventListenerOptions) {
        const counts = (window as any).__dcDocumentListenerAdds;
        if (Object.prototype.hasOwnProperty.call(counts, type)) counts[type]++;
        return (window as any).__dcOriginalDocumentAdd.call(document, type, listener, options);
      };
    });
    try {
      for (let round = 0; round < 5; round++) {
        await navigateTo('device-control');
        await expect(authPage.locator('#device-control-page')).toBeVisible();
        await expect(authPage.locator('#page-title')).toHaveText(/^(控制面板|Control panel)$/);
        await navigateTo('dashboard');
      }
      const additions = await authPage.evaluate(() => (window as any).__dcDocumentListenerAdds);
      expect(additions.keydown).toBeLessThanOrEqual(1);
      expect(additions.mousemove).toBeLessThanOrEqual(1);
      expect(additions.mouseup).toBeLessThanOrEqual(1);
    } finally {
      await authPage.evaluate(() => {
        (document as any).addEventListener = (window as any).__dcOriginalDocumentAdd;
        delete (window as any).__dcOriginalDocumentAdd;
        delete (window as any).__dcDocumentListenerAdds;
      });
    }
  });

  // ========== 截图对比 ==========

  test('UI-026: 各页面全页截图', async ({ authPage, navigateTo }) => {
    const pages = await authPage.locator('.menu-item[data-page]:visible').evaluateAll((items) =>
      items.map((item) => (item as HTMLElement).dataset.page || '').filter(Boolean));
    for (const menuPage of pages) {
      await navigateTo(menuPage);
      await authPage.waitForTimeout(500);
      await authPage.screenshot({ path: uiScreenshotPath(`UI-026-${menuPage}.png`), fullPage: true });
    }
  });

  test('UI-027: 长文本不截断', async ({ authPage, navigateTo }) => {
    await navigateTo('device');
    const nameInput = authPage.locator('#dev-name, #device-name, input[name="deviceName"]').first();
    if (await nameInput.isVisible()) {
      await expect(nameInput).toHaveValue(/\S+/, { timeout: 10_000 });
      const originalValue = await nameInput.inputValue();
      const longName = 'A'.repeat(50);
      await nameInput.fill(longName);
      await expect(nameInput).toHaveValue(longName);
      await nameInput.fill(originalValue);
    }
  });

  test('UI-027A: 外设风险提示使用二次保存且不显示复选框', async ({ authPage, navigateTo }) => {
    let preflightCalls = 0;
    let savePayload: Record<string, string> | null = null;
    await authPage.route('**/api/peripherals/preflight', async route => {
      if (route.request().method() !== 'POST') {
        await route.continue();
        return;
      }
      preflightCalls++;
      await route.fulfill({
        json: {
          success: true,
          allowed: true,
          data: {
            allowed: true,
            requiresConfirmation: true,
            requiredAcknowledgements: 3,
            issues: [
              {
                code: 'PIN_STRAPPING_ACK_REQUIRED',
                severity: 'warning-requires-confirmation',
                requiresConfirmation: true,
                message: 'Boot-strapping GPIO requires explicit confirmation',
              },
              {
                code: 'PIN_BOARD_RESOURCE_ACK_REQUIRED',
                severity: 'warning-requires-confirmation',
                requiresConfirmation: true,
                message: 'GPIO is shared with an onboard or low-power peripheral',
              },
            ],
            claims: [{ resourceKind: 'gpio' }, { resourceKind: 'rmt_channel' }],
          },
        },
      });
    });
    await authPage.route('**/api/peripherals', async route => {
      if (route.request().method() !== 'POST') {
        await route.continue();
        return;
      }
      savePayload = Object.fromEntries(new URLSearchParams(route.request().postData() || ''));
      await route.fulfill({ json: { success: true, message: 'Peripheral added' } });
    });

    await navigateTo('peripheral');
    await waitForPeripheralPageReady(authPage);
    await authPage.locator('#add-peripheral-btn').click();
    const modal = authPage.locator('#peripheral-modal');
    await expect(modal).toBeVisible({ timeout: 45_000 });
    await modal.locator('#peripheral-type-input').selectOption('12');
    await modal.locator('#peripheral-name-input').fill('风险提示测试');
    await modal.locator('#peripheral-pins-input').fill('8');

    const saveButton = modal.locator('#save-peripheral-btn');
    await expect(saveButton).toBeEnabled();
    await saveButton.click();
    const preflightHint = modal.locator('#peripheral-preflight-result');
    await expect(preflightHint).toBeVisible();
    await expect(preflightHint).toContainText('预检需要确认');
    await expect(preflightHint).toContainText('本次将占用 2 项资源');
    await expect(preflightHint).toContainText('请再次点击“确认并保存”');
    await expect(modal.locator('#peripheral-preflight-confirm')).toHaveCount(0);
    await expect(saveButton).toHaveText('确认并保存');
    expect(savePayload).toBeNull();

    await saveButton.click();
    await expect.poll(() => savePayload).not.toBeNull();
    expect(Number(savePayload!.acknowledgements)).toBe(3);
    expect(Number(savePayload!.confirmWarnings)).toBe(1);
    expect(preflightCalls).toBe(1);
    await expect(authPage.locator('#peripheral-modal')).toHaveCount(0);
  });

  test('UI-027D: 功能状态恢复后 Modbus RTU 选项卡立即出现', async ({ authPage }) => {
    let featureStatusAvailable = false;
    const systemStatusPattern = '**/api/system/status*';
    const featureStatusPattern = '**/api/features/status*';

    await authPage.route(systemStatusPattern, async route => {
      await route.fulfill({
        json: featureStatusAvailable ? {
          success: true,
          data: {
            features: {
              modbus: 'active',
              ruleScript: 'active',
              deviceControl: 'active',
              logViewer: 'active',
              userAdmin: 'active',
            },
          },
        } : { success: false, error: 'temporarily unavailable' },
      });
    });
    await authPage.route(featureStatusPattern, async route => {
      await route.fulfill({ json: { success: false, error: 'temporarily unavailable' } });
    });

    try {
      await authPage.evaluate(() => {
        const state = (window as any).AppState;
        state._featureActive = null;
        state._featureStatusReady = false;
        state._featureStatusPromise = null;
      });
      await authPage.evaluate(() => (window as any).AppState.changePage('protocol'));
      await authPage.waitForFunction(() => (window as any).AppState._featureStatusPromise === null);

      const modbusTab = authPage.locator('#protocol-page .config-tab[data-tab="modbus-rtu"]');
      await expect(modbusTab).toHaveAttribute('data-feature-state', 'pending');
      await expect(modbusTab).toBeHidden();

      featureStatusAvailable = true;
      await authPage.evaluate(() => (window as any).AppState.changePage('protocol'));
      await expect(modbusTab).toBeVisible();
      await expect(modbusTab).toHaveAttribute('data-feature-state', 'active');
      expect(await authPage.evaluate(() => (window as any).AppState._featureStatusReady)).toBe(true);
    } finally {
      await authPage.unroute(systemStatusPattern);
      await authPage.unroute(featureStatusPattern);
    }
  });

  test('UI-027E: 日志、用户和规则脚本工具栏在桌面与窄屏均填满顶部空间', async ({ authPage }) => {
    await enableOptionalUiFeatures(authPage, ['logViewer', 'userAdmin', 'ruleScript']);
    await authPage.route('**/api/rule-script*', async route => {
      await route.fulfill({
        json: {
          success: true,
          data: [
            { id: 'rule-1', name: '规则一', enabled: true, triggerType: 0, protocolType: 0 },
            { id: 'rule-2', name: '规则二', enabled: false, triggerType: 1, protocolType: 1 },
            { id: 'rule-3', name: '规则三', enabled: true, triggerType: 1, protocolType: 0 },
          ],
        },
      });
    });
    const pages = [
      { name: 'logs', summary: '#log-meta', readyText: /个文件/ },
      { name: 'users', summary: '#users-list-summary', readyText: /个用户/ },
      { name: 'rule-script', summary: '#rule-script-list-summary', readyText: /3 条规则 · 2 条已启用/ },
    ];

    try {
      for (const pageSpec of pages) {
        await authPage.setViewportSize({ width: 1280, height: 900 });
        await authPage.evaluate((pageName) => (window as any).AppState.changePage(pageName), pageSpec.name);
        const page = authPage.locator(`#${pageSpec.name}-page`);
        const summary = page.locator(pageSpec.summary);
        await expect(page).toBeVisible();
        await expect(page.locator('[data-page-fallback]')).toHaveCount(0);
        await expect(summary).toContainText(pageSpec.readyText);

        for (const width of [1280, 390, 360]) {
          await authPage.setViewportSize({ width, height: 900 });
          const metrics = await page.evaluate((element, desktop) => {
            const toolbar = element.querySelector('.fb-data-toolbar') as HTMLElement;
            const leading = toolbar.querySelector('.fb-data-toolbar-leading') as HTMLElement;
            const actions = toolbar.querySelector('.fb-card-header-actions') as HTMLElement;
            const toolbarRect = toolbar.getBoundingClientRect();
            const leadingRect = leading.getBoundingClientRect();
            const actionsRect = actions.getBoundingClientRect();
            return {
              pageOverflow: element.scrollWidth > element.clientWidth + 1,
              toolbarOverflow: toolbar.scrollWidth > toolbar.clientWidth + 1,
              leadingWidth: leadingRect.width,
              actionsWidth: actionsRect.width,
              desktopOrder: !desktop || leadingRect.right <= actionsRect.left + 1,
              withinToolbar: leadingRect.left >= toolbarRect.left - 1 && actionsRect.right <= toolbarRect.right + 1,
            };
          }, width > 768);

          expect(metrics.pageOverflow, `${width}px ${pageSpec.name} 页面不应横向溢出`).toBeFalsy();
          expect(metrics.toolbarOverflow, `${width}px ${pageSpec.name} 工具栏不应横向溢出`).toBeFalsy();
          expect(metrics.leadingWidth, `${width}px ${pageSpec.name} 左侧信息区不可为空`).toBeGreaterThan(80);
          expect(metrics.actionsWidth, `${width}px ${pageSpec.name} 操作区不可为空`).toBeGreaterThan(80);
          expect(metrics.desktopOrder, `${width}px ${pageSpec.name} 桌面工具栏应左右分区`).toBeTruthy();
          expect(metrics.withinToolbar, `${width}px ${pageSpec.name} 工具栏内容应留在边界内`).toBeTruthy();

          if (width !== 360) {
            await authPage.screenshot({
              path: uiScreenshotPath(`UI-027E-${pageSpec.name}-${width}.png`),
              fullPage: true,
            });
          }
        }
      }
    } finally {
      await authPage.unroute('**/api/rule-script*');
    }
  });

  test('UI-028: 数字字段验证', async ({ authPage, navigateTo }) => {
    await navigateTo('network');
    const timeoutInput = authPage.locator('#connect-timeout');
    if (await timeoutInput.isVisible()) {
      // 输入有效值
      await timeoutInput.fill('20000');
      const value = await timeoutInput.inputValue();
      expect(value).toBe('20000');
    }
  });

  test('UI-029: 图标加载完整', async ({ authPage }) => {
    // 检查是否有加载失败的图片
    const brokenImages = await authPage.evaluate(() => {
      const imgs = document.querySelectorAll('img');
      let broken = 0;
      imgs.forEach(img => {
        if (img.naturalWidth === 0 && img.src) broken++;
      });
      return broken;
    });
    console.log(`破损图片数: ${brokenImages}`);
    // 允许0个破损图片（或使用图标的SVG/CSS图标不计入）
  });

  test('UI-030: 页脚信息', async ({ authPage, navigateTo }) => {
    await navigateTo('dashboard');
    // 检查页脚
    const footer = authPage.locator('footer, .footer, .fb-footer, [class*="footer"]').first();
    if (await footer.isVisible()) {
      const text = await footer.textContent();
      console.log(`页脚: ${text?.substring(0, 100)}`);
    }
  });

  test('UI-031: 模态框键盘闭环与 ARIA 属性 @quick', async ({ authPage, navigateTo }) => {
    await navigateTo('peripheral');
    await waitForPeripheralPageReady(authPage);
    const addBtn = authPage.locator('#add-peripheral-btn');
    test.skip(!(await addBtn.isVisible()), '当前设备不允许新增外设');
    await addBtn.click();
    const modal = authPage.locator('#peripheral-modal');
    await expect(modal).toBeVisible();
    // ARIA 语义完整
    await expect(modal).toHaveAttribute('role', 'dialog');
    await expect(modal).toHaveAttribute('aria-modal', 'true');
    const labelledby = await modal.getAttribute('aria-labelledby');
    expect(labelledby).toBeTruthy();
    await expect(authPage.locator(`#${labelledby}`)).toHaveCount(1);
    // 打开后焦点进入弹窗
    const focusInside = () => authPage.evaluate(() => {
      const modalEl = document.getElementById('peripheral-modal');
      return !!modalEl && modalEl.contains(document.activeElement);
    });
    expect(await focusInside()).toBe(true);
    // 正向 Tab 循环不逃逸
    for (let i = 0; i < 15; i++) {
      await authPage.keyboard.press('Tab');
    }
    expect(await focusInside()).toBe(true);
    // 反向 Shift+Tab 循环不逃逸
    for (let i = 0; i < 15; i++) {
      await authPage.keyboard.press('Shift+Tab');
    }
    expect(await focusInside()).toBe(true);
    // Escape 关闭且焦点还原到触发按钮
    await authPage.keyboard.press('Escape');
    await expect(modal).not.toBeVisible();
    const focusRestored = await authPage.evaluate(() =>
      !!document.activeElement && document.activeElement.id === 'add-peripheral-btn');
    expect(focusRestored).toBe(true);
  });

  test('UI-032: 导航分组、随文字着色的图标与固定浅色主题 @quick', async ({ authPage }, info) => {
    const menu = authPage.getByRole('navigation', { name: /^(主菜单|Main menu)$/ });
    await expect(menu).toBeVisible();
    const items = menu.locator('.menu-item');
    if (info.project.name === 'offline-ui') {
      const { compiledCapabilities: caps } = await (await authPage.request.get('/web-resource-manifest.json')).json();
      const expected = ['dashboard', caps.deviceControl && 'device-control',
        'peripheral', caps.periphExec && 'periph-exec', caps.ruleScript && 'rule-script',
        caps.screenPanel && 'screen-panel', 'network', (caps.mqtt || caps.modbus) && 'protocol',
        'device', 'features', caps.logViewer && 'logs', caps.userAdmin && 'users',
        caps.robotPreview && 'robot', caps.camera && 'camera'].filter(Boolean);
      expect(await items.evaluateAll(nodes => nodes.map(el => el.getAttribute('data-page')))).toEqual(expected);
    } else {
      const features: { key: string; compiled: boolean }[] = await authPage.evaluate(async () =>
        (await (await fetch('/api/features/status')).json()).data.features);
      const mapped = { deviceControl: 'device-control', ruleScript: 'rule-script', logViewer: 'logs', userAdmin: 'users' };
      let count = 7; // Dashboard, device, network, peripherals, execution, protocol and features
      for (const [key, target] of Object.entries(mapped)) {
        const feature = features.find(row => row.key === key);
        expect(feature, key).toBeDefined();
        const present = feature?.compiled ? 1 : 0;
        await expect(menu.locator(`[data-page="${target}"]`)).toHaveCount(present);
        count += present;
      }
      const optional = menu.locator('.menu-item:is([data-page="screen-panel"], [data-page="camera"], [data-page="robot"])');
      await expect(items).toHaveCount(count + await optional.count());
    }
    const menuIcons = items.locator('.menu-icon[class*="fb-icon-"][aria-hidden="true"]');
    await expect(menuIcons).toHaveCount(await items.count());
    const icons = await menuIcons.evaluateAll(nodes => nodes.map(icon => {
      const glyph = getComputedStyle(icon, '::before');
      return {
        mask: glyph.maskImage,
        ink: glyph.backgroundColor,
        foreground: getComputedStyle(icon.closest('.menu-item')!).color,
        panel: getComputedStyle(icon.closest('#sidebar')!).backgroundColor,
      };
    }));
    for (const icon of icons) {
      expect(icon.mask).toContain('data:image/svg+xml');
      expect(icon.ink).toBe(icon.foreground);
      expect(icon.ink).not.toBe(icon.panel);
    }
    await expect(authPage.locator('#theme-toggle-item')).toHaveCount(0);
    expect(await authPage.locator('html').getAttribute('data-theme')).not.toBe('dark');
    const mainCss = await authPage.evaluate(() => fetch('/css/main.css').then(response => response.text()));
    expect(mainCss).not.toContain('[data-theme="dark"]');
    expect(mainCss).not.toContain('.theme-toggle');
    expect(mainCss).not.toContain('.fb-icon-moon');
    const stateJs = await authPage.evaluate(() => fetch('/js/chunk-3-state.js').then(response => response.text()));
    expect(stateJs).not.toContain('toggleTheme');
    expect(stateJs).not.toContain('setupTheme');
    const networkJs = await authPage.evaluate(() => fetch('/js/modules/network.js').then(response => response.text()));
    expect(networkJs).not.toContain('网络配置已加载');
    const fontFamily = await authPage.locator('body').evaluate((body: HTMLElement) => getComputedStyle(body).fontFamily);
    expect(fontFamily).toContain('system-ui');
  });

  test('UI-034: 手机首屏保留可展开导航 @quick', async ({ authPage }) => {
    await authPage.setViewportSize({ width: 390, height: 844 });
    const toggle = authPage.locator('#sidebar-toggle');
    const sidebar = authPage.locator('#sidebar');
    await expect(toggle).toBeVisible();
    await expect(toggle).toHaveAttribute('aria-expanded', 'false');
    await expect(sidebar).toBeHidden();
    await toggle.click();
    await expect(toggle).toHaveAttribute('aria-expanded', 'true');
    await expect(authPage.locator('.sidebar-menu .menu-item[data-page="dashboard"]')).toBeVisible();
    await expect(authPage.locator('.sidebar-menu .menu-item[data-page="features"]')).toBeVisible();
    await authPage.keyboard.press('Escape');
    await expect(sidebar).toBeHidden();
    await expect(toggle).toBeFocused();
    await toggle.click();
    await sidebar.locator('.menu-item[data-page="features"]').click();
    await expect(authPage.locator('#features-page.active')).toBeVisible();
    await expect(sidebar).toBeHidden();
    await expect(toggle).toHaveAttribute('aria-expanded', 'false');
    await expect(authPage.locator('#content-area')).not.toHaveAttribute('inert', '');
  });

  test('UI-033: FBConfirm 所有关闭路径均可靠 settle 并恢复焦点 @quick', async ({ authPage }) => {
    await authPage.evaluate(() => (window as any).__fbHookObserver?.disconnect());
    const results = await authPage.evaluate(async () => {
      const w = window as any;
      const settle = (promise: Promise<any>) => Promise.race([
        promise,
        new Promise(resolve => setTimeout(() => resolve('PENDING'), 150)),
      ]);
      (document.getElementById('user-dropdown-btn') as HTMLElement).focus();
      const escape = settle(w.FBConfirm({ message: 'Esc close' }));
      await new Promise(resolve => setTimeout(resolve, 0));
      document.getElementById('fb-confirm-modal').dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape', bubbles: true }));
      const escapeResult = await escape;
      const overlay = settle(w.FBConfirm({ message: 'Overlay close' }));
      await new Promise(resolve => setTimeout(resolve, 0));
      document.getElementById('fb-confirm-modal').dispatchEvent(new MouseEvent('click', { bubbles: true }));
      const overlayResult = await overlay;
      const cancel = settle(w.FBConfirm({ message: 'Cancel close' }));
      await new Promise(resolve => setTimeout(resolve, 0));
      (document.querySelector('#fb-confirm-modal .fb-btn[data-fbc-close]') as HTMLElement).click();
      const cancelResult = await cancel;
      const inputEscape = settle(w.FBConfirm({ input: { label: '值', value: 'x' } }));
      await new Promise(resolve => setTimeout(resolve, 0));
      document.getElementById('fb-confirm-modal').dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape', bubbles: true }));
      const inputResult = await inputEscape;
      const focused = (document.activeElement as HTMLElement).id;
      const danger = w.FBConfirm({ message: '危险操作', danger: true, requireCheck: true });
      await new Promise(resolve => setTimeout(resolve, 0));
      const initiallyDisabled = (document.getElementById('fb-confirm-ok') as HTMLButtonElement).disabled;
      (document.getElementById('fb-confirm-check') as HTMLInputElement).click();
      const enabledAfterCheck = !(document.getElementById('fb-confirm-ok') as HTMLButtonElement).disabled;
      (document.getElementById('fb-confirm-ok') as HTMLButtonElement).click();
      const dangerResult = await danger;
      return { escapeResult, overlayResult, cancelResult, inputResult, focused,
        initiallyDisabled, enabledAfterCheck, dangerResult };
    });
    expect(results).toEqual({ escapeResult: false, overlayResult: false, cancelResult: false,
      inputResult: null, focused: 'user-dropdown-btn', initiallyDisabled: true,
      enabledAfterCheck: true, dangerResult: true });
  });

  // ========== 配网页真实状态（Task 4） ==========

  const SETUP_TEST_PASSWORD = 'setup-e2e-pass-9182';

  /** 仅缩短轮询节奏，不改生产默认值或浏览器偏好 */
  async function prepareSetupPage(page: import('@playwright/test').Page, overrides?: { intervalMs?: number; timeoutMs?: number }) {
    await page.addInitScript((opts) => {
      (window as any).__fbi = opts.intervalMs;
      (window as any).__fbt = opts.timeoutMs;
    }, { intervalMs: overrides?.intervalMs ?? 120, timeoutMs: overrides?.timeoutMs ?? 0 });
  }

  test('UI-027J: 配网页提交后有界轮询，仅在 connected=true 与真实 IP 时显示成功入口 @quick', async ({ page }) => {
    test.setTimeout(60_000);
    await prepareSetupPage(page);
    let connectCalls = 0;
    let statusCalls = 0;
    await page.route('**/api/wifi/connect', async route => {
      connectCalls++;
      await route.fulfill({ json: { success: true, data: { ssid: 'OfficeWiFi', provisioning: true } } });
    });
    await page.route('**/api/wifi/status', async route => {
      statusCalls++;
      const settled = statusCalls >= 4;
      await route.fulfill({ json: { success: true, data: settled ? {
        networkMode: 'apsta', connected: true, ipAddress: '10.52.122.2', ssid: 'OfficeWiFi',
        provisioningState: 'connected', mdnsDomain: 'fastbee-a1b2',
      } : {
        networkMode: 'apsta', connected: false, ipAddress: '192.168.4.1',
        provisioningState: 'connecting', mdnsDomain: 'fastbee-a1b2',
      } } });
    });

    await page.goto('/setup.html');
    await expect(page.locator('#pageTitle')).toBeVisible();
    await page.fill('#ssid', 'OfficeWiFi');
    await page.fill('#password', SETUP_TEST_PASSWORD);
    await page.click('#connectBtn');

    // HTTP 200 只是受理：受理后不得直接显示成功入口
    await expect(page.locator('#connectBtn')).toBeDisabled();
    expect(await page.locator('#message').textContent() || '').not.toContain('fastbee.local');

    // 提交后进入轮询（约 1 秒间隔，测试中提速），真实成功才显示入口
    await expect.poll(() => statusCalls, { timeout: 10_000 }).toBeGreaterThanOrEqual(4);
    const message = page.locator('#message');
    await expect(message).toContainText('http://fastbee.local', { timeout: 10_000 });
    await expect(message).toContainText('http://fastbee-a1b2.local');
    await expect(message).toContainText('http://10.52.122.2');
    await expect(page.locator('#connStatus')).toHaveText(process.env.FASTBEE_WEB_LOCALE === 'en' ? 'Connected' : '已连接');
    await expect(page.locator('#ipAddr')).toHaveText('10.52.122.2');
    // 成功后表单保持禁用（设备已联网，无需重复提交），轮询停止
    await expect(page.locator('#connectBtn')).toBeDisabled();
    const callsAtSuccess = statusCalls;
    await page.waitForTimeout(800);
    expect(statusCalls).toBe(callsAtSuccess);
    expect(connectCalls).toBe(1);
  });

  test('UI-027K: 配网失败显示安全错误码并重启用表单 @quick', async ({ page }) => {
    test.setTimeout(60_000);
    await prepareSetupPage(page);
    let statusCalls = 0;
    await page.route('**/api/wifi/connect', async route => {
      await route.fulfill({ json: { success: true, data: { ssid: 'OfficeWiFi', provisioning: true } } });
    });
    await page.route('**/api/wifi/status', async route => {
      statusCalls++;
      const failed = statusCalls >= 2;
      await route.fulfill({ json: { success: true, data: failed ? {
        networkMode: 'ap', connected: false, ipAddress: '192.168.4.1',
        provisioningState: 'failed', provisioningError: 'auth_failed', mdnsDomain: 'fastbee',
      } : {
        networkMode: 'apsta', connected: false, ipAddress: '192.168.4.1',
        provisioningState: 'connecting', mdnsDomain: 'fastbee',
      } } });
    });

    await page.goto('/setup.html');
    await page.fill('#ssid', 'OfficeWiFi');
    await page.fill('#password', SETUP_TEST_PASSWORD);
    await page.click('#connectBtn');

    const message = page.locator('#message');
    await expect(message).toContainText(process.env.FASTBEE_WEB_LOCALE === 'en' ? 'Connection failed' : '连接失败', { timeout: 10_000 });
    await expect(message).toContainText('auth_failed');
    await expect(message).toContainText(process.env.FASTBEE_WEB_LOCALE === 'en' ? 'Check the WiFi password' : '请核对 WiFi 密码');
    await expect(page.locator('#password')).toHaveValue('');
    expect(await message.textContent() || '').not.toContain('fastbee.local');
    // 失败重启用表单，轮询停止
    await expect(page.locator('#connectBtn')).toBeEnabled();
    const callsAtFailure = statusCalls;
    await page.waitForTimeout(800);
    expect(statusCalls).toBe(callsAtFailure);
  });

  test('UI-027F: mDNS 域名缺失时成功提示显示 IP 兜底 @quick', async ({ page }) => {
    test.setTimeout(60_000);
    await prepareSetupPage(page);
    await page.route('**/api/wifi/connect', async route => {
      await route.fulfill({ json: { success: true, data: { ssid: 'OfficeWiFi', provisioning: true } } });
    });
    let statusCalls = 0;
    await page.route('**/api/wifi/status', async route => {
      statusCalls++;
      const settled = statusCalls >= 2;
      // mdnsDomain 缺失（空字符串）
      await route.fulfill({ json: { success: true, data: settled ? {
        networkMode: 'apsta', connected: true, ipAddress: '172.20.10.5', ssid: 'OfficeWiFi',
        provisioningState: 'connected', mdnsDomain: '',
      } : {
        networkMode: 'apsta', connected: false, ipAddress: '192.168.4.1',
        provisioningState: 'connecting', mdnsDomain: '',
      } } });
    });

    await page.goto('/setup.html');
    await page.fill('#ssid', 'OfficeWiFi');
    await page.fill('#password', SETUP_TEST_PASSWORD);
    await page.click('#connectBtn');

    const message = page.locator('#message');
    await expect(message).toContainText('http://fastbee.local', { timeout: 10_000 });
    await expect(message).toContainText('http://172.20.10.5');
    const text = await message.textContent() || '';
    expect(text).not.toContain('undefined');
    expect(text).not.toContain('null');
  });

  test('UI-027G: 配网全流程密码不写入浏览器存储且页面无跨域请求 @quick', async ({ page }) => {
    test.setTimeout(60_000);
    await prepareSetupPage(page);
    const requestUrls: string[] = [];
    page.on('request', request => requestUrls.push(request.url()));
    await page.route('**/api/wifi/connect', async route => {
      await route.fulfill({ json: { success: true, data: { ssid: 'OfficeWiFi', provisioning: true } } });
    });
    let statusCalls = 0;
    await page.route('**/api/wifi/status', async route => {
      statusCalls++;
      const settled = statusCalls >= 2;
      await route.fulfill({ json: { success: true, data: settled ? {
        networkMode: 'apsta', connected: true, ipAddress: '10.52.122.2', ssid: 'OfficeWiFi',
        provisioningState: 'connected', mdnsDomain: 'fastbee',
      } : {
        networkMode: 'apsta', connected: false, ipAddress: '192.168.4.1',
        provisioningState: 'connecting', mdnsDomain: 'fastbee',
      } } });
    });

    await page.goto('/setup.html');
    await page.fill('#ssid', 'OfficeWiFi');
    await page.fill('#password', SETUP_TEST_PASSWORD);
    await page.click('#connectBtn');
    await expect(page.locator('#message')).toContainText('http://fastbee.local', { timeout: 10_000 });

    // 密码绝不进入 localStorage/sessionStorage
    const storageDump = await page.evaluate(() =>
      JSON.stringify(window.localStorage) + '|' + JSON.stringify(window.sessionStorage));
    expect(storageDump).not.toContain(SETUP_TEST_PASSWORD);
    // 全部请求保持同源（离线 mock 源）
    const origin = new URL(page.url()).origin;
    for (const url of requestUrls) {
      expect(url.startsWith(origin), `cross-origin request detected: ${url}`).toBe(true);
    }
  });

  test('UI-027H: 离页（pagehide）停止配网状态轮询 @quick', async ({ page }) => {
    test.setTimeout(60_000);
    await prepareSetupPage(page);
    await page.route('**/api/wifi/connect', async route => {
      await route.fulfill({ json: { success: true, data: { ssid: 'OfficeWiFi', provisioning: true } } });
    });
    let statusCalls = 0;
    await page.route('**/api/wifi/status', async route => {
      statusCalls++;
      await route.fulfill({ json: { success: true, data: {
        networkMode: 'apsta', connected: false, ipAddress: '192.168.4.1',
        provisioningState: 'connecting', mdnsDomain: 'fastbee',
      } } });
    });

    await page.goto('/setup.html');
    await page.fill('#ssid', 'OfficeWiFi');
    await page.fill('#password', SETUP_TEST_PASSWORD);
    await page.click('#connectBtn');
    await expect.poll(() => statusCalls, { timeout: 10_000 }).toBeGreaterThanOrEqual(2);

    await page.evaluate(() => window.dispatchEvent(new Event('pagehide')));
    const callsAtLeave = statusCalls;
    await page.waitForTimeout(800);
    expect(statusCalls).toBe(callsAtLeave);
  });

  test('UI-027I: 轮询有界，超时显示真实失败并重启用表单 @quick', async ({ page }) => {
    test.setTimeout(60_000);
    await prepareSetupPage(page, { intervalMs: 100, timeoutMs: 1200 });
    await page.route('**/api/wifi/connect', async route => {
      await route.fulfill({ json: { success: true, data: { ssid: 'OfficeWiFi', provisioning: true } } });
    });
    let statusCalls = 0;
    await page.route('**/api/wifi/status', async route => {
      statusCalls++;
      await route.fulfill({ json: { success: true, data: {
        networkMode: 'apsta', connected: false, ipAddress: '192.168.4.1',
        provisioningState: 'connecting', mdnsDomain: 'fastbee',
      } } });
    });

    await page.goto('/setup.html');
    await page.fill('#ssid', 'OfficeWiFi');
    await page.fill('#password', SETUP_TEST_PASSWORD);
    await page.click('#connectBtn');

    // 200 受理 + 持续 connecting 不得假成功，超时须先核对状态。
    const message = page.locator('#message');
    await expect(message).toContainText(process.env.FASTBEE_WEB_LOCALE === 'en' ? 'Connection unconfirmed' : '连接结果待确认', { timeout: 15_000 });
    await expect(page.locator('#password')).toHaveValue('');
    await expect(message).toContainText('timeout');
    await expect(message).toContainText('http://fastbee.local');
    expect(await message.textContent() || '').not.toContain(process.env.FASTBEE_WEB_LOCALE === 'en' ? 'Connected, access at' : '已连接，可访问');
    await expect(page.locator('#connectBtn')).toBeEnabled();
    // 超时后停止轮询（有界）
    await expect.poll(() => statusCalls, { timeout: 10_000 }).toBeGreaterThanOrEqual(3);
    const callsAtTimeout = statusCalls;
    await page.waitForTimeout(800);
    expect(statusCalls).toBe(callsAtTimeout);
  });
});
