import { test, expect } from '@playwright/test';
import { existsSync, readFileSync } from 'node:fs';
import { resolve } from 'node:path';

const root = resolve(__dirname, '../../..');
const ORIGIN = 'http://device-mcp.test';
const CLOUD = 'https://ca.fastbee.cn';
const FRAGMENT = resolve(root, 'web-src/pages/fragments/device-mcp.html');
const RUNTIME = resolve(root, 'web-src/modules/runtime/device-mcp.js');

async function installMcp(page: any, options: any = {}) {
  expect(existsSync(FRAGMENT), 'MCP fragment must exist').toBe(true);
  expect(existsSync(RUNTIME), 'MCP runtime must exist').toBe(true);
  await page.route(ORIGIN + '/**', (route: any) =>
    route.fulfill({ contentType: 'text/html', body: '<html><body><main id="dev-mcp"></main></body></html>' }));
  await page.goto(ORIGIN + '/' + (options.query ? '?' + options.query : ''));
  await page.locator('#dev-mcp').evaluate((el: HTMLElement, html: string) => { el.innerHTML = html; },
    readFileSync(FRAGMENT, 'utf8'));
  await page.evaluate((opts: any) => {
    const w = window as any;
    w.putCalls = [] as any[];
    w.pairingPosts = [] as any[];
    w.pairingQueue = [] as ((value: any) => void)[];
    w.generatedCalls = [] as any[];
    w.registerCalls = [] as string[];
    w.opened = [] as string[];
    w.copied = '';
    w.bgCalls = [] as boolean[];
    w.handoffs = [] as any[];
    Object.defineProperty(window, 'opener', { configurable: true, value: {
      postMessage: (message: any, origin: string) => { w.handoffs.push({ message, origin }); },
    } });
    w.open = (url: string) => { w.opened.push(url); return null; };
    Object.defineProperty(window.navigator, 'clipboard', {
      configurable: true,
      value: { writeText: async (text: string) => { w.copied = text; } },
    });
    w.apiGet = async (path: string) => {
      if (path !== '/api/ai/config') throw new Error('unexpected GET ' + path);
      return { success: true, data: {
        enabled: opts.active !== false, active: opts.active !== false, runtimeReason: '',
        baseUrl: 'https://api.deepseek.com', model: 'deepseek-chat', apiKeyConfigured: false,
        mcpBaseUrl: opts.configCloud || opts.cloud || CLOUD, localCompiled: false, mcpConfigBridge: true,
        voiceChat: opts.voice === true,
        voiceBinding: opts.binding === true,
        useCloudAssistant: true, onlineAssistantUrl: opts.onlineUrl || 'https://www.fastbee.cn/doc/ai-assistant.html',
      } };
    };
    w.apiPut = async (path: string, body: any) => {
      w.putCalls.push({ path, body });
      return { success: true, data: { saved: true, ...body } };
    };
    w.apiPostJson = (path: string, body: any) => {
      if (path !== '/api/ai/pairing-code') throw new Error('unexpected POST ' + path);
      w.pairingPosts.push({ path, body });
      if (opts.deferredPairing) return new Promise((resolve) => w.pairingQueue.push(resolve));
      return Promise.resolve({ success: true, data: { code: 'K7X9M2PQ4R', expiresAt: 999999 } });
    };
    w.bound = opts.bound === true;
    w.voiceCalls = [];
    const off = { word: '小蜜蜂', state: 'off', enabled: false, count: 0, remainingMs: 0, handsFree: false };
    w.wake = opts.wake ? off : undefined;
    w.apiPost = async (path: string, body: { command: string, word?: string, enabled?: string }) => {
      w.voiceCalls.push({ path, ...body });
      if (path !== '/api/features/voice') throw new Error('unexpected path');
      if (body.command === 'forget') w.bound = false;
      else if (w.wake && body.command === 'wakeLearn') {
        w.wake = { ...off, word: body.word, state: 'learning', remainingMs: 180000 };
      } else if (w.wake && body.command === 'wakeClear') w.wake = off;
      else if (w.wake && body.command === 'wakeHandsFree') w.wake.handsFree = body.enabled === '1';
      else if (body.command !== 'status') throw new Error('unexpected command');
      return { success: true, data: { bound: w.bound, pending: false, failed: false, ...(w.wake && { wake: w.wake }) } };
    };
    w.AppState = {
      registerModule: (_name: string, methods: any) => { w.deviceMcp = methods; },
      isDeveloperModeEnabled: () => opts.dev !== false,
    };
    w.ModuleLoader = { loadModule: (_name: string, callback: () => void) => callback() };
    w.connectorState = opts.paired
      ? { paired: true, running: false, deviceId: 'dev-paired', cloudBase: opts.cloud || CLOUD,
        sessionExpiresAt: Date.now() + (opts.expired ? -1000 : 8 * 3600_000), selfService: opts.selfService === true }
      : { paired: false, running: false, deviceId: null, cloudBase: null };
    w.FastBeeAiMcpConnector = {
      status: () => w.connectorState,
      canStartVoiceTrial: () => opts.voice === true && w.connectorState.paired && !w.connectorState.selfService,
      bindVoice: async (base: string, consent: boolean) => {
        w.bound = base === opts.cloud && consent === true;
        return w.bound;
      },
      start: () => { w.connectorState.running = true; return true; },
      pairDeviceGenerated: async (cloudBase: string, code: string) => {
        w.generatedCalls.push({ cloudBase, code });
        w.connectorState = { paired: true, running: false, deviceId: 'dev-auto', cloudBase,
          selfService: true, sessionExpiresAt: Date.now() + 8 * 3600_000 };
        return { ok: true, deviceId: 'dev-auto', pairingCodeExpiresAt: opts.until };
      },
      registerDevicePairingCode: async (code: string) => {
        w.registerCalls.push(code);
        return { ok: true, expiresAt: Date.now() + 5 * 60_000 };
      },
      revoke: () => { w.connectorState = { paired: false, running: false, deviceId: null, cloudBase: null }; },
      setBackgroundAllowed: (allowed: boolean) => {
        w.bgCalls.push(allowed === true);
        w.connectorState.backgroundAllowed = allowed === true;
        window.dispatchEvent(new Event('fastbee:mcp-connector-status'));
        return true;
      },
      readGlobalRevision: async () => 'rev-1',
    };
  }, { cloud: CLOUD, ...options });
  await page.addScriptTag({ path: RUNTIME });
  if (options.withStyles) await page.addStyleTag({ path: resolve(root, 'web-src/css/main.css') });
  await page.evaluate(() => (window as any).deviceMcp.loadDeviceMcpConfig());
}

