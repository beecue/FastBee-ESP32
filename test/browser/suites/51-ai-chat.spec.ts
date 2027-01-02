import { test, expect } from '@playwright/test';
import { resolve } from 'node:path';
import { readFileSync } from 'node:fs';

const root = resolve(__dirname, '../../..');
const ORIGIN = 'http://ai-local.test';
const DEFAULT_ONLINE_URL = 'https://www.fastbee.cn/doc/ai-assistant.html';

async function install(page: any, active = true, mcpBaseUrl = '', options: any = {}) {
  const localCompiled = options.localCompiled !== false;
  const useCloudAssistant = options.useCloudAssistant === true;
  const onlineAssistantUrl = options.onlineAssistantUrl || DEFAULT_ONLINE_URL;
  await page.route(ORIGIN + '/**', (route: any) => route.fulfill({
    contentType: 'text/html', body: '<html><body><div id="content"></div></body></html>' }));
  await page.goto(ORIGIN + '/' + (options.query ? '?' + options.query : ''));
  await page.locator('#content').evaluate((el: HTMLElement, html: string) => { el.innerHTML = html; },
    readFileSync(resolve(root, 'web-src/pages/ai.html'), 'utf8'));
  await page.addStyleTag({ path: resolve(root, 'web-src/css/ai.css') });
  await page.evaluate(({ active, mcpBaseUrl, localCompiled, useCloudAssistant, onlineAssistantUrl }) => {
    const w = window as any;
    w.calls = [] as any[];
    w.jobs = 0;
    w.apiGet = async (path: string) => {
      w.calls.push({ method: 'GET', path });
      if (path === '/api/ai/config') return { success: true, data: {
        enabled: active, active, runtimeReason: active ? '' : 'user_disabled',
        baseUrl: 'https://api.deepseek.com', model: 'deepseek-chat', apiKeyConfigured: false, mcpBaseUrl,
        localCompiled, useCloudAssistant, onlineAssistantUrl } };
      if (path.startsWith('/api/ai/jobs/')) return { success: true, data: { jobId: 'job-1', state: w.holdJob ? 'running' : 'completed',
        text: '已生成配置草案，请确认执行', proposalId: 'proposal-1' } };
      throw new Error('unexpected GET ' + path);
    };
    w.apiPost = async (path: string, body: any) => {
      w.calls.push({ method: 'POST', path, body });
      if (path === '/api/ai/jobs') return { success: true, data: { jobId: 'job-1' } };
      if (path === '/api/ai/proposals/proposal-1/execute') return { success: true, data: {
        accepted: true, persisted: true, readback: true, observed: false, physicalConfirmed: false } };
      if (path.endsWith('/cancel')) return { success: true, data: { cancelRequested: true } };
      throw new Error('unexpected POST ' + path);
    };
    w.apiPostJson = async (path: string, body: any) => {
      w.calls.push({ method: 'JSON', path, body });
      if (path === '/api/ai/jobs') return { success: true, data: { jobId: 'job-1' } };
      if (path === '/api/ai/proposals/proposal-1/execute') return { success: true, data: {
        accepted: true, persisted: true, readback: true, observed: false, physicalConfirmed: false } };
      if (path.endsWith('/cancel')) return { success: true, data: { cancelRequested: true } };
      throw new Error('unexpected JSON POST ' + path);
    };
    w.apiPut = async (path: string, body: any) => {
      w.calls.push({ method: 'PUT', path, body });
      return { success: true, data: {} };
    };
    w.apiDelete = async (path: string) => { w.calls.push({ method: 'DELETE', path }); return { success: true, data: {} }; };
    w.AppState = { registerModule: (name: string, methods: any) => { w.ai = methods; } };
  }, { active, mcpBaseUrl, localCompiled, useCloudAssistant, onlineAssistantUrl });
  if (options.connector) {
    await page.evaluate(({ connector, opener }) => {
      const w = window as any;
      w.opened = [] as string[];
      w.bgCalls = [] as boolean[];
      w.handoffSent = [] as { message: any; origin: string }[];
      w.open = (url: string) => { w.opened.push(url); return null; };
      if (opener) {
        // 与真实浏览器一致：window.opener 可被页面赋 null 切断
        Object.defineProperty(window, 'opener', {
          configurable: true,
          writable: true,
          value: { postMessage: (message: any, origin: string) => { w.handoffSent.push({ message, origin }); } },
        });
      }
      w.ModuleLoader = { loadModule: (_name: string, callback: () => void) => callback() };
      const state = {
        paired: connector.paired === true,
        deviceId: connector.deviceId || null,
        cloudBase: connector.cloudBase || null,
        backgroundAllowed: false
      };
      w.FastBeeAiMcpConnector = {
        status: () => state,
        start: () => {},
        setBackgroundAllowed: (allowed: boolean) => {
          state.backgroundAllowed = allowed === true;
          w.bgCalls.push(state.backgroundAllowed);
          return true;
        },
        readGlobalRevision: async () => 'rev-1'
      };
      w.FastBeeAiMcpTools = {
        resume: async () => {}, configure: () => {}, cancel: () => {}, cancelAll: () => {},
        providerCatalog: () => ({ tools: [] })
      };
      w.FastBeeAiMcpDocuments = {};
    }, { connector: options.connector, opener: options.opener === true });
  }
  await page.addScriptTag({ path: resolve(root, 'web-src/modules/runtime/ai.js') });
  await page.evaluate(() => (window as any).ai.loadAiPage());
}

