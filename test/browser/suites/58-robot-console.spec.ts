import { test, expect, Page } from '@playwright/test';
import { readFileSync } from 'node:fs';
import { resolve } from 'node:path';

const { selectSource } = require('../../../scripts/optional-device-features');
const source = (file: string) => readFileSync(resolve(__dirname, '../../../web-src', file), 'utf8');
const forward = '[data-key=ArrowUp]';
const view = (page: Page, name: string) => page.locator('[data-view=' + name + ']').click();

test.use({ serviceWorkers: 'block' });
test.beforeEach(async ({}, info) => {
  test.skip(info.project.name !== 'offline-ui', '只在离线项目加载隔离的页面夹具');
});

async function open(page: Page, options: {
  chassis?: boolean, microRos?: boolean, multi?: boolean, empty?: boolean, status?: Record<string, unknown>
} = {}) {
  // about:blank, all real network blocked. Only the authenticated API boundary is
  // replaced. Load the same template and JS after production capability selection.
  await page.route('**/*', route => route.abort());
  const caps = { chassis: options.chassis ?? true, microRos: options.microRos ?? false,
    dcMotor: options.chassis ?? true, microRosSensors: !!options.multi };
  await page.setContent('<!doctype html><html lang="zh-CN"><head><meta charset="utf-8"></head>' +
    '<body><div id="app-container" class="app-container"><div class="app-wrapper"><div class="main-content"><div class="header"></div><main class="content" id="content-area"></main><div class="app-footer"></div></div></div></div></body></html>');
  await page.addStyleTag({ content: source('css/main.css') });
  await page.evaluate(({ html, caps, empty, overrides }) => {
    const w = window as any;
    const state: any = w.fixture = {
      status: {
        capabilities: { ...caps, drive: caps.chassis, udp: caps.microRos, battery: true, imu: true },
        deviceName: '测试台', deviceId: 'test-01', revision: 1, owner: 'none', feedbackValid: true,
        enabled: true, available: true, estop: false, ageMs: 10, canAcquire: caps.chassis,
        canEstop: caps.chassis, canReset: caps.chassis, speedMps: 0, yawRadps: 0,
        stoppedConfirmed: true, outputUnknown: false, targetActive: false, stopPending: false,
        batteryV: 7.6, agent: { state: 'stopped', rx: 0, tx: 0 }, rosEnabled: caps.microRos,
        ...overrides
      },
      config: {
        revision: 1,
        ...(caps.chassis ? { drive: empty ?
          { model: 'none', wheels: [], diameterMm: 0, trackMm: 0, maxSpeedMps: 0 } : {
            model: 'diff2', diameterMm: 60, trackMm: 160, maxSpeedMps: 0.4,
            wheels: [1, 2].map(i => ({ motor: 'm' + i, encoder: 'e' + i, reversed: false }))
          } } : {}),
        ...(caps.microRos ? { ros: {
          transport: 'udp', host: '192.0.2.1', port: 8888, node: 'test_node', namespace: '/', domain: 0,
          mappings: [{ direction: 'pub', type: 'Float32', hz: 1, topic: '/elapsed', source: 'uptimeSeconds' }]
        } } : {})
      },
      sensors: { revision: 2, imu: { model: 'ICM42670P', busId: 'bus', address: 104, accelG: 4,
        gyroDps: 500, maxAgeMs: 200 }, battery: { source: 'adc', peripheralId: 'meter', divider: 3,
        gain: 1, offsetV: 0, alpha: 1, minV: 5, tripV: 6, recoverV: 7, maxV: 9, maxAgeMs: 500 } },
      calls: [] as any[], generation: 50, delayed: '', pending: [] as Function[], fail: '',
      unverified: false, mismatch: false, videoCalls: [] as any[], videoMode: 'jpeg'
    };
    w.fetch = async (path: string, opts: RequestInit) => {
      if (/^https?:/.test(path)) {
        const { mode, credentials, cache, redirect, referrerPolicy } = opts;
        state.videoCalls.push({ path, mode, credentials, cache, redirect, referrerPolicy });
        // A denied CORS read rejects fetch before the page can see any
        // response headers or bytes. Do not simulate a readable HTTP 403.
        if (state.videoMode === 'corsDenied') throw new TypeError('Failed to fetch');
        const headers: Record<string, string> = { 'Content-Type': 'image/jpeg' };
        if (state.videoMode === 'oversize') return new Response(new Uint8Array(262145), { headers });
        if (state.videoMode === 'broken') return new Response(new Uint8Array([255, 216, 255]), { headers });
        const image = document.createElement('canvas');
        image.width = 12;
        image.height = 8;
        const jpeg = await new Promise<Blob | null>(resolve => image.toBlob(resolve, 'image/jpeg'));
        if (state.videoMode.startsWith('stream')) {
          const scenario = state.videoMode;
          // V2 Camera_Display / app_myhttpd.cpp uses a bare numeric boundary.
          // Exercise the response shape without attributing it to ROS-WiFi.
          const demo = scenario === 'streamV2Demo';
          const boundary = demo ? '123456789000000000000987654321' : 'yahboom';
          const chunk = new Uint8Array(await jpeg!.arrayBuffer());
          const size = scenario === 'streamLarge' ? 262145 : chunk.length;
          const type = scenario === 'streamType' ? 'text/plain' : 'image/jpeg';
          const length = scenario === 'streamNoLength' ? '' : 'Content-Length: ' + size + '\r\n';
          const header = 'Content-Type: ' + type + '\r\n' + length +
            (scenario === 'streamDuplicate' ? length : '') + 'X-Timestamp: 1.450000\r\n\r\n';
          const encoder = new TextEncoder();
          const stream = new ReadableStream<Uint8Array>({
            start(controller) {
              state.streamCancelled = false;
              const write = (v: string) => controller.enqueue(encoder.encode(v));
              // Split the leading CRLF, boundary, header, JPEG and trailing CRLF.
              write('\r');
              write('\n--' + boundary.slice(0, 3));
              write(boundary.slice(3) + '\r\n');
              state.nextPart = () => {
                write(header.slice(0, 11));
                write(header.slice(11));
                controller.enqueue(chunk.slice(0, 3));
                controller.enqueue(chunk.slice(3));
                if (scenario === 'streamTruncated') return controller.close();
                write('\r');
                write('\n--' + (scenario === 'streamBoundary' ? 'wrong' : boundary) + '\r\n');
              };
              state.nextPart();
            },
            cancel() { state.streamCancelled = true; }
          });
          if (demo) {
            headers['Content-Type'] = 'multipart/x-mixed-replace;boundary=' + boundary;
            headers['Access-Control-Allow-Origin'] = '*';
            headers['X-Framerate'] = '60';
          } else headers['Content-Type'] = 'multipart/x-mixed-replace; boundary="yahboom"';
          return new Response(stream, { headers });
        }
        return new Response(jpeg, { headers });
      }
      if (!/^\/api\/robot\/(config|control|status|sensors)$/.test(path)) throw Error('unexpected API');
      const name = path.split('/').pop()!;
      const body = opts.body && JSON.parse(String(opts.body));
      const action = body?.action || name;
      state.calls.push({ name, method: opts.method, body, keepalive: opts.keepalive });
      const result = (data: any, status = 200) => new Response(JSON.stringify({
        success: status === 200, data, message: status === 200 ? '' : 'BUSY'
      }), { status });
      if (state.fail === action) return result({}, 409);
      if (state.fail === 'session') return result({}, 401);
      let data: any;
      if (name === 'control') {
        if (action === 'acquire') {
          state.status.owner = 'web';
          state.generation++;
        }
        if (action === 'release') state.status.owner = 'none';
        if (action === 'estop') {
          if (state.status.aux?.jog) {
            state.status.aux.jogLocked = true;
            delete state.status.aux.jog;
          } else state.status.estop = true;
          state.status.stoppedConfirmed = false;
        }
        if (action === 'reset') state.status.estop = false;
        if (state.status.aux?.jog && (action === 'jogAcquire' || action === 'jogStop')) {
          const reserve = action === 'jogAcquire';
          if (reserve) state.generation++;
          state.status.aux.jog.reserved = state.status.aux.busy = reserve;
        }
        data = { accepted: true, owner: state.status.owner, generation: state.generation };
        if (action === 'jogAcquire') {
          const { leaseMs, pulseMs } = state.status.aux.jog;
          Object.assign(data, { leaseMs, pulseMs });
        }
        if (action === 'estimateGeometry') data = {
          accepted: true, revision: state.config.revision, preview: true,
          suggestedDiameterMm: 62, suggestedTrackMm: 163, worstDistanceErrorM: 0.02, worstTurnErrorRad: 0.04
        };
      } else if (body) {
        const draft = body.dryRun === true;
        if (!draft) {
          state[name] = { ...(name === 'config' ? state.config : {}), ...body, revision: body.revision + 1 };
          if (name === 'config') state.status.revision = state.config.revision;
          if (state.mismatch) state[name].revision++;
        }
        data = { revision: draft ? body.revision : body.revision + 1, dryRun: draft,
          persisted: !draft && !state.unverified, readback: !draft && !state.unverified };
      } else {
        data = structuredClone(state[name]);
        if (name === 'sensors' && data.imu?.bias) {
          data.imu.bias.ax = Math.fround(data.imu.bias.ax);
          if (state.biasMismatch) data.imu.bias.ax += 0.001;
        }
      }
      if (state.delayed === action) await new Promise<void>((resolve, reject) => {
        state.pending.push(resolve);
        // The timeout case needs a real AbortSignal rejection. In the late-delivery
        // case the mock intentionally ignores cancellation until manually released.
        if (state.obeyAbort) opts.signal?.addEventListener('abort', () => reject(new DOMException('', 'AbortError')));
      });
      return result(data);
    };
    w.AppState = {
      currentPage: 'robot',
      registerModule(name: string, methods: object) {
        if (name !== 'robot' && !(caps.chassis && name === 'robot-video') &&
            !((caps.chassis || caps.microRos) && name === 'robot-axes')) throw Error(name);
        Object.assign(this, methods);
      },
      _loadModule(name: string, callback: () => void) {
        if (name !== 'robot-video') throw Error(name);
        queueMicrotask(callback);
      },
      onPageHide(name: string, fn: Function) {
        if (caps.dcMotor && name === 'robot-axes') return;
        if (name !== 'robot' || w.hidePage) throw Error(name);
        w.hidePage = fn;
      },
      changePage(name: string) {
        w.hidePage();
        this.currentPage = name;
        document.getElementById('content-area')!.replaceChildren();
      }
    };
    w.openPage = () => {
      w.AppState.currentPage = 'robot';
      document.getElementById('content-area')!.innerHTML = html;
      document.getElementById('robot-page')!.classList.add('active');
      w.AppState.loadRobotPage();
    };
  }, { html: selectSource(source('pages/robot-console.html'), caps), caps,
    empty: !!options.empty, overrides: options.status || {} });
  if (caps.chassis) await page.addScriptTag({ content: source('modules/runtime/robot-video.js') });
  if (caps.chassis || caps.microRos)
    await page.addScriptTag({ content: selectSource(source('modules/runtime/robot-axes.js'), caps) });
  await page.addScriptTag({ content: selectSource(source('modules/runtime/robot.js'), caps) });
  await page.evaluate(() => (window as any).openPage());
  await expect(page.locator('#rb-link')).toContainText('在线');
  await expect(page.locator('#rb-edit')).not.toContainText('正在处理');
}