test('AI-MCP published device page lazily opens the MCP tab and saves through the real shell', async ({ page }, testInfo) => {
  await page.route('**/api/ai/config', (route) => route.fulfill({
    contentType: 'application/json', body: JSON.stringify({ success: true, data: {
      enabled: true, active: false, runtimeReason: '', mcpBaseUrl: CLOUD,
      localCompiled: false, mcpConfigBridge: true, useCloudAssistant: true,
      onlineAssistantUrl: 'https://www.fastbee.cn/doc/ai-assistant.html',
    } }),
  }));
  await page.route('**/api/ai/pairing-code', (route) => route.fulfill({
    contentType: 'application/json', body: JSON.stringify({ success: true, data: {
      code: 'K7X9M2PQ4R', expiresAt: 999999,
    } }),
  }));
  await page.route('**/api/ai/mcp-config', (route) => route.fulfill({
    contentType: 'application/json', body: JSON.stringify({ success: true, data: {
      saved: true, mcpBaseUrl: route.request().postDataJSON().mcpBaseUrl,
    } }),
  }));
  await page.route(CLOUD + '/**', (route) => route.fulfill({
    status: 400, contentType: 'application/json', body: JSON.stringify({ code: 'OFFLINE_PAIR_DISABLED' }),
  }));
  await page.goto('/');
  await expect(page.locator('.menu-item[data-page="ai"]')).toHaveCount(0);
  await page.locator('.menu-item[data-page="device"]').click();
  await page.locator('#device-page .config-tab[data-tab="dev-mcp"]').click();
  await expect(page.locator('#ai-mcp-url')).toHaveValue(CLOUD);
  await expect(page.locator('#ai-custom-service')).not.toHaveAttribute('open', '');
  await page.locator('#ai-custom-service > summary').click();
  await page.fill('#ai-mcp-url', 'https://mcp.example.cn');
  await page.click('#ai-save-mcp');
  await expect(page.locator('#ai-config-status')).toContainText('已保存');
  await page.screenshot({ path: testInfo.outputPath('device-mcp-desktop.png'), fullPage: true });
  await page.setViewportSize({ width: 390, height: 844 });
  await expect(page.locator('#ai-save-mcp')).toBeVisible();
  await page.screenshot({ path: testInfo.outputPath('device-mcp-mobile.png'), fullPage: true });
});

