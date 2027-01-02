import { test, expect } from '@playwright/test';
import { resolve } from 'node:path';

/**
 * AI MCP 浏览器连接器离线套件（Task 3）。
 *
 * 不连接真实设备/云服务：device 同源 API 由 apiGet mock 承担，
 * 云端 /connector/v1/** 由 fetch mock 承担，验证配对、白名单任务执行、
 * 有界长轮询、续期上限与离页/离线停止行为。
 */

const root = resolve(__dirname, '../../..');
const CONNECTOR = resolve(root, 'web-src/modules/ai/ai-mcp-connector.js');
const GOVERNOR = resolve(root, 'web-src/js/request-governor.js');
const CLOUD = 'https://mcp.fastbee.test';
const ORIGIN = 'http://192.168.4.1';

const DEVICE_INFO = {
  success: true,
  data: {
    deviceId: 'FBE001122334455',
    deviceName: 'connector-test',
    chip: { model: 'ESP32-S3', macAddress: '00:11:22:33:44:55' },
  },
};
const SYSTEM_INFO = { success: true, data: { device: { firmwareVersion: '1.2.3' } } };
const CAPABILITIES = { success: true, data: { mqtt: true, modbus: true } };
const DEVICE_CONFIG = { success: true, data: { deviceName: 'connector-test', timezone: 'UTC+8' } };
// 与固件 /api/periph-exec/trigger-types 和 /api/periph-exec/events/static 契约同形状的执行目录
const TRIGGER_TYPES = {
  success: true,
  data: [
    { type: 0, name: '平台触发', description: 'IoT平台通过MQTT下发指令时触发' },
    { type: 1, name: '定时触发', description: '按指定时间间隔或每日时间点触发' },
    { type: 4, name: '事件触发', description: 'WiFi/MQTT/按键/数据/外设执行等事件触发' },
    { type: 5, name: '轮询触发', description: '本地数据源周期轮询条件评估触发' },
  ],
};
const STATIC_EVENTS = {
  success: true,
  data: [
    { id: 'wifi_connected', name: 'WiFi连接成功', category: 'WiFi', type: 1 },
    { id: 'system_boot', name: '系统启动', category: '系统', type: 70 },
  ],
};
// 与固件 /api/periph-exec/action-types 契约同形状的生产动作目录
const ACTION_TYPES = {
  success: true,
  data: {
    schemaVersion: 1,
    firmwareVersion: '1.2.3',
    actions: [
      { value: 0, name: 'ACTION_HIGH', requiresPeripheralTarget: true, targetTypes: [12, 16, 17],
        valueSchema: { kind: 'none', relaxedByReceivedValue: false, receivedValueAllowed: true } },
      { value: 4, name: 'ACTION_SET_PWM', requiresPeripheralTarget: true, targetTypes: [16, 17, 41],
        valueSchema: { kind: 'integer', min: 0, max: 65535, relaxedByReceivedValue: true, receivedValueAllowed: true } },
      { value: 6, name: 'ACTION_SYS_RESTART', requiresPeripheralTarget: false,
        valueSchema: { kind: 'none', relaxedByReceivedValue: false, receivedValueAllowed: true } },
      { value: 10, name: 'ACTION_CALL_PERIPHERAL', requiresPeripheralTarget: true,
        valueSchema: { kind: 'nonempty-text', relaxedByReceivedValue: false, receivedValueAllowed: true } },
    ],
  },
};
// 与固件 /api/periph-exec/controls 契约同形状的控制目录（分组原始行）
const CONTROLS = {
  success: true,
  data: {
    gpio: [{ id: 'rule_1', name: '规则1', actionType: 0, enabled: true, actionCount: 1,
      targetPeriphId: 'do1', targets: [{ id: 'do1' }], hasSystemAction: false, hasSetMode: false, pollTaskIndex: [] }],
    modbus: [], system: [], script: [], sensor: [], other: [],
  },
};
// 与固件 /api/mcp/config/snapshot 契约同形状的全局 revision
const MCP_SNAPSHOT = { success: true, revision: 'rev-a', sections: {} };

// 与固件 /api/peripherals/types 契约同形状的外设类型目录
const PERIPHERAL_TYPES = {
  success: true,
  profile: { name: 'ESP32-S3', max: 16, used: 0, remaining: 16 },
  hardware: { chip: 'ESP32-S3', maxGpio: 48, inputPins: [4], outputPins: [15, 16], adcPins: [], dacPins: [], touchPins: [], reservedPins: [26] },
  data: {
    gpio: [{ value: 12, name: 'Digital Output', pinCount: 1, implemented: true, configurable: true, pinRoles: ['GPIO'], operations: [] }],
  },
};

async function setup(page: any) {
  await page.clock.install();
  // 以固定设备 Origin 提供空页面，使 window.location.origin 与配对绑定一致
  await page.route(ORIGIN + '/**', (route: any) =>
    route.fulfill({ contentType: 'text/html', body: '<html><body></body></html>' }));
  await page.goto(ORIGIN + '/');
  await page.addScriptTag({ path: CONNECTOR });
  await page.evaluate(() => {
    const w = window as any;
    w.sessionStorage.clear();
    w.apiCalls = [] as string[];
    w.apiPostCalls = [] as { path: string; body: any }[];
    w.cloudCalls = [] as { path: string; body: any; auth: string | null }[];
    w.pendingPolls = [] as ((jobs: any[]) => void)[];
    w.pairResponse = {
      status: 200,
      body: {
        connectorToken: 'tok-1',
        tokenExpiresAt: Date.now() + 15 * 60_000,
        sessionExpiresAt: Date.now() + 8 * 3600_000,
        deviceId: 'FBE001122334455',
      },
    };
    w.apiGet = async (path: string) => {
      w.apiCalls.push(path);
      if (path === '/api/device/info') return structuredClone((window as any).DEVICE_INFO);
      if (path.startsWith('/api/system/info')) return structuredClone((window as any).SYSTEM_INFO);
      if (path === '/api/system/capabilities') return structuredClone((window as any).CAPABILITIES);
      if (path === '/api/features/status') return { success: true, data: {
        summary: { total: 1 }, features: [{ key: 'deviceControl', userEnabled: false, active: false }],
      } };
      if (path === '/api/peripherals/types') {
        if ((window as any).typesFail) throw new Error('types endpoint down');
        return structuredClone((window as any).PERIPHERAL_TYPES);
      }
      if (path === '/api/peripherals/config') {
        return { peripherals: [{ id: 'dht11_1', name: '温湿度', type: 21, enabled: true, pins: [10], params: {} }] };
      }
      if (path === '/api/periph-exec') {
        return { success: true, data: [{ id: 'sample_dht11_1', name: '温湿度采集', enabled: true,
          triggerCount: 1, actionCount: 1, triggerSummary: 1, actionSummary: 19 }] };
      }
      if (path === '/api/periph-exec?id=sample_dht11_1') {
        return { success: true, data: { id: 'sample_dht11_1', name: '温湿度采集', enabled: true,
          triggers: [{ triggerType: 1, interval: 10, lastTriggerTime: 123, triggerCount: 4,
            triggerPeriphName: '温湿度' }],
          actions: [{ actionType: 19, targetPeriphId: 'dht11_1', actionValue: '{}',
            targetPeriphName: '温湿度', targetPeriphType: 44 }] } };
      }
      if (path.startsWith('/api/peripherals/read?id=')) {
        return { success: true, data: { id: decodeURIComponent(path.slice(path.indexOf('=') + 1)),
          type: 38, value: 0, unit: '°C', sampledAtMs: 123456, quality: 'good' } };
      }
      if (path === '/api/periph-exec/trigger-types') {
        if ((window as any).execCatalogFail) throw new Error('exec catalog down');
        return structuredClone((window as any).TRIGGER_TYPES);
      }
      if (path === '/api/periph-exec/events/static') {
        if ((window as any).execCatalogFail) throw new Error('exec catalog down');
        return structuredClone((window as any).STATIC_EVENTS);
      }
      if (path === '/api/periph-exec/action-types') {
        if ((window as any).execCatalogFail) throw new Error('exec catalog down');
        return structuredClone((window as any).ACTION_TYPES);
      }
      if (path.startsWith('/api/periph-exec/controls')) {
        if ((window as any).execCatalogFail) throw new Error('exec catalog down');
        return structuredClone((window as any).CONTROLS);
      }
      if (path.startsWith('/api/mcp/config/snapshot')) {
        const w = window as any;
        if (w.snapshotFailures > 0) {
          w.snapshotFailures -= 1;
          throw { status: 503, data: { success: false, error: 'temporarily unavailable' }, retryAfterMs: 1000 };
        }
        return structuredClone(w.MCP_SNAPSHOT);
      }
      if (path === '/api/mcp/config/operations/op-browser') {
        return { success: true, operationId: 'op-browser', state: 'APPLYING', steps: [
          { section: 'features', state: 'PENDING', accepted: false, persisted: false, readback: false },
        ] };
      }
      if (path === '/api/system/metrics') return { success: true, data: {
        memory: { freeHeap: 123456, maxAlloc: 65536, psramFree: 789012 }, taskStackMinFree: 8192 } };
      if (path === '/api/mqtt/status') return { success: true, data: { state: 'CONNECTED', connected: true } };
      if (path === '/api/modbus/status') return { success: true, data: { state: 'DISCONNECTED', connected: false } };
      if (path.startsWith('/api/mcp/capabilities')) {
        if ((window as any).revisionFail) throw new Error('revision down');
        if (w.reviewMetadata) return structuredClone(w.reviewMetadata);
        return { success: true, revision: 'rev-heartbeat', sections: {}, developerModeEnabled: (window as any).devMode,
          limits: { maxOperations: 8, maxApplyBodyBytes: 32768, maxSnapshotResultBytes: 49152 } };
      }
      if (path === '/api/device/config') return structuredClone((window as any).DEVICE_CONFIG);
      throw new Error('unexpected device api: ' + path);
    };
    w.apiPost = async (path: string, body: any) => {
      w.apiPostCalls.push({ path, body });
      if (path.startsWith('/api/mcp/secrets/')) return { success: true, data: { consumed: true } };
      if (path === '/api/mcp/config/apply') {
        if (w.applyResponses?.length) return w.applyResponses.shift();
        return { success: true, operationId: 'op-browser', state: 'SUCCEEDED', steps: [
          { section: 'features', state: 'SUCCEEDED', accepted: true, persisted: true, readback: true },
        ] };
      }
      if (path === '/api/mcp/config/preflight') return { success: true, allowed: true, persisted: false };
      if (path === '/api/mcp/config/readback') {
        if (w.readbackDisconnect) throw new TypeError('network down');
        return { success: true, operationId: 'op-browser', state: 'SUCCEEDED', steps: [
          { section: 'features', state: 'SUCCEEDED', accepted: true, persisted: true, readback: true },
        ] };
      }
      if (path === '/api/mcp/config/rollback') {
        if (w.rollbackResponses?.length) return w.rollbackResponses.shift();
        return { success: true, operationId: 'op-browser', state: 'ROLLED_BACK', steps: [
          { section: 'features', state: 'SUCCEEDED', accepted: true, persisted: true, readback: true },
        ] };
      }
      throw new Error('unexpected device write api: ' + path);
    };
    w.apiPostJson = async (path: string, body: any) => w.apiPost(path, body);
    w.fetch = (url: string, opts: any = {}) => {
      const u = new URL(url, window.location.origin);
      if (u.pathname === '/api/peripherals/config') {
        w.apiCalls.push(u.pathname);
        return Promise.resolve({ status: 200, ok: true, json: async () => ({
          peripherals: [{ id: 'dht11_1', name: '温湿度', type: 21, enabled: true, pins: [10], params: {} }],
        }) });
      }
      const body = opts.body ? JSON.parse(opts.body) : {};
      w.cloudCalls.push({ path: u.pathname, body, auth: opts.headers?.Authorization ?? null, keepalive: !!opts.keepalive });
      const respond = (status: number, payload: any) =>
        Promise.resolve({ status, ok: status >= 200 && status < 300, json: async () => payload });
      if (u.pathname === '/connector/v1/pair') return respond(w.pairResponse.status, w.pairResponse.body);
      if (u.pathname === '/connector/v1/device-pair') return respond(w.pairResponse.status, w.pairResponse.body);
      if (u.pathname === '/connector/v1/device-pairing-code') {
        if (w.registerPairingCodeResponse) {
          return respond(w.registerPairingCodeResponse.status, w.registerPairingCodeResponse.body);
        }
        return respond(200, { registered: true, expiresAt: Date.now() + 5 * 60_000 });
      }
      if (u.pathname === '/connector/v1/token/refresh') {
        if (w.refreshInvalidExpiryOnce) {
          w.refreshInvalidExpiryOnce = false;
          return respond(200, { connectorToken: 'tok-invalid', tokenExpiresAt: Date.now() - 1,
            sessionExpiresAt: w.pairResponse.body.sessionExpiresAt });
        }
        if (w.refreshOutage) return respond(503, { code: 'UNAVAILABLE' });
        return respond(200, {
          connectorToken: 'tok-2',
          tokenExpiresAt: Date.now() + 15 * 60_000,
          sessionExpiresAt: w.pairResponse.body.sessionExpiresAt,
        });
      }
      if (u.pathname === '/connector/v1/heartbeat') return respond(200, w.heartbeatReply || { serverTime: Date.now() });
      if (u.pathname === '/connector/v1/revoke') return respond(200, { revoked: true });
      if (u.pathname === '/connector/v1/jobs/poll') {
        if (w.pollMode === '401') return respond(401, { code: 'SESSION_REVOKED' });
        if (w.pollMode === 'error') return Promise.reject(new TypeError('network down'));
        return new Promise((_resolve, reject) => {
          w.pendingPolls.push((jobs: any[]) => {
            if (!jobs && w.pollMode === '401') return _resolve({ status: 401, ok: false, json: async () => ({ code: 'SESSION_REVOKED' }) });
            if (!jobs && w.pollMode === 'error') return reject(new TypeError('network down'));
            return _resolve({ status: 200, ok: true, json: async () => ({ jobs: jobs || [], serverTime: Date.now(), waitMs: Math.min(body.waitMs ?? 0, 20000) }) });
          });
          opts.signal?.addEventListener('abort', () => reject(new DOMException('aborted', 'AbortError')));
        });
      }
      if (u.pathname.endsWith('/result')) return respond(200, { recorded: true, duplicate: false, status: body.status });
      return respond(404, { code: 'NOT_FOUND' });
    };
  },);
  await page.evaluate((fixtures: any) => {
    const w = window as any;
    w.DEVICE_INFO = fixtures.DEVICE_INFO;
    w.SYSTEM_INFO = fixtures.SYSTEM_INFO;
    w.CAPABILITIES = fixtures.CAPABILITIES;
    w.DEVICE_CONFIG = fixtures.DEVICE_CONFIG;
    w.PERIPHERAL_TYPES = fixtures.PERIPHERAL_TYPES;
    w.TRIGGER_TYPES = fixtures.TRIGGER_TYPES;
    w.STATIC_EVENTS = fixtures.STATIC_EVENTS;
    w.ACTION_TYPES = fixtures.ACTION_TYPES;
    w.CONTROLS = fixtures.CONTROLS;
    w.MCP_SNAPSHOT = fixtures.MCP_SNAPSHOT;
  }, { DEVICE_INFO, SYSTEM_INFO, CAPABILITIES, DEVICE_CONFIG, PERIPHERAL_TYPES, TRIGGER_TYPES, STATIC_EVENTS,
    ACTION_TYPES, CONTROLS, MCP_SNAPSHOT });
}

const LICENSE_CODE = 'FBMCP2.' + 'A'.repeat(43);

async function pair(page: any) {
  const result = await page.evaluate(async ({ cloud, licenseCode }) => {
    return await (window as any).FastBeeAiMcpConnector.pair(cloud, 'ABCD234567', licenseCode);
  }, { cloud: CLOUD, licenseCode: LICENSE_CODE });
  expect(result.ok).toBe(true);
}

test('pair sends the company license code without persisting it or exposing tokens in URLs', async ({ page }) => {
  await setup(page);
  await pair(page);
  const stored = await page.evaluate(() => window.sessionStorage.getItem('fastbee.mcp.connector.session'));
  expect(stored).toContain('tok-1');
  expect(stored).not.toContain(LICENSE_CODE);
  const localDump = await page.evaluate(() => Object.keys(window.localStorage).map((k) => window.localStorage.getItem(k)).join('|'));
  expect(localDump).not.toContain('tok-1');
  expect(localDump).not.toContain(LICENSE_CODE);
  const calls = await page.evaluate(() => (window as any).cloudCalls);
  expect(calls[0].path).toBe('/connector/v1/pair');
  expect(calls[0].body.code).toBe('ABCD234567');
  expect(calls[0].body.origin).toBe(ORIGIN);
  expect(calls[0].body.device.deviceId).toBe('FBE001122334455');
  expect(calls[0].body.device.macAddress).toBe('00:11:22:33:44:55');
  expect(calls[0].body.device.chipModel).toBe('ESP32-S3');
  expect(calls[0].body.device.firmwareVersion).toBe('1.2.3');
  expect(calls[0].body.device.authorizationCode).toBe(LICENSE_CODE);
  expect(calls[0].body.device.capabilities.limits).toEqual({
    maxOperations: 8, maxApplyBodyBytes: 32768, maxSnapshotResultBytes: 49152 });
  const status = await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status());
  expect(status.cloudBase).toBe(CLOUD);
  // token 不得出现在任何请求 URL 中
  const urls = await page.evaluate(() => (window as any).cloudCalls.map((c: any) => c.path).join('|'));
  expect(urls).not.toContain('tok-1');
  expect(urls).not.toContain(LICENSE_CODE);
});