const actions = (page: Page): Promise<any[]> => page.evaluate(() => (window as any).fixture.calls
  .filter((r: any) => r.name === 'control').map((r: any) => r.body));

async function acquire(page: Page) {
  await page.locator('#rb-acquire').click();
  await expect(page.locator('#rb-owner')).toHaveText('我在控制');
  await expect(page.locator(forward)).toBeEnabled();
}

async function hold(page: Page, selector = forward) {
  const box = (await page.locator(selector).boundingBox())!;
  await page.mouse.move(box.x + box.width / 2, box.y + box.height / 2);
  await page.mouse.down();
}

test('WEB-UX-ROBOT-101 空配置只给引导，绑定冲突和未确认方向禁止保存', async ({ page }) => {
  await open(page, { empty: true, status: { feedbackValid: false, canAcquire: false } });
  await expect(page.locator('#rb-status')).toBeVisible();
  await view(page, 'drive');
  await expect(page.locator('#rb-motion')).toContainText('绑定底盘');
  await expect(page.locator('#rb-acquire')).toBeDisabled();
  await view(page, 'manage');
  await page.selectOption('#rb-model', 'diff2');
  await page.fill('#rb-diameterMm', '65');
  await page.fill('#rb-trackMm', '160');
  await page.fill('#rb-maxSpeedMps', '0.3');
  await page.click('#rb-check');
  await expect(page.locator('#rb-result')).toContainText('方向');
  for (const [i, wheel] of (await page.locator('#rb-wheels fieldset').all()).entries()) {
    await wheel.locator('[data-field=motor]').fill('m1');
    await wheel.locator('[data-field=encoder]').fill('e' + i);
    await wheel.locator('[data-field=reversed]').selectOption('false');
  }
  await page.click('#rb-check');
  await expect(page.locator('#rb-result')).toContainText('重复绑定');
  await expect(page.locator('#rb-save')).toBeDisabled();
  expect(await actions(page)).toEqual([]);
});

test('WEB-UX-ROBOT-102 纯遥测无方向键，Agent 预检和回读，模板无动作', async ({ page }) => {
  await open(page, { chassis: false, microRos: true });
  await expect(page.locator('#rb-pad')).toHaveCount(0);
  await expect(page.locator('#rb-estop')).toBeHidden();
  await expect(page.locator('#rb-agent')).toContainText('stopped');
  await expect(page.locator('#rb-topics')).toContainText('/elapsed');
  await view(page, 'manage');
  await page.click('#rb-template');
  await expect(page.locator('#rb-diff')).toContainText('/odom_raw');
  expect(await actions(page)).toEqual([]);
  for (const host of ['127.0.0.1', '192.0.2.255']) {
    await page.fill('#rb-host', host);
    await page.click('#rb-check');
    await expect(page.locator('#rb-result')).toContainText('请检查传输、地址和端口');
    await expect(page.locator('#rb-save')).toBeDisabled();
  }
  await page.fill('#rb-host', '192.0.2.254');
  await expect(page.locator('#rb-probe')).toBeDisabled();
  await page.click('#rb-check');
  await expect(page.locator('#rb-result')).toContainText('预检通过');
  await page.click('#rb-save');
  await expect(page.locator('#rb-result')).toContainText('已保存并回读');
  const writes = await page.evaluate(() => (window as any).fixture.calls.filter((r: any) => r.method === 'POST'));
  expect(writes.map((r: any) => r.body.dryRun)).toEqual([true, undefined]);
  expect(writes[1].body.ros.host).toBe('192.0.2.254');
  await page.click('#rb-probe');
  await expect(page.locator('#rb-result')).toContainText('已受理');
  await expect(page.locator('#rb-result')).not.toContainText('连接成功');
  expect(await actions(page)).toEqual([{ action: 'probe' }]);
  await page.evaluate(() => { (window as any).fixture.config.ros.host = '192.0.2.255'; });
  await page.click('#rb-reload');
  await expect(page.locator('#rb-host')).toHaveValue('192.0.2.255');
  await expect(page.locator('#rb-probe')).toBeDisabled();
  await expect(page.locator('#rb-connect')).toBeDisabled();
  await expect(page.locator('#rb-disconnect')).toBeEnabled();
});

test('WEB-UX-ROBOT-103 本地车不依赖协议，按住行驶，键盘松手回零且不重复处理', async ({ page }) => {
  await open(page);
  await expect(page.locator('#rb-node')).toHaveCount(0);
  await expect(page.locator('#rb-drive')).toBeVisible();
  await expect(page.locator(forward)).toBeDisabled();
  expect(await actions(page)).toEqual([]);
  await acquire(page);
  await page.locator(forward).focus();
  await page.keyboard.down('ArrowUp');
  await page.keyboard.down('ArrowUp');
  await expect.poll(async () => (await actions(page)).filter(a => a.action === 'drive').length).toBeGreaterThan(1);
  await page.keyboard.up('ArrowUp');
  const calls = await actions(page);
  expect(calls[1]).toMatchObject({ action: 'drive', speedMps: 0.1, yawRadps: 0, generation: 51, sequence: 1 });
  expect(calls.at(-1).action).toBe('stop');
  expect(calls.slice(1).map(a => a.sequence)).toEqual(calls.slice(1).map((_, i) => i + 1));
  await page.waitForTimeout(240);
  expect(await actions(page)).toEqual(calls);
  await page.keyboard.down('ArrowRight');
  await page.keyboard.press('Space');
  await page.keyboard.up('ArrowRight');
  expect((await actions(page)).slice(-2).map(a => a.action)).toEqual(['drive', 'stop']);
  await view(page, 'manage');
  await expect.poll(async () => (await actions(page)).at(-1).action).toBe('release');
  await page.locator('#rb-trackMm').focus();
  await page.keyboard.press('ArrowUp');
  expect((await actions(page)).at(-1).action).toBe('release');
});