test('AI-MCP first voice setup keeps self-service until explicit switch on a narrow screen', async ({ page }, testInfo) => {
  await page.setViewportSize({ width: 360, height: 800 });
  await installMcp(page, { binding: true, voice: true, paired: true, selfService: true, withStyles: true });
  const panel = page.locator('#ai-voice-panel');
  await expect(panel).toContainText('服务设置');
  await expect(panel).toContainText('设备接入');
  await expect(page.locator('#ai-voice-code')).toBeHidden();
  await expect(page.locator('#ai-voice-bind')).toBeHidden();
  await page.locator('#ai-voice-refresh').click();
  expect(await page.evaluate(() => (window as any).connectorState.paired)).toBe(true);
  expect(await panel.evaluate(el => el.scrollWidth <= el.clientWidth + 1)).toBeTruthy();
  await panel.screenshot({ path: testInfo.outputPath('voice-setup-360.png') });
  await page.locator('#ai-voice-switch').click();
  await expect(page.locator('#ai-voice-code')).toBeFocused();
  await expect(page.locator('#ai-voice-license')).toBeVisible();
  await expect(page.locator('#ai-voice-switch')).toBeHidden();
  await page.locator('#ai-voice-pair').click();
  await expect(page.locator('#ai-voice-pair-status')).toContainText('请填写');
  expect(await page.evaluate(() => (window as any).connectorState.paired)).toBe(false);
  expect(await page.evaluate(() => (window as any).pairingPosts)).toEqual([]);
  expect(await panel.evaluate(el => el.scrollWidth <= el.clientWidth + 1)).toBeTruthy();
});

test('AI-MCP standalone voice survives closing the page without automatic pairing', async ({ page }, testInfo) => {
  await page.setViewportSize({ width: 390, height: 844 });
  const options = { binding: true, voice: true, withStyles: true };
  await installMcp(page, { ...options, paired: true });
  const consent = () => page.evaluate(() => {
    (window as any).FBConfirm = async ({ message }: { message: string }) => {
      (window as any).promptText = message;
      return true;
    };
  });
  await consent();
  const panel = page.locator('#ai-voice-panel');
  await expect(page.locator('#ai-voice-bind')).toBeVisible();
  await page.locator('#ai-voice-read-status').check();
  await page.locator('#ai-voice-bind').click();
  expect(await page.evaluate(() => (window as any).promptText)).toContain('企业模型额度');
  await expect(panel).toContainText('本机已绑定');
  await expect(page.locator('#ai-voice-trial')).toBeHidden();
  await expect(page.locator('#ai-voice-read-status')).not.toBeChecked();
  const bound = await page.evaluate(() => (window as any).bound);
  await installMcp(page, { ...options, bound });
  await consent();
  await expect(panel).toContainText('可关闭网页');
  await expect(page.locator('#ai-voice-enterprise')).toBeHidden();
  expect(await page.evaluate(() => (window as any).pairingPosts)).toEqual([]);
  expect(await panel.evaluate(el => el.getBoundingClientRect().right)).toBeLessThanOrEqual(390);
  await panel.screenshot({ path: testInfo.outputPath('standalone-voice-390.png') });
  await page.locator('#ai-voice-forget').click();
  await expect(panel).toContainText('首次绑定');
  await expect(page.locator('#ai-voice-enterprise')).toBeVisible();
  expect(await page.evaluate(() => (window as any).pairingPosts)).toEqual([]);
  await page.locator('#ai-pairing-refresh').click();
  await expect(page.locator('#ai-pairing-code')).toHaveText('K7X9M2PQ4R');
});