test('AI-LOCAL two tabs, independent provider/MCP config and no-MCP proposal flow', async ({ page }) => {
  await install(page);
  await expect(page.locator('[data-ai-tab="chat"]')).toBeVisible();
  await expect(page.locator('[data-ai-tab="config"]')).toBeVisible();
  await expect(page.locator('[data-ai-tab]')).toHaveCount(2);
  await expect(page.locator('#ai-document-upload')).toBeDisabled();
  await page.click('[data-ai-tab="config"]');
  await page.click('#ai-deepseek-preset');
  await page.click('#ai-save-provider');
  await page.click('#ai-save-mcp');
  const saves = await page.evaluate(() => (window as any).calls.filter((c: any) => c.method === 'PUT'));
  expect(saves[0].path).toBe('/api/ai/config');
  expect(saves[0].body.baseUrl).toBe('https://api.deepseek.com');
  expect(saves[1]).toEqual({ method: 'PUT', path: '/api/ai/mcp-config', body: { mcpBaseUrl: '' } });
  await page.click('[data-ai-tab="chat"]');
  await page.fill('#ai-message', '在 GPIO4 添加继电器');
  await page.click('#ai-send');
  await expect(page.locator('#ai-proposal')).toContainText('尚未写入设备');
  await page.click('#ai-confirm-proposal');
  await expect(page.locator('#ai-execution-result')).toContainText('已持久化');
  await expect(page.locator('#ai-execution-result')).toContainText('物理动作未确认');
  const apply = await page.evaluate(() => (window as any).calls.find((c: any) => c.path.includes('/execute')));
  expect(apply.body).toEqual({ confirmationText: '确认执行' });
});

test('AI-LOCAL disabled feature, loading errors and pagehide cleanup fail closed', async ({ page }) => {
  await install(page, false);
  await expect(page.locator('#ai-message')).toBeDisabled();
  await expect(page.locator('#ai-feature-hint')).toContainText('功能配置');
  await install(page, true);
  await page.evaluate(() => { (window as any).holdJob = true; });
  await page.fill('#ai-message', '问题');
  await page.click('#ai-send');
  await page.evaluate(() => window.dispatchEvent(new Event('pagehide')));
  const cancel = await page.evaluate(() => (window as any).calls.find((c: any) => c.path.endsWith('/cancel')));
  expect(cancel).toBeTruthy();
});

test('AI-LOCAL narrow layout and issue draft contain no secrets', async ({ page }) => {
  await page.setViewportSize({ width: 390, height: 844 });
  await install(page);
  await page.click('#ai-issue-draft');
  const draft = await page.locator('#ai-issue-preview').inputValue();
  expect(draft).toContain('runtimeReason');
  expect(draft).not.toContain('apiKey');
  expect(await page.evaluate(() => document.documentElement.scrollWidth <= window.innerWidth)).toBe(true);
});

test('AI-LOCAL default MCP URL is visible without automatic pairing or connection', async ({ page }) => {
  await install(page, true, 'https://ca.fastbee.cn');
  await expect(page.locator('#ai-mcp-url')).toHaveValue('https://ca.fastbee.cn');
  await page.click('[data-ai-tab="config"]');
  await expect(page.locator('#ai-mcp-url')).toHaveValue('https://ca.fastbee.cn');
  const calls = await page.evaluate(() => (window as any).calls);
  expect(calls.filter((call: any) => call.path === '/api/ai/mcp-config')).toHaveLength(0);
  expect(calls.filter((call: any) => call.path.includes('pair') || call.path.includes('connect'))).toHaveLength(0);
});


test('AI-LOCAL device rejection preserves the stable error code', async ({ page }) => {
  await install(page);
  await page.evaluate(() => {
    (window as any).apiPostJson = async () => Promise.reject({
      status: 400, data: { success: false, code: 400, error: 'AI_INVALID_REQUEST' }
    });
  });
  await page.fill('#ai-message', '触发设备拒绝');
  await page.click('#ai-send');
  await expect(page.locator('#ai-chat-status')).toHaveText('发送失败：AI_INVALID_REQUEST');
});

test('AI-LOCAL composer enforces the firmware UTF-8 byte limit before submit', async ({ page }) => {
  await install(page);
  await page.fill('#ai-message', '中'.repeat(667));
  await expect(page.locator('#ai-message-counter')).toHaveText('2001 / 2000 字节');
  await page.click('#ai-send');
  await expect(page.locator('#ai-chat-status')).toHaveText('发送失败：AI_MESSAGE_TOO_LARGE');
  const jobs = await page.evaluate(() => (window as any).calls.filter((call: any) => call.path === '/api/ai/jobs'));
  expect(jobs).toHaveLength(0);
});

test('AI-LOCAL empty prompts and repeated page load keep a single send binding', async ({ page }) => {
  await install(page);
  await expect(page.locator('.ai-empty')).toBeVisible();
  await expect(page.locator('[data-ai-prompt]')).toHaveCount(3);
  await page.locator('[data-ai-prompt]').first().click();
  await expect(page.locator('#ai-message')).toHaveValue('在 GPIO4 添加一个继电器');
  await page.locator('#ai-message').press('Enter');
  await page.evaluate(() => (window as any).ai.loadAiPage());
  await page.locator('#ai-message').fill('再次进入后只发送一次');
  await page.locator('#ai-message').press('Enter');
  const jobs = await page.evaluate(() => (window as any).calls.filter((call: any) => call.path === '/api/ai/jobs'));
  expect(jobs).toHaveLength(2);
});