test('WEB-UX-ROBOT-104 权限和反馈分别校验，旧数据与断线均不显示停车成功', async ({ page }) => {
  await open(page, { status: { readOnly: true, canEstop: false, ageMs: 60000, speedMps: 2 } });
  await expect(page.locator('#rb-estop')).toBeDisabled();
  await expect(page.locator('#rb-acquire')).toBeDisabled();
  await expect(page.locator('#rb-motion')).toContainText('暂无有效数据');
  await view(page, 'manage');
  await expect(page.locator('#rb-model')).toBeDisabled();
  await page.evaluate(() => window.dispatchEvent(new Event('offline')));
  await expect(page.locator('#rb-link')).toContainText('失联');
  await expect(page.locator('#rb-head')).not.toContainText('已确认停止');
  expect(await actions(page)).toEqual([]);
});

test('WEB-UX-ROBOT-105 接管冲突、旧回包与急停不跟随普通动作排队', async ({ page }) => {
  await open(page, { microRos: true, status: { owner: 'ros' } });
  await page.click('#rb-acquire');
  await expect(page.locator('#rb-owner')).toContainText('ROS');
  expect(await actions(page)).toEqual([]);
  await page.evaluate(() => { (window as any).fixture.fail = 'acquire'; });
  await page.click('#rb-acquire');
  await expect(page.locator('#rb-notice')).toContainText('BUSY');
  await expect(page.locator(forward)).toBeDisabled();
  await page.evaluate(() => { (window as any).fixture.fail = ''; });
  await page.click('#rb-acquire');
  await acquire(page);
  await page.evaluate(() => { (window as any).fixture.delayed = 'drive'; });
  await page.focus(forward);
  await page.keyboard.down('ArrowUp');
  await page.evaluate(() => document.getElementById('rb-estop')!.click());
  await page.keyboard.up('ArrowUp');
  await expect(page.locator('#rb-alert')).toContainText('已锁定');
  await expect(page.locator('#rb-alert')).toContainText('结果未知');
  await page.evaluate(() => (window as any).fixture.pending.shift()());
  await page.waitForTimeout(240);
  const calls = await actions(page);
  expect(calls.filter(a => a.action === 'drive')).toHaveLength(1);
  expect(calls.filter(a => a.action === 'estop')).toHaveLength(1);
  await expect(page.locator('#rb-reset')).toBeDisabled();
  await page.evaluate(() => { (window as any).fixture.status.stoppedConfirmed = true; });
  await expect(page.locator('#rb-alert')).toContainText('已确认停止');
  await page.click('#rb-reset');
  await expect(page.locator('#rb-reset')).toBeHidden();
  await expect(page.locator(forward)).toBeDisabled();
  expect((await actions(page)).at(-1)).toEqual({ action: 'reset' });
});

test('WEB-UX-ROBOT-106 多点冲突、指针取消和失焦均停发，不接续旧触点', async ({ page }) => {
  await open(page);
  await acquire(page);
  await hold(page);
  await page.evaluate(() => {
    window.dispatchEvent(new PointerEvent('pointerdown', { pointerId: 9, pointerType: 'touch', isPrimary: false }));
  });
  await page.mouse.up();
  const first = await actions(page);
  expect(first.at(-1).action).toBe('stop');
  await page.waitForTimeout(220);
  expect(await actions(page)).toEqual(first);
  await page.evaluate(() => {
    document.addEventListener('pointerdown', e => {
      (window as any).lastPointer = e.pointerId;
    }, { once: true, capture: true });
  });
  await hold(page);
  await page.evaluate(() => {
    window.dispatchEvent(new PointerEvent('pointercancel', { pointerId: (window as any).lastPointer }));
  });
  await page.mouse.up();
  expect((await actions(page)).filter(a => a.action === 'stop')).toHaveLength(2);
  await hold(page);
  await page.evaluate(() => window.dispatchEvent(new Event('blur')));
  await page.mouse.up();
  const last = await actions(page);
  expect(last.slice(-2).map(a => a.action)).toEqual(['stop', 'release']);
  await expect(page.locator(forward)).toBeDisabled();
  await page.waitForTimeout(220);
  expect(await actions(page)).toEqual(last);
});

test('WEB-UX-ROBOT-107 后台、失联及会话过期均撤权，恢复不重放', async ({ page }) => {
  await open(page);
  await acquire(page);
  await hold(page);
  await page.evaluate(() => {
    Object.defineProperty(document, 'hidden', { configurable: true, value: true });
    document.dispatchEvent(new Event('visibilitychange'));
  });
  await page.mouse.up();
  const count = await page.evaluate(() => (window as any).fixture.calls.length);
  await page.waitForTimeout(1150);
  expect(await page.evaluate(() => (window as any).fixture.calls.length)).toBe(count);
  expect((await actions(page)).slice(-2).map(a => a.action)).toEqual(['stop', 'release']);
  await page.evaluate(() => {
    Reflect.deleteProperty(document, 'hidden');
    document.dispatchEvent(new Event('visibilitychange'));
  });
  await expect(page.locator('#rb-link')).toContainText('在线');
  await expect(page.locator(forward)).toBeDisabled();
  expect((await actions(page)).filter(a => a.action === 'acquire')).toHaveLength(1);
  await acquire(page);
  await hold(page);
  await page.evaluate(() => window.dispatchEvent(new Event('offline')));
  await page.mouse.up();
  await expect(page.locator('#rb-alert')).toContainText('结果未知');
  await expect(page.locator('#rb-retry')).toBeHidden();
  await page.evaluate(() => {
    (window as any).fixture.fail = 'session';
    window.dispatchEvent(new Event('online'));
  });
  await expect(page.locator('#rb-link')).toContainText('登录已失效');
  await expect(page.locator('#rb-retry')).toBeHidden();
  await expect(page.locator(forward)).toBeDisabled();
  expect((await actions(page)).filter(a => a.action === 'acquire')).toHaveLength(2);
});

test('WEB-UX-ROBOT-108 保存回读版本不符时保持草案，未确认前不能驾驶', async ({ page }) => {
  await open(page, { microRos: true });
  await view(page, 'manage');
  await page.fill('#rb-host', '192.0.2.22');
  await page.click('#rb-check');
  await page.evaluate(() => { (window as any).fixture.mismatch = true; });
  await page.click('#rb-save');
  await expect(page.locator('#rb-result')).toContainText('回读不一致');
  await expect(page.locator('#rb-host')).toHaveValue('192.0.2.22');
  await expect(page.locator('#rb-save')).toBeDisabled();
  const write = await page.evaluate(() => (window as any).fixture.calls.find((r: any) =>
    r.method === 'POST' && !r.body.dryRun));
  expect(Object.keys(write.body).sort()).toEqual(['revision', 'ros']);
  await view(page, 'drive');
  await expect(page.locator('#rb-acquire')).toBeDisabled();
});

test('WEB-UX-ROBOT-109 感知独立版本，修改电池不丢 IMU，不能由电压推断电量', async ({ page }) => {
  await open(page, { chassis: false, status: { feedbackValid: false, sensors: {
    battery: { valid: true, ageMs: 4 }, imu: { valid: false, ageMs: 5000 }
  } } });
  await expect(page.locator('#rb-metrics')).toContainText('7.6 V');
  await expect(page.locator('#rb-metrics')).not.toContainText('%');
  await view(page, 'manage');
  await page.click('#rb-sense summary');
  await page.click('#rb-readSensors');
  await page.fill('[data-field=gain]', '1.02');
  await page.click('#rb-checkSensors');
  await page.click('#rb-saveSensors');
  await expect(page.locator('#rb-senseResult')).toContainText('已保存并回读');
  const bindings = await page.evaluate(() => (window as any).fixture.sensors);
  expect(bindings).toMatchObject({ revision: 3, imu: { model: 'ICM42670P', busId: 'bus' },
    battery: { peripheralId: 'meter', gain: 1.02 } });
  expect(await actions(page)).toEqual([]);
});