for (const width of [390, 1280]) {
  test('AI-MCP local wake word enrolment and removal at ' + width, async ({ page }, testInfo) => {
    await page.setViewportSize({ width, height: 844 });
    const unexpected: string[] = [];
    await page.route('**/*', route => {
      unexpected.push(route.request().url());
      return route.abort();
    });
    const options = { binding: true, voice: true, bound: true, withStyles: true };
    const wake = page.locator('#ai-wake');
    const panel = page.locator('#ai-voice-panel');
    const input = page.locator('#ai-wake-word');
    const state = page.locator('#ai-wake-state');
    const learn = page.locator('#ai-wake-learn');
    const clear = page.locator('#ai-wake-clear');
    const dialog = page.getByRole('dialog');
    const commands = () => page.evaluate(() => (window as any).voiceCalls);
    const path = '/api/features/voice';
    const status = { path, command: 'status' };
    await installMcp(page, options);
    await expect(panel).toContainText('本机已绑定');
    await expect(wake).toBeHidden();
    expect(await commands()).toEqual([status]);
    await installMcp(page, { ...options, wake: true });
    for (const module of ['state-ui', 'utils']) {
      await page.addScriptTag({ path: resolve(root, 'web-src/js/' + module + '.js') });
    }
    await expect(wake).toBeVisible();
    await expect(input).toHaveValue('小蜜蜂');
    await expect(state).toContainText('未监听');
    await expect(wake).toContainText(/本地录放.*授权.*三次/);
    await expect(wake).toContainText(/不识别文字.*息屏.*按住说话.*不会自动上传/);
    await input.fill('蜜蜂');
    await learn.click();
    await expect(state).toContainText('3～6 个汉字');
    await expect(dialog).toHaveCount(0);
    const word = '你好小蜜蜂';
    await input.fill(word);
    await learn.click();
    await expect(dialog).toContainText(word);
    await expect(dialog).toContainText(/声学特征仅保存在设备.*息屏.*不自动上传/);
    await expect(clear).toBeDisabled();
    await dialog.getByRole('button', { name: '取消' }).click();
    expect(await commands()).toEqual([status]);
    await learn.click();
    await dialog.locator('#fb-confirm-ok').click();
    const start = { path, command: 'wakeLearn', word };
    await expect(state).toContainText(/录入中.*0\/3.*180 秒/);
    expect(await commands()).toEqual([status, start]);
    for (const section of [panel, wake]) {
      expect(await section.evaluate(el => el.scrollWidth <= el.clientWidth + 1 &&
        el.getBoundingClientRect().right <= innerWidth + 1)).toBeTruthy();
    }
    await panel.screenshot({ path: testInfo.outputPath('voice-wake-learning-' + width + '.png') });
    // Only the simulated device can finish training. A fresh tab load must read the saved word back.
    await page.evaluate(() => {
      const w = window as any;
      w.wake = { ...w.wake, state: 'listening', count: 3, enabled: true, remainingMs: 0 };
    });
    await page.locator('#ai-voice-refresh').click();
    await expect(state).toContainText(/已启用.*本机监听.*3\/3/);
    await input.fill('尚未保存');
    await page.evaluate(() => {
      const app = (window as any).deviceMcp;
      app.unloadDeviceMcpConfig();
      return app.loadDeviceMcpConfig();
    });
    await expect(input).toHaveValue(word);
    await expect(state).toContainText(/已启用.*本机监听.*3\/3/);
    await panel.screenshot({ path: testInfo.outputPath('voice-wake-saved-' + width + '.png') });
    const hands = page.locator('#ai-wake-handsfree');
    // Only a physical confirmation can enable hands-free. The browser may revoke it.
    await expect(hands).toBeHidden();
    await expect(hands).toBeDisabled();
    await expect(wake).toContainText(/触屏语音页.*按住确认键 2 秒/);
    await hands.dispatchEvent('click');
    await expect(dialog).toHaveCount(0);
    expect(await commands()).toEqual([status, start, status, status]);
    await page.evaluate(() => { (window as any).wake.handsFree = true; });
    await page.locator('#ai-voice-refresh').click();
    await expect(hands).toBeVisible();
    await expect(hands).toBeEnabled();
    await expect(hands).toHaveText('关闭免提');
    await expect(panel).toContainText('免提已开启');
    await panel.screenshot({ path: testInfo.outputPath('voice-hands-free-' + width + '.png') });
    await hands.click();
    await expect(hands).toBeHidden();
    await expect(hands).toBeDisabled();
    await expect(panel).toContainText('免提需在触屏确认');
    const updates = [status, { path, command: 'wakeHandsFree', enabled: '0' }];
    expect(await commands()).toEqual([status, start, status, status, ...updates]);
    await clear.click();
    await expect(dialog).toContainText(/停用.*清除声学特征.*不会解除语音绑定/);
    await dialog.getByRole('button', { name: '取消' }).click();
    expect(await commands()).toEqual([status, start, status, status, ...updates]);
    await clear.click();
    await dialog.locator('#fb-confirm-ok').click();
    await expect(state).toContainText(/未监听.*0\/3/);
    await page.locator('#ai-voice-refresh').click();
    await expect(input).toHaveValue('小蜜蜂');
    await expect(panel).toContainText('本机已绑定');
    expect(await commands()).toEqual([status, start, status, status, ...updates, { path, command: 'wakeClear' }, status]);
    expect(await page.evaluate(() => {
      const w = window as any;
      return [...w.pairingPosts, ...w.putCalls, ...w.generatedCalls, ...w.registerCalls, ...w.opened, ...w.bgCalls,
        ...Object.keys(localStorage), ...Object.keys(sessionStorage)];
    })).toEqual([]);
    expect(unexpected).toEqual([]);
  });
}

test('AI-MCP mobile voice consent only shares status for the selected trial', async ({ page }) => {
  await page.setViewportSize({ width: 390, height: 844 });
  await installMcp(page, { paired: true, voice: true, withStyles: true });
  await page.evaluate(() => {
    const w = window as any;
    w.trials = [];
    w.FBConfirm = async ({ message }: { message: string }) => { w.promptText = message; return true; };
    w.FastBeeAiMcpConnector.startVoiceTrial = async (_base: string, consent: boolean, read: boolean) => {
      w.trials.push({ consent, read });
      return true;
    };
  });
  const scope = page.locator('#ai-voice-read-status');
  const trial = page.locator('#ai-voice-trial');
  await expect(scope).toBeVisible();
  await expect(scope).not.toBeChecked();
  expect(await page.locator('#ai-voice-scope').evaluate(el => el.getBoundingClientRect().right)).toBeLessThanOrEqual(390);
  await scope.check();
  await trial.click();
  await expect(scope).not.toBeChecked();
  expect(await page.evaluate(() => (window as any).promptText)).toContain('MQTT');
  await trial.click();
  expect(await page.evaluate(() => (window as any).trials)).toEqual([
    { consent: true, read: true }, { consent: true, read: false }
  ]);
});