test('whitelisted job executes via same-origin device api and submits idempotent result', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await page.evaluate(() => {
    (window as any).pendingPolls.shift()([
      { jobId: 'job-1', type: 'device.config.section.read', section: 'device', idempotencyKey: 'k-1', deadlineAt: Date.now() + 60_000, leaseExpiresAt: Date.now() + 60_000 },
    ]);
  });
  await expect.poll(() => page.evaluate(() => (window as any).cloudCalls.filter((c: any) => c.path.endsWith('/result')).length)).toBe(1);
  const apiCalls = await page.evaluate(() => (window as any).apiCalls);
  expect(apiCalls).toContain('/api/device/config');
  const result = (await page.evaluate(() => (window as any).cloudCalls)).find((c: any) => c.path.endsWith('/result'));
  expect(result.path).toBe('/connector/v1/jobs/job-1/result');
  expect(result.body.status).toBe('SUCCEEDED');
  expect(result.body.idempotencyKey).toBe('k-1');
  expect(result.body.result.deviceName).toBe('connector-test');
  expect(result.auth).toBe('Bearer tok-1');
});

test('managed apply job uses only the fixed same-origin apply API and forwards its idempotency envelope', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await page.evaluate(() => {
    (window as any).pendingPolls.shift()([
      { jobId: 'job-apply', type: 'device.config.apply', idempotencyKey: 'cloud-job-key', deadlineAt: Date.now() + 60_000,
        draftId: 'draft-1', baseRevision: 'rev-a', approvalHash: 'approval', deviceIdempotencyKey: 'device-apply-key',
        operations: [{ section: 'features', schemaVersion: 1, patch: { enabled: true } }] },
    ]);
  });
  await expect.poll(() => page.evaluate(() => (window as any).cloudCalls.filter((c: any) => c.path.includes('job-apply')).length)).toBe(1);
  const posts = await page.evaluate(() => (window as any).apiPostCalls);
  expect(posts).toHaveLength(1);
  expect(posts[0].path).toBe('/api/mcp/config/apply');
  expect(posts[0].body).toEqual({ draftId: 'draft-1', baseRevision: 'rev-a', approvalHash: 'approval',
    idempotencyKey: 'device-apply-key', operations: [{ section: 'features', schemaVersion: 1, patch: { enabled: true } }] });
  const result = (await page.evaluate(() => (window as any).cloudCalls)).find((c: any) => c.path.includes('job-apply'));
  expect(result.body.status).toBe('SUCCEEDED');
  expect(result.body.result.state).toBe('SUCCEEDED');
});

test('managed writes prefer the production JSON request helper over form apiPost', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => {
    const w = window as any;
    w.jsonPostCalls = [];
    w.apiPostJson = async (path: string, body: any, timeoutMs?: number) => {
      w.jsonPostCalls.push({ path, body, timeoutMs });
      return { success: true, operationId: 'op-json', state: 'SUCCEEDED', steps: [
        { section: 'peripherals', state: 'SUCCEEDED', accepted: true, persisted: true, readback: true },
      ] };
    };
    w.FastBeeAiMcpConnector.start();
  });
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await page.evaluate(() => {
    (window as any).pendingPolls.shift()([
      { jobId: 'job-json-apply', type: 'device.config.apply', idempotencyKey: 'cloud-json-key', deadlineAt: Date.now() + 60_000,
        draftId: 'draft-1', baseRevision: 'rev-a', approvalHash: 'approval', deviceIdempotencyKey: 'device-json-key',
        operations: [{ section: 'peripherals', schemaVersion: 1, patch: { enabled: true } }] },
    ]);
  });
  await expect.poll(() => page.evaluate(() => (window as any).cloudCalls.filter((c: any) => c.path.includes('job-json-apply')).length)).toBe(1);
  const jsonPosts = await page.evaluate(() => (window as any).jsonPostCalls);
  const formPosts = await page.evaluate(() => (window as any).apiPostCalls);
  expect(jsonPosts).toHaveLength(1);
  expect(jsonPosts[0].path).toBe('/api/mcp/config/apply');
  expect(jsonPosts[0].timeoutMs).toBe(130000);
  expect(formPosts).toHaveLength(0);
});

test('managed preflight preserves structured rejections from the production JSON helper', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => {
    const w = window as any;
    w.apiPostJson = async () => Promise.reject({ status: 400, data: {
      success: false, code: 'INVALID_ARGUMENT', error: 'Unknown section',
    } });
    w.FastBeeAiMcpConnector.start();
  });
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await page.evaluate(() => {
    (window as any).pendingPolls.shift()([
      { jobId: 'job-rejected-preflight', type: 'device.config.preflight', idempotencyKey: 'k-rejected',
        deadlineAt: Date.now() + 60_000, baseRevision: 'rev-a',
        operations: [{ section: 'ai', schemaVersion: 1, patch: { model: 'deepseek-chat' } }] },
    ]);
  });
  await expect.poll(() => page.evaluate(() => (window as any).cloudCalls.filter((c: any) =>
    c.path.includes('job-rejected-preflight')).length)).toBe(1);
  const result = (await page.evaluate(() => (window as any).cloudCalls)).find((c: any) =>
    c.path.includes('job-rejected-preflight'));
  expect(result.body.status).toBe('FAILED');
  expect(result.body.error).toBe('INVALID_ARGUMENT');
});

test('request governor sends structured JSON and honors an explicit MCP deadline', async ({ page }) => {
  await page.route(ORIGIN + '/**', (route: any) =>
    route.fulfill({ contentType: 'text/html', body: '<html><body></body></html>' }));
  await page.goto(ORIGIN + '/');
  await page.addScriptTag({ path: GOVERNOR });
  const result = await page.evaluate(async () => {
    const w = window as any;
    w.deadlines = [];
    const originalSetTimeout = w.setTimeout;
    w.setTimeout = (callback: any, delay: number) => {
      w.deadlines.push(delay);
      return originalSetTimeout(callback, delay);
    };
    w.apiRequest = null;
    w.fetch = async (url: string, options: any) => {
      w.apiRequest = { url, options };
      return new Response(JSON.stringify({ success: true, allowed: true }),
        { status: 200, headers: { 'Content-Type': 'application/json' } });
    };
    const response = await w.apiPostJson('/api/mcp/config/preflight',
      { baseRevision: 'rev-a', operations: [{ section: 'peripherals', patch: { enabled: true } }] }, 45000);
    return { response, request: w.apiRequest, deadlines: w.deadlines };
  });
  expect(result.response.allowed).toBe(true);
  expect(result.request.options.headers['Content-Type']).toBe('application/json');
  expect(JSON.parse(result.request.options.body).operations).toEqual([{ section: 'peripherals', patch: { enabled: true } }]);
  expect(result.deadlines).toContain(45000);
});

test('large section snapshot uses a bounded independent result budget', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => {
    const w = window as any;
    w.MCP_SNAPSHOT = { success: true, revision: 'rev-large', sections: {
      network: { value: { large: 'x'.repeat(40000) } }
    } };
    w.FastBeeAiMcpConnector.start();
  });
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await page.evaluate(() => {
    (window as any).pendingPolls.shift()([
      { jobId: 'job-large-snapshot', type: 'device.config.snapshot.read', section: 'network',
        idempotencyKey: 'k-large-snapshot', deadlineAt: Date.now() + 60_000 }
    ]);
  });
  await expect.poll(() => page.evaluate(() => (window as any).cloudCalls.filter((c: any) =>
    c.path.includes('job-large-snapshot')).length)).toBe(1);
  const result = (await page.evaluate(() => (window as any).cloudCalls)).find((c: any) =>
    c.path.includes('job-large-snapshot'));
  expect(result.body.status).toBe('SUCCEEDED');
  expect(result.body.result.sections.network.value.large).toHaveLength(40000);
});

test('transient snapshot failures retry read-only requests with a bounded recovery budget', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => {
    const w = window as any;
    w.snapshotFailures = 2;
    w.FastBeeAiMcpConnector.start();
  });
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await page.evaluate(() => {
    (window as any).pendingPolls.shift()([
      { jobId: 'job-retry-snapshot', type: 'device.config.snapshot.read', section: 'network',
        idempotencyKey: 'k-retry-snapshot', deadlineAt: Date.now() + 60_000 }
    ]);
  });
  await page.clock.runFor(4000);
  await expect.poll(() => page.evaluate(() => (window as any).cloudCalls.filter((c: any) =>
    c.path.includes('job-retry-snapshot')).length)).toBe(1);
  const result = (await page.evaluate(() => (window as any).cloudCalls)).find((c: any) =>
    c.path.includes('job-retry-snapshot'));
  expect(result.body.status).toBe('SUCCEEDED');
  const snapshotCalls = (await page.evaluate(() => (window as any).apiCalls))
    .filter((path: string) => path.startsWith('/api/mcp/config/snapshot'));
  expect(snapshotCalls).toHaveLength(3);
});

test('paired sampling registers only adapter evidence and stamps both current light snapshots', async ({ page }) => {
  await setup(page);
  await page.evaluate(() => {
    (window as any).reviewMetadata = {
      mcpConfigBridge: true,
      success: true, schemaVersion: 1, compiled: true, runtimeAvailable: true, developerModeEnabled: true,
      revision: 'rev-heartbeat', limits: { maxOperations: 8, maxApplyBodyBytes: 32768, maxSnapshotResultBytes: 49152 },
      reviewSections: Object.fromEntries(['peripherals', 'periphExec'].map(name => [name, {
        schemaVersion: 1, readOnly: false, preflightAdapter: name + '.preflight.v1',
        readbackAdapter: name + '.readback.v1', value: { ignoredInventory: [] }
      }]))
    };
  });
  await pair(page);
  const report = await page.evaluate(() => (window as any).cloudCalls.find((c: any) =>
    c.path === '/connector/v1/pair').body.device.capabilities);
  expect(report.mcpConfigBridge).toBe(true);
  expect(report.schemeReview.revision).toBe('rev-heartbeat');
  expect(JSON.stringify(report)).not.toContain('ignoredInventory');
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  for (const section of ['peripherals', 'periphExec']) {
    expect(report.schemeReview.sections[section].readbackAdapter).toBe(section + '.readback.v1');
    await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
    await page.evaluate(section => {
      (window as any).pendingPolls.shift()([{ jobId: 'paired-' + section, type: 'device.config.snapshot.read',
        section, idempotencyKey: 'review-' + section, deadlineAt: Date.now() + 60_000 }]);
    }, section);
    await expect.poll(() => page.evaluate(section => (window as any).cloudCalls.find((c: any) =>
      c.path.includes('paired-' + section))?.body?.result?.sections?.[section], section))
      .toMatchObject({ revision: 'rev-heartbeat', schemaVersion: 1, readOnly: false });
  }
});

test('peripheral snapshot uses lightweight direct reads with matching revision guards', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await page.evaluate(() => {
    (window as any).pendingPolls.shift()([
      { jobId: 'job-light-snapshot', type: 'device.config.snapshot.read', section: 'peripherals',
        idempotencyKey: 'k-light-snapshot', deadlineAt: Date.now() + 60_000 }
    ]);
  });
  await expect.poll(() => page.evaluate(() => (window as any).cloudCalls.filter((c: any) =>
    c.path.includes('job-light-snapshot')).length)).toBe(1);
  const result = (await page.evaluate(() => (window as any).cloudCalls)).find((c: any) =>
    c.path.includes('job-light-snapshot'));
  expect(result.body.status, JSON.stringify(result.body)).toBe('SUCCEEDED');
  expect(result.body.result.sections.peripherals.value.peripherals[0].id).toBe('dht11_1');
  const apiCalls = await page.evaluate(() => (window as any).apiCalls);
  expect(apiCalls.filter((path: string) => path.startsWith('/api/mcp/config/snapshot'))).toHaveLength(0);
  const revisionIndex = apiCalls.indexOf('/api/mcp/capabilities?metadata=1');
  const peripheralIndex = apiCalls.indexOf('/api/peripherals/config');
  const lastRevisionIndex = apiCalls.lastIndexOf('/api/mcp/capabilities?metadata=1');
  expect(revisionIndex).toBeGreaterThanOrEqual(0);
  expect(peripheralIndex).toBeGreaterThan(revisionIndex);
  expect(lastRevisionIndex).toBeGreaterThan(peripheralIndex);
});

test('peripheral config fetch is bounded by the device request timeout', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await page.evaluate(() => {
    const w = window as any;
    const original = w.fetch;
    w.fetch = (url: string, opts: any = {}) => {
      if (new URL(url, window.location.origin).pathname === '/api/peripherals/config') {
        return new Promise((_resolve, reject) => {
          opts.signal?.addEventListener('abort', () => reject(new DOMException('aborted', 'AbortError')));
        });
      }
      return original(url, opts);
    };
    w.pendingPolls.shift()([
      { jobId: 'job-hanging-peripherals', type: 'device.config.snapshot.read', section: 'peripherals',
        idempotencyKey: 'k-hanging-peripherals', deadlineAt: Date.now() + 60000 }
    ]);
  });
  await page.clock.runFor(25000);
  const calls = await page.evaluate(() => (window as any).cloudCalls);
  const result = calls.find((call: any) => call.path.includes('job-hanging-peripherals'));
  expect(result.body.status).toBe('FAILED');
});

test('execution snapshot normalizes the production rule array into the cloud section shape', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await page.evaluate(() => {
    (window as any).pendingPolls.shift()([
      { jobId: 'job-light-rules', type: 'device.config.snapshot.read', section: 'periphExec',
        idempotencyKey: 'k-light-rules', deadlineAt: Date.now() + 60_000 }
    ]);
  });
  await expect.poll(() => page.evaluate(() => (window as any).cloudCalls.filter((c: any) =>
    c.path.includes('job-light-rules')).length)).toBe(1);
  const result = (await page.evaluate(() => (window as any).cloudCalls)).find((c: any) =>
    c.path.includes('job-light-rules'));
  expect(result.body.status).toBe('SUCCEEDED');
  expect(result.body.result.sections.periphExec.value.rules[0].id).toBe('sample_dht11_1');
  expect(result.body.result.sections.periphExec.value.rules[0].triggers[0].triggerType).toBe(1);
  expect(result.body.result.sections.periphExec.value.rules[0].actions[0].actionType).toBe(19);
  expect(result.body.result.sections.periphExec.value.rules[0].triggers[0]).not.toHaveProperty('lastTriggerTime');
  expect(result.body.result.sections.periphExec.value.rules[0].triggers[0]).not.toHaveProperty('triggerCount');
  expect(result.body.result.sections.periphExec.value.rules[0].triggers[0]).not.toHaveProperty('triggerPeriphName');
  expect(result.body.result.sections.periphExec.value.rules[0].actions[0]).not.toHaveProperty('targetPeriphName');
  expect(result.body.result.sections.periphExec.value.rules[0].actions[0]).not.toHaveProperty('targetPeriphType');
});

test('non-light sections use managed persisted snapshots instead of runtime views', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await page.evaluate(() => {
    (window as any).pendingPolls.shift()([
      { jobId: 'job-persisted-features', type: 'device.config.snapshot.read', section: 'features',
        idempotencyKey: 'k-persisted-features', deadlineAt: Date.now() + 60_000 },
      { jobId: 'job-persisted-device', type: 'device.config.snapshot.read', section: 'device',
        idempotencyKey: 'k-persisted-device', deadlineAt: Date.now() + 60_000 },
      { jobId: 'job-persisted-scripts', type: 'device.config.snapshot.read', section: 'ruleScripts',
        idempotencyKey: 'k-persisted-scripts', deadlineAt: Date.now() + 60_000 },
    ]);
  });
  await expect.poll(() => page.evaluate(() => (window as any).cloudCalls.filter((c: any) =>
    c.path.includes('job-persisted-')).length)).toBe(3);
  const calls = await page.evaluate(() => (window as any).cloudCalls);
  for (const id of ['job-persisted-features', 'job-persisted-device', 'job-persisted-scripts']) {
    expect(calls.find((c: any) => c.path.includes(id)).body.status).toBe('SUCCEEDED');
  }
  const apiCalls = await page.evaluate(() => (window as any).apiCalls);
  expect(apiCalls).toContain('/api/mcp/config/snapshot?sections=features');
  expect(apiCalls).toContain('/api/mcp/config/snapshot?sections=device');
  expect(apiCalls).toContain('/api/mcp/config/snapshot?sections=ruleScripts');
  expect(apiCalls).not.toContain('/api/rule-script');
});