test('AI-LOCAL composer respects IME, Shift+Enter and untrusted assistant text', async ({ page }) => {
  await install(page);
  await page.locator('#ai-message').fill('中文输入中');
  await page.locator('#ai-message').evaluate((el: HTMLTextAreaElement) => {
    el.dispatchEvent(new CompositionEvent('compositionstart', { data: '中' }));
    el.dispatchEvent(new KeyboardEvent('keydown', { key: 'Enter', bubbles: true, isComposing: true }));
  });
  expect(await page.evaluate(() => (window as any).calls.filter((call: any) => call.path === '/api/ai/jobs'))).toHaveLength(0);
  await page.locator('#ai-message').press('Shift+Enter');
  expect(await page.evaluate(() => (window as any).calls.filter((call: any) => call.path === '/api/ai/jobs'))).toHaveLength(0);
  await page.locator('#ai-message').evaluate((el: HTMLTextAreaElement) => {
    el.dispatchEvent(new CompositionEvent('compositionend', { data: '中' }));
  });
  await page.evaluate(() => { (window as any).holdJob = false; });
  await page.locator('#ai-message').press('Enter');
  expect(await page.evaluate(() => (window as any).calls.filter((call: any) => call.path === '/api/ai/jobs'))).toHaveLength(1);
  await expect(page.locator('#ai-messages img')).toHaveCount(0);
  await expect(page.locator('#ai-messages')).toContainText('已生成配置草案');
});

test('AI-LOCAL shell uses the available content width instead of a centered maximum', async ({ page }) => {
  await page.setViewportSize({ width: 1920, height: 900 });
  await install(page);
  const ratio = await page.locator('.ai-shell').evaluate((el: HTMLElement) =>
    el.getBoundingClientRect().width / document.documentElement.clientWidth);
  expect(ratio).toBeGreaterThan(0.75);
  await page.click('[data-ai-tab="config"]');
  const left = await page.locator('.settings-inner').evaluate((el: HTMLElement) =>
    el.getBoundingClientRect().left - document.getElementById('content').getBoundingClientRect().left);
  expect(left).toBeLessThan(40);
});

test('AI-LOCAL connection settings use bounded desktop columns and collapse without overflow', async ({ page }) => {
  await page.setViewportSize({ width: 1920, height: 900 });
  await install(page);
  await page.click('[data-ai-tab="config"]');
  const settings = await page.locator('.settings-inner').evaluate((el: HTMLElement) => getComputedStyle(el));
  expect(settings.display).toBe('grid');
  const provider = await page.locator('#ai-provider-form').boundingBox();
  const mcp = await page.locator('#ai-mcp-form').boundingBox();
  expect(provider.width).toBeGreaterThanOrEqual(360);
  expect(provider.width).toBeLessThanOrEqual(520);
  expect(mcp.width).toBeGreaterThanOrEqual(600);
  expect(mcp.x - provider.x - provider.width).toBeGreaterThanOrEqual(16);
  await page.setViewportSize({ width: 820, height: 900 });
  const narrowProvider = await page.locator('#ai-provider-form').boundingBox();
  const narrowMcp = await page.locator('#ai-mcp-form').boundingBox();
  expect(narrowMcp.y).toBeGreaterThanOrEqual(narrowProvider.y + narrowProvider.height);
  expect(await page.evaluate(() => document.documentElement.scrollWidth <= document.documentElement.clientWidth)).toBe(true);
});

test('AI-LOCAL online assistant card is centered and bounded on wide screens', async ({ page }) => {
  await page.setViewportSize({ width: 1920, height: 900 });
  await install(page, true, '', { useCloudAssistant: true });
  await page.addStyleTag({ content: '.ai-detail-card { width: fit-content; }' });
  await page.addStyleTag({ path: resolve(root, 'web-src/css/ai.css') });
  const card = await page.locator('#ai-online-card').boundingBox();
  const panel = await page.locator('#ai-chat-panel').boundingBox();
  expect(card.width).toBeGreaterThanOrEqual(560);
  expect(card.width).toBeLessThanOrEqual(760);
  expect(Math.abs((card.x + card.width / 2) - (panel.x + panel.width / 2))).toBeLessThanOrEqual(2);
});

test('AI-LOCAL workbench uses three cards with tools left and separated composer actions', async ({ page }) => {
  await page.setViewportSize({ width: 1440, height: 900 });
  await install(page);
  await expect(page.locator('.ai-workspace')).toBeVisible();
  await expect(page.locator('.ai-tool-dock')).toBeVisible();
  await expect(page.locator('#ai-document-search-row')).toBeVisible();
  await expect(page.locator('#ai-doc-query')).toBeVisible();
  const head = await page.locator('.ai-head').boundingBox();
  const main = await page.locator('.ai-chat-main').boundingBox();
  const dock = await page.locator('.ai-tool-dock').boundingBox();
  expect(head.y + head.height).toBeLessThanOrEqual(main.y);
  expect(dock.x + dock.width).toBeLessThanOrEqual(main.x);
  expect(Math.abs(dock.y - main.y)).toBeLessThanOrEqual(1);
  const message = await page.locator('#ai-message').boundingBox();
  const actions = await page.locator('.ai-input-actions').boundingBox();
  expect(message.height).toBeGreaterThanOrEqual(92);
  expect(actions.y - message.y - message.height).toBeGreaterThanOrEqual(10);
  const send = await page.locator('#ai-send').boundingBox();
  expect(send.width).toBeLessThan(180);
});

test('AI-LOCAL navigation keeps dashboard first without the retired AI workspace entry', async ({ page }) => {
  const pages = await page.evaluate((html: string) => {
    const document = new DOMParser().parseFromString(html, 'text/html');
    return [...document.querySelectorAll('.sidebar-menu .menu-item')]
      .map((element) => element.getAttribute('data-page'));
  }, readFileSync(resolve(root, 'web-src/index.html'), 'utf8'));
  expect(pages[0]).toBe('dashboard');
  expect(pages).not.toContain('ai');
});