test('WEB-UX-ROBOT-110 手机、横屏、桌面及摇杆，三视图急停可见', async ({ page }) => {
  await open(page, { microRos: true });
  for (const [width, height] of [[320, 568], [375, 667], [430, 932], [768, 1024], [844, 390], [1280, 800]]) {
    await page.setViewportSize({ width, height });
    for (const name of ['drive', 'status', 'manage']) {
      await view(page, name);
      const root = page.locator('#robot-page');
      expect(await root.evaluate(el => el.scrollWidth <= el.clientWidth + 1)).toBe(true);
      await expect(page.locator('#rb-estop')).toBeInViewport({ ratio: 1 });
      if (name === 'drive') {
        for (const selector of ['#rb-estop', '#rb-acquire', '#rb-stop', forward, '[data-limit="0.25"]']) {
          const box = (await page.locator(selector).boundingBox())!;
          expect(Math.min(box.width, box.height)).toBeGreaterThanOrEqual(48);
          expect(box.y + box.height).toBeLessThanOrEqual(height);
        }
      }
      if (name === 'manage') {
        await page.locator('#rb-probe').scrollIntoViewIfNeeded();
        await expect(page.locator('#rb-estop')).toBeInViewport({ ratio: 1 });
      }
    }
  }
  await view(page, 'drive');
  await acquire(page);
  await page.click('#rb-mode');
  const stick = (await page.locator('#rb-stick').boundingBox())!;
  await page.mouse.move(stick.x + stick.width / 2, stick.y + stick.height * 0.25);
  await page.mouse.down();
  await page.mouse.up();
  expect((await actions(page)).slice(-2).map(a => a.action)).toEqual(['drive', 'stop']);
});

test('WEB-UX-ROBOT-111 一百次重入无重复监听，旧状态回包不得改写新页面', async ({ page }) => {
  await open(page);
  const reads = await page.evaluate(async () => {
    const w = window as any, f = w.fixture;
    f.delayed = 'status';
    w.AppState.changePage('dashboard');
    w.openPage();
    f.delayed = '';
    f.status.deviceName = '重入';
    for (let i = 0; i < 100; i++) {
      w.AppState.changePage('dashboard');
      w.openPage();
      w.AppState.loadRobotPage();
      await new Promise(resolve => setTimeout(resolve, 0));
    }
    f.pending.shift()();
    return f.calls.filter((r: any) => r.name === 'status').length;
  });
  expect(reads).toBe(102);
  await expect(page.locator('#rb-name')).toContainText('重入');
  await acquire(page);
  await hold(page);
  await page.evaluate(() => (window as any).AppState.changePage('dashboard'));
  await page.mouse.up();
  const sent = await actions(page);
  expect(sent.filter(a => a.action === 'acquire' || a.action === 'release').map(a => a.action))
    .toEqual(['acquire', 'release']);
  expect(sent.at(-2).action).toBe('stop');
  const count = await page.evaluate(() => (window as any).fixture.calls.length);
  await page.waitForTimeout(1150);
  expect(await page.evaluate(() => (window as any).fixture.calls.length)).toBe(count);
});

test('WEB-UX-ROBOT-112 速度响应超时只停止并撤权，不向恢复后的页面重发', async ({ page }) => {
  await open(page);
  await acquire(page);
  await page.evaluate(() => Object.assign((window as any).fixture, { delayed: 'drive', obeyAbort: true }));
  await hold(page);
  await expect.poll(async () => (await actions(page)).at(-1).action).toBe('release');
  await page.mouse.up();
  await page.evaluate(() => (window as any).fixture.pending.shift()());
  await page.waitForTimeout(240);
  expect((await actions(page)).map(a => a.action)).toEqual(['acquire', 'drive', 'stop', 'release']);
});

test('WEB-UX-ROBOT-113 协议未启用不影响本地车，接管连点与迟到授权不触发运动', async ({ page }) => {
  await open(page, { microRos: true, status: { rosEnabled: false } });
  await page.evaluate(() => {
    (window as any).fixture.delayed = 'acquire';
    const button = document.getElementById('rb-acquire')!;
    button.click();
    button.click();
  });
  await view(page, 'status');
  await expect(page.locator('#rb-enable')).toBeVisible();
  await page.evaluate(() => (window as any).fixture.pending.shift()());
  await expect.poll(async () => (await actions(page)).map(a => a.action)).toEqual(['acquire', 'release']);
  await view(page, 'drive');
  await expect(page.locator(forward)).toBeDisabled();
});

test('WEB-UX-ROBOT-114 低压或无效反馈禁止驾驶，停机权限独立，锁定不代替停稳', async ({ page }) => {
  await open(page, { status: { readOnly: true, canAcquire: false, canEstop: true,
    outputUnknown: true, stoppedConfirmed: false, sensors: { battery: {
      valid: true, ageMs: 20, low: true, motionAllowed: false
    } } } });
  await expect(page.locator('#rb-acquire')).toBeDisabled();
  await expect(page.locator('#rb-alert')).toContainText('欠压');
  await view(page, 'manage');
  await page.click('#rb-estop');
  await expect(page.locator('#rb-alert')).toContainText('已锁定');
  await expect(page.locator('#rb-alert')).toContainText('结果未知');
  await expect(page.locator('#rb-reset')).toBeDisabled();
  expect(await actions(page)).toEqual([{ action: 'estop' }]);
});

test('WEB-UX-ROBOT-115 轮数能力与传感器有效期独立生效，过期扇区不显示畅通', async ({ page }) => {
  await open(page, { status: { capabilities: { chassis: true, maxWheels: 2, lidar: true },
    sensors: { lidar: { valid: true, ageMs: 0, maxAgeMs: 1500, minMm: [null, 530, 310] } } } });
  await view(page, 'manage');
  const model = page.locator('#rb-model');
  await expect(model).toBeEnabled();
  await expect(model).toHaveValue('diff2');
  // toBeDisabled() follows the enclosing label to its select. Check each option itself.
  await expect(model.locator('option[value=diff2]')).toHaveJSProperty('disabled', false);
  await expect(model.locator('option[value=diff4]')).toHaveJSProperty('disabled', true);
  await model.evaluate((select: HTMLSelectElement) => {
    select.value = 'diff4';
    select.dispatchEvent(new Event('change', { bubbles: true }));
  });
  await expect(model).toHaveValue('diff4');
  await page.click('#rb-check');
  await expect(page.locator('#rb-result')).toContainText('轮数');
  await expect(page.locator('#rb-save')).toBeDisabled();
  expect(await page.evaluate(() => (window as any).fixture.calls.filter((c: any) => c.method !== 'GET'))).toEqual([]);
  await view(page, 'status');
  await page.locator('#rb-status summary').click();
  await expect(page.locator('#rb-metrics')).toContainText('310 mm');
  await expect(page.locator('.rb-sectors span')).toHaveCount(3);
  await page.evaluate(() => { (window as any).fixture.status.sensors.lidar.ageMs = 5000; });
  await expect(page.locator('.rb-sectors')).toHaveCount(0);
  await expect(page.locator('#rb-metrics')).not.toContainText('310 mm');
});

const aux = { revision: 1, busy: false, cleanupPending: false };
const camera = { ip: [192, 168, 20, 30], port: 8080, path: '/image.jpg', tls: false };
const streamCamera = { ...camera, port: 81, path: '/stream', format: 'mjpeg' };
const pictures = (page: Page): Promise<any[]> => page.evaluate(() => (window as any).fixture.videoCalls);

async function calibration(page: Page, leaseMs = 2500) {
  await open(page, { status: { canAcquire: false, feedbackValid: false, motionReason: 'MOTION_BOARD_REQUIRED',
    aux: { ...aux, jogLocked: false, jog: { count: 2, milliRpm: 2000, leaseMs, pulseMs: 180, reserved: false } } } });
  await view(page, 'manage');
  await page.click('#rb-jog summary');
  await page.selectOption('#rb-wheelId', '1');
}

test('WEB-UX-ROBOT-116 云台中位只填表，越界不发动作，短鸣与云台共用接管代次和序号', async ({ page }) => {
  await open(page, { status: { aux: { ...aux, gimbal: { pan: [-30, 0, 45], tilt: [-20, 5, 30] }, beepMs: 100 } } });
  await expect(page.locator('#rb-beep')).toBeDisabled();
  await acquire(page);
  await page.click('#rb-gimbal summary');
  await page.click('#rb-center');
  await expect(page.locator('#rb-pan')).toHaveValue('0');
  await expect(page.locator('#rb-tilt')).toHaveValue('5');
  await page.fill('#rb-pan', '46');
  await page.click('#rb-turn');
  await expect(page.locator('#rb-auxResult')).toContainText('限位');
  expect(await actions(page)).toEqual([{ action: 'acquire' }]);
  await page.fill('#rb-pan', '-30');
  await page.click('#rb-turn');
  await expect(page.locator('#rb-auxResult')).toContainText('核对实物');
  await page.evaluate(() => {
    const beep = document.getElementById('rb-beep')!;
    beep.click();
    beep.click();
  });
  await expect(page.locator('#rb-beep')).toBeDisabled();
  expect(await actions(page)).toEqual([{ action: 'acquire' },
    { action: 'gimbal', panDeg: -30, tiltDeg: 5, generation: 51, sequence: 1 },
    { action: 'beep', generation: 51, sequence: 2 }]);
  await page.evaluate(() => { (window as any).fixture.status.aux.revision++; });
  await expect(page.locator('#rb-aux')).toBeHidden();
});