test('production top-level managed responses preserve success partial UNKNOWN snapshot and pending operation states', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => {
    const w = window as any;
    w.applyResponses = [{ success: true, operationId: 'op-partial', state: 'PARTIAL_APPLY', error: 'PARTIAL_APPLY',
      manualRecoveryRequired: true, steps: [
        { section: 'features', state: 'SUCCEEDED', accepted: true, persisted: true, readback: true },
        { section: 'peripherals', state: 'PENDING', accepted: false, persisted: false, readback: false },
      ] }];
    w.rollbackResponses = [{ success: true, operationId: 'op-browser', state: 'PARTIAL_ROLLBACK', error: 'PARTIAL_ROLLBACK',
      manualRecoveryRequired: true, steps: [
        { section: 'features', state: 'FAILED', accepted: true, persisted: true, readback: false },
      ] }];
    w.FastBeeAiMcpConnector.start();
  });
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await page.evaluate(() => {
    (window as any).pendingPolls.shift()([
      { jobId: 'job-snapshot', type: 'device.config.snapshot.read', idempotencyKey: 'k-s', deadlineAt: Date.now() + 60_000 },
      { jobId: 'job-preflight', type: 'device.config.preflight', idempotencyKey: 'k-p', deadlineAt: Date.now() + 60_000,
        baseRevision: 'rev-a', operations: [{ section: 'features' }] },
      { jobId: 'job-partial', type: 'device.config.apply', idempotencyKey: 'k-a', deadlineAt: Date.now() + 60_000,
        draftId: 'draft-1', baseRevision: 'rev-a', approvalHash: 'approval', deviceIdempotencyKey: 'd-a', operations: [] },
      { jobId: 'job-operation', type: 'device.config.operation.read', operationId: 'op-browser', idempotencyKey: 'k-o',
        deadlineAt: Date.now() + 60_000 },
      { jobId: 'job-readback', type: 'device.config.readback', operationId: 'op-browser', idempotencyKey: 'k-r',
        deadlineAt: Date.now() + 60_000 },
      { jobId: 'job-rollback', type: 'device.config.rollback', operationId: 'op-browser', currentRevision: 'rev-b',
        approvalHash: 'rollback-approval', deviceIdempotencyKey: 'd-r', idempotencyKey: 'k-b', deadlineAt: Date.now() + 60_000 },
    ]);
  });
  await expect.poll(() => page.evaluate(() => (window as any).cloudCalls.filter((c: any) => c.path.endsWith('/result')).length))
    .toBe(6);
  const calls = await page.evaluate(() => (window as any).cloudCalls);
  const result = (id: string) => calls.find((c: any) => c.path.includes(id)).body;
  expect(result('job-snapshot').status).toBe('SUCCEEDED');
  expect(result('job-snapshot').result.revision).toBe('rev-a');
  expect(result('job-preflight').status).toBe('SUCCEEDED');
  expect(result('job-preflight').result.allowed).toBe(true);
  expect(result('job-partial').status).toBe('SUCCEEDED');
  expect(result('job-partial').result.state).toBe('PARTIAL_APPLY');
  expect(result('job-partial').result.steps[1].state).toBe('PENDING');
  expect(result('job-operation').status).toBe('SUCCEEDED');
  expect(result('job-operation').result.state).toBe('APPLYING');
  expect(result('job-operation').result.steps[0].state).toBe('PENDING');
  expect(result('job-readback').status).toBe('SUCCEEDED');
  expect(result('job-readback').result.state).toBe('SUCCEEDED');
  expect(result('job-rollback').status).toBe('SUCCEEDED');
  expect(result('job-rollback').result.state).toBe('PARTIAL_ROLLBACK');
});

test('cloud leased-job transport metadata and section query reach the snapshot handler without weakening status validation', async ({ page }) => {
  await setup(page);
  await pair(page);
  const snapshotCallsBefore = await page.evaluate(() => (window as any).apiCalls
    .filter((path: string) => path.startsWith('/api/mcp/config/snapshot')).length);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await page.evaluate(() => {
    (window as any).pendingPolls.shift()([
      { jobId: 'job-leased-snapshot', type: 'device.config.snapshot.read', idempotencyKey: 'k-leased-s',
        section: 'peripherals', status: 'LEASED', duplicate: false, deadlineAt: Date.now() + 60_000 },
      { jobId: 'job-unleased-snapshot', type: 'device.config.snapshot.read', idempotencyKey: 'k-unleased-s',
        status: 'PENDING', duplicate: false, deadlineAt: Date.now() + 60_000 },
      { jobId: 'job-screen-snapshot', type: 'device.config.snapshot.read', idempotencyKey: 'k-screen-s',
        section: 'screenPanel', status: 'LEASED', duplicate: false, deadlineAt: Date.now() + 60_000 },
    ]);
  });
  await expect.poll(() => page.evaluate(() => (window as any).cloudCalls.filter((c: any) => c.path.endsWith('/result')).length))
    .toBe(3);
  const calls = await page.evaluate(() => (window as any).cloudCalls);
  const leased = calls.find((c: any) => c.path.includes('job-leased-snapshot')).body;
  const unleased = calls.find((c: any) => c.path.includes('job-unleased-snapshot')).body;
  const screen = calls.find((c: any) => c.path.includes('job-screen-snapshot')).body;
  expect(leased.status).toBe('SUCCEEDED');
  expect(leased.result.revision).toBe('rev-heartbeat');
  expect(unleased.status).toBe('FAILED');
  expect(unleased.error).toBe('INVALID_ARGUMENT');
  expect(screen.status).toBe('SUCCEEDED');
  const apiCalls = await page.evaluate(() => (window as any).apiCalls);
  expect(apiCalls.filter((path: string) => path.startsWith('/api/mcp/config/snapshot')))
    .toHaveLength(snapshotCallsBefore + 1);
  expect(apiCalls).toContain('/api/peripherals/config');
  expect(apiCalls).toContain('/api/mcp/config/snapshot?sections=screenPanel');
});

test('peripheral catalog compaction preserves cloud validation semantics within the registration budget', async ({ page }) => {
  await setup(page);
  await page.evaluate(() => {
    const row = (window as any).PERIPHERAL_TYPES.data.gpio[0];
    row.outputCapable = true;
    row.requiredFeature = 'deviceControl';
    row.fields = { mode: { enum: ['safe', 'unsafe'], description: 'display only' } };
    row.pinCountVariants = [{ when: { interface: 2 }, pinCount: 2, pinRoles: ['SDA', 'SCL'] }];
    row.driverDescriptors = [{ padding: 'x'.repeat(20000) }];
  });
  await pair(page);
  const pairCall = (await page.evaluate(() => (window as any).cloudCalls))
    .find((call: any) => call.path === '/connector/v1/pair');
  const capabilities = pairCall.body.device.capabilities;
  const catalog = capabilities.peripheralCatalog;
  expect(capabilities.peripheralCatalogOversize).toBeUndefined();
  expect(catalog).toBeDefined();
  expect(catalog.profile.max).toBe(16);
  expect(catalog.hardware.maxGpio).toBe(48);
  expect(catalog.hardware.reservedPins).toEqual([26]);
  expect(catalog.data.gpio[0].value).toBe(12);
  expect(catalog.data.gpio[0].outputCapable).toBe(true);
  expect(catalog.data.gpio[0].requiredFeature).toBe('deviceControl');
  expect(catalog.data.gpio[0].fields.mode.enum).toEqual(['safe', 'unsafe']);
  expect(catalog.data.gpio[0].pinCountVariants).toEqual([
    { when: { interface: 2 }, pinCount: 2, pinRoles: ['SDA', 'SCL'] },
  ]);
  expect(catalog.data.gpio[0].driverDescriptors).toBeUndefined();
  expect(new TextEncoder().encode(JSON.stringify(capabilities)).length).toBeLessThan(15360);
});

test('malformed success data and structured UNKNOWN are UNKNOWN while definitive rejection stays FAILED', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => {
    (window as any).applyResponses = [
      { success: true, state: 'SUCCEEDED' },
      { success: true, operationId: 'op-bad-state', state: 'MAYBE' },
      { success: false, data: { message: 'bad request' } },
      { success: false, code: 'OUTCOME_UNKNOWN' },
      { success: false, code: 'INVALID_ARGUMENT' },
      { success: true, operationId: 'op-success-unknown', state: 'FAILED', error: 'OUTCOME_UNKNOWN' },
    ];
    (window as any).FastBeeAiMcpConnector.start();
  });
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await page.evaluate(() => {
    (window as any).pendingPolls.shift()([
      { jobId: 'job-missing-op', type: 'device.config.apply', idempotencyKey: 'k-m1', deadlineAt: Date.now() + 60_000,
        draftId: 'draft-1', baseRevision: 'rev-a', approvalHash: 'approval', deviceIdempotencyKey: 'd-m1', operations: [] },
      { jobId: 'job-bad-state', type: 'device.config.apply', idempotencyKey: 'k-m2', deadlineAt: Date.now() + 60_000,
        draftId: 'draft-1', baseRevision: 'rev-a', approvalHash: 'approval', deviceIdempotencyKey: 'd-m2', operations: [] },
      { jobId: 'job-bad-error', type: 'device.config.apply', idempotencyKey: 'k-m3', deadlineAt: Date.now() + 60_000,
        draftId: 'draft-1', baseRevision: 'rev-a', approvalHash: 'approval', deviceIdempotencyKey: 'd-m3', operations: [] },
      { jobId: 'job-structured-unknown', type: 'device.config.apply', idempotencyKey: 'k-m4', deadlineAt: Date.now() + 60_000,
        draftId: 'draft-1', baseRevision: 'rev-a', approvalHash: 'approval', deviceIdempotencyKey: 'd-m4', operations: [] },
      { jobId: 'job-known-rejection', type: 'device.config.apply', idempotencyKey: 'k-m5', deadlineAt: Date.now() + 60_000,
        draftId: 'draft-1', baseRevision: 'rev-a', approvalHash: 'approval', deviceIdempotencyKey: 'd-m5', operations: [] },
      { jobId: 'job-success-unknown', type: 'device.config.apply', idempotencyKey: 'k-m6', deadlineAt: Date.now() + 60_000,
        draftId: 'draft-1', baseRevision: 'rev-a', approvalHash: 'approval', deviceIdempotencyKey: 'd-m6', operations: [] },
    ]);
  });
  await expect.poll(() => page.evaluate(() => (window as any).cloudCalls.filter((c: any) => c.path.includes('job-')).length >= 6))
    .toBe(true);
  const calls = await page.evaluate(() => (window as any).cloudCalls);
  for (const id of ['job-missing-op', 'job-bad-state', 'job-bad-error', 'job-structured-unknown', 'job-success-unknown']) {
    const result = calls.find((c: any) => c.path.includes(id));
    expect(result.body.status).toBe('UNKNOWN');
    expect(result.body.error).toBe('OUTCOME_UNKNOWN');
  }
  const rejection = calls.find((c: any) => c.path.includes('job-known-rejection'));
  expect(rejection.body.status).toBe('FAILED');
  expect(rejection.body.error).toBe('INVALID_ARGUMENT');
});

test('readback disconnect reports UNKNOWN instead of a known device failure', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => {
    (window as any).readbackDisconnect = true;
    (window as any).FastBeeAiMcpConnector.start();
  });
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await page.evaluate(() => {
    (window as any).pendingPolls.shift()([
      { jobId: 'job-readback-down', type: 'device.config.readback', operationId: 'op-browser', idempotencyKey: 'k-r',
        deadlineAt: Date.now() + 60_000 },
    ]);
  });
  await expect.poll(() => page.evaluate(() => (window as any).cloudCalls.filter((c: any) => c.path.includes('job-readback-down')).length)).toBe(1);
  const result = (await page.evaluate(() => (window as any).cloudCalls)).find((c: any) => c.path.includes('job-readback-down'));
  expect(result.body.status).toBe('UNKNOWN');
  expect(result.body.error).toBe('OUTCOME_UNKNOWN');
});

test('job carrying url or method is rejected without touching the url', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await page.evaluate(() => {
    (window as any).pendingPolls.shift()([
      { jobId: 'job-evil', type: 'device.info.read', url: 'http://evil.example/x', method: 'POST', idempotencyKey: 'k-e', deadlineAt: Date.now() + 60_000, leaseExpiresAt: Date.now() + 60_000 },
    ]);
  });
  await expect.poll(() => page.evaluate(() => (window as any).cloudCalls.filter((c: any) => c.path.endsWith('/result')).length)).toBe(1);
  const calls = await page.evaluate(() => (window as any).cloudCalls);
  const result = calls.find((c: any) => c.path.endsWith('/result'));
  expect(result.path).toBe('/connector/v1/jobs/job-evil/result');
  expect(result.body.status).toBe('FAILED');
  expect(result.body.error).toBe('INVALID_ARGUMENT');
  // 不得请求云端任务夹带的任意地址
  expect(calls.every((c: any) => !c.path.includes('evil.example'))).toBe(true);
  const apiCalls = await page.evaluate(() => (window as any).apiCalls);
  expect(apiCalls.some((p: string) => p.includes('evil'))).toBe(false);
});

for (const end of ['stop', 'lease', 'limit']) {
  test(`MQTT test stops polling at ${end} without starting another probe`, async ({ page }) => {
    await setup(page);
    await pair(page);
    await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
    await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
    await page.evaluate(end => {
      const w = window as any;
      w.testReads = w.testStarts = 0;
      w.apiPostJson = async () => {
        w.testStarts++;
        return { success: true, data: { started: true, testId: 'probe-1' } };
      };
      w.apiGet = async (path: string) => {
        if (path === '/api/mcp/mqtt/test?testId=probe-1') w.testReads++;
        return { success: true, data: { active: true } };
      };
      w.pendingPolls.shift()([{
        jobId: 'test', idempotencyKey: 'test', type: 'device.mqtt.test', operations: [],
        draftId: 'draft', baseRevision: 'rev', deadlineAt: Date.now() + 90_000,
        leaseExpiresAt: Date.now() + (end === 'lease' ? 3000 : 90_000),
      }]);
    }, end);
    await expect.poll(() => page.evaluate(() => (window as any).testReads)).toBe(1);
    if (end === 'stop') await page.evaluate(() => (window as any).FastBeeAiMcpConnector.stop());
    await page.clock.runFor(27_000);
    expect(await page.evaluate(() => [(window as any).testStarts, (window as any).testReads]))
      .toEqual([1, end === 'limit' ? 25 : 1]);
  });
}

test('an expired lease does not access the device and mixed UTF-8 fits at exactly 96 KiB', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await page.evaluate(() => {
    const w = window as any;
    w.apiCalls = [];
    w.DEVICE_CONFIG = { success: true, data: { blob: '温'.repeat(32764) + 'x' } };
    const job = { type: 'device.config.section.read', section: 'device', deadlineAt: Date.now() + 60_000 };
    w.pendingPolls.shift()([
      { ...job, jobId: 'late', idempotencyKey: 'late', leaseExpiresAt: Date.now() },
      { ...job, jobId: 'fits', idempotencyKey: 'fits', leaseExpiresAt: Date.now() + 60_000 },
    ]);
  });
  const results = () => page.evaluate(() => (window as any).cloudCalls
    .filter((item: any) => item.path.endsWith('/result')).map((item: any) => item.body.status));
  await expect.poll(results).toEqual(['UNKNOWN', 'SUCCEEDED']);
  expect(await page.evaluate(() => (window as any).apiCalls)).toEqual(['/api/device/config']);
});

test('unknown section and oversized results fail explicitly without fake success', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await page.evaluate(() => {
    (window as any).pendingPolls.shift()([
      { jobId: 'job-bad-section', type: 'device.config.section.read', section: 'ota', idempotencyKey: 'k-2', deadlineAt: Date.now() + 60_000, leaseExpiresAt: Date.now() + 60_000 },
    ]);
  });
  await expect.poll(() => page.evaluate(() => (window as any).cloudCalls.filter((c: any) => c.path.includes('job-bad-section')).length)).toBe(1);
  let calls = await page.evaluate(() => (window as any).cloudCalls);
  expect(calls.find((c: any) => c.path.includes('job-bad-section')).body.status).toBe('FAILED');

  await page.evaluate(() => {
    // JSON envelope plus Chinese and ASCII is one byte above 96 KiB.
    (window as any).DEVICE_CONFIG = { success: true, data: { blob: '温'.repeat(32764) + 'xy' } };
    (window as any).pendingPolls.shift()([
      { jobId: 'job-big', type: 'device.config.section.read', section: 'device', idempotencyKey: 'k-3', deadlineAt: Date.now() + 60_000, leaseExpiresAt: Date.now() + 60_000 },
    ]);
  });
  await expect.poll(() => page.evaluate(() => (window as any).cloudCalls.filter((c: any) => c.path.includes('job-big')).length)).toBe(1);
  calls = await page.evaluate(() => (window as any).cloudCalls);
  const big = calls.find((c: any) => c.path.includes('job-big'));
  expect(big.body.status).toBe('FAILED');
  expect(big.body.error).toBe('RESULT_TOO_LARGE');
  expect(JSON.stringify(big.body).length).toBeLessThan(20000);
});

test('poll waitMs is clamped to twenty seconds', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  const calls = await page.evaluate(() => (window as any).cloudCalls);
  const poll = calls.find((c: any) => c.path === '/connector/v1/jobs/poll');
  expect(poll.body.waitMs).toBeLessThanOrEqual(20000);
  expect(poll.body.waitMs).toBe(20000);
});

test('pagehide aborts polling, sends final heartbeat and stays silent afterwards', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await page.evaluate(() => window.dispatchEvent(new Event('pagehide')));
  await expect.poll(() => page.evaluate(() => (window as any).cloudCalls.filter((c: any) => c.path === '/connector/v1/heartbeat').length)).toBeGreaterThanOrEqual(1);
  let calls = await page.evaluate(() => (window as any).cloudCalls);
  const finalHeartbeat = calls.filter((c: any) => c.path === '/connector/v1/heartbeat').pop();
  expect(finalHeartbeat.body.state).toBe('offline');
  expect(finalHeartbeat.keepalive).toBe(true);
  const pollsBefore = calls.filter((c: any) => c.path === '/connector/v1/jobs/poll').length;
  await page.clock.runFor(120000);
  calls = await page.evaluate(() => (window as any).cloudCalls);
  expect(calls.filter((c: any) => c.path === '/connector/v1/jobs/poll').length).toBe(pollsBefore);
});

test('connector does not refresh repeatedly when the token already reaches the session cap', async ({ page }) => {
  await setup(page);
  await page.evaluate(() => {
    const session = (window as any).pairResponse.body;
    session.tokenExpiresAt = session.sessionExpiresAt = Date.now() + 45_000;
  });
  await pair(page);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await page.clock.runFor(30_000);
  expect(await page.evaluate(() => (window as any).cloudCalls.filter((c: any) =>
    c.path === '/connector/v1/token/refresh').length)).toBe(0);
  await page.clock.runFor(16_000);
  expect(await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().running)).toBe(false);
});

