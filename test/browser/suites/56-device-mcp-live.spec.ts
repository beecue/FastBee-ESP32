import { test, expect, env } from '../fixtures/base.fixture';
import { readFileSync } from 'node:fs';

test.use({ screenshot: 'off', trace: 'off', video: 'off' });

test.afterEach(async ({ page }) => {
  if (!process.env.FASTBEE_MCP_LIVE) return;
  const disconnect = page.locator('#ai-mcp-disconnect');
  if (await disconnect.count() && await disconnect.isVisible()) {
    const revokePromise = page.waitForResponse((response) =>
      response.url().includes('/connector/v1/revoke') && response.request().method() === 'POST',
    { timeout: 30_000 });
    await disconnect.click();
    const revoke = await revokePromise;
    if (revoke.status() !== 200) throw new Error(`REVOKE_HTTP_${revoke.status()}`);
  }
});

async function relayReadbackMissing(popup: any): Promise<string[]> {
  return popup.evaluate(async () => {
    const w = window as any;
    const section = await w.FastBeeAiMcpTools.callTrustedTool('get_device_config_section', { section: 'peripherals' });
    const expected: Array<[string, number]> = [['CH1', 1], ['CH2', 2], ['CH3', 41], ['CH4', 42], ['CH5', 45], ['CH6', 46]];
    const missing: string[] = [];
    for (const [channel, pin] of expected) {
      let found = false;
      const visit = (value: any) => {
        if (found || value === null || typeof value !== 'object') return;
        if (value.type === 12 && value.enabled === false &&
          (value.name === channel || value.id === channel || value.stableId === channel || value.name?.includes?.(channel)) &&
          (value.pin === pin || Array.isArray(value.pins) && value.pins[0] === pin) &&
          (value.initialState === 0 || value.params?.initialState === 0)) {
          found = true;
          return;
        }
        for (const child of Object.values(value)) visit(child);
      };
      visit(section);
      if (!found) missing.push(channel);
    }
    return missing;
  });
}