test('WEB-UX-ROBOT-117 单轮许可不启动，按住反转，松开即撤权', async ({ page }) => {
  await calibration(page);
  const reverse = page.locator('[data-sign="-1"]');
  await expect(reverse).toBeDisabled();
  await page.click('#rb-reserve');
  await expect(reverse).toBeEnabled();
  expect(await actions(page)).toEqual([{ action: 'jogAcquire', wheel: 1 }]);
  await expect(page.locator('#rb-wheelId')).toBeDisabled();
  await reverse.focus();
  await page.keyboard.down('Space');
  await expect(reverse).toHaveAttribute('aria-pressed', 'true');
  await page.keyboard.up('Space');
  await expect(reverse).toBeDisabled();
  const sent = await actions(page);
  expect(sent.length).toBeGreaterThanOrEqual(3);
  for (let i = 1; i < sent.length - 1; i++)
    expect(sent[i]).toEqual({ action: 'jog', generation: 51, sequence: i, direction: -1 });
  expect(sent.at(-1)).toEqual({ action: 'jogStop', generation: 51, sequence: sent.length - 1 });
  await page.waitForTimeout(230);
  expect(await actions(page)).toEqual(sent);
});

test('WEB-UX-ROBOT-118 切页后迟到的单轮许可只发撤销，过期许可也不触发点动', async ({ page }) => {
  await calibration(page, 500);
  await page.evaluate(() => { (window as any).fixture.delayed = 'jogAcquire'; });
  await page.click('#rb-reserve');
  await view(page, 'status');
  await page.evaluate(() => {
    const f = (window as any).fixture;
    f.delayed = '';
    f.pending.shift()();
  });
  await expect.poll(async () => (await actions(page)).map(a => a.action)).toEqual(['jogAcquire', 'jogStop']);
  await view(page, 'manage');
  await page.click('#rb-reserve');
  await expect.poll(async () => (await actions(page)).map(a => a.action))
    .toEqual(['jogAcquire', 'jogStop', 'jogAcquire', 'jogStop']);
  await expect(page.locator('[data-sign="1"]')).toBeDisabled();
});

test('WEB-UX-ROBOT-119 点动失焦立即停，迟到的脉冲回执不再续发', async ({ page }) => {
  await calibration(page);
  await page.click('#rb-reserve');
  const plus = '[data-sign="1"]';
  await expect(page.locator(plus)).toBeEnabled();
  await page.evaluate(() => { (window as any).fixture.delayed = 'jog'; });
  await page.locator(plus).scrollIntoViewIfNeeded();
  await hold(page, plus);
  await page.evaluate(() => {
    window.dispatchEvent(new Event('blur'));
    (window as any).fixture.pending.shift()();
  });
  await page.mouse.up();
  await page.waitForTimeout(230);
  expect(await actions(page)).toEqual([{ action: 'jogAcquire', wheel: 1 },
    { action: 'jog', direction: 1, generation: 51, sequence: 1 },
    { action: 'jogStop', generation: 51, sequence: 2 }]);
});

test('WEB-UX-ROBOT-120 只读图传须手动开启，独立请求不带凭证，切页清空画面', async ({ page }) => {
  await open(page, { status: { readOnly: true, aux: { ...aux, video: camera } } });
  await expect(page.locator('#rb-acquire')).toBeDisabled();
  expect(await pictures(page)).toEqual([]);
  await page.click('#rb-watch');
  await expect(page.locator('#rb-preview')).toBeVisible();
  await expect(page.locator('#rb-preview')).toHaveAttribute('width', '12');
  expect((await pictures(page))[0]).toEqual({ path: 'http://192.168.20.30:8080/image.jpg',
    mode: 'cors', credentials: 'omit', redirect: 'error', cache: 'no-store', referrerPolicy: 'no-referrer' });
  await view(page, 'status');
  await expect(page.locator('#rb-preview')).toBeHidden();
  await expect(page.locator('#rb-preview')).toHaveAttribute('width', '1');
  const calls = await pictures(page);
  await page.waitForTimeout(600);
  expect(await pictures(page)).toEqual(calls);
  expect(await actions(page)).toEqual([]);
});

test('WEB-UX-ROBOT-121 未受信地址、超限帧和截断帧不得显示或自动重试', async ({ page }) => {
  await open(page, { status: { aux: { ...aux, video: { ...camera, ip: [127, 0, 0, 1] } } } });
  await expect(page.locator('#rb-watch')).toBeHidden();
  await page.evaluate(video => { (window as any).fixture.status.aux.video = video; }, camera);
  for (const mode of ['oversize', 'broken']) {
    await page.evaluate(value => { (window as any).fixture.videoMode = value; }, mode);
    await page.click('#rb-watch');
    await expect(page.locator('#rb-videoStatus')).toContainText('图传不可用');
    await expect(page.locator('#rb-preview')).toBeHidden();
    await page.waitForTimeout(600);
  }
  expect(await pictures(page)).toHaveLength(2);
});

test('WEB-UX-ROBOT-122 标定急停独立锁存，无反馈时不宣称停稳，网页不能复位', async ({ page }) => {
  await open(page, { status: { canAcquire: false, canEstop: undefined, estop: undefined, feedbackValid: false,
    reason: 'MOTION_FEEDBACK_REQUIRED', aux: { ...aux, jogLocked: false,
      jog: { count: 2, milliRpm: 2000, leaseMs: 2500, pulseMs: 180, reserved: false } } } });
  await view(page, 'manage');
  await page.click('#rb-jog summary');
  await page.click('#rb-reserve');
  await expect(page.locator('[data-sign="1"]')).toBeEnabled();
  await page.click('#rb-estop');
  await expect(page.locator('#rb-alert')).toContainText('标定急停已锁定');
  await expect(page.locator('#rb-alert')).not.toContainText('已确认停止');
  await expect(page.locator('#rb-reset')).toBeHidden();
  await expect(page.locator('#rb-jog')).toBeHidden();
  expect((await actions(page)).map(a => a.action)).toEqual(['jogAcquire', 'estop', 'jogStop']);
});

test('WEB-UX-ROBOT-123 轮径试算和填入草案均无输出，未保存时禁止申请点动', async ({ page }) => {
  await open(page, { status: {
    capabilities: { chassis: true, odometry: true },
    odometry: { ageMs: 1, signedDistanceM: 0.02, turnRad: 0.04 },
    aux: { ...aux, jogLocked: false, jog: { count: 2, milliRpm: 2000, leaseMs: 2500, pulseMs: 180, reserved: false } }
  } });
  await view(page, 'manage');
  const wizard = page.locator('#rb-calibration');
  await wizard.locator('summary').click();
  const estimate = wizard.getByRole('button', { name: '试算轮径和轮距' });
  await estimate.click();
  await expect(wizard.getByRole('status')).toContainText('正反方向');
  expect(await actions(page)).toEqual([]);
  const straight = [[1, 1.02], [-1, -1.02], [1, 1.02], [-1, -1.02]];
  const turns = [[2, 2.04], [-2, -2.04], [2, 2.04], [-2, -2.04]];
  for (const [index, value] of [...straight, ...turns].flat().entries())
    await wizard.locator('input').nth(index).fill(String(value));
  await estimate.click();
  await expect(wizard.getByRole('status')).toContainText('建议轮径');
  await expect(page.locator('#rb-diameterMm')).toHaveValue('60');
  await wizard.getByRole('button', { name: '填入草案' }).click();
  await expect(page.locator('#rb-diameterMm')).toHaveValue('62');
  await expect(page.locator('#rb-trackMm')).toHaveValue('163');
  await expect(page.locator('#rb-reserve')).toBeDisabled();
  expect(await actions(page)).toEqual([{ action: 'estimateGeometry', revision: 1, straight, turns }]);
  expect(await page.evaluate(() => (window as any).fixture.calls.filter(
    (item: any) => item.name === 'config' && item.method === 'POST'))).toEqual([]);
});