test('late 401 from an old heartbeat does not invalidate the rotated token', async ({ page }) => {
  await setup(page);
  await page.evaluate(() => {
    const w = window as any;
    w.pairResponse.body.tokenExpiresAt = Date.now() + 61_000;
    const fetch = w.fetch;
    w.fetch = (url: string, options: any) => {
      if (url.endsWith('/connector/v1/heartbeat') && options.headers.Authorization === 'Bearer tok-1') {
        return new Promise(resolve => { w.expireOldHeartbeat = () => resolve({ status: 401, json: async () => ({}) }); });
      }
      return fetch(url, options);
    };
  });
  await pair(page);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await page.clock.runFor(2000);
  await page.evaluate(() => (window as any).expireOldHeartbeat());
  await expect.poll(() => page.evaluate(() => (window as any).cloudCalls.filter((c: any) =>
    c.path === '/connector/v1/heartbeat' && c.auth === 'Bearer tok-2').length)).toBe(1);
  expect(await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().running)).toBe(true);
});

test('a delayed refresh cannot replace credentials of a later pairing', async ({ page }) => {
  await setup(page);
  await page.evaluate(() => {
    const w = window as any;
    w.pairResponse.body.tokenExpiresAt = Date.now() + 61_000;
    const fetch = w.fetch;
    w.fetch = (url: string, options: any) => url.endsWith('/connector/v1/token/refresh')
      ? new Promise(resolve => { w.completeRefresh = () => resolve(fetch(url, options)); })
      : fetch(url, options);
  });
  await pair(page);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await page.clock.runFor(2000);
  await page.evaluate(() => {
    const w = window as any;
    w.FastBeeAiMcpConnector.stop();
    w.pairResponse.body.connectorToken = 'next-pair';
  });
  await pair(page);
  await page.evaluate(() => (window as any).completeRefresh());
  await page.clock.runFor(100);
  expect(await page.evaluate(() => sessionStorage.getItem('fastbee.mcp.connector.session'))).toContain('next-pair');
});

test('token refreshes before expiry and session stops at absolute cap', async ({ page }) => {
  await setup(page);
  await page.evaluate(() => {
    const w = window as any;
    w.pairResponse.body.tokenExpiresAt = Date.now() + 61_000;
    w.pairResponse.body.sessionExpiresAt = Date.now() + 120_000;
  });
  await pair(page);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  // 距 token 过期 1 秒（小于 60s 边距）→ 时钟前进触发续期
  await page.clock.runFor(2000);
  await expect.poll(() => page.evaluate(() => (window as any).cloudCalls.filter((c: any) => c.path === '/connector/v1/token/refresh').length)).toBe(1);
  const stored = await page.evaluate(() => window.sessionStorage.getItem('fastbee.mcp.connector.session'));
  expect(stored).toContain('tok-2');
  // 越过 8 小时总会话上限后停止并清除会话
  await page.clock.runFor(200000);
  await expect.poll(() => page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().running)).toBe(false);
  const cleared = await page.evaluate(() => window.sessionStorage.getItem('fastbee.mcp.connector.session'));
  expect(cleared).toBeNull();
});

test('refresh outage and invalid returned expiry use bounded exponential backoff then unreachable lifecycle', async ({ page }) => {
  await setup(page);
  await page.evaluate(() => {
    const w = window as any;
    w.pairResponse.body.tokenExpiresAt = Date.now() + 61_000;
    w.refreshInvalidExpiryOnce = true;
    w.refreshOutage = true;
  });
  await pair(page);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await page.clock.runFor(2000);
  await expect.poll(() => page.evaluate(() => (window as any).cloudCalls.filter((c: any) => c.path === '/connector/v1/token/refresh').length))
    .toBe(1);
  expect(await page.evaluate(() => window.sessionStorage.getItem('fastbee.mcp.connector.session'))).not.toContain('tok-invalid');
  expect(await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().refreshFailures)).toBe(1);
  await page.clock.runFor(500);
  expect(await page.evaluate(() => (window as any).cloudCalls.filter((c: any) => c.path === '/connector/v1/token/refresh').length))
    .toBe(1);
  for (let i = 0; i < 80; i++) {
    await page.clock.runFor(5000);
    if (!(await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().running))) break;
  }
  const status = await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status());
  expect(status.running).toBe(false);
  expect(status.state).toBe('unreachable');
  const calls = await page.evaluate(() => (window as any).cloudCalls);
  const refreshCount = calls.filter((c: any) => c.path === '/connector/v1/token/refresh').length;
  expect(refreshCount).toBeGreaterThan(2);
  expect(refreshCount).toBeLessThanOrEqual(10);
  const total = calls.length;
  await page.clock.runFor(300000);
  expect(await page.evaluate(() => (window as any).cloudCalls.length)).toBe(total);
});

test('peripheral read job uses only the fixed live-read route and returns the device sample', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await page.evaluate(() => {
    (window as any).pendingPolls.shift()([
      { jobId: 'job-read', type: 'device.peripheral.read', peripheralId: 'sht30', idempotencyKey: 'k-read', deadlineAt: Date.now() + 60_000 },
    ]);
  });
  await expect.poll(() => page.evaluate(() =>
    (window as any).cloudCalls.filter((c: any) => c.path.endsWith('/result')).length)).toBe(1);
  const calls = await page.evaluate(() => (window as any).cloudCalls);
  const result = calls.find((c: any) => c.path.endsWith('/result'));
  expect(result.body.status).toBe('SUCCEEDED');
  expect(result.body.result.id).toBe('sht30');
  expect(result.body.result.value).toBe(0);
  expect(result.body.result.quality).toBe('good');
  expect(await page.evaluate(() => (window as any).apiCalls)).toContain('/api/peripherals/read?id=sht30');
});

test('peripheral read job rejects a missing or unsafe peripheral id before any device request', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await page.evaluate(() => {
    (window as any).pendingPolls.shift()([
      { jobId: 'job-read-invalid', type: 'device.peripheral.read', peripheralId: '../secret', idempotencyKey: 'k-invalid', deadlineAt: Date.now() + 60_000 },
    ]);
  });
  await expect.poll(() => page.evaluate(() =>
    (window as any).cloudCalls.filter((c: any) => c.path.endsWith('/result')).length)).toBe(1);
  const calls = await page.evaluate(() => (window as any).cloudCalls);
  expect(calls.find((c: any) => c.path.endsWith('/result')).body.status).toBe('FAILED');
  expect(calls.find((c: any) => c.path.endsWith('/result')).body.error).toBe('INVALID_ARGUMENT');
  expect(await page.evaluate(() => (window as any).apiCalls.some((path: string) => path.startsWith('/api/peripherals/read')))).toBe(false);
});

test('peripheral read job rejects a missing peripheral id before any device request', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await page.evaluate(() => {
    (window as any).pendingPolls.shift()([
      { jobId: 'job-read-missing-id', type: 'device.peripheral.read', idempotencyKey: 'k-missing-id', deadlineAt: Date.now() + 60_000 },
    ]);
  });
  await expect.poll(() => page.evaluate(() =>
    (window as any).cloudCalls.filter((c: any) => c.path.endsWith('/result')).length)).toBe(1);
  const result = (await page.evaluate(() => (window as any).cloudCalls)).find((c: any) => c.path.endsWith('/result'));
  expect(result.body.status).toBe('FAILED');
  expect(result.body.error).toBe('INVALID_ARGUMENT');
  expect(await page.evaluate(() => (window as any).apiCalls.some((path: string) => path.startsWith('/api/peripherals/read')))).toBe(false);
});

test('peripheral read job rejects a section override before any device request', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await page.evaluate(() => {
    (window as any).pendingPolls.shift()([
      { jobId: 'job-read-section', type: 'device.peripheral.read', peripheralId: 'sht30', section: 'peripherals',
        idempotencyKey: 'k-read-section', deadlineAt: Date.now() + 60_000 },
    ]);
  });
  await expect.poll(() => page.evaluate(() =>
    (window as any).cloudCalls.filter((c: any) => c.path.endsWith('/result')).length)).toBe(1);
  const result = (await page.evaluate(() => (window as any).cloudCalls)).find((c: any) => c.path.endsWith('/result'));
  expect(result.body.status).toBe('FAILED');
  expect(result.body.error).toBe('INVALID_ARGUMENT');
  expect(await page.evaluate(() => (window as any).apiCalls.some((path: string) => path.startsWith('/api/peripherals/read')))).toBe(false);
});

test('without pairing the connector stays inert and issues no requests', async ({ page }) => {
  await setup(page);
  const started = await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  expect(started).toBe(false);
  await page.clock.runFor(300000);
  const calls = await page.evaluate(() => (window as any).cloudCalls);
  expect(calls.length).toBe(0);
  const apiCalls = await page.evaluate(() => (window as any).apiCalls);
  expect(apiCalls.length).toBe(0);
});

test('terminal 401 clears the session and stops polling and heartbeat', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await page.evaluate(() => {
    const w = window as any;
    w.pollMode = '401';
    w.pendingPolls.shift()();
  });
  await expect.poll(() => page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().running)).toBe(false);
  // 终态 401：会话清除，轮询与心跳都不得继续
  expect(await page.evaluate(() => window.sessionStorage.getItem('fastbee.mcp.connector.session'))).toBeNull();
  const before = await page.evaluate(() => (window as any).cloudCalls.length);
  await page.clock.runFor(300000);
  const after = await page.evaluate(() => (window as any).cloudCalls);
  expect(after.length).toBe(before);
  expect(after.filter((c: any) => c.path === '/connector/v1/jobs/poll').length).toBe(1);
});

test('consecutive network failures are bounded and halt with unreachable state', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await page.evaluate(() => {
    const w = window as any;
    w.pollMode = 'error';
    w.pendingPolls.shift()();
  });
  // 退避重试有上限：推进时钟直到停机
  for (let i = 0; i < 60; i++) {
    await page.clock.runFor(5000);
    const running = await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().running);
    if (!running) break;
  }
  const status = await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status());
  expect(status.running).toBe(false);
  expect(status.state).toBe('unreachable');
  const calls = await page.evaluate(() => (window as any).cloudCalls);
  const pollCount = calls.filter((c: any) => c.path === '/connector/v1/jobs/poll').length;
  expect(pollCount).toBeLessThanOrEqual(12);
  // 停机前上报一次 unreachable；会话保留（非终态 401，可恢复）
  expect(calls.some((c: any) => c.path === '/connector/v1/heartbeat' && c.body.state === 'unreachable')).toBe(true);
  expect(await page.evaluate(() => window.sessionStorage.getItem('fastbee.mcp.connector.session'))).not.toBeNull();
  // 停机后不再有任何云端请求
  const total = calls.length;
  await page.clock.runFor(300000);
  const later = await page.evaluate(() => (window as any).cloudCalls);
  expect(later.length).toBe(total);
});

test('pageshow with persisted resumes polling after pagehide', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await page.evaluate(() => window.dispatchEvent(new Event('pagehide')));
  await expect.poll(() => page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().running)).toBe(false);
  // bfcache 恢复：pageshow.persisted 后继续轮询
  await page.evaluate(() => window.dispatchEvent(new PageTransitionEvent('pageshow', { persisted: true })));
  await expect.poll(() => page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().running)).toBe(true);
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(2);
});

test('pair sends the real peripheral type catalog with device capabilities', async ({ page }) => {
  await setup(page);
  await pair(page);
  const calls = await page.evaluate(() => (window as any).cloudCalls);
  const pairCall = calls.find((c: any) => c.path === '/connector/v1/pair');
  // 能力载荷必须携带真实 /api/peripherals/types 目录（云端外设工具的 schema 来源）
  expect(pairCall.body.device.capabilities.peripheralCatalog.data.gpio[0].value).toBe(12);
  expect(pairCall.body.device.capabilities.peripheralCatalog.hardware.maxGpio).toBe(48);
  const apiCalls = await page.evaluate(() => (window as any).apiCalls);
  expect(apiCalls).toContain('/api/peripherals/types');
});

test('pair proceeds without catalog when the types endpoint fails and marks it unavailable', async ({ page }) => {
  await setup(page);
  await page.evaluate(() => { (window as any).typesFail = true; });
  const result = await page.evaluate(async (cloud: string) => {
    return await (window as any).FastBeeAiMcpConnector.pair(cloud, 'ABCD234567', 'FBMCP2.' + 'A'.repeat(43));
  }, CLOUD);
  // 目录读取失败不阻断配对；云端外设工具按目录缺失失败关闭
  expect(result.ok).toBe(true);
  const calls = await page.evaluate(() => (window as any).cloudCalls);
  const pairCall = calls.find((c: any) => c.path === '/connector/v1/pair');
  expect(pairCall.body.device.capabilities.peripheralCatalog).toBeUndefined();
  expect(pairCall.body.device.capabilities.peripheralCatalogAvailable).toBe(false);
});

test('capabilities refresh job returns the combined bounded catalog payload', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await page.evaluate(() => {
    (window as any).pendingPolls.shift()([
      { jobId: 'job-cap', type: 'device.capabilities.read', idempotencyKey: 'k-cap', deadlineAt: Date.now() + 60_000, leaseExpiresAt: Date.now() + 60_000 },
    ]);
  });
  await expect.poll(() => page.evaluate(() =>
    (window as any).cloudCalls.filter((c: any) => c.path.endsWith('/result')).length)).toBe(1);
  const calls = await page.evaluate(() => (window as any).cloudCalls);
  const result = calls.find((c: any) => c.path.endsWith('/result'));
  expect(result.body.status).toBe('SUCCEEDED');
  expect(result.body.result.mqtt).toBe(true);
  expect(result.body.result.peripheralCatalog.data.gpio[0].name).toBe('Digital Output');
});

test('multibyte catalog oversize drops the catalog by UTF-8 bytes without pairing rejection', async ({ page }) => {
  await setup(page);
  // 多字节目录：UTF-16 长度低于上限但 UTF-8 字节数超限；必须按字节口径放弃目录，
  // 且配对不被拒绝（云端按目录缺失失败关闭，不产生注册拒绝）
  await page.evaluate(() => {
    const w = window as any;
    const big = structuredClone(w.PERIPHERAL_TYPES);
    const cjk = '温度传感器汉字填充'.repeat(600); // 10 字 × 600 ≈ UTF-16 6000 字符 / UTF-8 18000 字节
    big.data.gpio[0].name = cjk;
    w.PERIPHERAL_TYPES = big;
  });
  const result = await page.evaluate(async (cloud: string) => {
    return await (window as any).FastBeeAiMcpConnector.pair(cloud, 'ABCD234567', 'FBMCP2.' + 'A'.repeat(43));
  }, CLOUD);
  expect(result.ok).toBe(true);
  const calls = await page.evaluate(() => (window as any).cloudCalls);
  const pairCall = calls.find((c: any) => c.path === '/connector/v1/pair');
  const capabilities = pairCall.body.device.capabilities;
  expect(capabilities.peripheralCatalog).toBeUndefined();
  expect(capabilities.peripheralCatalogAvailable).toBe(false);
  expect(capabilities.peripheralCatalogOversize).toBe(true);
});

test('pair sends the real execution catalog with device capabilities', async ({ page }) => {
  await setup(page);
  await pair(page);
  const calls = await page.evaluate(() => (window as any).cloudCalls);
  const pairCall = calls.find((c: any) => c.path === '/connector/v1/pair');
  // 执行目录经独立的 device.executionCatalog 字段（不占能力载荷预算），能力只带状态标记
  expect(pairCall.body.device.capabilities.executionCatalog).toBeUndefined();
  expect(pairCall.body.device.capabilities.executionCatalogAvailable).toBe(true);
  const exec = pairCall.body.device.executionCatalog;
  expect(exec.schemaVersion).toBe(1);
  expect(exec.firmwareVersion).toBe('1.2.3');
  expect(exec.configRevision).toBe('rev-heartbeat');
  expect(exec.triggerTypes.map((t: any) => t.type)).toEqual([0, 1, 4, 5]);
  expect(exec.events.map((e: any) => e.id)).toEqual(['wifi_connected', 'system_boot']);
  expect(exec.actions.map((a: any) => a.value)).toEqual([0, 4, 6, 10]);
  expect(exec.actions[0].targetTypes).toEqual([12, 16, 17]);
  expect(exec.actions[1].valueSchema).toEqual({ kind: 'integer', min: 0, max: 65535,
    relaxedByReceivedValue: true, receivedValueAllowed: true });
  expect(exec.controls.gpio[0]).toEqual({ id: 'rule_1', actionType: 0, enabled: true,
    targetPeriphId: 'do1', targets: [{ id: 'do1' }] });
  const apiCalls = await page.evaluate(() => (window as any).apiCalls);
  expect(apiCalls).toContain('/api/periph-exec/trigger-types');
  expect(apiCalls).toContain('/api/periph-exec/events/static');
  expect(apiCalls).toContain('/api/periph-exec/action-types');
  expect(apiCalls).toContain('/api/periph-exec/controls?catalog=1');
  expect(apiCalls).toContain('/api/mcp/capabilities?metadata=1');
  expect(apiCalls).not.toContain('/api/mcp/config/snapshot');
});

test('pair proceeds without execution catalog when its endpoints fail and marks it unavailable', async ({ page }) => {
  await setup(page);
  await page.evaluate(() => { (window as any).execCatalogFail = true; });
  const result = await page.evaluate(async (cloud: string) => {
    return await (window as any).FastBeeAiMcpConnector.pair(cloud, 'ABCD234567', 'FBMCP2.' + 'A'.repeat(43));
  }, CLOUD);
  // 执行目录读取失败不阻断配对；云端规则工具按目录缺失失败关闭
  expect(result.ok).toBe(true);
  const calls = await page.evaluate(() => (window as any).cloudCalls);
  const pairCall = calls.find((c: any) => c.path === '/connector/v1/pair');
  expect(pairCall.body.device.executionCatalog).toBeNull();
  expect(pairCall.body.device.capabilities.executionCatalogAvailable).toBe(false);
  expect(pairCall.body.device.capabilities.executionCatalogFailed).toBe(true);
  // 外设目录不受影响
  expect(pairCall.body.device.capabilities.peripheralCatalog.data.gpio[0].value).toBe(12);
});