test('AI-LOCAL login stays on dashboard regardless of the legacy feature flag', async ({ page }) => {
  async function boot(aiAssistant: boolean) {
    await page.route(ORIGIN + '/**', (route: any) => route.fulfill({
      contentType: 'text/html', body: '<html><body></body></html>' }));
    await page.goto(ORIGIN + '/');
    await page.evaluate(() => {
      const w = window as any;
      w.apiGetSilent = async () => ({ success: true, data: { memory: { heapFree: 0, psramTotal: 0 } } });
      w.AppState = { currentPage: 'dashboard', _pageNavSeq: 0 };
    });
    await page.addScriptTag({ path: resolve(root, 'web-src/js/state-session.js') });
    await page.evaluate((active) => {
      const state = (window as any).AppState;
      state._showAppPage = async () => true;
      state.applyFeatureMenuVisibility = async function() { this._featureActive = { aiAssistant: active }; };
      state.changePage = async function(page: string) { this.currentPage = page; };
      state._loadModule = function(_name: string, callback: () => void) { callback(); };
      state.bootDashboardPage = function() { this.dashboardBooted = true; };
    }, aiAssistant);
    return page.evaluate(async () => {
      const state = (window as any).AppState;
      await state._bootDashboardAfterAuth();
      return { currentPage: state.currentPage, dashboardBooted: state.dashboardBooted === true };
    });
  }

  expect(await boot(true)).toEqual({ currentPage: 'dashboard', dashboardBooted: true });
  expect(await boot(false)).toEqual({ currentPage: 'dashboard', dashboardBooted: true });
});

test('AI-LOCAL workbench stacks tools below the conversation on narrow screens', async ({ page }) => {
  await page.setViewportSize({ width: 390, height: 844 });
  await install(page);
  await expect(page.locator('.ai-tool-dock')).toBeVisible();
  await expect(page.locator('#ai-document-search-row')).toBeVisible();
  const main = await page.locator('.ai-chat-main').boundingBox();
  const dock = await page.locator('.ai-tool-dock').boundingBox();
  expect(dock.y).toBeGreaterThanOrEqual(main.y + main.height - 1);
  expect(await page.evaluate(() => document.documentElement.scrollWidth <= window.innerWidth)).toBe(true);
});

test('AI-LOCAL composer aligns horizontally with the conversation content', async ({ page }) => {
  await page.setViewportSize({ width: 1440, height: 900 });
  await install(page);
  const metrics = await page.evaluate(() => ({
    conversation: getComputedStyle(document.querySelector('.ai-conversation')).paddingLeft,
    composer: getComputedStyle(document.querySelector('.ai-composer')).paddingLeft,
    conversationRight: getComputedStyle(document.querySelector('.ai-conversation')).paddingRight,
    composerRight: getComputedStyle(document.querySelector('.ai-composer')).paddingRight,
  }));
  expect(metrics.composer).toBe(metrics.conversation);
  expect(metrics.composerRight).toBe(metrics.conversationRight);
});

test('AI-LOCAL new chat keeps empty-state prompt actions working', async ({ page }) => {
  await install(page);
  await page.click('#ai-new-chat');
  await page.locator('[data-ai-prompt]').first().click();
  await expect(page.locator('#ai-message')).toHaveValue('在 GPIO4 添加一个继电器');
});

test('AI-LOCAL desktop shell fits the application content viewport', async ({ page }) => {
  await page.setViewportSize({ width: 1440, height: 900 });
  await install(page);
  await page.addStyleTag({ path: resolve(root, 'web-src/css/main.css') });
  await page.locator('#content').evaluate((element: HTMLElement) => {
    element.classList.add('content');
    element.style.height = 'calc(100vh - 100px)';
    document.getElementById('ai-page').classList.add('active');
  });
  const metrics = await page.locator('#content').evaluate((element: HTMLElement) => ({
    clientHeight: element.clientHeight,
    scrollHeight: element.scrollHeight,
    shellHeight: document.querySelector('.ai-shell').getBoundingClientRect().height,
    contentHeight: element.getBoundingClientRect().height,
  }));
  expect(metrics.scrollHeight, JSON.stringify(metrics)).toBeLessThanOrEqual(metrics.clientHeight);
});


test('AI-LOCAL template entry is visible but disabled before MCP pairing', async ({ page }) => {
  await install(page);
  await expect(page.locator('#ai-template-library')).toBeVisible();
  await expect(page.locator('#ai-template-library')).toBeDisabled();
  await expect(page.locator('#ai-template-help')).toBeVisible();
  await page.locator('#ai-template-help').click();
  await expect(page.locator('#ai-template-help-text')).toBeVisible();
});

test('AI-LOCAL low-memory MCP-only device shows online entry but blocks opening until paired', async ({ page }) => {
  await install(page, true, 'https://ca.fastbee.cn', { localCompiled: false });
  await expect(page.locator('#ai-online-card')).toBeVisible();
  await expect(page.locator('#ai-open-online')).toBeDisabled();
  await expect(page.locator('#ai-online-guide')).toContainText('配对');
  await expect(page.locator('#ai-message')).toBeDisabled();
  await expect(page.locator('.ai-workspace')).toBeHidden();
  const opened = await page.evaluate(() => (window as any).opened || []);
  expect(opened).toHaveLength(0);
});

test('AI-LOCAL paired low-memory device opens online assistant with only deviceId after background grant', async ({ page }) => {
  await install(page, true, 'https://ca.fastbee.cn', {
    localCompiled: false,
    connector: { paired: true, deviceId: 'dev-123', cloudBase: 'https://ca.fastbee.cn' }
  });
  await expect(page.locator('#ai-online-card')).toBeVisible();
  await expect(page.locator('#ai-open-online')).toBeEnabled();
  await page.click('#ai-open-online');
  const opened = await page.evaluate(() => (window as any).opened);
  expect(opened).toEqual([DEFAULT_ONLINE_URL + '?deviceId=dev-123']);
  const bgCalls = await page.evaluate(() => (window as any).bgCalls);
  expect(bgCalls).toEqual([true]);
  await expect(page.locator('#ai-background-state')).toContainText('已允许');
});