test('WEB-UX-ROBOT-124 辅助绑定失效关闭图传，旧能力不能恢复输出', async ({ page }) => {
  await open(page, { status: { aux: { ...aux, video: camera, beepMs: 120, jogLocked: false,
    jog: { count: 2, milliRpm: 2000, leaseMs: 2500, pulseMs: 180, reserved: false } } } });
  await page.click('#rb-watch');
  await expect(page.locator('#rb-preview')).toBeVisible();
  await page.evaluate(() => { (window as any).fixture.status.auxReason = 'AUX_REVIEW_REQUIRED'; });
  await expect(page.locator('#rb-aux')).toBeHidden();
  await expect(page.locator('#rb-preview')).toHaveAttribute('width', '1');
  const paused = await pictures(page);
  await view(page, 'manage');
  await expect(page.locator('#rb-jog')).toBeHidden();
  await view(page, 'status');
  await page.locator('#rb-status summary').click();
  await expect(page.locator('#rb-detail')).toContainText('AUX_REVIEW_REQUIRED');
  await page.waitForTimeout(600);
  expect(await pictures(page)).toEqual(paused);
  expect(await actions(page)).toEqual([]);
});

test('WEB-UX-ROBOT-125 图传流逐帧处理拆包，关闭时取消唯一连接', async ({ page }) => {
  await open(page, { status: { readOnly: true, aux: { ...aux, video: streamCamera } } });
  await page.evaluate(() => { (window as any).fixture.videoMode = 'stream'; });
  await page.click('#rb-watch');
  const status = page.locator('#rb-videoStatus');
  await expect(status).toContainText('已接收图片 1');
  await page.waitForTimeout(180);
  await page.evaluate(() => (window as any).fixture.nextPart());
  await expect(status).toContainText('已接收图片 2');
  await expect(page.locator('#rb-preview')).toHaveAttribute('height', '8');
  await view(page, 'status');
  await expect(page.locator('#rb-preview')).toHaveAttribute('height', '1');
  expect(await page.evaluate(() => (window as any).fixture.streamCancelled)).toBe(true);
  expect(await pictures(page)).toEqual([{ path: 'http://192.168.20.30:81/stream',
    mode: 'cors', credentials: 'omit', redirect: 'error', cache: 'no-store', referrerPolicy: 'no-referrer' }]);
  expect(await actions(page)).toEqual([]);
});

test('WEB-UX-ROBOT-129 离页后解析器加载完毕不能打开图传', async ({ page }) => {
  await open(page, { status: { readOnly: true, aux: { ...aux, video: streamCamera } } });
  await page.evaluate(() => {
    const w = window as any;
    w.AppState._loadModule = (name: string, callback: () => void) => {
      if (name !== 'robot-video') throw Error(name);
      w.finishVideoLoad = callback;
    };
  });
  await page.click('#rb-watch');
  await page.evaluate(() => {
    const w = window as any;
    w.AppState.changePage('dashboard');
    w.finishVideoLoad();
  });
  expect(await pictures(page)).toEqual([]);
  expect(await actions(page)).toEqual([]);
});

test('WEB-UX-ROBOT-126 图传拒绝错端口、错误协议、缺失或重复长度、超限帧与截断流', async ({ page }) => {
  await open(page, { status: { aux: { ...aux, video: { ...streamCamera, port: 9999 } } } });
  await expect(page.locator('#rb-watch')).toBeHidden();
  expect(await pictures(page)).toEqual([]);
  await page.evaluate(video => { (window as any).fixture.status.aux.video = video; }, streamCamera);
  const modes = ['jpeg', 'streamType', 'streamLarge', 'streamNoLength', 'streamDuplicate',
    'streamBoundary', 'streamTruncated'];
  for (const mode of modes) {
    await page.evaluate(value => { (window as any).fixture.videoMode = value; }, mode);
    await page.click('#rb-watch');
    await expect(page.locator('#rb-videoStatus')).toContainText('图传不可用');
    await expect(page.locator('#rb-preview')).toBeHidden();
  }
  expect(await pictures(page)).toHaveLength(modes.length);
  expect(await actions(page)).toEqual([]);
});

test('WEB-UX-ROBOT-127 图传流静默后取消并抹去旧帧，恢复状态不重连', async ({ page }) => {
  await open(page, { status: { aux: { ...aux, video: streamCamera } } });
  await page.evaluate(() => { (window as any).fixture.videoMode = 'stream'; });
  await page.click('#rb-watch');
  await expect(page.locator('#rb-preview')).toBeVisible();
  await expect(page.locator('#rb-videoStatus')).toContainText('图传超时，已关闭');
  await expect(page.locator('#rb-preview')).toHaveAttribute('width', '1');
  expect(await page.evaluate(() => (window as any).fixture.streamCancelled)).toBe(true);
  await page.waitForTimeout(600);
  expect(await pictures(page)).toHaveLength(1);
});

test('WEB-UX-ROBOT-128 跨源图传被拒绝后清空画面，不降级或自动重连', async ({ page }) => {
  await open(page, { status: { readOnly: true, aux: { ...aux, video: streamCamera } } });
  await page.evaluate(() => { (window as any).fixture.videoMode = 'corsDenied'; });
  await page.click('#rb-watch');
  await expect(page.locator('#rb-videoStatus')).toContainText('图传不可用');
  await expect(page.locator('#rb-preview')).toBeHidden();
  await expect(page.locator('#rb-preview')).toHaveAttribute('width', '1');
  await expect(page.locator('#rb-watch')).toHaveText('查看图传');
  const expected = { path: 'http://192.168.20.30:81/stream', mode: 'cors', credentials: 'omit',
    redirect: 'error', cache: 'no-store', referrerPolicy: 'no-referrer' };
  const refreshes = () => page.evaluate(() =>
    (window as any).fixture.calls.filter((call: any) => call.name === 'status').length);
  const previous = await refreshes();
  await page.evaluate(() => { (window as any).fixture.videoMode = 'streamV2Demo'; });
  await expect.poll(refreshes).toBeGreaterThan(previous);
  expect(await pictures(page)).toEqual([expected]);
  await expect(page.locator('#rb-preview')).toBeHidden();
  await page.click('#rb-watch');
  await expect(page.locator('#rb-preview')).toBeVisible();
  await expect(page.locator('#rb-videoStatus')).toContainText('已接收图片 1');
  await page.click('#rb-watch');
  expect(await pictures(page)).toEqual([expected, expected]);
  expect(await actions(page)).toEqual([]);
});

const posts = (page: Page): Promise<any[]> => page.evaluate(() =>
  (window as any).fixture.calls.filter((r: any) => r.method === 'POST'));

const integratedStatus = {
  capabilities: { chassis: true, maxWheels: 4, fullScan: true, maxSectors: 64, lidar: true, imu: true, battery: true,
    odometry: true, microRos: true, udp: true },
  agent: { state: 'stopped', multiMapping: true, scalarPublisher: true, batteryPublisher: true,
    scanPublisher: true, imuPublisher: true, odometryPublisher: true, controlSubscriber: true,
    generation: 3, controlArmed: false, rejected: 7, tx: 1, rx: 2, controlReason: 'APPROVAL_REQUIRED' }
};

test('WEB-UX-ROBOT-130 四轮对照只显示参考与草案，容量匹配不能预填方向或驱动', async ({ page }) => {
  await page.setViewportSize({ width: 320, height: 740 });
  await open(page, { empty: true, status: {
    capabilities: { chassis: true, maxWheels: 4 },
    board: { registered: false, yahboom: { id: 'yahboom-microros-robot', module: 'ESP32-S3-WROOM-1U-N4R2',
      capacityMatch: true, verified: false, reason: 'AUX_YAHBOOM_N4R2_UNVERIFIED',
      pins: { m1: [4, 5, 6, 7], expansion: [35, 36] } } }
  } });
  await view(page, 'manage');
  await page.click('#rb-board summary');
  const board = page.locator('#rb-board');
  await expect(board).toContainText('容量匹配，实物待核验');
  await expect(board).toContainText('AUX_YAHBOOM_N4R2_UNVERIFIED');
  await expect(board).toContainText('GPIO 4 / 5 / 6 / 7');
  await expect(board).toContainText('M3 · 右前');
  await expect(page.locator('#rb-model')).toHaveValue('none');
  await page.selectOption('#rb-model', 'diff4');
  await expect(page.locator('#rb-wheels fieldset')).toHaveCount(4);
  for (const item of await page.locator('#rb-wheels [data-field]').all()) await expect(item).toHaveValue('');
  await page.locator('#rb-wheels [data-field=motor]').first().fill('front_left');
  await expect(board).toContainText('front_left');
  await expect(board).toContainText('4 / 4 · 请核对');
  expect(await board.evaluate(node => node.scrollWidth <= node.clientWidth + 1)).toBe(true);
  expect(await posts(page)).toEqual([]);
});