test('capabilities refresh job carries flags only; catalog travels on its own bounded job', async ({ page }) => {
  await setup(page);
  await page.evaluate(() => { (window as any).devMode = false; });
  await pair(page);
  expect(await page.evaluate(() => (window as any).cloudCalls.find((c: any) =>
    c.path.endsWith('/pair')).body.device.capabilities.developerModeEnabled)).toBe(false);
  await page.evaluate(() => { (window as any).devMode = true; });
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await page.evaluate(() => {
    (window as any).pendingPolls.shift()([
      { jobId: 'job-cap-exec', type: 'device.capabilities.read', idempotencyKey: 'k-capx', deadlineAt: Date.now() + 60_000, leaseExpiresAt: Date.now() + 60_000 },
    ]);
  });
  await expect.poll(() => page.evaluate(() =>
    (window as any).cloudCalls.filter((c: any) => c.path.endsWith('/result')).length)).toBe(1);
  let calls = await page.evaluate(() => (window as any).cloudCalls);
  let result = calls.find((c: any) => c.path.endsWith('/result'));
  expect(result.body.status).toBe('SUCCEEDED');
  // 能力刷新载荷只带状态标记与固件版本；目录本体不占用该载荷
  expect(result.body.result.executionCatalog).toBeUndefined();
  expect(result.body.result.executionCatalogAvailable).toBe(true);
  expect(result.body.result.firmwareVersion).toBe('1.2.3');
  expect(result.body.result.developerModeEnabled).toBe(true);

  // 独立的执行目录任务：有界载荷返回完整目录
  await page.evaluate(() => {
    (window as any).pendingPolls.shift()([
      { jobId: 'job-exec-cat', type: 'device.execution-catalog.read', idempotencyKey: 'k-exec', deadlineAt: Date.now() + 60_000, leaseExpiresAt: Date.now() + 60_000 },
    ]);
  });
  await expect.poll(() => page.evaluate(() =>
    (window as any).cloudCalls.filter((c: any) => c.path.includes('job-exec-cat')).length)).toBe(1);
  calls = await page.evaluate(() => (window as any).cloudCalls);
  result = calls.find((c: any) => c.path.includes('job-exec-cat'));
  expect(result.body.status).toBe('SUCCEEDED');
  expect(result.body.result.configRevision).toBe('rev-heartbeat');
  expect(result.body.result.actions).toHaveLength(4);
  expect(result.body.result.controls.gpio[0].id).toBe('rule_1');
});

test('malformed or duplicate catalog rows drop the whole execution catalog', async ({ page }) => {
  await setup(page);
  // 重复事件 ID：整个目录不可用（不挑选部分行伪造可用目录）
  await page.evaluate(() => {
    const w = window as any;
    const bad = structuredClone(w.STATIC_EVENTS);
    bad.data.push({ id: 'system_boot', name: '重复事件', category: '系统', type: 70 });
    w.STATIC_EVENTS = bad;
  });
  await pair(page);
  let calls = await page.evaluate(() => (window as any).cloudCalls);
  let pairCall = calls.find((c: any) => c.path === '/connector/v1/pair');
  expect(pairCall.body.device.executionCatalog).toBeNull();
  expect(pairCall.body.device.capabilities.executionCatalogAvailable).toBe(false);
});

test('action catalog without firmware metadata or with duplicate values is rejected', async ({ page }) => {
  await setup(page);
  await page.evaluate(() => {
    const w = window as any;
    const bad = structuredClone(w.ACTION_TYPES);
    delete bad.data.firmwareVersion;
    w.ACTION_TYPES = bad;
  });
  await pair(page);
  let calls = await page.evaluate(() => (window as any).cloudCalls);
  expect(calls.find((c: any) => c.path === '/connector/v1/pair')
    .body.device.capabilities.executionCatalogAvailable).toBe(false);

  await page.evaluate(() => {
    const w = window as any;
    const bad = structuredClone(w.ACTION_TYPES);
    bad.data.actions.push({ value: 0, name: 'ACTION_HIGH', requiresPeripheralTarget: true, targetTypes: [12] });
    w.ACTION_TYPES = bad;
  });
  const pairCall = await page.evaluate((cloud: string) => {
    return (window as any).FastBeeAiMcpConnector.pair(cloud, 'ABCD234567', 'FBMCP2.' + 'A'.repeat(43)).then(() =>
      (window as any).cloudCalls.filter((c: any) => c.path === '/connector/v1/pair').pop());
  }, CLOUD);
  expect(pairCall.body.device.capabilities.executionCatalogAvailable).toBe(false);
});

test('oversize execution catalog is dropped from its own bounded channel without touching capabilities', async ({ page }) => {
  await setup(page);
  // 控制目录超界：事件/触发类型已裁剪展示名，超限压力来自控制行目标引用
  await page.evaluate(() => {
    const w = window as any;
    const big = structuredClone(w.CONTROLS);
    const targets = [];
    for (let j = 0; j < 90; j++) targets.push({ id: 'target_peripheral_pad_' + String(j).padStart(8, '0') });
    for (let i = 0; i < 95; i++) {
      big.data.gpio.push({ id: 'rule_pad_' + String(i).padStart(6, '0'), name: 'x', actionType: 0,
        enabled: true, actionCount: 1, targets: targets, hasSystemAction: false, hasSetMode: false, pollTaskIndex: [] });
    }
    w.CONTROLS = big;
  });
  const result = await page.evaluate(async (cloud: string) => {
    return await (window as any).FastBeeAiMcpConnector.pair(cloud, 'ABCD234567', 'FBMCP2.' + 'A'.repeat(43));
  }, CLOUD);
  expect(result.ok).toBe(true);
  const calls = await page.evaluate(() => (window as any).cloudCalls);
  const pairCall = calls.find((c: any) => c.path === '/connector/v1/pair');
  const capabilities = pairCall.body.device.capabilities;
  expect(pairCall.body.device.executionCatalog).toBeNull();
  expect(capabilities.executionCatalogAvailable).toBe(false);
  expect(capabilities.executionCatalogOversize).toBe(true);
  expect(capabilities.peripheralCatalog.data.gpio[0].value).toBe(12);
});

test('near-boundary execution catalog DTO round-trips intact through the bounded channel', async ({ page }) => {
  await setup(page);
  // 出站 DTO 压力样本：34 动作 + 33 控制行；41 生产 schema + 32 控制上限由 ADMIN 集成用例覆盖
  await page.evaluate(() => {
    const w = window as any;
    const big = structuredClone(w.CONTROLS);
    for (let i = 0; i < 32; i++) {
      big.data.gpio.push({ id: 'rule_near_max_' + String(i).padStart(16, '0'), name: '规则',
        actionType: 0, enabled: true, actionCount: 4, targetPeriphId: 'do1',
        targets: [{ id: 'do1' }, { id: 'pwm1' }, { id: 'i2c1' }, { id: 'modbus1' }],
        hasSystemAction: false, hasSetMode: false, pollTaskIndex: [] });
    }
    w.CONTROLS = big;
    const acts = structuredClone(w.ACTION_TYPES);
    for (let v = 11; v <= 40; v++) acts.data.actions.push({ value: v, name: 'ACTION_' + v,
      requiresPeripheralTarget: true, targetTypes: [12, 16, 17],
      valueSchema: { kind: 'nonempty-text', relaxedByReceivedValue: false, receivedValueAllowed: true } });
    w.ACTION_TYPES = acts;
  });
  await pair(page);
  const pairCall = (await page.evaluate(() => (window as any).cloudCalls))
    .find((c: any) => c.path === '/connector/v1/pair');
  const exec = pairCall.body.device.executionCatalog;
  // 近上界目录完整往返：动作数量、控制行数、值 schema 均不丢
  expect(exec.actions).toHaveLength(34);
  expect(exec.controls.gpio).toHaveLength(33);
  expect(exec.controls.gpio[1].targets).toHaveLength(4);
  expect(exec.actions[1].valueSchema.kind).toBe('integer');
  expect(pairCall.body.device.capabilities.executionCatalogAvailable).toBe(true);
  expect(pairCall.body.device.capabilities.executionCatalogOversize).toBeUndefined();
});

test('revision failure marks the execution catalog fetch as failed, not merely unavailable', async ({ page }) => {
  await setup(page);
  // revision 绑定读取失败：目录整体标记失败（供云端能力刷新保留旧注册），不伪造内容
  await page.evaluate(() => { (window as any).revisionFail = true; });
  const result = await page.evaluate(async (cloud: string) => {
    return await (window as any).FastBeeAiMcpConnector.pair(cloud, 'ABCD234567', 'FBMCP2.' + 'A'.repeat(43));
  }, CLOUD);
  expect(result.ok).toBe(true);
  const calls = await page.evaluate(() => (window as any).cloudCalls);
  const capabilities = calls.find((c: any) => c.path === '/connector/v1/pair').body.device.capabilities;
  expect(capabilities.executionCatalog).toBeUndefined();
  expect(capabilities.executionCatalogAvailable).toBe(false);
  expect(capabilities.executionCatalogFailed).toBe(true);
});

test('secret submission uses only the fixed device endpoint', async ({ page }) => {
  await setup(page);
  const result = await page.evaluate(async () => {
    return await (window as any).FastBeeAiMcpConnector.submitSecret('protocol.mqtt.password', 'secret-value', 'secret-key-1');
  });
  expect(result.consumed).toBe(true);
  const calls = await page.evaluate(() => (window as any).apiPostCalls);
  expect(calls[0].path).toBe('/api/mcp/secrets/protocol.mqtt.password');
  expect(calls[0].body).toEqual({ value: 'secret-value', idempotencyKey: 'secret-key-1' });
  const cloud = await page.evaluate(() => (window as any).cloudCalls);
  expect(JSON.stringify(cloud)).not.toContain('secret-value');
});

test('network AI and weather secrets use fixed references and never reach cloud', async ({ page }) => {
  await setup(page);
  const result = await page.evaluate(async () => {
    const w = window as any;
    await w.FastBeeAiMcpConnector.submitSecret('network.staPassword', 'wifi-secret', 'secret-network');
    await w.FastBeeAiMcpConnector.submitSecret('ai.apiKey', 'model-secret', 'secret-ai');
    await w.FastBeeAiMcpConnector.submitSecret('weather.sources.local.apiKey', 'weather-secret', 'secret-weather');
    await w.FastBeeAiMcpConnector.submitSecret('weather.sources.home_weather.apiKey', 'home-weather-secret', 'secret-home-weather');
    let rejected = '';
    try {
      await w.FastBeeAiMcpConnector.submitSecret('network.enterprisePassword', 'unsupported', 'secret-unsupported');
    } catch (error: any) { rejected = error.message; }
    return { calls: w.apiPostCalls, cloud: w.cloudCalls, rejected };
  });
  expect(result.calls.map((call: any) => call.path)).toEqual([
    '/api/mcp/secrets/network.staPassword',
    '/api/mcp/secrets/ai.apiKey',
    '/api/mcp/secrets/weather.sources.local.apiKey',
    '/api/mcp/secrets/weather.sources.home_weather.apiKey',
  ]);
  expect(result.rejected).toBe('INVALID_ARGUMENT');
  expect(JSON.stringify(result.cloud)).not.toContain('wifi-secret');
  expect(JSON.stringify(result.cloud)).not.toContain('model-secret');
  expect(JSON.stringify(result.cloud)).not.toContain('weather-secret');
  expect(JSON.stringify(result.cloud)).not.toContain('home-weather-secret');
});

test('resource heartbeat contains measured values and omits unavailable fields', async ({ page }) => {
  await setup(page);
  const sample = await page.evaluate(async () => {
    const w = window as any;
    const value = await w.FastBeeAiMcpConnector.readResourceSample();
    w.apiGet = async () => ({ success: true, data: {} });
    const missing = await w.FastBeeAiMcpConnector.readResourceSample();
    return { value, missing };
  });
  expect(sample.value.dramFree).toBe(123456);
  expect(sample.value.dramMaxBlock).toBe(65536);
  expect(sample.value.psramFree).toBe(789012);
  expect(sample.value.taskStackMinFree).toBe(8192);
  expect(sample.value.mqttState).toBe('CONNECTED');
  expect(sample.value.modbusState).toBe('DISCONNECTED');
  expect(sample.value.configRevision).toBe('rev-heartbeat');
  expect(sample.value.sampledAt).toBeGreaterThan(0);
  expect(sample.missing.dramFree).toBeUndefined();
  expect(sample.missing.psramFree).toBeUndefined();
  expect(sample.missing.configRevision).toBeUndefined();
  const actual = await page.evaluate(async () => {
    const w = window as any;
    w.apiGet = async (path: string) => {
      if (path === '/api/system/metrics') return { heap: { dram_free: 123, dram_largest: 78, psram_free: 2 } };
      if (path === '/api/modbus/status') return { success: true, data: { status: 'stopped' } };
      throw new Error('unavailable');
    };
    const partial = await w.FastBeeAiMcpConnector.readResourceSample();
    w.apiGet = async () => { throw new Error('offline'); };
    return { partial, failed: await w.FastBeeAiMcpConnector.readResourceSample() };
  });
  expect(actual.partial).toMatchObject({ dramFree: 123, dramMaxBlock: 78, psramFree: 2048, modbusState: 'stopped' });
  expect(actual.failed.online).toBe(false);
  expect(actual.failed.dramFree).toBeUndefined();
});

test('poll success cannot hide consecutive heartbeat failures', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => {
    const w = window as any;
    const original = w.fetch;
    w.fetch = (url: string, opts: any) => url.endsWith('/heartbeat')
      ? Promise.resolve({ status: 503, json: async () => ({}) }) : original(url, opts);
    w.FastBeeAiMcpConnector.start();
    w.pulse = setInterval(() => w.pendingPolls.shift()?.([]), 15_000);
  });
  await page.clock.runFor(9 * 60_000 + 100);
  const status = await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status());
  expect(status).toMatchObject({ heartbeatFailures: 10, consecutiveErrors: 0, running: false, state: 'unreachable' });
});

test('all device reads fail, then a new sample restores online state', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => {
    const w = window as any;
    w.originalApiGet = w.apiGet;
    w.apiGet = async () => { throw new Error('DEVICE_API_FAILED'); };
    w.FastBeeAiMcpConnector.start();
  });
  await page.clock.runFor(60000);
  expect(await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().state)).toBe('unreachable');
  await page.evaluate(() => { (window as any).apiGet = (window as any).originalApiGet; });
  await page.clock.runFor(60000);
  expect(await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().state)).toBe('online');
});

test('heartbeat is sent while device resource sampling is still pending', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => {
    (window as any).FastBeeAiMcpConnector.start();
  });
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await page.evaluate(() => {
    (window as any).apiGet = async () => new Promise(() => {});
  });
  await page.clock.runFor(60000);
  const calls = await page.evaluate(() => (window as any).cloudCalls);
  const heartbeats = calls.filter((call: any) => call.path === '/connector/v1/heartbeat');
  expect(heartbeats).toHaveLength(2);
  expect(heartbeats[1].body).toMatchObject({ state: 'unreachable', resources: { online: false } });
  const status = await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status());
  expect(status.lastHeartbeatAt).toBeGreaterThan(0);
  expect(status.lastHeartbeatError).toBe('');
});

test('a slow revision read leaves fresh device metrics usable at the heartbeat deadline', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => {
    const w = window as any;
    w.apiGet = async (path: string) => {
      if (path === '/api/system/metrics') return { heap: { dram_free: 12345 } };
      if (path.includes('metadata=1')) return new Promise(() => {});
      throw new Error('unavailable');
    };
    w.FastBeeAiMcpConnector.start();
  });
  await page.clock.runFor(60000);
  const heartbeat = await page.evaluate(() => (window as any).cloudCalls
    .filter((c: any) => c.path.endsWith('/heartbeat')).at(-1).body);
  expect(heartbeat).toMatchObject({ state: 'online', resources: { online: true, dramFree: 12345 } });
  expect(heartbeat.resources.configRevision).toBeUndefined();
  expect(heartbeat.resources.mqttState).toBeUndefined();
});

test('a new pair discards prior heartbeat evidence and late resource samples', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await page.clock.runFor(60000);
  await page.clock.runFor(60000);
  let calls = await page.evaluate(() => (window as any).cloudCalls);
  let heartbeats = calls.filter((call: any) => call.path === '/connector/v1/heartbeat');
  expect(heartbeats).toHaveLength(3);
  expect(heartbeats[2].body.resources.configRevision).toBe('rev-heartbeat');

  await page.evaluate(() => {
    const w = window as any;
    const original = w.apiGet;
    w.originalApiGet = original;
    w.pendingResourceReads = [];
    w.apiGet = (path: string) => {
      if (['/api/system/metrics', '/api/mqtt/status', '/api/modbus/status', '/api/mcp/capabilities?metadata=1'].includes(path)) {
        return new Promise((resolve) => w.pendingResourceReads.push(() => resolve({ success: true, data: {} })));
      }
      return original(path);
    };
  });
  await page.clock.runFor(60000);
  expect(await page.evaluate(() => (window as any).pendingResourceReads.length)).toBe(1);
  await page.evaluate(() => { (window as any).apiGet = (window as any).originalApiGet; });
  await pair(page);
  const restored = await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status());
  expect(restored.lastHeartbeatAt).toBe(0);
  expect(restored.lastHeartbeatError).toBe('');
  await page.evaluate(() => (window as any).pendingResourceReads.splice(0).forEach((resolve: any) => resolve()));
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  calls = await page.evaluate(() => (window as any).cloudCalls);
  heartbeats = calls.filter((call: any) => call.path === '/connector/v1/heartbeat');
  expect(heartbeats).toHaveLength(5);
  expect(heartbeats[4].body.state).toBe('online');
  expect(heartbeats[4].body.resources).toBeUndefined();
});