test('AI-LOCAL custom MCP deployment without synced online page disables the entry fail closed', async ({ page }) => {
  await install(page, true, 'https://mcp.internal.example', {
    localCompiled: false,
    connector: { paired: true, deviceId: 'dev-9', cloudBase: 'https://mcp.internal.example' }
  });
  await expect(page.locator('#ai-open-online')).toBeDisabled();
  await expect(page.locator('#ai-online-guide')).toContainText('onlineAssistantUrl');
  await page.click('#ai-open-online', { force: true });
  const opened = await page.evaluate(() => (window as any).opened || []);
  expect(opened).toHaveLength(0);
});

// ─── Task 5：一次性自动配对交接的设备侧失败关闭 ───

const HANDOFF_ID = 'a1b2c3d4e5f60718293a4b5c6d7e8f90';

test('AI-LOCAL handoff query without a registered code never posts to the opener or opens a page', async ({ page }) => {
  await install(page, true, 'https://ca.fastbee.cn', {
    localCompiled: false,
    connector: { paired: true, deviceId: 'dev-123', cloudBase: 'https://ca.fastbee.cn' },
    query: 'onboarding=' + HANDOFF_ID,
    opener: true
  });
  // 交接 ID 读取后立即从设备 URL 清理
  expect(page.url()).toBe(ORIGIN + '/');
  await expect(page.locator('#ai-open-online')).toBeEnabled();
  // 按钮点击前不得隐式开启后台权限
  expect(await page.evaluate(() => (window as any).bgCalls)).toEqual([]);
  // 配对码未登记成功（本用例连接器不支持配对码）：点击不得投递也不得新开页面
  await page.click('#ai-open-online');
  await expect(page.locator('#ai-pairing-status')).toContainText('配对码');
  expect(await page.evaluate(() => (window as any).handoffSent)).toEqual([]);
  expect(await page.evaluate(() => (window as any).opened)).toEqual([]);
});

test('AI-LOCAL deployment mismatch disables the handoff even with a valid query and opener', async ({ page }) => {
  await install(page, true, 'https://mcp.internal.example', {
    localCompiled: false,
    connector: { paired: true, deviceId: 'dev-9', cloudBase: 'https://mcp.internal.example' },
    query: 'onboarding=' + HANDOFF_ID,
    opener: true
  });
  expect(page.url()).toBe(ORIGIN + '/');
  await expect(page.locator('#ai-open-online')).toBeDisabled();
  await page.click('#ai-open-online', { force: true });
  expect(await page.evaluate(() => (window as any).handoffSent)).toEqual([]);
  expect(await page.evaluate(() => (window as any).opened)).toEqual([]);
  expect(await page.evaluate(() => (window as any).bgCalls)).toEqual([]);
});

test('AI-LOCAL high-memory defaults to local chat; cloud toggle switches entry and back without restart', async ({ page }) => {
  await install(page, true, 'https://ca.fastbee.cn', { localCompiled: true });
  await expect(page.locator('#ai-message')).toBeEnabled();
  await expect(page.locator('#ai-online-card')).toBeHidden();
  await page.click('[data-ai-tab="config"]');
  await expect(page.locator('#ai-cloud-mode-row')).toBeVisible();
  await page.locator('#ai-cloud-mode').check();
  const modePut = await page.evaluate(() => (window as any).calls.find((c: any) => c.path === '/api/ai/assistant-mode'));
  expect(modePut).toEqual({ method: 'PUT', path: '/api/ai/assistant-mode', body: { useCloudAssistant: true } });
  await page.click('[data-ai-tab="chat"]');
  await expect(page.locator('#ai-message')).toBeDisabled();
  await expect(page.locator('#ai-online-card')).toBeVisible();
  await expect(page.locator('.ai-workspace')).toBeHidden();
  await expect(page.locator('.ai-local-state')).toContainText('云 AI 对话');
  // 云模式下直接本地 job 被拒绝：前端守卫不发起请求
  await page.locator('#ai-message').evaluate((el: HTMLTextAreaElement) => {
    el.disabled = false;
    el.value = '云模式下直接发送';
    el.dispatchEvent(new KeyboardEvent('keydown', { key: 'Enter', bubbles: true, keyCode: 13 }));
  });
  await expect(page.locator('#ai-chat-status')).toContainText('AI_CLOUD_ASSISTANT_SELECTED');
  const jobs = await page.evaluate(() => (window as any).calls.filter((c: any) => c.path === '/api/ai/jobs'));
  expect(jobs).toHaveLength(0);
  await expect(page.locator('#ai-base-url')).toHaveValue('https://api.deepseek.com');
  // 切回本地恢复对话窗口，模型配置保留
  await page.click('[data-ai-tab="config"]');
  await page.locator('#ai-cloud-mode').uncheck();
  const restorePut = await page.evaluate(() => (window as any).calls.filter((c: any) => c.path === '/api/ai/assistant-mode'));
  expect(restorePut).toEqual([
    { method: 'PUT', path: '/api/ai/assistant-mode', body: { useCloudAssistant: true } },
    { method: 'PUT', path: '/api/ai/assistant-mode', body: { useCloudAssistant: false } }
  ]);
  await page.click('[data-ai-tab="chat"]');
  await expect(page.locator('#ai-message')).toBeEnabled();
  await expect(page.locator('#ai-online-card')).toBeHidden();
  await expect(page.locator('.ai-workspace')).toBeVisible();
  await expect(page.locator('#ai-cloud-mode')).not.toBeChecked();
});