test('AI-MCP device tab loads and saves configuration without local AI active', async ({ page }) => {
  await installMcp(page, { active: false });
  await expect(page.locator('#ai-mcp-url')).toHaveValue(CLOUD);
  await expect(page.locator('#ai-pairing-code')).toHaveText('K7X9M2PQ4R');
  await expect(page.locator('#ai-provider-form')).toHaveCount(0);
  await expect(page.locator('#ai-message')).toHaveCount(0);
  await page.locator('#ai-custom-service > summary').click();
  await page.fill('#ai-mcp-url', 'https://mcp.example.cn');
  await page.click('#ai-save-mcp');
  await expect.poll(() => page.evaluate(() => (window as any).putCalls)).toEqual([
    { path: '/api/ai/mcp-config', body: { mcpBaseUrl: 'https://mcp.example.cn' } },
  ]);
  await expect(page.locator('#ai-config-status')).toContainText('已保存');
});

test('AI-MCP self-service pairing copies device ID and code without duplicate registration guidance', async ({ page }) => {
  await installMcp(page);
  await expect(page.locator('#ai-pairing-code')).toHaveText('K7X9M2PQ4R');
  await expect(page.locator('#ai-pairing-status')).toHaveText('');
  await expect(page.locator('#ai-open-online')).toBeEnabled();
  await expect(page.locator('#ai-pairing-expiry')).not.toHaveClass(/is-hidden/);
  await page.click('#ai-pairing-device-copy');
  await expect.poll(() => page.evaluate(() => (window as any).copied)).toBe('dev-auto');
  await page.click('#ai-pairing-copy');
  await expect.poll(() => page.evaluate(() => (window as any).copied)).toBe('K7X9M2PQ4R');
  await page.click('#ai-open-online');
  expect(await page.evaluate(() => (window as any).opened)).toEqual([
    'https://www.fastbee.cn/doc/ai-assistant.html?deviceId=dev-auto',
  ]);
  expect(await page.evaluate(() => (window as any).bgCalls)).toEqual([true]);
  const stored = await page.evaluate(() => [window.localStorage, window.sessionStorage]
    .flatMap((storage) => Object.keys(storage).map((key) => storage.getItem(key))).join('|'));
  expect(stored).not.toContain('K7X9M2PQ4R');
});

test('AI-MCP existing session refresh is single-flight and registers the resolved code', async ({ page }) => {
  await installMcp(page, { paired: true, selfService: true, deferredPairing: true });
  expect(await page.evaluate(() => (window as any).pairingPosts)).toHaveLength(0);
  await page.click('#ai-pairing-refresh');
  await page.click('#ai-pairing-refresh');
  expect(await page.evaluate(() => (window as any).pairingPosts)).toHaveLength(1);
  await page.evaluate(() => (window as any).pairingQueue.shift()({
    success: true, data: { code: 'MNPQ3579BD', expiresAt: 999999 },
  }));
  await expect(page.locator('#ai-pairing-code')).toHaveText('MNPQ3579BD');
  expect(await page.evaluate(() => (window as any).registerCalls)).toEqual(['MNPQ3579BD']);
});

test('AI-MCP disconnect during pairing permits a fresh code and rejects the stale response', async ({ page }) => {
  await installMcp(page, { paired: true, selfService: true, deferredPairing: true });
  await page.click('#ai-pairing-refresh');
  await page.click('#ai-mcp-disconnect');
  await page.click('#ai-pairing-refresh');
  expect(await page.evaluate(() => (window as any).pairingPosts)).toHaveLength(2);
  await page.evaluate(() => (window as any).pairingQueue[0]({
    success: true, data: { code: 'STALECODE1', expiresAt: 1 },
  }));
  await expect(page.locator('#ai-pairing-code')).toHaveText('—');
  await page.evaluate(() => (window as any).pairingQueue[1]({
    success: true, data: { code: 'K7X9M2PQ4R', expiresAt: 999999 },
  }));
  await expect(page.locator('#ai-pairing-code')).toHaveText('K7X9M2PQ4R');
});