test('WEB-UX-ROBOT-145 导入逐轮清单只生成草案，不能替换未保存内容或沿用旧修订', async ({ page }) => {
  await page.setViewportSize({ width: 320, height: 740 });
  await open(page, { empty: true, status: { capabilities: { chassis: true, maxWheels: 4 } } });
  await view(page, 'manage');
  await page.click('#rb-board > summary');
  await page.click('#rb-board details > summary');
  const panel = page.locator('#rb-board');
  const sheet = panel.locator('textarea');
  const use = panel.getByRole('button', { name: '填入底盘草案' });
  const body = '60 170 0.2\nfl a +\nrl b -\nfr c +\nrr d -';
  for (const invalid of [body.replace('b -', 'a -'), body.replace('d -', 'd'), body.replace('60', '1e9')]) {
    await sheet.fill(invalid);
    await use.click();
    await expect(page.locator('#rb-model')).toHaveValue('none');
  }
  await sheet.fill(body);
  await use.click();
  await expect(page.locator('#rb-model')).toHaveValue('diff4');
  await expect(page.locator('#rb-wheels [data-field=reversed]').nth(1)).toHaveValue('true');
  await expect(use).toBeDisabled();
  await expect(page.locator('#rb-save')).toBeDisabled();
  await sheet.fill('');
  await panel.getByRole('button', { name: '从表单提取' }).click();
  await expect(sheet).toHaveValue(body);
  expect(await panel.evaluate(node => node.scrollWidth <= node.clientWidth + 1)).toBe(true);
  expect(await posts(page)).toEqual([]);
  await page.click('#rb-check');
  await expect(page.locator('#rb-result')).toContainText('预检通过');
  await page.click('#rb-save');
  await expect(page.locator('#rb-result')).toContainText('已保存并回读');
  await expect(sheet).toHaveValue('');
  expect(await actions(page)).toEqual([]);
});

test('WEB-UX-ROBOT-131 三发四收逐行填草案，预检只送变更分支，保存后回读无控制动作', async ({ page }) => {
  await page.setViewportSize({ width: 320, height: 740 });
  await open(page, { microRos: true, multi: true, status: integratedStatus });
  await view(page, 'manage');
  await page.click('#rb-protocol summary');
  await page.fill('#rb-namespace', '/car');
  await page.click('#rb-mappings button');
  await page.click('#rb-template');
  await expect(page.locator('#rb-diff')).toContainText('/car/cmd_vel');
  for (const source of ['imu', 'base', 'scan', 'cmd_vel', 'beep', 'servo_s1', 'servo_s2']) {
    await page.locator('[data-suggest="' + source + '"]').click();
  }
  const rows = page.locator('#rb-mappings fieldset');
  await expect(rows).toHaveCount(7);
  await expect(page.locator('#rb-save')).toBeDisabled();
  expect(await page.locator('#robot-page').evaluate(node => node.scrollWidth <= node.clientWidth + 1)).toBe(true);
  expect(await posts(page)).toEqual([]);
  await page.click('#rb-check');
  await expect(page.locator('#rb-result')).toContainText('预检通过');
  const dry = await posts(page);
  expect(dry).toHaveLength(1);
  expect(dry[0].body).toMatchObject({ revision: 1, dryRun: true });
  expect(dry[0].body).not.toHaveProperty('drive');
  expect(dry[0].body.ros.mappings.map((m: any) => [m.topic, m.type, m.direction])).toEqual([
    ['/car/imu', 'Imu', 'pub'], ['/car/odom_raw', 'Odometry', 'pub'], ['/car/scan', 'LaserScan', 'pub'],
    ['/car/cmd_vel', 'Twist', 'sub'], ['/car/beep', 'UInt16', 'sub'],
    ['/car/servo_s1', 'Int32', 'sub'], ['/car/servo_s2', 'Int32', 'sub']
  ]);
  await page.click('#rb-save');
  await expect(page.locator('#rb-result')).toContainText('已保存并回读');
  await view(page, 'status');
  await expect(page.locator('#rb-topics')).toContainText('↓ /car/cmd_vel');
  await expect(page.locator('#rb-agent')).toContainText('未授权控制');
  await expect(page.locator('#rb-agent')).toContainText('APPROVAL_REQUIRED');
  await expect(page.locator('#rb-agent')).toContainText('拒绝次数 7');
  expect(await actions(page)).toEqual([]);
});

test('WEB-UX-ROBOT-138 整车草案比较与回退保留当前修订，撤销只在内存中完成', async ({ page }) => {
  await open(page, { microRos: true, multi: true, status: integratedStatus });
  await view(page, 'manage');
  await page.click('#rb-board summary');
  const panel = page.locator('#rb-board');
  const undo = panel.getByRole('button', { name: '撤销修改' });
  await expect(panel).toContainText('2 / 4 · ✓');
  await expect(undo).toBeHidden();
  await page.fill('#rb-trackMm', '172');
  await page.click('#rb-check');
  await expect(panel).toContainText('160 → 172');
  await page.click('#rb-save');
  await expect(page.locator('#rb-result')).toContainText('已保存并回读');
  await expect(undo).toBeEnabled();
  await undo.click();
  await expect(page.locator('#rb-trackMm')).toHaveValue('160');
  await expect(page.locator('#rb-save')).toBeDisabled();
  await expect(undo).toBeHidden();
  expect(await posts(page)).toHaveLength(2);
  await page.click('#rb-check');
  await expect(panel).toContainText('172 → 160');
  expect((await posts(page))[2].body).toMatchObject({ revision: 2, dryRun: true, drive: { trackMm: 160 } });
  expect(await actions(page)).toEqual([]);
});

test('WEB-UX-ROBOT-132 重复源、保留话题、缓存键和总频率逐项校验', async ({ page }) => {
  await open(page, { microRos: true, multi: true, status: integratedStatus });
  await view(page, 'manage');
  await page.click('#rb-add');
  const row = page.locator('#rb-mappings fieldset').last();
  await page.click('#rb-check');
  await expect(page.locator('#rb-result')).toContainText('重复');
  await row.locator('[data-field=source]').selectOption('cache.');
  await row.locator('[data-field=type]').selectOption('Bool');
  await row.locator('[data-field=topic]').fill('/car/light');
  await row.locator('[data-cache]').fill('..');
  await page.click('#rb-check');
  await expect(page.locator('#rb-result')).toContainText('数据源');
  await row.locator('[data-cache]').fill('light_state');
  await row.locator('[data-field=topic]').fill('/car/odom');
  await page.click('#rb-check');
  await expect(page.locator('#rb-result')).toContainText('话题用途');
  await row.locator('[data-field=topic]').fill('/car/light');
  await row.locator('[data-field=hz]').fill('10');
  await page.click('#rb-check');
  await expect(page.locator('#rb-result')).toContainText('总发布频率');
  expect(await posts(page)).toEqual([]);
  await row.locator('[data-field=hz]').fill('9');
  await page.click('#rb-check');
  await expect(page.locator('#rb-result')).toContainText('预检通过');
  expect((await posts(page))[0].body.ros.mappings[1]).toEqual({
    topic: '/car/light', direction: 'pub', type: 'Bool', source: 'cache.light_state', hz: 9
  });
  await row.locator('[data-field=hz]').fill('11');
  await expect(page.locator('#rb-save')).toBeDisabled();
  expect(await actions(page)).toEqual([]);
});

