import { test, expect } from '@playwright/test';
import { resolve } from 'node:path';
import { readFileSync } from 'node:fs';

const root = resolve(__dirname, '../../..');
const ORIGIN = 'http://ai-local.test';

async function install(page: any, active = true, mcpBaseUrl = '') {
  await page.route(ORIGIN + '/**', (route: any) => route.fulfill({
    contentType: 'text/html', body: '<html><body><div id="content"></div></body></html>' }));
  await page.goto(ORIGIN + '/');
  await page.locator('#content').evaluate((el: HTMLElement, html: string) => { el.innerHTML = html; },
    readFileSync(resolve(root, 'web-src/pages/ai.html'), 'utf8'));
  await page.addStyleTag({ path: resolve(root, 'web-src/css/ai.css') });
  await page.evaluate(({ active, mcpBaseUrl }) => {
    const w = window as any;
    w.calls = [] as any[];
    w.jobs = 0;
    w.apiGet = async (path: string) => {
      w.calls.push({ method: 'GET', path });
      if (path === '/api/ai/config') return { success: true, data: {
        enabled: active, active, runtimeReason: active ? '' : 'user_disabled',
        baseUrl: 'https://api.deepseek.com', model: 'deepseek-chat', apiKeyConfigured: false, mcpBaseUrl } };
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
  }, { active, mcpBaseUrl });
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

test('AI-LOCAL navigation exposes AI assistant as the first menu entry', async ({ page }) => {
  const pages = await page.evaluate((html: string) => {
    const document = new DOMParser().parseFromString(html, 'text/html');
    return [...document.querySelectorAll('.sidebar-menu .menu-item')]
      .map((element) => element.getAttribute('data-page'));
  }, readFileSync(resolve(root, 'web-src/index.html'), 'utf8'));
  expect(pages[0]).toBe('ai');
});

test('AI-LOCAL login lands on AI only when the feature is active', async ({ page }) => {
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

  expect(await boot(true)).toEqual({ currentPage: 'ai', dashboardBooted: false });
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