test('AI-MCP self-service session restores automatically without OAuth tools', async ({ page }) => {
  await installMcp(page, { paired: true, selfService: true });
  await expect(page.locator('#ai-mcp-state')).toContainText('已配对');
  await expect(page.locator('#ai-open-online')).toBeEnabled();
  expect(await page.evaluate(() => typeof (window as any).FastBeeAiMcpTools)).toBe('undefined');
  expect(await page.evaluate(() => (window as any).connectorState.running)).toBe(true);
  await expect(page.locator('#ai-mcp-resume')).toHaveClass(/is-hidden/);
});

test('AI-MCP paired session only claims connected after heartbeat confirmation', async ({ page }) => {
  await installMcp(page, { paired: true, selfService: true });
  await expect(page.locator('#ai-mcp-state')).toContainText('已配对');
  await expect(page.locator('#ai-online-title')).toContainText('正在确认云端连接');
  await page.evaluate(() => {
    const w = window as any;
    w.connectorState.lastHeartbeatAt = Date.now();
    w.connectorState.lastHeartbeatError = '';
    window.dispatchEvent(new Event('fastbee:mcp-connector-status'));
  });
  await expect(page.locator('#ai-online-title')).toContainText('设备已连接，可以开始使用');
});

test('AI-MCP connected title expires when heartbeat freshness elapses', async ({ page }) => {
  // Keep the heartbeat and the refresh callback on the same clock, including the exact cutoff.
  const heartbeat = Date.UTC(2026, 0, 1);
  await page.clock.setFixedTime(new Date(heartbeat));
  await page.addInitScript(() => {
    const nativeSetInterval = window.setInterval;
    (window as any).__intervalDelays = [];
    (window as any).__intervalCallbacks = [];
    window.setInterval = ((callback: any, delay: number) => {
      (window as any).__intervalDelays.push(delay);
      (window as any).__intervalCallbacks.push(callback);
      return nativeSetInterval(callback, delay);
    }) as any;
  });
  await installMcp(page, { paired: true, selfService: true });
  await page.evaluate(() => {
    const w = window as any;
    w.connectorState.lastHeartbeatAt = Date.now();
    w.connectorState.lastHeartbeatError = '';
    window.dispatchEvent(new Event('fastbee:mcp-connector-status'));
  });
  await expect(page.locator('#ai-online-title')).toContainText('设备已连接，可以开始使用');
  await page.clock.setFixedTime(new Date(heartbeat + 90000));
  await page.evaluate(() => (window as any).__intervalCallbacks[0]());
  await expect(page.locator('#ai-online-title')).toContainText('设备已连接，可以开始使用');
  await page.clock.setFixedTime(new Date(heartbeat + 90001));
  await page.evaluate(() => (window as any).__intervalCallbacks[0]());
  await expect(page.locator('#ai-online-title')).toContainText('正在确认云端连接');
  expect(await page.evaluate(() => (window as any).__intervalDelays)).toEqual([30000]);
});

test('AI-MCP expired session uses a fresh device pairing instead of the expired bearer session', async ({ page }) => {
  await installMcp(page, { paired: true, selfService: true, expired: true });
  await expect(page.locator('#ai-pairing-code')).toHaveText('K7X9M2PQ4R');
  expect(await page.evaluate(() => (window as any).generatedCalls)).toEqual([
    { cloudBase: CLOUD, code: 'K7X9M2PQ4R' },
  ]);
  expect(await page.evaluate(() => (window as any).registerCalls)).toEqual([]);
});

test('AI-MCP service change blocks registration through the old cloud session', async ({ page }) => {
  await installMcp(page, { paired: true, selfService: true, configCloud: 'https://mcp.example.cn' });
  await expect(page.locator('#ai-mcp-state')).toContainText('已过期');
  await expect(page.locator('#ai-pairing-refresh')).toBeDisabled();
  await expect(page.locator('#ai-open-online')).toBeDisabled();
  expect(await page.evaluate(() => (window as any).registerCalls)).toEqual([]);
});

test('AI-MCP custom service expands automatically and legacy controls stay removed', async ({ page }) => {
  await installMcp(page, { cloud: 'https://mcp.example.cn' });
  await expect(page.locator('#ai-custom-service')).toHaveAttribute('open', '');
  await expect(page.locator('#ai-save-mcp')).toBeVisible();
  await expect(page.locator('#ai-open-online')).toBeDisabled();
  for (const id of ['#ai-advanced-pairing', '#ai-oauth-begin', '#ai-secret-submit',
    '#ai-mqtt-test', '#ai-maintenance-execute']) {
    await expect(page.locator(id)).toHaveCount(0);
  }
});