test('WEB-UX-ROBOT-133 ROS 在控时禁止改写，授权状态与断开、急停独立', async ({ page }) => {
  await open(page, { microRos: true, multi: true, status: { ...integratedStatus, owner: 'ros',
    agent: { ...integratedStatus.agent, state: 'running', busy: true, controlArmed: true, controlReason: '' } } });
  await view(page, 'status');
  await expect(page.locator('#rb-agent')).toContainText('现场已授权');
  await view(page, 'manage');
  await expect(page.locator('#rb-form')).toHaveJSProperty('disabled', true);
  await expect(page.locator('#rb-host')).toBeDisabled();
  await expect(page.locator('#rb-save')).toBeDisabled();
  await expect(page.locator('#rb-connect')).toBeDisabled();
  await expect(page.locator('#rb-probe')).toBeDisabled();
  await expect(page.locator('#rb-estop')).toBeEnabled();
  await page.click('#rb-disconnect');
  await expect(page.locator('#rb-result')).toContainText('已受理');
  expect(await actions(page)).toEqual([{ action: 'disconnect' }]);
  await page.evaluate(() => {
    const state = (window as any).fixture.status;
    state.owner = 'none';
    state.agent.controlArmed = false;
    state.agent.state = 'stopping';
  });
  await view(page, 'status');
  await expect(page.locator('#rb-agent')).toContainText('stopping');
  await expect(page.locator('#rb-agent')).not.toContainText('现场已授权');
  await view(page, 'manage');
  await expect(page.locator('#rb-form')).toHaveJSProperty('disabled', true);
  await expect(page.locator('#rb-host')).toBeDisabled();
  await expect(page.locator('#rb-save')).toBeDisabled();
});

test('WEB-UX-ROBOT-134 偏置、欠压和扇区告警须完整有效，变更预检回读和过期显示', async ({ page }) => {
  await open(page, { chassis: false, status: {
    capabilities: { battery: true, imu: true, lidar: true, fullScan: false, maxSectors: 32 },
    sensors: { imu: { valid: true, ageMs: 1, calibrated: true },
      lidar: { valid: true, ageMs: 1, maxAgeMs: 1800, minMm: [null, 115], sectorIndex: 1, tripMm: 150, alarm: true } }
  } });
  await expect(page.locator('#rb-metrics')).toContainText('已补偿');
  await expect(page.locator('#rb-metrics')).toContainText('已触发');
  await page.evaluate(() => {
    const f = (window as any).fixture;
    f.status.sensors.lidar.ageMs = 5000;
    f.sensors.lidar = { model: 'MS200', uartId: 'scan_uart', sectors: 12, maxAgeMs: 300, fullScan: false };
  });
  await expect(page.locator('#rb-metrics')).not.toContainText('已触发');
  await expect(page.locator('#rb-metrics')).not.toContainText('未触发');
  await view(page, 'manage');
  await page.click('#rb-sense summary');
  await page.click('#rb-readSensors');
  const input = (name: string) => page.locator('#rb-bindings [data-field="' + name + '"]');
  await expect(input('fullScan').locator('option[value=true]')).toHaveJSProperty('disabled', true);
  await expect(input('fullScan')).toBeHidden();
  await expect(page.locator('#rb-bindings')).toContainText('robot:lidarNear');
  await expect(page.locator('#rb-bindings')).toContainText('robot:batteryLow');
  await input('recoverV').fill('6');
  await page.click('#rb-checkSensors');
  await expect(page.locator('#rb-senseResult')).toContainText('电池标定');
  await input('recoverV').fill('7');
  await input('ax').fill('0.02');
  await page.click('#rb-checkSensors');
  await expect(page.locator('#rb-senseResult')).toContainText('六轴偏置');
  for (const name of ['ay', 'az', 'gx', 'gy', 'gz']) await input(name).fill('0');
  await input('tripMm').fill('150');
  await input('sectorIndex').fill('12');
  await page.click('#rb-checkSensors');
  await expect(page.locator('#rb-senseResult')).toContainText('扇区编号');
  expect(await posts(page)).toEqual([]);
  await input('sectorIndex').fill('0');
  await page.click('#rb-checkSensors');
  await page.click('#rb-saveSensors');
  await expect(page.locator('#rb-senseResult')).toContainText('已保存并回读');
  const writes = await posts(page);
  expect(writes.map(r => [r.name, r.body.dryRun])).toEqual([['sensors', true], ['sensors', undefined]]);
  expect(writes[1].body).toMatchObject({
    imu: { bias: { ax: 0.02, ay: 0, az: 0, gx: 0, gy: 0, gz: 0 } },
    lidar: { sectorIndex: 0, tripMm: 150 }, battery: { tripV: 6, recoverV: 7 }
  });
  await expect(input('sectorIndex')).toHaveValue('0');
  await expect(input('ax')).toHaveValue('0.02');
  await page.evaluate(() => { (window as any).fixture.biasMismatch = true; });
  await input('ax').fill('0.03');
  await page.click('#rb-checkSensors');
  await page.click('#rb-saveSensors');
  await expect(page.locator('#rb-senseResult')).toContainText('回读不一致');
});

test('WEB-UX-ROBOT-135 串口只在独占绑定后可探测，单发档无多话题选择', async ({ page }) => {
  await open(page, { chassis: false, microRos: true, status: {
    capabilities: { microRos: true, serial: true, udp: false },
    agent: { state: 'stopped', serialBound: false, scalarPublisher: true, multiMapping: false }
  } });
  await view(page, 'manage');
  await page.evaluate(() => Object.assign((window as any).fixture.config.ros, { transport: 'serial', host: '' }));
  await page.click('#rb-reload');
  await expect(page.locator('#rb-transport')).toHaveValue('serial');
  await expect(page.locator('#rb-host')).toBeHidden();
  await expect(page.locator('#rb-add')).toBeDisabled();
  await page.click('#rb-template');
  await expect(page.locator('[data-suggest]')).toHaveCount(0);
  await expect(page.locator('[data-batch]')).toHaveCount(0);
  await expect(page.locator('#rb-probe')).toBeDisabled();
  await page.evaluate(() => { (window as any).fixture.status.agent.serialBound = true; });
  await expect(page.locator('#rb-probe')).toBeEnabled();
  expect(await posts(page)).toEqual([]);
});

test('WEB-UX-ROBOT-136 分开发送与接收模板，撤销后重新预检，保留原有发布', async ({ page }) => {
  await page.setViewportSize({ width: 320, height: 740 });
  await open(page, { microRos: true, multi: true, status: integratedStatus });
  await view(page, 'manage');
  await page.click('#rb-protocol summary');
  await page.fill('#rb-namespace', '/car');
  await page.click('#rb-template');
  const batch = (kind: string) => page.locator('#rb-diff [data-batch=' + kind + ']');
  const rows = page.locator('#rb-mappings fieldset');
  await batch('pub').click();
  await expect(rows).toHaveCount(4);
  await expect(rows.first().locator('[data-field=topic]')).toHaveValue('/elapsed');
  await batch('sub').click();
  await expect(rows).toHaveCount(8);
  await expect(batch('pub')).toHaveCount(0);
  await expect(page.locator('#rb-save')).toBeDisabled();
  expect(await posts(page)).toEqual([]);
  await page.click('#rb-check');
  await expect(page.locator('#rb-result')).toContainText('预检通过');
  const first = (await posts(page))[0].body;
  expect(first.dryRun).toBe(true);
  expect(first.ros.mappings.map((m: any) => m.hz)).toEqual([1, 20, 20, 10, 20, 1, 10, 10]);
  await batch('undo').click();
  await expect(rows).toHaveCount(4);
  await expect(page.locator('#rb-save')).toBeDisabled();
  await page.click('#rb-check');
  await expect(page.locator('#rb-result')).toContainText('预检通过');
  const second = (await posts(page))[1].body;
  expect(second.dryRun).toBe(true);
  expect(second.ros.mappings.map((m: any) => m.topic)).toEqual(
    ['/elapsed', '/car/imu', '/car/odom_raw', '/car/scan']);
  await page.click('#rb-save');
  await expect(page.locator('#rb-result')).toContainText('已保存并回读');
  await page.click('#rb-template');
  await expect(batch('undo')).toHaveCount(0);
  expect(await actions(page)).toEqual([]);
});

test('WEB-UX-ROBOT-137 裁剪草案不加整帧扫描，编辑或命名冲突不得覆盖', async ({ page }) => {
  await open(page, { microRos: true, multi: true, status: {
    ...integratedStatus, agent: { ...integratedStatus.agent, scanPublisher: false }
  } });
  await view(page, 'manage');
  await page.click('#rb-protocol summary');
  await page.click('#rb-template');
  const rows = page.locator('#rb-mappings fieldset');
  const init = page.locator('#rb-diff [data-batch=pub]');
  await init.click();
  await expect(rows).toHaveCount(3);
  await expect(rows.last().locator('[data-field=topic]')).toHaveValue('/odom_raw');
  await rows.last().locator('[data-field=topic]').fill('/other/odom_raw');
  await expect(page.locator('[data-batch=undo]')).toHaveCount(0);
  await rows.nth(1).locator('button').click();
  await expect(init).toHaveCount(0);
  await expect(rows.last().locator('[data-field=topic]')).toHaveValue('/other/odom_raw');
  expect(await posts(page)).toEqual([]);
});