test('AI-LOCAL cloud mode toggle failure restores the checkbox fail closed', async ({ page }) => {
  await install(page, true, 'https://ca.fastbee.cn', { localCompiled: true });
  await page.click('[data-ai-tab="config"]');
  await page.evaluate(() => {
    (window as any).apiPut = async () => Promise.reject({
      status: 400, data: { success: false, code: 400, error: 'AI_INVALID_ASSISTANT_MODE' }
    });
  });
  await page.locator('#ai-cloud-mode').click();
  await expect(page.locator('#ai-config-status')).toContainText('AI_INVALID_ASSISTANT_MODE');
  await expect(page.locator('#ai-cloud-mode')).not.toBeChecked();
  await expect(page.locator('#ai-message')).toBeEnabled();
});

// ─── Task 2：设备端 AI 的产品包预览与下载 ───

const BUNDLE_DEVICE_INFO = {
  success: true,
  data: {
    deviceId: 'FBE001122334455',
    deviceName: '温湿度继电器',
    chip: { model: 'ESP32-S3', macAddress: '00:11:22:33:44:55' },
  },
};
const BUNDLE_SYSTEM_INFO = { success: true, data: { device: { firmwareVersion: '2.1.0' } } };
const BUNDLE_NETWORK_STATUS = { success: true, data: { deviceNetworkType: 0 } };
const BUNDLE_PERIPHERALS = {
  success: true,
  data: [
    { id: 'dht11', name: 'DHT11温湿度传感器', type: 38, enabled: true, pins: [10], params: {} },
    { id: 'relay1', name: '继电器 CH1', type: 12, enabled: true, pins: [8], params: { initialState: 0 } },
    { id: 'alarm_event', name: '报警事件', type: 60, enabled: true, pins: [], params: {} },
  ],
};
const BUNDLE_RULES = {
  success: true,
  data: [
    {
      id: 'exec_001', name: '温湿度采集上报', enabled: true,
      triggers: [{ triggerType: 5, triggerPeriphId: '', operatorType: 0, compareValue: '', intervalSec: 60 }],
      actions: [
        { targetPeriphId: 'dht11', actionType: 19, useReceivedValue: false,
          actionValue: '{"periphId":"dht11","sensorCategory":"dht11","scaleFactor":1,"offset":0,"decimalPlaces":1,"sensorLabel":"temperature","unit":"°C","dataField":"temperature"}' },
        { targetPeriphId: 'dht11', actionType: 19, useReceivedValue: false,
          actionValue: '{"periphId":"dht11","sensorCategory":"dht11","scaleFactor":1,"offset":0,"decimalPlaces":0,"sensorLabel":"humidity","unit":"%RH","dataField":"humidity"}' },
        { targetPeriphId: 'oled', actionType: 27, useReceivedValue: false, actionValue: 'T: ${dht11.temperature}' },
      ],
    },
    {
      id: 'platform_relay1', name: '平台控制 CH1', enabled: true,
      triggers: [{ triggerType: 0, triggerPeriphId: 'relay1', operatorType: 1, compareValue: '' }],
      actions: [{ targetPeriphId: 'relay1', actionType: 10, actionValue: '$value', useReceivedValue: false }],
    },
  ],
  total: 2,
};
const BUNDLE_PROTOCOL = {
  success: true,
  data: {
    mqtt: {
      enabled: true, deviceNum: '', clientId: 'S&FBE001122334455&1070&1',
      username: 'admin', password: '********', mqttSecret: '********', authCode: '********',
    },
    modbusRtu: { enabled: false, master: { tasks: [], devices: [] } },
  },
};

async function installBundle(page: any, options: any = {}) {
  await page.route(ORIGIN + '/**', (route: any) => route.fulfill({
    contentType: 'text/html', body: '<html><body><div id="content"></div></body></html>' }));
  await page.goto(ORIGIN + '/');
  await page.locator('#content').evaluate((el: HTMLElement, html: string) => { el.innerHTML = html; },
    readFileSync(resolve(root, 'web-src/pages/ai.html'), 'utf8'));
  await page.addStyleTag({ path: resolve(root, 'web-src/css/ai.css') });
  const fixtures = {
    revision: options.revision || 'rev-a',
    revisions: options.revisions || [],
    onlineUrl: DEFAULT_ONLINE_URL,
    deviceInfo: options.deviceInfo || BUNDLE_DEVICE_INFO,
    systemInfo: options.systemInfo || BUNDLE_SYSTEM_INFO,
    networkStatus: options.networkStatus || BUNDLE_NETWORK_STATUS,
    peripherals: options.empty ? { success: true, data: [] } : BUNDLE_PERIPHERALS,
    rules: options.empty ? { success: true, data: [], total: 0 } : BUNDLE_RULES,
    protocol: BUNDLE_PROTOCOL,
  };
  await page.evaluate((opts) => {
    const w = window as any;
    w.bundleFixtures = opts;
    w.calls = [] as any[];
    w.revision = opts.revision;
    w.revisions = opts.revisions.slice();
    w.deferredGets = {};
    w.apiGet = async (path: string, params?: any) => {
      w.calls.push({ method: 'GET', path, params });
      const defer = w.deferredGets[path];
      if (defer) return new Promise((resolveGet) => defer.push(resolveGet));
      if (path === '/api/ai/config') return { success: true, data: {
        enabled: true, active: true, runtimeReason: '',
        baseUrl: 'https://api.deepseek.com', model: 'deepseek-chat', apiKeyConfigured: true,
        mcpBaseUrl: 'https://ca.fastbee.cn', localCompiled: true, useCloudAssistant: false,
        onlineAssistantUrl: opts.onlineUrl } };
      if (path === '/api/mcp/capabilities') return { success: true,
        revision: w.revisions.length ? w.revisions.shift() : w.revision, sections: {}, limits: {} };
      if (path === '/api/device/info') return structuredClone(opts.deviceInfo);
      if (path === '/api/system/info') return structuredClone(opts.systemInfo);
      if (path === '/api/network/status') return structuredClone(opts.networkStatus);
      if (path === '/api/peripherals') return structuredClone(opts.peripherals);
      if (path === '/api/periph-exec') return structuredClone(opts.rules);
      if (path === '/api/protocol/config') return structuredClone(opts.protocol);
      throw new Error('unexpected GET ' + path);
    };
    w.apiPost = async (path: string, body: any) => {
      w.calls.push({ method: 'POST', path, body });
      throw new Error('unexpected POST ' + path);
    };
    w.apiPostJson = async (path: string, body: any) => {
      w.calls.push({ method: 'JSON', path, body });
      throw new Error('unexpected JSON POST ' + path);
    };
    w.apiPut = async (path: string, body: any) => {
      w.calls.push({ method: 'PUT', path, body });
      throw new Error('unexpected PUT ' + path);
    };
    w.apiDelete = async (path: string) => {
      w.calls.push({ method: 'DELETE', path });
      throw new Error('unexpected DELETE ' + path);
    };
    w.AppState = { registerModule: (_name: string, methods: any) => { w.ai = methods; } };
    w.ModuleLoader = { loadModule: (_name: string, callback: () => void) => callback() };
    w.bundleBlobs = [] as Blob[];
    w.anchorClicks = [] as any[];
    w.URL.createObjectURL = (blob: Blob) => { w.bundleBlobs.push(blob); return 'blob:bundle-mock'; };
    w.URL.revokeObjectURL = () => {};
    HTMLAnchorElement.prototype.click = function () {
      w.anchorClicks.push({ href: this.href, download: this.download });
    };
  }, fixtures);
  await page.addScriptTag({ path: resolve(root, 'web-src/modules/ai/product-bundle-export.js') });
  await page.addScriptTag({ path: resolve(root, 'web-src/modules/ai/product-bundle-panel.js') });
  await page.addScriptTag({ path: resolve(root, 'web-src/modules/runtime/ai.js') });
  await page.evaluate(() => (window as any).ai.loadAiPage());
}