async function runCallbackNavigation(page: any, query: string) {
  await page.route(ORIGIN + '/**', (route: any) =>
    route.fulfill({ contentType: 'text/html', body: '<html><body></body></html>' }));
  await page.goto(ORIGIN + '/?' + query);
  await page.addScriptTag({ path: resolve(root, 'web-src/js/state.js') });
  return page.evaluate(async () => {
    const w = window as any;
    w.AppState.changePage = async (target: string) => {
      w.navigated = target;
      w.AppState.currentPage = target;
    };
    w.AppState.showConfigTab = (_page: string, tab: string) => { w.selectedTab = tab; };
    w.AppState._handleUrlParams();
    await w.AppState._applyUrlParams();
    return { page: w.navigated, tab: w.selectedTab, url: window.location.href };
  });
}

test('AI-MCP plain device deep link selects only the supported tab and clears its query', async ({ page }) => {
  const result = await runCallbackNavigation(page, 'page=device&tab=dev-mcp');
  expect(result).toEqual({ page: 'device', tab: 'dev-mcp', url: ORIGIN + '/' });
});

test('AI-MCP code metadata is scoped to the displayed grant; an expired or redeemed code cannot be copied', async ({ page }) => {
  const until = Date.now() + 280000;
  await installMcp(page, { until });
  const setGrant = (expires: number) => page.evaluate((expires) => {
    const w = window as any;
    Object.assign(w.connectorState, { pairingCodeStatus: 'REDEEMED', pairingCodeExpiresAt: expires });
    window.dispatchEvent(new Event('fastbee:mcp-connector-status'));
  }, expires);
  await setGrant(until - 60000);
  await expect(page.locator('#ai-pairing-code')).toHaveText('K7X9M2PQ4R');
  await setGrant(until);
  await expect(page.locator('#ai-pairing-code')).toHaveText('—');
  await expect(page.locator('#ai-pairing-copy')).toBeDisabled();
  await expect(page.locator('#ai-pairing-status')).toContainText('已使用');
});

test('AI-MCP a locally expired code is cleared without issuing a replacement', async ({ page }) => {
  const now = Date.now();
  await page.clock.setFixedTime(new Date(now));
  await installMcp(page, { until: now + 5000 });
  await expect(page.locator('#ai-pairing-code')).toHaveText('K7X9M2PQ4R');
  await page.clock.setFixedTime(new Date(now + 6000));
  await page.evaluate(() => window.dispatchEvent(new Event('fastbee:mcp-connector-status')));
  await expect(page.locator('#ai-pairing-code')).toHaveText('—');
  await expect(page.locator('#ai-pairing-copy')).toBeDisabled();
  await expect(page.locator('#ai-pairing-status')).toContainText('已过期');
  expect(await page.evaluate(() => (window as any).pairingPosts.length)).toBe(1);
});

test('AI-MCP an enterprise session cannot register a personal code', async ({ page }) => {
  await installMcp(page, { paired: true, selfService: false });
  await expect(page.locator('#ai-pairing-refresh')).toBeDisabled();
  await expect(page.locator('#ai-pairing-status')).toContainText('企业');
  expect(await page.evaluate(() => (window as any).pairingPosts)).toHaveLength(0);
});

test('AI-MCP onboarding callback opens the device MCP tab without exposing the handoff', async ({ page }) => {
  const handoff = 'a1b2c3d4e5f60718293a4b5c6d7e8f90';
  const result = await runCallbackNavigation(page, 'onboarding=' + handoff);
  expect(result.page).toBe('device');
  expect(result.tab).toBe('dev-mcp');
  expect(result.url).toContain('onboarding=' + handoff);
});

test('AI-MCP onboarding handoff posts exactly once to the configured HTTPS origin', async ({ page }) => {
  const handoffId = 'a1b2c3d4e5f60718293a4b5c6d7e8f90';
  await installMcp(page, { query: 'onboarding=' + handoffId });
  await expect(page.locator('#ai-pairing-code')).toHaveText('K7X9M2PQ4R');
  expect(page.url()).toBe(ORIGIN + '/');
  await page.click('#ai-open-online');
  expect(await page.evaluate(() => (window as any).handoffs)).toEqual([{
    message: { type: 'fastbee.device-ai.pairing.v1', handoffId, deviceId: 'dev-auto', code: 'K7X9M2PQ4R' },
    origin: 'https://www.fastbee.cn',
  }]);
  await page.click('#ai-open-online');
  expect(await page.evaluate(() => (window as any).handoffs)).toHaveLength(1);
});

test('AI-MCP onboarding handoff is not created for a non-HTTPS target', async ({ page }) => {
  const handoffId = 'a1b2c3d4e5f60718293a4b5c6d7e8f90';
  await installMcp(page, { query: 'onboarding=' + handoffId, onlineUrl: 'http://assistant.example.cn' });
  await expect(page.locator('#ai-pairing-code')).toHaveText('K7X9M2PQ4R');
  await page.click('#ai-open-online');
  expect(await page.evaluate(() => (window as any).handoffs)).toEqual([]);
});