test('a hanging heartbeat request times out and schedules a bounded retry', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => {
    const w = window as any;
    const original = w.fetch;
    w.fetch = (url: string, opts: any = {}) => {
      if (new URL(url).pathname === '/connector/v1/heartbeat') {
        w.cloudCalls.push({ path: '/connector/v1/heartbeat', body: JSON.parse(opts.body), auth: opts.headers?.Authorization ?? null });
        return new Promise((_resolve, reject) => {
          opts.signal?.addEventListener('abort', () => reject(new DOMException('aborted', 'AbortError')));
        });
      }
      return original(url, opts);
    };
    w.FastBeeAiMcpConnector.start();
  });
  await page.clock.runFor(30000);
  let status = await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status());
  expect(status.lastHeartbeatError).toBe('CLOUD_UNREACHABLE');
  expect(status.heartbeatFailures).toBe(1);
  await page.clock.runFor(60000);
  const calls = await page.evaluate(() => (window as any).cloudCalls);
  expect(calls.filter((call: any) => call.path === '/connector/v1/heartbeat')).toHaveLength(2);
});

test('maintenance confirmation and execute use fixed connector endpoints with token in header only', async ({ page }) => {
  await setup(page);
  await pair(page);
  const result = await page.evaluate(async () => {
    const w = window as any;
    const original = w.fetch;
    w.fetch = (url: string, opts: any = {}) => {
      const u = new URL(url);
      if (u.pathname === '/connector/v1/maintenance/confirmation') {
        w.maintenanceConfirmation = { body: JSON.parse(opts.body), auth: opts.headers.Authorization || null };
        return Promise.resolve({ status: 200, ok: true, json: async () => ({
          operationId: '11111111-2222-4333-8444-555555555555', expiresAt: Date.now() + 60000 }) });
      }
      if (u.pathname.endsWith('/execute')) {
        w.maintenanceExecute = { path: u.pathname, body: JSON.parse(opts.body), auth: opts.headers.Authorization || null };
        return Promise.resolve({ status: 200, ok: true, json: async () => ({
          operationId: '11111111-2222-4333-8444-555555555555', state: 'SUCCEEDED',
          steps: [{ accepted: true, persisted: true, readback: true, observed: false, physicalConfirmed: false }] }) });
      }
      return original(url, opts);
    };
    const request = { action: 'RESTART', target: 'device', parameters: {},
      currentRevision: 'rev-a', channel: 'DEVICE_BROWSER' };
    const challenge = await w.FastBeeAiMcpConnector.requestMaintenanceConfirmation(request);
    const executed = await w.FastBeeAiMcpConnector.executeMaintenance(challenge.operationId, request, 'CONFIRM');
    return { challenge, executed, confirmation: w.maintenanceConfirmation, execute: w.maintenanceExecute };
  });
  expect(result.challenge.operationId).toBe('11111111-2222-4333-8444-555555555555');
  expect(result.confirmation.body).toEqual({ action: 'RESTART', target: 'device', parameters: {},
    currentRevision: 'rev-a', channel: 'DEVICE_BROWSER' });
  expect(result.confirmation.auth).toBe('Bearer tok-1');
  expect(result.execute.path).toBe('/connector/v1/maintenance/operations/11111111-2222-4333-8444-555555555555/execute');
  expect(result.execute.auth).toBe('Bearer tok-1');
  expect(result.execute.body.request).toEqual(result.confirmation.body);
  expect(result.execute.body.decision).toBe('CONFIRM');
  expect(result.executed.state).toBe('SUCCEEDED');
  // token 与维护请求不得出现在 URL 中
  expect(result.execute.path).not.toContain('tok-1');
  expect(result.execute.path).not.toContain('RESTART');
});

test('maintenance helpers fail closed without a paired session', async ({ page }) => {
  await setup(page);
  const result = await page.evaluate(async () => {
    const w = window as any;
    const grab = async (fn: () => Promise<any>) => {
      try { await fn(); return ''; } catch (error: any) { return error.message; }
    };
    return {
      confirmation: await grab(() => w.FastBeeAiMcpConnector.requestMaintenanceConfirmation({ action: 'RESTART' })),
      execute: await grab(() => w.FastBeeAiMcpConnector.executeMaintenance('op-1', {}, 'CONFIRM')),
      cloudCalls: w.cloudCalls.length,
    };
  });
  expect(result).toEqual({ confirmation: 'MCP_UNPAIRED', execute: 'MCP_UNPAIRED', cloudCalls: 0 });
});

async function mockHidden(page: any, hidden: boolean) {
  await page.evaluate((value: boolean) => {
    const w = window as any;
    if (!w.__hiddenPatched) {
      w.__hiddenPatched = true;
      Object.defineProperty(document, 'hidden', { get: () => w.__hidden === true, configurable: true });
    }
    w.__hidden = value;
    document.dispatchEvent(new Event('visibilitychange'));
  }, hidden);
}

test('background allowance defaults off and hidden pauses with hidden state report', async ({ page }) => {
  await setup(page);
  await pair(page);
  // 默认关闭：不自动授权，且不作为偏好写入会话
  expect(await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().backgroundAllowed)).toBe(false);
  expect(await page.evaluate(() => window.sessionStorage.getItem('fastbee.mcp.connector.session')))
    .not.toContain('backgroundAllowed');
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await mockHidden(page, true);
  await expect.poll(() => page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().running)).toBe(false);
  const calls = await page.evaluate(() => (window as any).cloudCalls);
  const finalHeartbeat = calls.filter((c: any) => c.path === '/connector/v1/heartbeat').pop();
  expect(finalHeartbeat.body.state).toBe('hidden');
  // 回显恢复轮询（数组中保留被中止的残留条目 + 新轮询）
  await mockHidden(page, false);
  await expect.poll(() => page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().running)).toBe(true);
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(2);
});

test('setBackgroundAllowed(true) keeps polling while hidden without reporting hidden', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  // 授权只写入同一 sessionStorage 会话
  expect(await page.evaluate(() => (window as any).FastBeeAiMcpConnector.setBackgroundAllowed(true))).toBe(true);
  expect(await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().backgroundAllowed)).toBe(true);
  expect(await page.evaluate(() => window.sessionStorage.getItem('fastbee.mcp.connector.session')))
    .toContain('"backgroundAllowed":true');
  // hidden 两态之授权态：不上报 hidden/offline，轮询继续
  await mockHidden(page, true);
  await page.waitForTimeout(100);
  expect(await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().running)).toBe(true);
  let calls = await page.evaluate(() => (window as any).cloudCalls);
  expect(calls.some((c: any) => c.path === '/connector/v1/heartbeat'
    && (c.body.state === 'hidden' || c.body.state === 'offline'))).toBe(false);
  await page.evaluate(() => (window as any).pendingPolls.shift()([]));
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  // 撤销授权且页面仍 hidden：按原逻辑暂停并上报 hidden
  expect(await page.evaluate(() => (window as any).FastBeeAiMcpConnector.setBackgroundAllowed(false))).toBe(true);
  await expect.poll(() => page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().running)).toBe(false);
  calls = await page.evaluate(() => (window as any).cloudCalls);
  expect(calls.some((c: any) => c.path === '/connector/v1/heartbeat' && c.body.state === 'hidden')).toBe(true);
  expect(await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().backgroundAllowed)).toBe(false);
  // 重新授权且仍 hidden：立即恢复（数组中保留被中止的残留条目 + 新轮询）
  expect(await page.evaluate(() => (window as any).FastBeeAiMcpConnector.setBackgroundAllowed(true))).toBe(true);
  await expect.poll(() => page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().running)).toBe(true);
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(2);
});

test('pagehide offline and revoke still stop with background allowance granted', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.setBackgroundAllowed(true));
  // pagehide 即使已授权后台也中止
  await page.evaluate(() => window.dispatchEvent(new Event('pagehide')));
  await expect.poll(() => page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().running)).toBe(false);
  let calls = await page.evaluate(() => (window as any).cloudCalls);
  const finalHeartbeat = calls.filter((c: any) => c.path === '/connector/v1/heartbeat').pop();
  expect(finalHeartbeat.body.state).toBe('offline');
  expect(finalHeartbeat.keepalive).toBe(true);
  const pollsBefore = calls.filter((c: any) => c.path === '/connector/v1/jobs/poll').length;
  await page.clock.runFor(120000);
  calls = await page.evaluate(() => (window as any).cloudCalls);
  expect(calls.filter((c: any) => c.path === '/connector/v1/jobs/poll').length).toBe(pollsBefore);
  // bfcache 恢复继续轮询
  await page.evaluate(() => window.dispatchEvent(new PageTransitionEvent('pageshow', { persisted: true })));
  await expect.poll(() => page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().running)).toBe(true);
  // 离线仍暂停
  await page.evaluate(() => window.dispatchEvent(new Event('offline')));
  await expect.poll(() => page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().running)).toBe(false);
  await page.evaluate(() => window.dispatchEvent(new Event('online')));
  await expect.poll(() => page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().running)).toBe(true);
  // revoke 清除标记：状态复位且会话清除
  expect(await page.evaluate(() => (window as any).FastBeeAiMcpConnector.revoke())).toBe(true);
  const status = await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status());
  expect(status.paired).toBe(false);
  expect(status.backgroundAllowed).toBe(false);
  expect(await page.evaluate(() => window.sessionStorage.getItem('fastbee.mcp.connector.session'))).toBeNull();
  // 重新配对默认关闭：不是全局持久偏好
  await pair(page);
  expect(await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().backgroundAllowed)).toBe(false);
  expect(await page.evaluate(() => window.sessionStorage.getItem('fastbee.mcp.connector.session')))
    .not.toContain('backgroundAllowed');
  // 未配对时拒绝设置，不产生任何偏好
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.revoke());
  expect(await page.evaluate(() => (window as any).FastBeeAiMcpConnector.setBackgroundAllowed(true))).toBe(false);
  expect(await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().backgroundAllowed)).toBe(false);
});

test('background poll resume rechecks absolute token expiry and never polls with an expired token', async ({ page }) => {
  await setup(page);
  await page.evaluate(() => {
    const w = window as any;
    w.pairResponse.body.tokenExpiresAt = Date.now() + 5000;
    w.refreshOutage = true;
  });
  await pair(page);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.setBackgroundAllowed(true));
  // 模拟后台：hidden 继续工作，但定时器延迟导致续期先失败（有界退避挂起）
  await mockHidden(page, true);
  await page.clock.runFor(6000);
  expect(await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().refreshFailures))
    .toBeGreaterThan(0);
  const pollsBefore = await page.evaluate(() => (window as any).cloudCalls
    .filter((c: any) => c.path === '/connector/v1/jobs/poll').length);
  // 长轮询返回时 token 已按绝对时间到期：不携带旧 token 发起新轮询，挂起等待续期
  await page.evaluate(() => (window as any).pendingPolls.shift()([]));
  await page.waitForTimeout(100);
  expect(await page.evaluate(() => (window as any).pendingPolls.length)).toBe(0);
  let calls = await page.evaluate(() => (window as any).cloudCalls);
  expect(calls.filter((c: any) => c.path === '/connector/v1/jobs/poll').length).toBe(pollsBefore);
  // 观察首个恢复轮询，避免跨过下一次 30 秒客户端请求超时。
  await page.evaluate(() => { (window as any).refreshOutage = false; });
  for (let second = 0; second < 60; second++) {
    await page.clock.runFor(1000);
    if (await page.evaluate(() => (window as any).pendingPolls.length)) break;
  }
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  calls = await page.evaluate(() => (window as any).cloudCalls);
  const polls = calls.filter((c: any) => c.path === '/connector/v1/jobs/poll');
  expect(polls.length).toBe(pollsBefore + 1);
  expect(polls[polls.length - 1].auth).toBe('Bearer tok-2');
  expect(polls.filter((c: any) => c.auth === 'Bearer tok-1').length).toBe(1);
  const status = await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status());
  expect(status.running).toBe(true);
  expect(status.backgroundAllowed).toBe(true);
});

test('background poll suspension stays bounded when refresh keeps failing', async ({ page }) => {
  await setup(page);
  await page.evaluate(() => {
    const w = window as any;
    w.pairResponse.body.tokenExpiresAt = Date.now() + 5000;
    w.refreshOutage = true;
  });
  await pair(page);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.setBackgroundAllowed(true));
  await page.clock.runFor(6000);
  await page.evaluate(() => (window as any).pendingPolls.shift()([]));
  await page.waitForTimeout(100);
  // 续期持续失败：停机且绝不携带过期 token 轮询
  for (let i = 0; i < 80; i++) {
    await page.clock.runFor(5000);
    if (!(await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().running))) break;
  }
  const status = await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status());
  expect(status.running).toBe(false);
  expect(status.state).toBe('unreachable');
  const calls = await page.evaluate(() => (window as any).cloudCalls);
  expect(calls.filter((c: any) => c.path === '/connector/v1/jobs/poll').length).toBe(1);
  expect(calls.filter((c: any) => c.path === '/connector/v1/token/refresh').length).toBeLessThanOrEqual(10);
});

test('poll resume rechecks absolute session expiry and clears the session even when background is allowed', async ({ page }) => {
  await setup(page);
  await page.evaluate(() => {
    (window as any).pairResponse.body.sessionExpiresAt = Date.now() + 30000;
  });
  await pair(page);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.setBackgroundAllowed(true));
  // 模拟后台定时器延迟：时间越过会话上限但 cap 定时器尚未触发
  const now = await page.evaluate(() => Date.now());
  await page.clock.setSystemTime(now + 31000);
  await page.evaluate(() => (window as any).pendingPolls.shift()([]));
  await expect.poll(() => page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().running)).toBe(false);
  expect(await page.evaluate(() => window.sessionStorage.getItem('fastbee.mcp.connector.session'))).toBeNull();
  expect(await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().backgroundAllowed)).toBe(false);
  const calls = await page.evaluate(() => (window as any).cloudCalls);
  expect(calls.filter((c: any) => c.path === '/connector/v1/jobs/poll').length).toBe(1);
});

// ─── Task 13：设备自助配对码（生成码首次登记 / 已有会话登记 / 页面自动 UX） ───

for (const event of ['stop', 'offline', 'pagehide', 'replace']) {
  test(`pending self-service identity cannot submit its code after ${event}`, async ({ page }) => {
    await setup(page);
    const result = await page.evaluate(async ({ cloud, event }) => {
      const w = window as any;
      const original = w.apiGet;
      const connector = w.FastBeeAiMcpConnector;
      let release!: () => void;
      const held = new Promise<void>(resolve => { release = resolve; });
      const reached = new Promise<void>(resolve => {
        w.apiGet = async (path: string) => {
          if (path === '/api/system/capabilities') {
            resolve();
            await held;
          }
          return original(path);
        };
      });
      const stale = connector.pairDeviceGenerated(cloud, 'K7X9M2PQ4R');
      await reached;
      w.apiGet = original;
      if (event === 'stop') connector.stop();
      else if (event === 'replace') await connector.pairDeviceGenerated(cloud, 'N7X9M2PQ4R');
      else window.dispatchEvent(new Event(event));
      release();
      return { ok: (await stale).ok, calls: w.cloudCalls.filter((c: any) => c.path.endsWith('/device-pair')).length };
    }, { cloud: CLOUD, event });
    expect(result).toEqual({ ok: false, calls: event === 'replace' ? 1 : 0 });
  });
}

test('pairDeviceGenerated collects the same device info via device-pair without a license code', async ({ page }) => {
  await setup(page);
  const result = await page.evaluate(async (cloud: string) => {
    return await (window as any).FastBeeAiMcpConnector.pairDeviceGenerated(cloud, 'K7X9M2PQ4R');
  }, CLOUD);
  expect(result).toEqual({ ok: true, deviceId: 'FBE001122334455' });
  const calls = await page.evaluate(() => (window as any).cloudCalls);
  expect(calls).toHaveLength(1);
  expect(calls[0].path).toBe('/connector/v1/device-pair');
  expect(calls[0].auth).toBeNull();
  expect(calls[0].body.code).toBe('K7X9M2PQ4R');
  expect(calls[0].body.origin).toBe(ORIGIN);
  const device = calls[0].body.device;
  expect(device.deviceId).toBe('FBE001122334455');
  expect(device.macAddress).toBe('00:11:22:33:44:55');
  expect(device.chipModel).toBe('ESP32-S3');
  expect(device.firmwareVersion).toBe('1.2.3');
  expect(device.capabilities.peripheralCatalog.data.gpio[0].value).toBe(12);
  expect(device.executionCatalog.configRevision).toBe('rev-heartbeat');
  expect(device.authorizationCode).toBeUndefined();
  // 连接器 token 仍只存 sessionStorage；配对码本身绝不持久化
  const stored = await page.evaluate(() => window.sessionStorage.getItem('fastbee.mcp.connector.session'));
  expect(stored).toContain('tok-1');
  expect(stored).not.toContain('K7X9M2PQ4R');
  const localDump = await page.evaluate(() => Object.keys(window.localStorage).map((k) => window.localStorage.getItem(k)).join('|'));
  expect(localDump).not.toContain('tok-1');
  expect(localDump).not.toContain('K7X9M2PQ4R');
  expect(calls[0].path).not.toContain('K7X9M2PQ4R');
});