async function lastDownloadedBundle(page: any) {
  return page.evaluate(async () => {
    const w = window as any;
    const blob = w.bundleBlobs[w.bundleBlobs.length - 1];
    return { text: await blob.text(), anchor: w.anchorClicks[w.anchorClicks.length - 1] };
  });
}

test('AI-BUNDLE entry previews summary warnings and guidance then downloads a sanitized bundle', async ({ page }) => {
  await installBundle(page);
  await page.click('#ai-product-bundle');
  await expect(page.locator('#ai-bundle-product-name')).toHaveValue('FastBee_温湿度继电器');
  await expect(page.locator('#ai-bundle-serial')).toContainText('FBE001122334455');
  await expect(page.locator('#ai-bundle-firmware')).toContainText('2.1');
  await expect(page.locator('#ai-bundle-models-count')).toContainText('4');
  await expect(page.locator('#ai-bundle-warnings')).toContainText('UNMAPPED_ACTION');
  await expect(page.locator('#ai-bundle-guidance')).toContainText('导入不等于上线');
  // 用户可修改产品名称后再下载
  await page.locator('#ai-bundle-product-name').evaluate((el: HTMLInputElement) => {
    el.value = '我的继电器产品';
    el.dispatchEvent(new Event('change', { bubbles: true }));
  });
  await page.click('#ai-bundle-download');
  await expect(page.locator('#ai-bundle-status')).toContainText('已下载');
  const downloaded = await lastDownloadedBundle(page);
  expect(downloaded.anchor.download).toBe('fastbee-product-bundle-FBE001122334455.json');
  expect(downloaded.text).not.toContain('********');
  expect(downloaded.text).not.toContain('password');
  expect(downloaded.text).not.toContain('warnings');
  const bundle = JSON.parse(downloaded.text);
  expect(bundle.product.productName).toBe('我的继电器产品');
  expect(bundle.product.networkMethod).toBe(1);
  expect(bundle.thingsModels.map((model: any) => model.identifier))
    .toEqual(['temperature', 'humidity', 'relay1', 'alarm_event']);
  expect(bundle.devices).toHaveLength(1);
  expect(bundle.devices[0].serialNumber).toBe('FBE001122334455');
  // firmware_version 来自真实系统信息（2.1.0 → 2.1），不是模板默认值
  expect(bundle.devices[0].firmware_version).toBe(2.1);
});

test('AI-BUNDLE collection uses only read-only GET requests and no developer mode', async ({ page }) => {
  await installBundle(page);
  await page.click('#ai-product-bundle');
  await expect(page.locator('#ai-bundle-download')).toBeEnabled();
  const calls = await page.evaluate(() => (window as any).calls);
  expect(calls.every((call: any) => call.method === 'GET')).toBe(true);
  const paths = calls.map((call: any) => call.path);
  for (const required of ['/api/device/info', '/api/system/info', '/api/network/status',
    '/api/peripherals', '/api/periph-exec', '/api/protocol/config']) {
    expect(paths).toContain(required);
  }
  // revision 前后各读一次
  expect(paths.filter((path: string) => path === '/api/mcp/capabilities')).toHaveLength(2);
});

test('AI-BUNDLE revision change during collection re-reads the configuration', async ({ page }) => {
  await installBundle(page, { revisions: ['rev-a', 'rev-b', 'rev-c', 'rev-c'] });
  await page.click('#ai-product-bundle');
  await expect(page.locator('#ai-bundle-revision')).toContainText('rev-c');
  const calls = await page.evaluate(() => (window as any).calls);
  // 第一轮 rev-a→rev-b 变化后整轮重读，第二轮 rev-c 稳定
  expect(calls.filter((call: any) => call.path === '/api/peripherals')).toHaveLength(2);
  expect(calls.filter((call: any) => call.path === '/api/mcp/capabilities')).toHaveLength(4);
  await expect(page.locator('#ai-bundle-download')).toBeEnabled();
});