test('AI-MCP legacy OAuth callback no longer routes to the MCP tab', async ({ page }) => {
  const result = await runCallbackNavigation(page, 'code=oauth-code&state=oauth-state');
  expect(result.page).toBeUndefined();
  expect(result.tab).toBeUndefined();
  expect(result.url).toContain('code=oauth-code');
  expect(result.url).toContain('state=oauth-state');
});

test('AI-MCP screen history deep links still clean their URL after navigation', async ({ page }) => {
  const result = await runCallbackNavigation(page, 'page=screen-panel&tab=history');
  expect(result.page).toBe('screen-panel');
  expect(result.url).toBe(ORIGIN + '/');
});

test('AI-MCP fragment retries its runtime when a previous script load failed', async ({ page }) => {
  await page.route(ORIGIN + '/**', (route: any) => route.fulfill({
    contentType: 'text/html', body: '<html><body><div id="device-page"><div id="device-mcp-container"></div></div></body></html>',
  }));
  await page.goto(ORIGIN + '/');
  await page.evaluate((html: string) => {
    const w = window as any;
    w.AppState = { registerModule: (_name: string, methods: any) => { w.deviceConfig = methods; } };
    w.PageLoader = {};
    document.getElementById('device-mcp-container')!.innerHTML = html;
  }, readFileSync(FRAGMENT, 'utf8'));
  await page.addScriptTag({ path: resolve(root, 'web-src/modules/runtime/device-config.js') });
  const result = await page.evaluate(async () => {
    const w = window as any;
    w.moduleCalls = [] as string[];
    w.loaded = 0;
    w.deviceConfig._deviceConfigActive = () => true;
    w.deviceConfig._loadModule = (name: string, callback: () => void) => {
      w.moduleCalls.push(name);
      w.deviceConfig.loadDeviceMcpConfig = () => { w.loaded += 1; return Promise.resolve(true); };
      callback();
    };
    await w.deviceConfig._loadDeviceMcpFragment();
    return { calls: w.moduleCalls, loaded: w.loaded };
  });
  expect(result).toEqual({ calls: ['device-mcp'], loaded: 1 });
});

test('AI-MCP leaving the device page clears pairing without legacy tool dependencies', async ({ page }) => {
  await installMcp(page, { paired: true, selfService: true });
  await page.click('#ai-pairing-refresh');
  await expect(page.locator('#ai-pairing-code')).toHaveText('K7X9M2PQ4R');
  await page.evaluate(() => (window as any).deviceMcp.unloadDeviceMcpConfig());
  await expect(page.locator('#ai-pairing-code')).toHaveText('—');
  expect(await page.evaluate(() => typeof (window as any).FastBeeAiMcpTools)).toBe('undefined');
  for (const id of ['#ai-maintenance-current-password', '#ai-maintenance-new-password', '#ai-secret-value']) {
    await expect(page.locator(id)).toHaveCount(0);
  }
});


test('AI-MCP self-service pairing hides the background toggle and shows automatic page-lifetime connection', async ({ page }) => {
  await installMcp(page, { paired: true, selfService: true, withStyles: true });
  await expect(page.locator('#ai-background-allow')).toBeHidden();
  await expect(page.locator('#ai-background-control')).toHaveClass(/fb-hidden/);
  await expect(page.locator('#ai-background-state')).toContainText('页面打开期间自动开启');
  expect(await page.evaluate(() => (window as any).bgCalls)).toEqual([]);
});

test('AI-MCP manual pairing offers explicit background persistence for the current session', async ({ page }) => {
  await installMcp(page, { paired: true, selfService: false });
  const toggle = page.locator('#ai-background-allow');
  await expect(toggle).toBeVisible();
  await expect(toggle).not.toBeChecked();
  await toggle.check();
  expect(await page.evaluate(() => (window as any).bgCalls)).toEqual([true]);
  await expect(page.locator('#ai-background-state')).toContainText('已允许');
  await toggle.uncheck();
  expect(await page.evaluate(() => (window as any).bgCalls)).toEqual([true, false]);
  await expect(page.locator('#ai-background-state')).toContainText('未允许');
});

test('AI-MCP heartbeat failure is shown as an error instead of perpetual confirmation', async ({ page }) => {
  await installMcp(page, { paired: true, selfService: true });
  await page.evaluate(() => {
    const w = window as any;
    w.connectorState.running = true;
    w.connectorState.lastHeartbeatError = 'CLOUD_UNREACHABLE';
    window.dispatchEvent(new Event('fastbee:mcp-connector-status'));
  });
  await expect(page.locator('#ai-online-title')).toContainText('云端连接异常');
  await expect(page.locator('#ai-online-guide')).toContainText('CLOUD_UNREACHABLE');
});