test('self-service grant status comes only from the cloud and stays in memory', async ({ page }) => {
  await setup(page);
  const until = await page.evaluate(async (cloud: string) => {
    const w = window as any;
    const ttl = Date.now() + 300000;
    Object.assign(w.pairResponse.body, { pairingCodeExpiresAt: ttl, pairingCodeStatus: 'ACTIVE' });
    w.heartbeatReply = { pairingCodeExpiresAt: ttl, pairingCodeStatus: 'LOCKED' };
    const result = await w.FastBeeAiMcpConnector.pairDeviceGenerated(cloud, 'K7X9M2PQ4R');
    w.FastBeeAiMcpConnector.start();
    return result.pairingCodeExpiresAt;
  }, CLOUD);
  expect(until).toBeGreaterThan(0);
  await expect.poll(() => page.evaluate(() => (window as any).FastBeeAiMcpConnector.status()))
    .toMatchObject({ pairingCodeStatus: 'LOCKED', pairingCodeExpiresAt: until });
  expect(await page.evaluate(() => window.sessionStorage.getItem('fastbee.mcp.connector.session'))).not.toContain('pairingCode');
});

test('pairDeviceGenerated failure keeps the session cleared without retrying', async ({ page }) => {
  await setup(page);
  await page.evaluate(() => { (window as any).pairResponse = { status: 403, body: { code: 'PAIRING_CODE_INVALID' } }; });
  const result = await page.evaluate(async (cloud: string) => {
    return await (window as any).FastBeeAiMcpConnector.pairDeviceGenerated(cloud, 'K7X9M2PQ4R');
  }, CLOUD);
  expect(result).toEqual({ ok: false, error: 'PAIRING_CODE_INVALID' });
  expect(await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().paired)).toBe(false);
  expect(await page.evaluate(() => window.sessionStorage.getItem('fastbee.mcp.connector.session'))).toBeNull();
  expect(await page.evaluate(() => (window as any).cloudCalls)).toHaveLength(1);
});

test('registerDevicePairingCode uses the existing bearer session and returns expiresAt', async ({ page }) => {
  await setup(page);
  await pair(page);
  const result = await page.evaluate(async () => {
    return await (window as any).FastBeeAiMcpConnector.registerDevicePairingCode('MNPQ3579BD');
  });
  expect(result.ok).toBe(true);
  expect(typeof result.expiresAt).toBe('number');
  const calls = await page.evaluate(() => (window as any).cloudCalls);
  const register = calls.find((c: any) => c.path === '/connector/v1/device-pairing-code');
  expect(register).toBeTruthy();
  expect(register.auth).toBe('Bearer tok-1');
  expect(register.body).toEqual({ code: 'MNPQ3579BD' });
  expect(register.path).not.toContain('MNPQ3579BD');
  // 会话与 token 不因登记配对码而改变
  expect(await page.evaluate(() => window.sessionStorage.getItem('fastbee.mcp.connector.session'))).toContain('tok-1');
  expect(await page.evaluate(() => window.sessionStorage.getItem('fastbee.mcp.connector.session'))).not.toContain('MNPQ3579BD');
});

test('registerDevicePairingCode fails closed without a paired session and never retries', async ({ page }) => {
  await setup(page);
  const result = await page.evaluate(async () => {
    return await (window as any).FastBeeAiMcpConnector.registerDevicePairingCode('MNPQ3579BD');
  });
  expect(result).toEqual({ ok: false, error: 'MCP_UNPAIRED' });
  expect(await page.evaluate(() => (window as any).cloudCalls)).toHaveLength(0);
});

test('generated pairing entry points reject invalid arguments before any request', async ({ page }) => {
  await setup(page);
  const result = await page.evaluate(async (cloud: string) => {
    const w = window as any;
    return {
      emptyCode: await w.FastBeeAiMcpConnector.pairDeviceGenerated(cloud, ''),
      emptyBase: await w.FastBeeAiMcpConnector.pairDeviceGenerated('', 'K7X9M2PQ4R'),
      registerEmpty: await w.FastBeeAiMcpConnector.registerDevicePairingCode(''),
    };
  }, CLOUD);
  expect(result.emptyCode).toEqual({ ok: false, error: 'INVALID_ARGUMENT' });
  expect(result.emptyBase).toEqual({ ok: false, error: 'INVALID_ARGUMENT' });
  expect(result.registerEmpty).toEqual({ ok: false, error: 'INVALID_ARGUMENT' });
  expect(await page.evaluate(() => (window as any).cloudCalls)).toHaveLength(0);
  expect(await page.evaluate(() => (window as any).apiCalls)).toHaveLength(0);
});

const RUNTIME = resolve(root, 'web-src/modules/runtime/ai.js');
const AI_PAGE = resolve(root, 'web-src/pages/ai.html');

async function installPairingPage(page: any, options: any = {}) {
  await page.clock.install();
  await page.route(ORIGIN + '/**', (route: any) =>
    route.fulfill({ contentType: 'text/html', body: '<html><body></body></html>' }));
  await page.goto(ORIGIN + '/' + (options.query ? '?' + options.query : ''));
  const { readFileSync } = await import('node:fs');
  await page.evaluate((html: string) => { document.body.innerHTML = html; },
    readFileSync(AI_PAGE, 'utf8'));
  await page.evaluate((opts: any) => {
    const w = window as any;
    w.pairingPosts = [] as any[];
    w.pairDeviceGeneratedCalls = [] as any[];
    w.registerCalls = [] as string[];
    w.pairingQueue = [] as ((value: any) => void)[];
    w.pairingResults = opts.pairingResults || [];
    w.pairingFail = opts.pairingFail === true;
    w.copied = '';
    w.opened = [] as string[];
    w.bgCalls = [] as boolean[];
    w.handoffSent = [] as { message: any; origin: string }[];
    w.open = (url: string) => { w.opened.push(url); return null; };
    if (opts.opener) {
      // 与真实浏览器一致：window.opener 可被页面赋 null 切断
      Object.defineProperty(window, 'opener', {
        configurable: true,
        writable: true,
        value: { postMessage: (message: any, origin: string) => { w.handoffSent.push({ message, origin }); } },
      });
    }
    Object.defineProperty(window.navigator, 'clipboard', {
      configurable: true,
      value: { writeText: async (text: string) => { w.copied = text; } },
    });
    w.apiGet = async (path: string) => {
      if (path === '/api/ai/config') return { success: true, data: {
        enabled: true, active: true, runtimeReason: '',
        baseUrl: 'https://api.deepseek.com', model: 'deepseek-chat', apiKeyConfigured: true,
        mcpBaseUrl: opts.cloud, localCompiled: false, useCloudAssistant: true,
        onlineAssistantUrl: 'https://www.fastbee.cn/doc/ai-assistant.html' } };
      throw new Error('unexpected GET ' + path);
    };
    w.apiPostJson = (path: string, body: any) => {
      if (path !== '/api/ai/pairing-code') throw new Error('unexpected POST ' + path);
      w.pairingPosts.push({ path, body });
      if (w.pairingFail) return Promise.reject(new Error('DEVICE_API_FAILED'));
      if (w.pairingResults.length) return Promise.resolve(w.pairingResults.shift());
      return new Promise((resolve) => w.pairingQueue.push(resolve));
    };
    w.apiPut = async () => ({ success: true, data: {} });
    w.AppState = { registerModule: (_name: string, methods: any) => { w.ai = methods; } };
    w.ModuleLoader = { loadModule: (_name: string, callback: () => void) => callback() };
    w.connectorState = opts.paired
      ? { paired: true, running: false, deviceId: 'dev-paired', cloudBase: opts.cloud,
        sessionExpiresAt: Date.now() + 8 * 3600_000 }
      : { paired: false, running: false, deviceId: null, cloudBase: null };
    w.FastBeeAiMcpConnector = {
      status: () => w.connectorState,
      start: () => { w.connectorState.running = true; return true; },
      pairDeviceGenerated: async (cloudBase: string, code: string) => {
        w.pairDeviceGeneratedCalls.push({ cloudBase, code });
        if (opts.pairError) return { ok: false, error: opts.pairError };
        // 与真实连接器一致：自助配对会话持久化 selfService 标记
        w.connectorState = { paired: true, running: false, deviceId: 'dev-auto', cloudBase,
          selfService: true };
        return { ok: true, deviceId: 'dev-auto' };
      },
      registerDevicePairingCode: async (code: string) => {
        w.registerCalls.push(code);
        return { ok: true, expiresAt: Date.now() + 5 * 60_000 };
      },
      setBackgroundAllowed: (allowed: boolean) => { w.bgCalls.push(allowed === true); return true; },
      readGlobalRevision: async () => 'rev-1',
    };
    w.FastBeeAiMcpTools = {
      resume: async () => { if (opts.resumeFails) throw new Error('MCP_UNAUTHENTICATED'); },
      configure: () => {}, cancel: () => {}, cancelAll: () => {},
      providerCatalog: () => ({ tools: [] }),
    };
    w.FastBeeAiMcpDocuments = {};
  }, { cloud: CLOUD, ...options });
  await page.addScriptTag({ path: RUNTIME });
  await page.evaluate(() => (window as any).ai.loadAiPage());
  // 旧配对码用例通过真实按钮显式触发首码；会话恢复用例保持无点击以验证不自动生成。
  if (options.paired && options.restoreExisting !== true) await page.click('#ai-pairing-refresh');
}

test('AI page restores a valid existing session without generating another pairing code', async ({ page }) => {
  await installPairingPage(page, { paired: true, restoreExisting: true, pairingResults: [
    { success: true, data: { code: 'UNUSEDCODE', expiresAt: 999999 } },
  ] });
  await expect.poll(() => page.evaluate(() => (window as any).connectorState.running)).toBe(true);
  expect(await page.evaluate(() => (window as any).pairingPosts)).toHaveLength(0);
  expect(await page.evaluate(() => (window as any).pairDeviceGeneratedCalls)).toHaveLength(0);
  expect(await page.evaluate(() => (window as any).registerCalls)).toHaveLength(0);
  await expect(page.locator('#ai-pairing-device')).toHaveText('dev-paired');
});

test('another active page produces clear recovery guidance without an automatic pairing loop', async ({ page }) => {
  await installPairingPage(page, { pairError: 'CONNECTOR_SESSION_ACTIVE', pairingResults: [
    { success: true, data: { code: 'K7X9M2PQ4R', expiresAt: 999999 } },
  ] });
  await expect(page.locator('#ai-pairing-status')).toContainText('其他页面正在连接');
  await expect(page.locator('#ai-pairing-status')).toContainText('90 秒');
  await expect(page.locator('#ai-pairing-refresh')).toBeEnabled();
  await page.clock.runFor(10_000);
  expect(await page.evaluate(() => (window as any).pairingPosts)).toHaveLength(1);
  expect(await page.evaluate(() => (window as any).pairDeviceGeneratedCalls)).toHaveLength(1);
});

test('AI page auto-generates and registers the pairing code once on entry without a generate click', async ({ page }) => {
  await installPairingPage(page, { pairingResults: [
    { success: true, data: { code: 'K7X9M2PQ4R', expiresAt: 999999 } },
  ] });
  await expect.poll(() => page.evaluate(() => (window as any).pairingPosts.length)).toBe(1);
  await expect.poll(() => page.locator('#ai-pairing-code').textContent()).toBe('K7X9M2PQ4R');
  const generated = await page.evaluate(() => (window as any).pairDeviceGeneratedCalls);
  expect(generated).toEqual([{ cloudBase: CLOUD, code: 'K7X9M2PQ4R' }]);
  expect(await page.evaluate(() => (window as any).registerCalls)).toHaveLength(0);
  await expect(page.locator('#ai-pairing-device')).toHaveText('dev-auto');
  await expect(page.locator('#ai-pairing-expiry')).toContainText('有效期');
  await expect(page.locator('#ai-pairing-status')).toContainText('已登记');
  // 配对码只在页面内存：不进 URL 或任何浏览器存储
  const storedDump = await page.evaluate(() =>
    [window.sessionStorage, window.localStorage]
      .map((s) => Object.keys(s).map((k) => s.getItem(k)).join('|')).join('|'));
  expect(storedDump).not.toContain('K7X9M2PQ4R');
  expect(page.url()).toBe(ORIGIN + '/');
  // 复制按钮只把配对码写入剪贴板
  await page.click('#ai-pairing-copy');
  await expect.poll(() => page.evaluate(() => (window as any).copied)).toBe('K7X9M2PQ4R');
  // 到期前不重复生成
  await page.clock.runFor(60000);
  expect(await page.evaluate(() => (window as any).pairingPosts.length)).toBe(1);
});

test('HTTP device page without navigator.clipboard falls back to execCommand copy with cleanup', async ({ page }) => {
  await installPairingPage(page, { pairingResults: [
    { success: true, data: { code: 'K7X9M2PQ4R', expiresAt: 999999 } },
  ] });
  await expect.poll(() => page.locator('#ai-pairing-code').textContent()).toBe('K7X9M2PQ4R');
  // HTTP 设备页（非安全上下文）：没有 navigator.clipboard，必须退化为选择 + execCommand 复制
  await page.evaluate(() => {
    const w = window as any;
    Object.defineProperty(window.navigator, 'clipboard', { configurable: true, value: undefined });
    w.execCalls = [] as string[];
    document.execCommand = (command: string) => {
      w.execCalls.push(command);
      if (command === 'copy') {
        const active = document.activeElement as HTMLTextAreaElement | null;
        w.copied = active && active.value ? active.value : '';
      }
      return true;
    };
  });
  await page.click('#ai-pairing-copy');
  await expect.poll(() => page.evaluate(() => (window as any).copied)).toBe('K7X9M2PQ4R');
  expect(await page.evaluate(() => (window as any).execCalls)).toEqual(['copy']);
  await expect(page.locator('#ai-pairing-status')).toContainText('已复制');
  // 临时元素已清理：页面不留任何包含配对码的输入元素
  expect(await page.evaluate(() => Array.from(document.querySelectorAll('textarea,input'))
    .some((el) => ((el as HTMLTextAreaElement).value || '').includes('K7X9M2PQ4R')))).toBe(false);
  // 配对码不进入 URL 或任何浏览器存储
  const storedDump = await page.evaluate(() =>
    [window.sessionStorage, window.localStorage]
      .map((s) => Object.keys(s).map((k) => s.getItem(k)).join('|')).join('|'));
  expect(storedDump).not.toContain('K7X9M2PQ4R');
  expect(page.url()).toBe(ORIGIN + '/');
});

test('paired page registers the generated code through the existing session', async ({ page }) => {
  await installPairingPage(page, { paired: true, pairingResults: [
    { success: true, data: { code: 'MNPQ3579BD', expiresAt: 999999 } },
  ] });
  await expect.poll(() => page.locator('#ai-pairing-code').textContent()).toBe('MNPQ3579BD');
  expect(await page.evaluate(() => (window as any).registerCalls)).toEqual(['MNPQ3579BD']);
  expect(await page.evaluate(() => (window as any).pairDeviceGeneratedCalls)).toHaveLength(0);
  await expect(page.locator('#ai-pairing-device')).toHaveText('dev-paired');
});

test('visible page auto-refreshes an expired code once while a hidden page never refreshes', async ({ page }) => {
  await installPairingPage(page, { paired: true, pairingResults: [
    { success: true, data: { code: 'FIRSTCODE1', expiresAt: 1 } },
    { success: true, data: { code: 'SECONDCODE', expiresAt: 2 } },
  ] });
  await expect.poll(() => page.locator('#ai-pairing-code').textContent()).toBe('FIRSTCODE1');
  // 页面可见：越过 5 分钟有效期自动更新一次并重新登记
  await page.clock.runFor(5 * 60_000 + 1000);
  await expect.poll(() => page.locator('#ai-pairing-code').textContent()).toBe('SECONDCODE');
  expect(await page.evaluate(() => (window as any).pairingPosts.length)).toBe(2);
  expect(await page.evaluate(() => (window as any).registerCalls)).toEqual(['FIRSTCODE1', 'SECONDCODE']);
});

test('hidden page does not refresh at expiry; returning visible refreshes once', async ({ page }) => {
  await installPairingPage(page, { paired: true, pairingResults: [
    { success: true, data: { code: 'FIRSTCODE1', expiresAt: 1 } },
    { success: true, data: { code: 'SECONDCODE', expiresAt: 2 } },
  ] });
  await expect.poll(() => page.locator('#ai-pairing-code').textContent()).toBe('FIRSTCODE1');
  await mockHidden(page, true);
  await page.clock.runFor(10 * 60_000);
  expect(await page.evaluate(() => (window as any).pairingPosts.length)).toBe(1);
  expect(await page.evaluate(() => (window as any).registerCalls)).toEqual(['FIRSTCODE1']);
  // 回显后立即补一次更新
  await mockHidden(page, false);
  await expect.poll(() => page.locator('#ai-pairing-code').textContent()).toBe('SECONDCODE');
  expect(await page.evaluate(() => (window as any).pairingPosts.length)).toBe(2);
});

test('manual refresh is single-flight and stale responses never overwrite the latest code', async ({ page }) => {
  await installPairingPage(page, { paired: true });
  await expect.poll(() => page.evaluate(() => (window as any).pairingQueue.length)).toBe(1);
  // 单航班：在途请求未完成时手动更新被合并，不发起第二次请求
  await page.click('#ai-pairing-refresh');
  expect(await page.evaluate(() => (window as any).pairingQueue.length)).toBe(1);
  await page.evaluate(() => (window as any).pairingQueue.shift()({
    success: true, data: { code: 'AAAAAAAAAA', expiresAt: 1 } }));
  await expect.poll(() => page.locator('#ai-pairing-code').textContent()).toBe('AAAAAAAAAA');
  expect(await page.evaluate(() => (window as any).registerCalls)).toEqual(['AAAAAAAAAA']);
  // 手动更新立即作废旧码并发起新请求
  await page.click('#ai-pairing-refresh');
  await expect.poll(() => page.evaluate(() => (window as any).pairingQueue.length)).toBe(1);
  await expect(page.locator('#ai-pairing-code')).toHaveText('—');
  // 页面重新进入后由用户显式发起新一代请求；迟到的旧响应不得覆盖
  await page.evaluate(() => (window as any).ai.loadAiPage());
  await page.click('#ai-pairing-refresh');
  await expect.poll(() => page.evaluate(() => (window as any).pairingQueue.length)).toBe(2);
  await page.evaluate(() => (window as any).pairingQueue[0]({
    success: true, data: { code: 'STALECODE1', expiresAt: 1 } }));
  await page.waitForTimeout(50);
  await expect(page.locator('#ai-pairing-code')).not.toHaveText('STALECODE1');
  await page.evaluate(() => (window as any).pairingQueue[1]({
    success: true, data: { code: 'CCCCCCCCCC', expiresAt: 2 } }));
  await expect.poll(() => page.locator('#ai-pairing-code').textContent()).toBe('CCCCCCCCCC');
  expect(await page.evaluate(() => (window as any).registerCalls)).not.toContain('STALECODE1');
});