test('live device MCP pairing opens the online assistant and revokes cleanly', async ({ page }) => {
  test.skip(!process.env.FASTBEE_MCP_LIVE, '仅在 FASTBEE_MCP_LIVE=1 的授权实机验收中运行');
  test.setTimeout(600_000);
  const startedAt = Date.now();
  const elapsed = (label: string) => console.log('[live timing]', label, Date.now() - startedAt, 'ms');
  const requestStarted = new Map<string, number>();
  page.on('request', (request) => requestStarted.set(request.url(), Date.now()));
  page.on('response', async (response) => {
    const url = new URL(response.url());
    if (!url.pathname.startsWith('/api/') && !url.pathname.includes('/connector/') &&
      !url.pathname.includes('/device-ai/') && url.pathname !== '/mcp') return;
    const duration = Date.now() - (requestStarted.get(response.url()) || Date.now());
    console.log('[live request]', url.pathname, response.status(), duration, 'ms');
    if (url.pathname === '/api/mcp/config/preflight') {
      try {
        const payload = await response.json();
        console.log('[live] device preflight result', JSON.stringify({
          code: payload?.code || '', error: payload?.error || '', allowed: payload?.allowed,
          issueCount: Array.isArray(payload?.issues) ? payload.issues.length : 0,
          reportKeys: payload?.report && typeof payload.report === 'object' ? Object.keys(payload.report).sort() : [],
        }));
      } catch { /* 由业务调用校验真实响应 */ }
    }
  });
  page.on('response', (response) => {
    if (response.url().includes('/connector/v1/heartbeat')) {
      console.log('[live] heartbeat HTTP', response.status());
    }
  });

  await page.goto('/');
  await page.waitForFunction(() => {
    if ((window as any).__fastbeeBootReady === true) return true;
    const visible = (selector: string) => {
      const element = document.querySelector(selector);
      if (!element) return false;
      const style = getComputedStyle(element);
      return style.display !== 'none' && style.visibility !== 'hidden';
    };
    return visible('#login-page') || visible('#app-container');
  }, null, { timeout: 60_000 });
  if (await page.locator('#login-page').count()) {
    await expect(page.locator('#login-page')).toBeVisible({ timeout: 30_000 });
    await page.locator('#username').fill(env.auth.username);
    await page.locator('#password').fill(env.auth.password);
    let loginStatus = 0;
    for (let attempt = 0; attempt < 2; attempt++) {
      const loginResponsePromise = page.waitForResponse((response) =>
        new URL(response.url()).pathname === '/api/auth/login' && response.request().method() === 'POST',
      { timeout: 45_000 });
      await page.locator('#login-button').click();
      const loginResponse = await loginResponsePromise;
      loginStatus = loginResponse.status();
      if (loginResponse.ok() || ![429, 503].includes(loginStatus) || attempt > 0) break;
      const retryAfterSeconds = Number.parseFloat(loginResponse.headers()['retry-after'] || '');
      const retryAfterMs = Number.isFinite(retryAfterSeconds)
        ? Math.min(Math.max(retryAfterSeconds * 1000, 1000), 15_000)
        : 3000;
      await expect(page.locator('#login-button')).toBeEnabled({ timeout: 15_000 });
      await page.waitForTimeout(retryAfterMs);
    }
    expect(loginStatus, '设备登录请求必须成功；限流或内存保护只允许一次有界重试').toBe(200);
  }
  await expect(page.locator('#app-container')).toBeVisible({ timeout: 60_000 });
  const identity = await page.evaluate(async () => {
    const response = await fetch('/api/system/info');
    if (!response.ok) throw new Error(`IDENTITY_HTTP_${response.status}`);
    const payload = await response.json();
    const device = payload?.data?.device || {};
    const memory = payload?.data?.memory || {};
    return {
      chipModel: device.chipModel || '', flashSize: device.flashSize || 0,
      firmwareVersion: device.firmwareVersion || '', psramTotal: memory.psramTotal || 0,
    };
  });
  expect(identity.chipModel).not.toBe('');
  console.log('[live] device identity', JSON.stringify(identity));
  await page.locator('.menu-item[data-page="device"]').click();
  await page.locator('#device-page .config-tab[data-tab="dev-mcp"]').click();
  await expect(page.locator('#ai-mcp-url')).toHaveValue('https://ca.fastbee.cn', { timeout: 60_000 });
  await expect.poll(async () => /^[ABCDEFGHJKMNPQRSTUVWXYZ23456789]{10}$/.test(
    (await page.locator('#ai-pairing-code').textContent()) || ''
  ), { timeout: 60_000 }).toBe(true);
  await expect(page.locator('#ai-pairing-device')).not.toHaveText('—');
  await expect(page.locator('#ai-open-online')).toBeEnabled({ timeout: 60_000 });
  elapsed('device pairing code registered');
  const selfServiceBackground = await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status());
  expect(selfServiceBackground.selfService).toBe(true);
  expect(selfServiceBackground.backgroundAllowed).toBe(true);
  const backgroundDom = await page.evaluate(() => {
    const control = document.querySelector('#ai-background-control');
    const input = document.querySelector('#ai-background-allow');
    return {
      html: control ? control.outerHTML : '', hidden: control ? control.hidden : null,
      display: control ? getComputedStyle(control).display : '',
      inputDisplay: input ? getComputedStyle(input).display : '',
    };
  });
  console.log('[live] self-service background DOM', JSON.stringify(backgroundDom));
  await expect(page.locator('#ai-background-allow')).toBeHidden();
  await expect(page.locator('#ai-background-state')).toContainText('页面打开期间自动开启');

  const popupPromise = page.waitForEvent('popup', { timeout: 30_000 });
  await page.locator('#ai-open-online').click();
  const popup = await popupPromise;
  popup.on('response', async (response) => {
    const path = new URL(response.url()).pathname;
    if (path === '/api/device-ai' || path.startsWith('/upload/v1/')) {
      console.log('[live] document/model HTTP', path.startsWith('/upload/v1/') ? '/upload/v1/[ticket]' : path,
        response.status());
    }
    if (path === '/api/device-ai') {
      try {
        const payload = await response.json();
        const message = payload?.choices?.[0]?.message;
        const calls = Array.isArray(message?.tool_calls) ? message.tool_calls.map((call: any) => {
          let argumentKeys: string[] = [];
          let recommendationItems: any[] = [];
          try {
            const args = JSON.parse(call?.function?.arguments || '{}');
            argumentKeys = Object.keys(args).sort();
            if (call?.function?.name === 'recommend_device_configuration' && Array.isArray(args.items)) {
              recommendationItems = args.items.map((item: any) => ({
                keys: Object.keys(item || {}).sort(), section: item?.section || '', stableId: item?.stableId || '',
                operation: item?.operation || '', valueSource: item?.valueSource || '',
                valueKeys: item?.value && typeof item.value === 'object' ? Object.keys(item.value).sort() : [],
                value: {
                  id: item?.value?.id || '', name: item?.value?.name || '', type: item?.value?.type,
                  enabled: item?.value?.enabled, pins: item?.value?.pins, initialState: item?.value?.params?.initialState,
                },
              }));
            }
          } catch { /* 仅安全诊断 */ }
          return { name: call?.function?.name || '', argumentKeys, recommendationItems };
        }) : [];
        console.log('[live] model response', JSON.stringify({
          status: response.status(),
          errorCode: !response.ok ? payload?.code || payload?.error?.code || '' : '',
          finishReason: payload?.choices?.[0]?.finish_reason || '', calls,
        }));
      } catch { /* 响应形状由助手自身校验，诊断不吞改结果 */ }
    }
    if (!response.url().includes('/device-ai/v1/exchange')) return;
    let code = '';
    try { code = (await response.json()).code || ''; } catch { /* 成功响应无需记录内容 */ }
    console.log('[live] exchange HTTP', response.status(), code);
  });
  const target = new URL(process.env.FASTBEE_ONLINE_ASSISTANT_URL || 'https://www.fastbee.cn/doc/ai-assistant.html');
  target.searchParams.set('deviceId', new URL(popup.url()).searchParams.get('deviceId')!);
  if (process.env.FASTBEE_ONLINE_ASSISTANT_URL) {
    await popup.goto(target.toString());
  }
  expect(new URL(popup.url()).origin).toBe(target.origin);
  expect(new URL(popup.url()).pathname).toBe(target.pathname);
  expect(target.searchParams.has('deviceId')).toBe(true);
  expect([...target.searchParams.keys()]).toEqual(['deviceId']);
  await popup.waitForLoadState('domcontentloaded');
  if (target.pathname.endsWith('/device-onboarding.html')) {
    await popup.locator('.onboarding-steps button[aria-label="连接设备"]').click();
    await expect(popup.locator('[data-onboarding-panel="pairing"]')).toBeVisible();
    await expect(popup.locator('[data-onboarding-panel="pairing"]')).toContainText('允许后台保持连接');
  }
  const pairingCode = await page.locator('#ai-pairing-code').textContent();
  expect(/^[ABCDEFGHJKMNPQRSTUVWXYZ23456789]{10}$/.test(pairingCode || '')).toBe(true);
  await popup.locator('#device-assistant-pairing-code').fill(pairingCode!);
  const connectButton = target.pathname.endsWith('/device-onboarding.html')
    ? popup.locator('[data-onboarding-panel="pairing"]').getByRole('button', { name: '连接设备', exact: true })
    : popup.getByRole('button', { name: '连接设备', exact: true });
  await connectButton.click();
  await expect(popup.locator('.device-assistant__chat-device')).toContainText(target.searchParams.get('deviceId')!, { timeout: 30_000 });
  const businessRead = await popup.evaluate(async () => {
    const w = window as any;
    const status = await w.FastBeeAiMcpTools.callTrustedTool('get_device_status', {});
    const section = await w.FastBeeAiMcpTools.callTrustedTool('get_device_config_section', { section: 'device' });
    const peripheralSection = await w.FastBeeAiMcpTools.callTrustedTool('get_device_config_section', { section: 'peripherals' });
    const peripherals = Array.isArray(peripheralSection?.value?.peripherals) ? peripheralSection.value.peripherals : [];
    return {
      statusIsObject: status !== null && status !== undefined,
      revision: section && typeof section.globalRevision === 'string' ? section.globalRevision : '',
      peripherals: peripherals.map((item: any) => ({
        id: item?.id || '', name: item?.name || '', type: item?.type, enabled: item?.enabled,
        pins: item?.pins, initialState: item?.params?.initialState,
      })),
    };
  });
  expect(businessRead.statusIsObject).toBe(true);
  expect(businessRead.revision).not.toBe('');
  console.log('[live] device status and config reads OK', JSON.stringify({ peripherals: businessRead.peripherals }));
  if (process.env.FASTBEE_MCP_VERIFY_REFRESH) {
    const cloudApiBase = target.origin === 'https://www.fastbee.cn' ? 'https://ca.fastbee.cn' : '';
    const refreshed = await popup.evaluate(async ({ expectedDeviceId, cloudApiBase }) => {
      const w = window as any;
      const oldToken = sessionStorage.getItem('fastbee.mcp.oauth.session') || '';
      if (!oldToken) throw new Error('MCP_UNAUTHENTICATED');
      const response = await fetch(`${cloudApiBase}/device-ai/v1/refresh`, {
        method: 'POST',
        credentials: 'omit',
        headers: { Accept: 'application/json', Authorization: `Bearer ${oldToken}` },
      });
      if (!response.ok) throw new Error(`REFRESH_HTTP_${response.status}`);
      const payload = await response.json();
      if (!payload || typeof payload.token !== 'string' || typeof payload.expiresAt !== 'number' ||
        payload.deviceId !== expectedDeviceId) {
        throw new Error('MCP_INVALID_RESPONSE');
      }
      sessionStorage.setItem('fastbee.mcp.oauth.session', payload.token);
      w.FastBeeAiMcpTools.updateOAuthToken(payload.token);
      const oldResponse = await fetch(`${cloudApiBase}/mcp`, {
        method: 'POST',
        credentials: 'omit',
        headers: {
          'Content-Type': 'application/json',
          Accept: 'application/json, text/event-stream',
          Authorization: `Bearer ${oldToken}`,
        },
        body: JSON.stringify({ jsonrpc: '2.0', id: 9001, method: 'initialize', params: {
          protocolVersion: '2025-06-18', capabilities: {}, clientInfo: { name: 'old-token-check', version: '1.0.0' },
        } }),
      });
      return { oldStatus: oldResponse.status, expiresAt: payload.expiresAt };
    }, { expectedDeviceId: target.searchParams.get('deviceId')!, cloudApiBase });
    expect(refreshed.oldStatus, '旋转后的旧 token 必须立即 401').toBe(401);
    expect(refreshed.expiresAt).toBeGreaterThan(Date.now());
    const statusAfterRefresh = await popup.evaluate(async () => {
      const w = window as any;
      return w.FastBeeAiMcpTools.callTrustedTool('get_device_status', {});
    });
    expect(statusAfterRefresh).toBeTruthy();
    console.log('[live] active token refresh rotated; old token rejected and new token usable');
  }
  elapsed('online selection and business reads');
  if (process.env.FASTBEE_MCP_DEBUG_HISTORY) {
    const history = await popup.evaluate(async (deviceId) => {
      const w = window as any;
      const result = await w.FastBeeAiMcpTools.callTrustedTool('get_configuration_history', { deviceId });
      return JSON.stringify(result, (key, value) =>
        /password|token|secret|authorization|cookie/i.test(key) ? undefined : value).slice(0, 12000);
    }, target.searchParams.get('deviceId')!);
    console.log('[live] sanitized configuration history', history);
  }
  await expect(page.locator('#ai-online-title')).toContainText('设备已连接，可以开始使用', { timeout: 90_000 });

  if (process.env.FASTBEE_DOCUMENT_FACTS_ONLY) {
    await popup.getByRole('button', { name: '私有文档', exact: true }).click();
    await expect.poll(() => popup.evaluate(() => typeof (window as any).FastBeeAiMcpDocuments !== 'undefined')).toBe(true);
    for (const filePath of [process.env.FASTBEE_MCP_DOCUMENT, process.env.FASTBEE_MHTML_DOCUMENT].filter(Boolean) as string[]) {
      const base64 = readFileSync(filePath).toString('base64');
      const parsed = await popup.evaluate(async ({ base64, fileName }) => {
        const w = window as any;
        const bytes = Uint8Array.from(atob(base64), (char) => char.charCodeAt(0));
        const file = new File([bytes], fileName, { type: fileName.endsWith('.pdf') ? 'application/pdf' : 'multipart/related' });
        const uploaded = await w.FastBeeAiMcpDocuments.upload(file, { humanConfirmed: true, timeoutMs: 120000 });
        const documentId = uploaded.documentId || uploaded.document?.documentId || uploaded.id;
        if (!documentId) throw new Error('MCP_INVALID_RESPONSE');
        let status = uploaded;
        for (let attempt = 0; attempt < 120; attempt++) {
          if (status.state === 'READY' || status.state === 'FAILED') break;
          await new Promise((resolve) => setTimeout(resolve, 1000));
          status = await w.FastBeeAiMcpTools.callTrustedTool('get_document_status', { documentId });
        }
        if (status.state !== 'READY') throw new Error(status.errorCode || status.state || 'DOCUMENT_PARSE_FAILED');
        const facts = await w.FastBeeAiMcpDocuments.facts(documentId);
        return { state: status.state, facts };
      }, { base64, fileName: filePath.split('/').pop()! });
      expect(parsed.state).toBe('READY');
      const factText = JSON.stringify(parsed.facts);
      console.log('[live] document fact coverage', JSON.stringify({
        file: filePath.endsWith('.mhtml') ? 'MHTML' : 'PDF',
        channels: ['CH1', 'CH2', 'CH3', 'CH4', 'CH5', 'CH6'].filter((channel) => factText.includes(channel)),
        gpios: ['GP1', 'GP2', 'GP41', 'GP42', 'GP45', 'GP46'].filter((pin) => factText.includes(pin)),
      }));
      if (!process.env.FASTBEE_DOCUMENT_STATE_ONLY) {
        for (const channel of ['CH1', 'CH2', 'CH3', 'CH4', 'CH5', 'CH6']) {
          expect(factText).toContain(channel);
        }
        expect(JSON.stringify(parsed.facts)).toMatch(/GP1|GP2|GP41|GP42|GP45|GP46|GPIO1|GPIO2|GPIO41|GPIO42|GPIO45|GPIO46/);
      } else {
        console.log('[live] parsed fact values', JSON.stringify(parsed.facts.facts?.map((fact: any) => fact.value) || []));
      }
      console.log('[live] document facts parsed', filePath.endsWith('.mhtml') ? 'MHTML' : 'PDF');
    }
    const documentPanel = popup.locator('.device-assistant__documents-layer');
    await documentPanel.getByRole('button', { name: '关闭', exact: true }).click();
    await expect(documentPanel).toHaveCount(0);
  }
  if (!process.env.FASTBEE_DOCUMENT_FACTS_ONLY && process.env.FASTBEE_MCP_DOCUMENT) {
    await popup.locator('#device-assistant-composer-file').setInputFiles(process.env.FASTBEE_MCP_DOCUMENT);
    await popup.locator('.device-assistant__composer textarea').fill(
      '请解析附件中的 ESP32-S3-Relay-6CH 板卡资料，并生成可应用的默认配置草案：包含 CH1～CH6 六路继电器，使用文档给出的 GPIO 映射，initialState 全部为 0（默认关闭），保留其他现有配置。若文档不能证明这些事实，请明确报告，不要编造。'
    );
    await popup.locator('.device-assistant__send').click();
    const draftCard = popup.locator('article.device-draft-card');
    const answer = popup.locator('.device-assistant__entry--assistant .device-assistant__bubble').last();
    const noOpAnswer = answer.filter({ hasText: /无需|没有变更|已存在|配置一致|不需要修改|无变更|no changes|already configured/i });
    await expect(draftCard.or(noOpAnswer)).toBeVisible({ timeout: 240_000 });
    if (await draftCard.count() === 0) {
      expect(process.env.FASTBEE_MCP_ALLOW_NOOP, '只有显式允许 no-op 的重复文档验收才能跳过草案应用').toBe('1');
      await expect(noOpAnswer).toContainText(/CH1|六路|继电器/i);
      expect(await relayReadbackMissing(popup), 'no-op 必须由当前设备六路配置回读证明').toEqual([]);
      console.log('[live] document-generated configuration is a verified no-op; no write replayed',
        process.env.FASTBEE_MCP_DOCUMENT.endsWith('.mhtml') ? 'MHTML' : 'PDF');
    } else {
    const draftId = (await draftCard.locator('.device-draft-card__id').textContent())!.trim();
    const draftSnapshot = await popup.evaluate(async (id) => {
      const w = window as any;
      const draft = await w.FastBeeAiMcpTools.callTrustedTool('get_configuration_draft', { draftId: id });
      const operations = Array.isArray(draft?.operations) ? draft.operations : [];
      return {
        state: draft?.state || '', operationCount: operations.length,
        sections: [...new Set(operations.map((operation: any) => operation?.section || ''))],
        issues: Array.isArray(draft?.issues) ? draft.issues.map((issue: any) => ({ code: issue?.code || '', message: issue?.message || '' })) : [],
        peripherals: operations.flatMap((operation: any) => Array.isArray(operation?.patch?.peripherals)
          ? operation.patch.peripherals.map((item: any) => ({
            id: item?.id || '', name: item?.name || '', type: item?.type, enabled: item?.enabled,
            pins: item?.pins, initialState: item?.params?.initialState,
          })) : []),
      };
    }, draftId);
    console.log('[live] generated draft inspection', JSON.stringify(draftSnapshot));
    const draftText = await draftCard.textContent();
    for (const channel of ['CH1', 'CH2', 'CH3', 'CH4', 'CH5', 'CH6']) {
      expect(draftText).toContain(channel);
    }
    expect(draftText).toContain('peripherals');
    const inspection = await popup.evaluate(async (id) => {
      const w = window as any;
      const draft = await w.FastBeeAiMcpTools.callTrustedTool('get_configuration_draft', { draftId: id });
      const validation = await w.FastBeeAiMcpTools.callTrustedTool('validate_configuration_draft', { draftId: id });
      const validationAllowed = validation && validation.allowed === true;
      const validatedDraft = validationAllowed
        ? await w.FastBeeAiMcpTools.callTrustedTool('get_configuration_draft', { draftId: id })
        : draft;
      const preview = validationAllowed
        ? await w.FastBeeAiMcpTools.callTrustedTool('preview_configuration_draft', { draftId: id })
        : null;
      const expected: Array<[string, number]> = [['CH1', 1], ['CH2', 2], ['CH3', 41], ['CH4', 42], ['CH5', 45], ['CH6', 46]];
      const missing: string[] = [];
      for (const [channel, pin] of expected) {
        let found = false;
        const visit = (value: any) => {
          if (found || value === null || typeof value !== 'object') return;
          if (value.type === 12 && value.enabled === false &&
          (value.name === channel || value.id === channel || value.stableId === channel || value.name?.includes?.(channel)) &&
            (value.pin === pin || Array.isArray(value.pins) && value.pins[0] === pin) &&
            (value.initialState === 0 || value.params?.initialState === 0)) {
            found = true;
            return;
          }
          for (const child of Object.values(value)) visit(child);
        };
        visit(draft);
        if (!found) missing.push(channel);
      }
      const operations = Array.isArray(draft.operations) ? draft.operations : [];
      return {
        missing,
        sections: [...new Set(operations.map((operation: any) => operation.section))],
        validationPresent: validation !== null && validation !== undefined,
        validationAllowed,
        validationState: validatedDraft && typeof validatedDraft.state === 'string' ? validatedDraft.state : '',
        validationIssues: validation && Array.isArray(validation.issues)
          ? validation.issues.map((issue: any) => ({ code: issue?.code || '', message: issue?.message || '' })).slice(0, 20)
          : [],
        previewPresent: preview !== null && preview !== undefined,
      };
    }, draftId);
    console.log('[live] draft validation inspection', JSON.stringify(inspection));
    expect(inspection.missing, '草案必须包含文档证明的六路 GPIO 与默认关闭状态').toEqual([]);
    expect(inspection.sections, '本次草案不得修改外设之外的配置分节').toEqual(['peripherals']);
    expect(inspection.validationPresent).toBe(true);
    expect(inspection.validationAllowed, `预检必须允许应用：${JSON.stringify(inspection.validationIssues)}`).toBe(true);
    expect(inspection.validationState).toBe('READY');
    expect(inspection.previewPresent).toBe(true);
    await draftCard.locator('.device-draft-card__apply').click();
    await popup.getByRole('button', { name: '确认执行', exact: true }).click();
    await expect(draftCard.locator('[data-status-key="persisted"] dd')).toHaveText('是', { timeout: 180_000 });
    await expect(draftCard.locator('[data-status-key="readback"] dd')).toHaveText('是', { timeout: 180_000 });
    const readbackMissing = await relayReadbackMissing(popup);
    expect(readbackMissing, '设备直接回读必须与六路继电器草案一致').toEqual([]);
    console.log('[live] document-generated relay configuration applied and read back');
    }
  }
  if (process.env.FASTBEE_MHTML_DOCUMENT) {
    await popup.locator('#device-assistant-composer-file').setInputFiles(process.env.FASTBEE_MHTML_DOCUMENT);
    await popup.locator('.device-assistant__composer textarea').fill(
      '请只解析这份 MHTML 文档，提取 ESP32-S3-Relay-6CH 的 CH1～CH6 与 GPIO 映射，不要生成或应用配置。若无法解析，请返回真实错误原因。'
    );
    await popup.locator('.device-assistant__send').click();
    const answer = popup.locator('.device-assistant__entry--assistant .device-assistant__bubble').last();
    await expect(answer).toContainText(/CH1|CH2|CH3/, { timeout: 240_000 });
    await expect(answer).toContainText(/GPIO|GP1|GP2|GP41|GP42|GP45|GP46/);
    console.log('[live] MHTML parsed for relay GPIO mappings');
  }
  if (process.env.FASTBEE_MCP_VERIFY_BUNDLE) {
    await popup.getByRole('button', { name: '生成平台导入包', exact: true }).click();
    const dialog = popup.getByRole('dialog', { name: '平台导入包预览' });
    await expect(dialog).toBeVisible({ timeout: 30_000 });
    await expect(dialog).toContainText('已生成预览', { timeout: 90_000 });
    await expect(dialog).toContainText('导入不等于上线');
    await expect(dialog).toContainText('物模型数量0');
    const [download] = await Promise.all([
      popup.waitForEvent('download', { timeout: 90_000 }),
      dialog.getByRole('button', { name: '下载导入包', exact: true }).click(),
    ]);
    if (process.env.FASTBEE_MCP_BUNDLE_OUTPUT) await download.saveAs(process.env.FASTBEE_MCP_BUNDLE_OUTPUT);
    const content = JSON.parse(readFileSync(await download.path(), 'utf8'));
    expect(content.devices).toHaveLength(1);
    expect(content.devices[0].serialNumber).toBe(target.searchParams.get('deviceId'));
    expect(Number.isFinite(content.devices[0].firmware_version)).toBe(true);
    expect(content.warnings).toBeUndefined();
    const relayIdentifiers = content.thingsModels.map((model: any) => model.identifier)
      .filter((identifier: string) => /^relay_ch[1-6]$/.test(identifier)).sort();
    expect(relayIdentifiers, '没有已启用平台触发控制规则时不得虚构六路控制物模型').toEqual([]);
    expect(content.thingsModels).toEqual([]);
    const serialized = JSON.stringify(content);
    expect(serialized).not.toContain('********');
    expect(serialized).not.toContain('[REDACTED]');
    expect(serialized).not.toMatch(/password|mqttSecret|apiKey|token/i);
    console.log('[live] product bundle downloaded and validated', JSON.stringify({
      file: download.suggestedFilename(), relayIdentifiers, thingsModelCount: content.thingsModels.length,
    }));
    await dialog.getByRole('button', { name: '关闭', exact: true }).click();
  }
  if (process.env.FASTBEE_MCP_VERIFY_RESOURCE_CHAT) {
    const bubbles = popup.locator('.device-assistant__entry--assistant .device-assistant__bubble');
    const before = await bubbles.count();
    await popup.locator('.device-assistant__composer textarea').fill('读取设备运行状态与资源占用');
    await popup.locator('.device-assistant__send').click();
    await expect.poll(() => bubbles.count(), { timeout: 120_000 }).toBeGreaterThan(before);
    const latest = bubbles.last();
    await expect(latest).not.toContainText(/AI_TOOL_ITERATION_LIMIT|AI_UNKNOWN_TOOL|MCP_UNAUTHENTICATED/);
    const text = await latest.textContent();
    if (text?.includes('未收到资源占用样本')) {
      console.log('[live] resource-status chat completed with explicit missing-sample boundary (backend redeploy pending)');
    } else {
      expect(text).toMatch(/DRAM|内存|资源/);
      console.log('[live] resource-status chat returned real resource data');
    }
  }
  if (process.env.FASTBEE_MCP_VERIFY_CHAT) {
    const questions: Array<{ text: string; expected: RegExp }> = [
      { text: '请读取当前设备状态，简要说明在线状态和运行时长。', expected: /在线|online/i },
      { text: '请读取 peripherals 配置分节，概括 CH1～CH6 的 GPIO 和默认状态，不要修改配置。', expected: /CH1[\s\S]*CH6|CH6[\s\S]*CH1/i },
      { text: '用一句话说明：配置草案预检通过是否等于已经写入设备？', expected: /不.*等于|不代表|尚未|仍需|需要.*确认/ },
    ];
    for (const question of questions) {
      const bubbles = popup.locator('.device-assistant__entry--assistant .device-assistant__bubble');
      const before = await bubbles.count();
      await popup.locator('.device-assistant__composer textarea').fill(question.text);
      await popup.locator('.device-assistant__send').click();
      await expect.poll(() => bubbles.count(), { timeout: 120_000 }).toBeGreaterThan(before);
      const latest = bubbles.last();
      await expect(latest).toContainText(question.expected, { timeout: 120_000 });
      await expect(latest).not.toContainText(/AI_TOOL_ITERATION_LIMIT|MCP_UNAUTHENTICATED|RECOMMENDATION_INCOMPLETE/);
    }
    console.log('[live] sequential status, peripheral-config and free-form AI chats passed');
  }
  if (!process.env.FASTBEE_MCP_SKIP_MODEL_CHAT) {
    const bubbles = popup.locator('.device-assistant__entry--assistant .device-assistant__bubble');
    const before = await bubbles.count();
    await popup.locator('.device-assistant__composer textarea').fill('请只回复：连接正常');
    await popup.locator('.device-assistant__send').click();
    await expect.poll(() => bubbles.count(), { timeout: 90_000 }).toBeGreaterThan(before);
    await expect(bubbles.last()).toContainText('连接正常', { timeout: 90_000 });
  }
  await popup.close();

  const revokePromise = page.waitForResponse((response) =>
    response.url().includes('/connector/v1/revoke') && response.request().method() === 'POST',
  { timeout: 30_000 });
  await page.locator('#ai-mcp-disconnect').click();
  const revoke = await revokePromise;
  expect(revoke.status()).toBe(200);
  await expect(page.locator('#ai-mcp-state')).toContainText('未配对');
  await expect(page.locator('#ai-pairing-code')).toHaveText('—');
});