test('AI-BUNDLE repeated revision changes fail closed without a preview', async ({ page }) => {
  await installBundle(page, { revisions: ['rev-a', 'rev-b', 'rev-c', 'rev-d'] });
  await page.click('#ai-product-bundle');
  await expect(page.locator('#ai-bundle-status')).toContainText('REVISION_CHANGED');
  await expect(page.locator('#ai-bundle-product-name')).toHaveCount(0);
  await expect(page.locator('#ai-bundle-download')).toHaveCount(0);
  const blobs = await page.evaluate(() => (window as any).bundleBlobs.length);
  expect(blobs).toBe(0);
});

test('AI-BUNDLE download refuses stale results when the device revision changed', async ({ page }) => {
  await installBundle(page);
  await page.click('#ai-product-bundle');
  await expect(page.locator('#ai-bundle-download')).toBeEnabled();
  await page.evaluate(() => { (window as any).revision = 'rev-b'; });
  await page.click('#ai-bundle-download');
  await expect(page.locator('#ai-bundle-status')).toContainText('REVISION_STALE');
  await expect(page.locator('#ai-bundle-status')).toContainText('重新生成');
  const blobs = await page.evaluate(() => (window as any).bundleBlobs.length);
  expect(blobs).toBe(0);
});

test('AI-BUNDLE page leave during collection discards the in-flight result', async ({ page }) => {
  await installBundle(page);
  await page.evaluate(() => { (window as any).deferredGets['/api/peripherals'] = []; });
  await page.click('#ai-product-bundle');
  await expect(page.locator('#ai-bundle-status')).toContainText('正在读取');
  await page.evaluate(() => window.dispatchEvent(new Event('pagehide')));
  await page.evaluate(() => {
    const w = window as any;
    w.deferredGets['/api/peripherals'].forEach((resolveGet: any) =>
      resolveGet(structuredClone(w.bundleFixtures.peripherals)));
  });
  await page.waitForTimeout(50);
  // 离页后预览被关闭，旧响应不得完成渲染或下载
  await expect(page.locator('#ai-bundle-product-name')).toHaveCount(0);
  await expect(page.locator('.ai-bundle-modal')).toHaveCount(0);
  const blobs = await page.evaluate(() => (window as any).bundleBlobs.length);
  expect(blobs).toBe(0);
});

test('AI-BUNDLE empty peripherals shows the notice and downloads a device-only bundle', async ({ page }) => {
  await installBundle(page, { empty: true });
  await page.click('#ai-product-bundle');
  await expect(page.locator('#ai-bundle-empty-note')).toContainText('没有外设');
  await expect(page.locator('#ai-bundle-models-count')).toContainText('0');
  await page.click('#ai-bundle-download');
  await expect(page.locator('#ai-bundle-status')).toContainText('已下载');
  const downloaded = await lastDownloadedBundle(page);
  const bundle = JSON.parse(downloaded.text);
  expect(bundle.thingsModels).toEqual([]);
  expect(bundle.devices).toHaveLength(1);
});

test('AI-BUNDLE edited JSON is validated and invalid edits block the download', async ({ page }) => {
  await installBundle(page);
  await page.click('#ai-product-bundle');
  await expect(page.locator('#ai-bundle-download')).toBeEnabled();
  await page.locator('#ai-bundle-json').fill('{bad json');
  await page.click('#ai-bundle-apply');
  await expect(page.locator('#ai-bundle-status')).toContainText('JSON_INVALID');
  await page.locator('#ai-bundle-json').fill(JSON.stringify({
    product: { productName: 'X', categoryId: null, deviceType: 1, protocolCode: 'ALINK_JSON',
      transport: 'EXTERNAL', networkMethod: 1, vertificateMethod: null, locationWay: null,
      firmwareType: null, remark: null },
    thingsModels: [], devices: [] }));
  await page.click('#ai-bundle-apply');
  await page.click('#ai-bundle-download');
  await expect(page.locator('#ai-bundle-status')).toContainText('DEVICE_COUNT_INVALID');
  const blobs = await page.evaluate(() => (window as any).bundleBlobs.length);
  expect(blobs).toBe(0);
});

test('AI-BUNDLE real ModuleLoader completes the lazy load and fires the open callback', async ({ page }) => {
  await page.route(ORIGIN + '/**', (route: any) => route.fulfill({
    contentType: 'text/html', body: '<html><body></body></html>' }));
  await page.route(ORIGIN + '/js/modules/product-bundle.js', (route: any) => route.fulfill({
    contentType: 'application/javascript',
    body: readFileSync(resolve(root, 'web-src/modules/ai/product-bundle-panel.js'), 'utf8') }));
  await page.goto(ORIGIN + '/');
  await page.addScriptTag({ path: resolve(root, 'web-src/js/module-loader.js') });
  const result = await page.evaluate(() => new Promise((resolveLoad) => {
    const w = window as any;
    // 与生产 state.js 一致：AppState.registerModule 委托 ModuleLoader 完成加载
    w.AppState = {
      registerModule: (name: string, methods: any) =>
        w.ModuleLoader.registerModule(name, methods, w.AppState),
    };
    w.ModuleLoader.loadModule('product-bundle', () => resolveLoad({
      loaded: w.ModuleLoader.isLoaded('product-bundle'),
      panelOpen: typeof w.FastBeeProductBundlePanel?.open === 'function',
      timeout: false,
    }));
    setTimeout(() => resolveLoad({ loaded: false, panelOpen: false, timeout: true }), 5000);
  }));
  expect(result).toEqual({ loaded: true, panelOpen: true, timeout: false });
});