test('pairing failure offers retry without any automatic request loop', async ({ page }) => {
  await installPairingPage(page, { paired: true, pairingFail: true });
  await expect.poll(() => page.evaluate(() => (window as any).pairingPosts.length)).toBe(1);
  await expect(page.locator('#ai-pairing-status')).toContainText('重试');
  await expect(page.locator('#ai-pairing-code')).toHaveText('—');
  await expect(page.locator('#ai-pairing-refresh')).toBeEnabled();
  // 失败绝不自动重试
  await page.clock.runFor(20 * 60_000);
  expect(await page.evaluate(() => (window as any).pairingPosts.length)).toBe(1);
  // 手动重试复用同一管线并成功
  await page.evaluate(() => { (window as any).pairingFail = false; });
  await page.evaluate(() => { (window as any).pairingResults = [
    { success: true, data: { code: 'RETRYCODE9', expiresAt: 1 } }]; });
  await page.click('#ai-pairing-refresh');
  await expect.poll(() => page.locator('#ai-pairing-code').textContent()).toBe('RETRYCODE9'.slice(0, 10));
  expect(await page.evaluate(() => (window as any).pairingPosts.length)).toBe(2);
});

test('self-service pair marks and persists status().selfService while admin pair stays unmarked', async ({ page }) => {
  await setup(page);
  const result = await page.evaluate(async (cloud: string) => {
    const w = window as any;
    await w.FastBeeAiMcpConnector.pairDeviceGenerated(cloud, 'K7X9M2PQ4R');
    const generated = w.FastBeeAiMcpConnector.status();
    const generatedStored = window.sessionStorage.getItem('fastbee.mcp.connector.session');
    await w.FastBeeAiMcpConnector.revoke();
    await w.FastBeeAiMcpConnector.pair(cloud, 'ABCD234567', 'FBMCP2.' + 'A'.repeat(43));
    const admin = w.FastBeeAiMcpConnector.status();
    const adminStored = window.sessionStorage.getItem('fastbee.mcp.connector.session');
    return { generated, generatedStored, admin, adminStored };
  }, CLOUD);
  // 自助配对会话：selfService 持久化在同一 sessionStorage 会话中
  expect(result.generated.selfService).toBe(true);
  expect(result.generatedStored).toContain('"selfService":true');
  // 旧管理员配对：默认非自助，且不向持久化会话写入该标记
  expect(result.admin.selfService).toBe(false);
  expect(result.adminStored).not.toContain('selfService');
  // 标记与配对码/凭据无关
  expect(result.generatedStored).not.toContain('K7X9M2PQ4R');
});

test('self-service sessions keep hidden polling without a background toggle while lifecycle stop boundaries remain', async ({ page }) => {
  await setup(page);
  await page.evaluate(async (cloud: string) => {
    await (window as any).FastBeeAiMcpConnector.pairDeviceGenerated(cloud, 'K7X9M2PQ4R');
    (window as any).FastBeeAiMcpConnector.start();
  }, CLOUD);
  await expect.poll(() => page.evaluate(() => (window as any).pendingPolls.length)).toBe(1);
  let status = await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status());
  expect(status.selfService).toBe(true);
  expect(status.backgroundAllowed).toBe(true);
  await mockHidden(page, true);
  await page.waitForTimeout(100);
  expect(await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().running)).toBe(true);
  let calls = await page.evaluate(() => (window as any).cloudCalls);
  expect(calls.some((c: any) => c.path === '/connector/v1/heartbeat' && c.body.state === 'hidden')).toBe(false);
  expect(await page.evaluate(() => (window as any).FastBeeAiMcpConnector.setBackgroundAllowed(false))).toBe(true);
  status = await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status());
  expect(status.backgroundAllowed).toBe(true);
  expect(status.running).toBe(true);

  await page.evaluate(() => window.dispatchEvent(new Event('pagehide')));
  await expect.poll(() => page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().running)).toBe(false);
  calls = await page.evaluate(() => (window as any).cloudCalls);
  expect(calls.filter((c: any) => c.path === '/connector/v1/heartbeat').pop().body.state).toBe('offline');
  await page.evaluate(() => window.dispatchEvent(new Event('offline')));
  expect(await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().running)).toBe(false);
  expect(await page.evaluate(() => (window as any).FastBeeAiMcpConnector.revoke())).toBe(true);
  status = await page.evaluate(() => (window as any).FastBeeAiMcpConnector.status());
  expect(status.paired).toBe(false);
  expect(status.backgroundAllowed).toBe(false);
});

test('self-service pairing enables the online entry without OAuth mcpReady', async ({ page }) => {
  await installPairingPage(page, { cloud: 'https://ca.fastbee.cn', resumeFails: true, pairingResults: [
    { success: true, data: { code: 'K7X9M2PQ4R', expiresAt: 1 } },
  ] });
  await expect.poll(() => page.locator('#ai-pairing-code').textContent()).toBe('K7X9M2PQ4R');
  // OAuth 恢复失败（mcpReady=false）不阻塞自助会话打开在线入口
  await expect(page.locator('#ai-mcp-state')).toContainText('过期');
  await expect(page.locator('#ai-open-online')).toBeEnabled();
  const guide = await page.locator('#ai-online-guide').textContent();
  expect(guide).toContain('deviceId');
  // 自助会话不得被要求恢复 OAuth
  expect(guide).not.toContain('OAuth');
  expect(guide).not.toContain('恢复会话');
  await page.click('#ai-open-online');
  const opened = await page.evaluate(() => (window as any).opened);
  expect(opened).toEqual(['https://www.fastbee.cn/doc/ai-assistant.html?deviceId=dev-auto']);
});

test('admin pairing without selfService still requires mcpReady for the online entry', async ({ page }) => {
  await installPairingPage(page, { cloud: 'https://ca.fastbee.cn', paired: true, resumeFails: true, pairingResults: [
    { success: true, data: { code: 'MNPQ3579BD', expiresAt: 1 } },
  ] });
  await expect.poll(() => page.locator('#ai-pairing-code').textContent()).toBe('MNPQ3579BD');
  // 旧管理员会话（无 selfService 标记）：mcpReady 失败时入口保持禁用并提示恢复
  await expect(page.locator('#ai-open-online')).toBeDisabled();
  const guide = await page.locator('#ai-online-guide').textContent();
  expect(guide).toContain('MCP 未就绪');
  await page.click('#ai-open-online', { force: true });
  expect(await page.evaluate(() => (window as any).opened)).toHaveLength(0);
});

// ─── Task 5：一次性自动配对交接（query 读取、登记后投递、失败关闭） ───

const HANDOFF_ID = 'a1b2c3d4e5f60718293a4b5c6d7e8f90';

test('handoff click posts the registered pairing code once to the verified online origin without opening a page', async ({ page }) => {
  await installPairingPage(page, { cloud: 'https://ca.fastbee.cn', resumeFails: true,
    query: 'onboarding=' + HANDOFF_ID, opener: true, pairingResults: [
    { success: true, data: { code: 'K7X9M2PQ4R', expiresAt: 1 } },
  ] });
  // 交接 ID 读取后立即从设备 URL 清理
  expect(page.url()).toBe(ORIGIN + '/');
  await expect.poll(() => page.locator('#ai-pairing-code').textContent()).toBe('K7X9M2PQ4R');
  await expect(page.locator('#ai-open-online')).toBeEnabled();
  // 按钮点击前不得隐式开启后台权限
  expect(await page.evaluate(() => (window as any).bgCalls)).toEqual([]);
  await page.click('#ai-open-online');
  const sent = await page.evaluate(() => (window as any).handoffSent);
  expect(sent).toEqual([{ message: { type: 'fastbee.device-ai.pairing.v1', handoffId: HANDOFF_ID,
    deviceId: 'dev-auto', code: 'K7X9M2PQ4R' }, origin: 'https://www.fastbee.cn' }]);
  expect(await page.evaluate(() => (window as any).opened)).toEqual([]);
  expect(await page.evaluate(() => (window as any).bgCalls)).toEqual([true]);
  // 一次性投递成功后切断设备页保留的 opener；页面保持打开且后台授权仍有效
  expect(await page.evaluate(() => window.opener)).toBeNull();
  expect(await page.evaluate(() => (window as any).closed)).toBe(false);
  await expect(page.locator('#ai-pairing-status')).toContainText('已发送');
  // 一次性：再次点击不重发配对码，回退为独立打开
  await page.click('#ai-open-online');
  expect(await page.evaluate(() => (window as any).handoffSent)).toHaveLength(1);
  expect(await page.evaluate(() => (window as any).opened))
    .toEqual(['https://www.fastbee.cn/doc/ai-assistant.html?deviceId=dev-auto']);
  // 配对码与交接 ID 不进入 URL 或任何浏览器存储
  const storedDump = await page.evaluate(() =>
    [window.sessionStorage, window.localStorage]
      .map((s) => Object.keys(s).map((k) => s.getItem(k)).join('|')).join('|'));
  expect(storedDump).not.toContain('K7X9M2PQ4R');
  expect(storedDump).not.toContain(HANDOFF_ID);
  expect(page.url()).toBe(ORIGIN + '/');
});

test('handoff stays silent while the pairing code registration is pending', async ({ page }) => {
  await installPairingPage(page, { cloud: 'https://ca.fastbee.cn',
    query: 'onboarding=' + HANDOFF_ID, opener: true });
  await expect.poll(() => page.evaluate(() => (window as any).pairingQueue.length)).toBe(1);
  // 未配对：按钮禁用，强制点击也不投递、不打开、不授权后台
  await expect(page.locator('#ai-open-online')).toBeDisabled();
  await page.click('#ai-open-online', { force: true });
  expect(await page.evaluate(() => (window as any).handoffSent)).toEqual([]);
  expect(await page.evaluate(() => (window as any).opened)).toEqual([]);
  expect(await page.evaluate(() => (window as any).bgCalls)).toEqual([]);
  // 登记成功后同一点击才投递固定消息
  await page.evaluate(() => (window as any).pairingQueue.shift()({
    success: true, data: { code: 'K7X9M2PQ4R', expiresAt: 1 } }));
  await expect.poll(() => page.locator('#ai-pairing-code').textContent()).toBe('K7X9M2PQ4R');
  await page.click('#ai-open-online');
  const sent = await page.evaluate(() => (window as any).handoffSent);
  expect(sent).toHaveLength(1);
  expect(sent[0].message).toEqual({ type: 'fastbee.device-ai.pairing.v1', handoffId: HANDOFF_ID,
    deviceId: 'dev-auto', code: 'K7X9M2PQ4R' });
  expect(sent[0].origin).toBe('https://www.fastbee.cn');
});

test('handoff query without an opener falls back to the standalone window.open flow', async ({ page }) => {
  await installPairingPage(page, { cloud: 'https://ca.fastbee.cn', paired: true,
    query: 'onboarding=' + HANDOFF_ID, pairingResults: [
    { success: true, data: { code: 'MNPQ3579BD', expiresAt: 1 } },
  ] });
  await expect.poll(() => page.locator('#ai-pairing-code').textContent()).toBe('MNPQ3579BD');
  await expect(page.locator('#ai-open-online')).toBeEnabled();
  await page.click('#ai-open-online');
  expect(await page.evaluate(() => (window as any).handoffSent)).toEqual([]);
  expect(await page.evaluate(() => (window as any).opened))
    .toEqual(['https://www.fastbee.cn/doc/ai-assistant.html?deviceId=dev-paired']);
  expect(await page.evaluate(() => (window as any).bgCalls)).toEqual([true]);
});

test('invalid handoff query is ignored and cleaned from the device URL', async ({ page }) => {
  await installPairingPage(page, { cloud: 'https://ca.fastbee.cn', paired: true,
    query: 'onboarding=ZZZZ-invalid', opener: true, pairingResults: [
    { success: true, data: { code: 'MNPQ3579BD', expiresAt: 1 } },
  ] });
  expect(page.url()).toBe(ORIGIN + '/');
  await expect.poll(() => page.locator('#ai-pairing-code').textContent()).toBe('MNPQ3579BD');
  await page.click('#ai-open-online');
  expect(await page.evaluate(() => (window as any).handoffSent)).toEqual([]);
  expect(await page.evaluate(() => (window as any).opened))
    .toEqual(['https://www.fastbee.cn/doc/ai-assistant.html?deviceId=dev-paired']);
});

test('handoff posts the latest registered code after a manual refresh', async ({ page }) => {
  await installPairingPage(page, { cloud: 'https://ca.fastbee.cn', paired: true,
    query: 'onboarding=' + HANDOFF_ID, opener: true, pairingResults: [
    { success: true, data: { code: 'FIRSTCODE1', expiresAt: 1 } },
    { success: true, data: { code: 'SECONDCODE', expiresAt: 2 } },
  ] });
  await expect.poll(() => page.locator('#ai-pairing-code').textContent()).toBe('FIRSTCODE1');
  await page.click('#ai-pairing-refresh');
  await expect.poll(() => page.locator('#ai-pairing-code').textContent()).toBe('SECONDCODE');
  await page.click('#ai-open-online');
  const sent = await page.evaluate(() => (window as any).handoffSent);
  expect(sent).toHaveLength(1);
  expect(sent[0].message).toEqual({ type: 'fastbee.device-ai.pairing.v1', handoffId: HANDOFF_ID,
    deviceId: 'dev-paired', code: 'SECONDCODE' });
  expect(sent[0].origin).toBe('https://www.fastbee.cn');
});

test('pagehide clears the handoff state and stale generations never post the code', async ({ page }) => {
  await installPairingPage(page, { cloud: 'https://ca.fastbee.cn',
    query: 'onboarding=' + HANDOFF_ID, opener: true });
  await expect.poll(() => page.evaluate(() => (window as any).pairingQueue.length)).toBe(1);
  await page.evaluate(() => window.dispatchEvent(new Event('pagehide')));
  // 旧代际响应迟到：离页后不得登记、不得渲染，更不得投递给 opener
  await page.evaluate(() => (window as any).pairingQueue.shift()({
    success: true, data: { code: 'STALECODE1', expiresAt: 1 } }));
  await page.waitForTimeout(50);
  expect(await page.evaluate(() => (window as any).handoffSent)).toEqual([]);
  expect(await page.evaluate(() => (window as any).opened)).toEqual([]);
  await expect(page.locator('#ai-pairing-code')).toHaveText('—');
  expect(await page.evaluate(() => (window as any).bgCalls)).toEqual([]);
});

// ─── Task 2：产品包入口在未加载面板模块时失败关闭 ───

test('product bundle entry without the panel module fails closed and issues no device requests', async ({ page }) => {
  await installPairingPage(page, { pairingResults: [
    { success: true, data: { code: 'K7X9M2PQ4R', expiresAt: 999999 } },
  ] });
  await expect.poll(() => page.evaluate(() => (window as any).pairingPosts.length)).toBe(1);
  // 云模式配对页隐藏对话工作区；入口存在于 DOM 但不在可见工作区
  await expect(page.locator('#ai-product-bundle')).toBeAttached();
  await page.evaluate(() => {
    const w = window as any;
    w.bundleProbe = { get: 0, write: 0 };
    const origGet = w.apiGet;
    w.apiGet = async (path: string) => {
      if (path !== '/api/ai/config') w.bundleProbe.get++;
      return origGet(path);
    };
    const origPost = w.apiPostJson;
    w.apiPostJson = async (path: string, body: any) => {
      if (path !== '/api/ai/pairing-code') w.bundleProbe.write++;
      return origPost(path, body);
    };
    (document.getElementById('ai-product-bundle') as HTMLButtonElement).click();
  });
  await expect(page.locator('#ai-chat-status')).toContainText('模块');
  // 失败关闭：不发起任何采集或写入请求，自助配对流程不受影响
  expect(await page.evaluate(() => (window as any).bundleProbe)).toEqual({ get: 0, write: 0 });
  expect(await page.evaluate(() => (window as any).pairingPosts.length)).toBe(1);
  await expect(page.locator('#ai-pairing-code')).toHaveText('K7X9M2PQ4R');
});


test('start and visibility resume confirm cloud presence with an immediate heartbeat', async ({ page }) => {
  await setup(page);
  await pair(page);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  await expect.poll(() => page.evaluate(() => (window as any).cloudCalls.filter((call: any) =>
    call.path === '/connector/v1/heartbeat' && call.body.state === 'online').length)).toBe(1);
  await expect.poll(() => page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().lastHeartbeatAt > 0)).toBe(true);
  await page.evaluate(() => (window as any).FastBeeAiMcpConnector.start());
  expect(await page.evaluate(() => (window as any).cloudCalls.filter((call: any) =>
    call.path === '/connector/v1/heartbeat' && call.body.state === 'online').length)).toBe(1);
  await mockHidden(page, true);
  await expect.poll(() => page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().running)).toBe(false);
  await mockHidden(page, false);
  await expect.poll(() => page.evaluate(() => (window as any).FastBeeAiMcpConnector.status().running)).toBe(true);
  await expect.poll(() => page.evaluate(() => (window as any).cloudCalls.filter((call: any) =>
    call.path === '/connector/v1/heartbeat' && call.body.state === 'online').length)).toBe(2);
});
