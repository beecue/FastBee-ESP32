import { env, expect, test } from '../fixtures/base.fixture';
import { copyFileSync, mkdirSync, readFileSync, writeFileSync, existsSync } from 'node:fs';
import path from 'node:path';
import type { Page, Request } from '@playwright/test';
import { offlineSuiteDir } from '../evidence-paths';

const source = process.env.FASTBEE_PANEL_SOURCE === '1';
const out = offlineSuiteDir('screen-gallery');
const canvas = '#sp-editor-canvas';
const styleModule = /\/js\/modules\/screen-panel-style\.js(?:\?|$)/;

// The dashboard timer can finish during a long gallery capture. Match its
// exact read pair. Unknown, mixed or malformed batches must still fail.
function isDashboardRead(req: Request) {
  return req.method() === 'POST' && req.url() === new URL('/api/batch', env.baseURL).href &&
    req.postData() === JSON.stringify({ requests: [{ url: '/api/system/info' }, { url: '/api/network/status' }] });
}

const temp = 'modbus.boiler.temperature', rh = 'i2c.room.humidity', speed = 'can.motor.rpm';
const captions = [
  '桌面工作区', '手机工作区 · 390 px', '组件库', '自定义颜色', '组件属性', '数据来源 · Modbus',
  '多选与对齐', '深色主题', '浅色主题', '全彩覆盖', 'S3 · 家居 480 × 480', 'S3 · 温湿度与语音布局 480 × 480',
  'S3 · 仪表 480 × 480', 'P4 · 工业中控 1024 × 600', 'P4 · 家居 1024 × 600',
  'P4 · 监控离线占位 1024 × 600（无视频流）', 'SPI · 320 × 240', '黑白配色 · 128 × 128（未接 OLED 驱动）',
  '数据离线与读取失败', '空白页面', '高对比度', '旋转 90°', '粘贴空间不足拦截', '全屏预览',
  'P4 · 与 C++ 光栅场景相同的读数和布局', '布局容量超限拦截', '点阵背景 · PNG 本地转换',
  '读数质量与阈值 · 相同数值，只有有效数据触发颜色', '内置工业仪表盘', '内置智慧家居', '内置环境监测',
  'P4 · 摄像头与人员检测状态模拟（固定输入，不请求视频）', '单页模板 · 更多菜单与导出入口'
];

async function capture(page: Page, id: number, selector?: string) {
  mkdirSync(out, { recursive: true });
  const options = { path: path.join(out, id + '.png'), animations: 'disabled' as const };
  if (selector) await page.locator(selector).screenshot(options);
  else await page.screenshot(options);
  const entries = captions.map((label, i) => existsSync(path.join(out, i + 1 + '.png'))
    ? '<figure><a href="' + (i + 1) + '.png"><img loading="lazy" alt="' + label + '" src="' + (i + 1) +
      '.png"></a><figcaption>' + (i + 1) + ' · ' + label + '</figcaption></figure>' : '').join('');
  const reference = process.env.FASTBEE_SCREEN_PREVIEW_DIR;
  let comparison = '';
  if (reference && existsSync(path.join(out, '25.png'))) {
    for (const file of ['r24-industrial-1024.png', 'r24-palette-dark.png']) {
      copyFileSync(path.join(reference, file), path.join(out, file));
    }
    comparison = '<h2>1024 × 600 工业面板对照</h2>' +
      '<p>同一组读数、卡片坐标和配色。设备温度 32.8 超过阈值 30。请分别检查数值、边界、字体和仪表形状。' +
      '左侧使用浏览器字体，右侧由生产 C++ 分条渲染器在主机输出，均为模拟。' +
      '<a href="r24-palette-dark.png">查看 480 × 480 配色光栅</a></p>' +
      '<main><figure><a href="25.png"><img alt="Web 预览" src="25.png"></a><figcaption>浏览器预览</figcaption></figure>' +
      '<figure><a href="r24-industrial-1024.png"><img alt="C++ 光栅" src="r24-industrial-1024.png"></a>' +
      '<figcaption>C++ RGB565 光栅</figcaption></figure></main>';
  }
  writeFileSync(path.join(out, 'index.html'), '<!doctype html><html lang="zh-CN"><meta charset="UTF-8">' +
    '<meta name="viewport" content="width=device-width,initial-scale=1"><title>FastBee 屏幕面板 · 离线模拟</title>' +
    '<style>body{max-width:1440px;margin:auto;padding:4vw;background:#101722;color:#d4e8f8;font:16px/1.6 system-ui}' +
    'main{display:grid;gap:24px;grid-template-columns:repeat(auto-fit,minmax(min(100%,480px),1fr))}' +
    'figure{margin:0;padding:12px;background:#1e2c3d;border-radius:12px}img{display:block;width:100%;height:420px;object-fit:contain}' +
    'h1,figcaption,a{color:#85e4dc}figcaption{padding:10px 0 0}</style><h1>FastBee · 屏幕面板</h1><p>' +
    (source ? '源码' : 'gzip 发布资源') + ' / Chromium 离线模拟。尺寸为逻辑像素，浏览器按窗口缩放。点击查看原图。' +
    '数据来自本地固定样例，界面截图不证明硬件、音视频、资源准入或固件像素一致性。</p>' +
    comparison + '<h2>界面与布局</h2><main>' + entries + '</main></html>');
}

async function open(page: Page, pages: object[] = [], photoWidth?: number) {
  expect(['127.0.0.1', '127.0.0.2', 'localhost', '[::1]']).toContain(new URL(page.url()).hostname);
  expect(new URL(page.url()).origin).toBe(new URL(env.baseURL).origin);
  expect((await page.request.post('/api/test/smart-panel-reset')).ok()).toBeTruthy();
  if (pages.length) {
    const { data } = await (await page.request.get('/api/screen-panel/config')).json();
    data.config.pages = pages;
    expect((await page.request.post('/api/screen-panel/config', {
      data: { config: data.config, expectedRevision: data.revision },
    })).ok()).toBeTruthy();
  }
  if (source) {
    for (const file of ['pages/screen-panel.html', 'css/screen-panel.css',
      'js/modules/screen-panel.js', 'js/modules/screen-panel-model.js', 'js/modules/screen-panel-geometry.js',
      'js/modules/screen-panel-style.js']) {
      const input = path.resolve(__dirname, '../../../web-src', file.replace('js/modules/', 'modules/runtime/'));
      await page.route('**/' + file + '*', route => route.fulfill({ body: readFileSync(input),
        contentType: file.endsWith('.js') ? 'application/javascript' : file.endsWith('.css') ? 'text/css' : 'text/html' }));
    }
  }
  await page.route(/\/api\/screen-panel\/(config|state)(?:\?|$)/, async route => {
    if (route.request().method() !== 'GET') return route.continue();
    const response = await route.fetch(), json = await response.json();
    json.data.capabilities = { ...json.data.capabilities, palette: true, pixelArt: true, photo: true, photoWidth };
    if (json.data.items) {
      json.data.items[temp].value = '24.8';
      Object.assign(json.data.items, {
        'fixture.temperature': { value: '32.8', unit: 'C', quality: 'good' },
        'fixture.speed': { value: '1450', unit: 'rpm', quality: 'good' },
        'fixture.uptime': { value: '126', unit: 'h', quality: 'good' },
        'fixture.stale': { value: '32.8', unit: 'C', quality: 'stale' },
        'fixture.offline': { value: '32.8', unit: 'C', quality: 'offline' },
        'fixture.error': { value: '32.8', unit: 'C', quality: 'error' },
        'system.network': { value: 'connected', quality: 'good' },
        'system.wifiRssi': { value: '-56', unit: 'dBm', quality: 'good' },
        'system.cameraActive': { value: '1', quality: 'good' },
        'system.cameraRegistered': { value: '1', quality: 'good' },
        'system.cameraStreaming': { value: '0', quality: 'good' },
        'system.cameraPresence': { value: '1', quality: 'good' },
        'system.cameraPresenceSeconds': { value: '36', unit: 's', quality: 'good' },
        'system.cameraCount': { value: '4', unit: '次', quality: 'good' },
      });
      json.data.items.camera = { quality: 'offline', text: '未接入' };
      json.data.items.sensor = { quality: 'error' };
    }
    await route.fulfill({ response, json });
  });
  await page.waitForFunction(() => (window as any).AppState?._featureStatusReady);
  const entry = page.locator('.menu-item[data-page="screen-panel"]');
  await expect(entry).toHaveCount(1);
  const script = page.waitForResponse(/\/js\/modules\/screen-panel\.js(?:\?|$)/);
  await entry.click();
  if (!source) expect((await script).headers()['content-encoding']).toBe('gzip');
  else await script;
  await page.waitForFunction(() => (window as any).AppState?._spModel?.loaded);
  await expect(page.locator(canvas)).toBeVisible();
}

type Widget = [string, string, string?, object?];
const room: Widget[] = [['室内温度', 'value', temp], ['空气湿度', 'gauge', rh],
  ['客厅灯', 'switch', 'rule.living-light'], ['离家场景', 'action', 'rule.away-scene']];
const dial: Widget[] = [['锅炉温度', 'gauge', temp], ['空气湿度', 'gauge', rh],
  ['主轴转速', 'bar', speed, { max: 2400, precision: 0 }], ['湿度', 'bar', rh]];

function scene(id: string, title: string, widgets: Widget[], width = 480, height = 480, extra = {}) {
  const cols = Math.min(widgets.length || 1, width > 900 ? 3 : 2);
  const rows = Math.ceil(widgets.length / cols);
  const w = Math.floor((width - 12 * (cols + 1)) / cols), h = Math.floor((height - 12 * (rows + 1)) / rows);
  return { id, title, logicalWidth: width, logicalHeight: height, layoutMode: 'canvas', rotation: 0,
    cards: widgets.map(([title, visualType, ref, fields], i) => ({
      id: id + '_' + i, title, visualType,
      ...(visualType === 'switch' || visualType === 'action' ? { kind: 'control', controlRef: ref, requireConfirmation: true }
        : visualType === 'voice-chat' ? { kind: 'system', systemActionId: visualType, visualType: 'action' }
        : { kind: 'data', sourceRef: ref }),
      rect: { x: 12 + (i % cols) * (w + 12), y: 12 + Math.floor(i / cols) * (h + 12), w, h }, ...fields
    })), ...extra };
}

async function preview(page: Page, scenes: ReturnType<typeof scene>[], ids: number[]) {
  await open(page, scenes);
  for (const [i, item] of scenes.entries()) {
    await page.locator('#sp-page-tabs [data-page-id="' + item.id + '"]').click();
    const toggle = page.locator(item.logicalWidth >= 1024 ? '#sp-fullscreen' : '#sp-preview-toggle');
    await toggle.click();
    const surface = page.locator(canvas);
    await expect(surface).toHaveAttribute('data-logical-width', String(item.logicalWidth));
    await expect(surface).toHaveAttribute('data-logical-height', String(item.logicalHeight));
    await expect(surface.locator('.sp-panel-card')).toHaveCount(item.cards.length);
    const issues = await surface.evaluate(root => {
      const bounds = root.getBoundingClientRect();
      const rects = Array.from(root.querySelectorAll('.sp-panel-card,.sp-device-footer'), c => c.getBoundingClientRect());
      return rects.filter((r, i) => r.left < bounds.left - 1 || r.top < bounds.top - 1 || r.bottom > bounds.bottom + 1 ||
        r.right > bounds.right + 1 || !r.width || !r.height || rects.slice(i + 1).some(other =>
          Math.min(r.right, other.right) > Math.max(r.left, other.left) + 1 &&
          Math.min(r.bottom, other.bottom) > Math.max(r.top, other.top) + 1)).length;
    });
    expect(issues, item.title).toEqual(0);
    await expect(surface).not.toContainText('\uFFFD');
    await capture(page, ids[i], canvas);
    if (item.title === '离线') {
      await expect(surface).toContainText('离线');
      await expect(surface).toContainText('读取失败');
    }
    if (item.title === '家居') {
      await expect(surface.locator('[data-kind="control"] button').first()).toBeDisabled();
      const control = surface.locator('[data-kind="control"]').first();
      await expect(control).toHaveCSS('pointer-events', 'none');
      const box = (await control.boundingBox())!;
      await page.mouse.click(box.x + 8, box.y + 8);
    }
    await toggle.click();
  }
  const { data } = await (await page.request.get('/api/test/smart-panel-state')).json();
  for (const api of ['screen-panel/execute', 'system/restart', 'periph-exec/run']) {
    expect(data.requestCounts['POST /api/' + api] || 0).toBe(0);
  }
}

test.use({ viewport: { width: 1600, height: 1024 }, serviceWorkers: 'block' });

test('WEB-PANEL-DESIGN-01 主题、家居、语音与仪表布局', async ({ authPage: page }) => {
  await preview(page, [
    scene('home', '深色', dial), scene('light', '浅色', dial, 480, 480, { themeId: 'light' }),
    scene('color', '全彩', dial, 480, 480, { palette: { background: '#210d3d', card: '#3c1b5a', accent: '#ffbd56', text: '#fff6eb' } }),
    scene('living', '家居', room), scene('voice', '语音', [room[0], room[1], ['语音助手', 'voice-chat']]),
    scene('meter', '仪表', dial, 480, 480, { background: { presetId: 'grid' } }),
  ], [8, 9, 10, 11, 12, 13]);
});

test('WEB-PANEL-DESIGN-02 P4 离线布局与异常数据', async ({ authPage: page }) => {
  const camera: Widget = ['摄像头', 'status', 'camera'];
  await preview(page, [
    scene('home', '产线', [...dial, ['电机转速', 'value', speed, { precision: 0 }], ['环境温度', 'value', temp]], 1024, 600),
    scene('living', '家居', room, 1024, 600, { themeId: 'light' }),
    scene('video', '监控', [camera, ['环境湿度', 'value', rh]], 1024, 600),
    scene('offline', '离线', [camera, ['温度探头', 'value', 'sensor']], 1024, 600),
  ], [14, 15, 16, 19]);
});

test('WEB-PANEL-DESIGN-03 小尺寸、黑白、空页面、高对比与旋转', async ({ authPage: page }) => {
  await preview(page, [
    scene('home', '温湿度', room.slice(0, 2), 320, 240),
    scene('mono', '湿度', [['湿度', 'value', rh]], 128, 128,
      { palette: { background: '#000000', card: '#000000', text: '#ffffff', accent: '#ffffff' } }),
    scene('blank', '空页', []), scene('contrast', '对比', dial, 480, 480, { themeId: 'high-contrast' }),
    scene('rotated', '旋转', room.slice(0, 2), 320, 240, { rotation: 90 })
  ], [17, 18, 20, 21, 22]);
});

test('WEB-PANEL-DESIGN-07 复现 C++ industrial-1024 数值、阈值和几何', async ({ authPage: page }) => {
  const industrial = scene('home', '首页', [
    ['设备温度', 'gauge', 'fixture.temperature', { highAt: 30, highColor: '#ff6941' }],
    ['空气湿度', 'gauge', rh], ['电机转速', 'gauge', 'fixture.speed', { precision: 0, max: 2000 }],
    ['网络状态', 'status', 'system.network'], ['运行时间', 'value', 'fixture.uptime', { precision: 0 }],
    ['无线信号', 'value', 'system.wifiRssi', { precision: 0 }],
  ], 1024, 600, { palette: { background: '#080829', card: '#10204a', text: '#eeffff', accent: '#29dede' } });
  industrial.cards.forEach((card, i) => {
    card.rect = { x: 14 + (i % 3) * 336, y: 14 + Math.floor(i / 3) * 278, w: 324, h: 266 };
  });
  await preview(page, [industrial], [25]);
  await expect(page.locator('[data-card-id="home_0"] .sp-card-value')).toHaveCSS('color', 'rgb(255, 105, 65)');
});

test('WEB-PANEL-DESIGN-12 摄像头只读快照不会开启视频', async ({ authPage: page }) => {
  const cameraRequests: string[] = [];
  page.on('request', request => {
    const url = new URL(request.url());
    if (/^\/api\/(camera|video)(\/|$)/.test(url.pathname)) cameraRequests.push(url.pathname);
  });
  await preview(page, [scene('home', '视觉状态模拟', [
    ['摄像头通道', 'status', 'system.cameraActive'],
    ['平台注册', 'status', 'system.cameraRegistered'],
    ['视频上行', 'status', 'system.cameraStreaming'],
    ['人员在场', 'status', 'system.cameraPresence'],
    ['持续时间', 'value', 'system.cameraPresenceSeconds', { precision: 0 }],
    ['窗口内进入', 'value', 'system.cameraCount', { precision: 0, highAt: 3, highColor: '#ffab54' }],
  ], 1024, 600, { palette: { background: '#071519', card: '#102932', text: '#e0fafa', accent: '#55dcca' } })], [32]);
  await expect(page.locator('[data-card-id="home_2"] .sp-status-dot')).toHaveClass(/is-off/);
  await expect(page.locator('[data-card-id="home_3"] .sp-status-dot')).toHaveClass(/is-on/);
  await expect(page.locator('[data-card-id="home_5"] .sp-card-value')).toHaveCSS('color', 'rgb(255, 171, 84)');
  expect(cameraRequests).toEqual([]);
});

async function edit(page: Page, selector: string, value: string) {
  await page.locator(selector).fill(value);
  await page.locator(selector).press('Tab');
}

async function palette(page: Page) {
  if (await page.locator('#sp-colors').getAttribute('open') === null) await page.locator('#sp-colors summary').click();
  await expect(page.locator('#sp-colors #sp-color-accent')).toBeVisible();
}

test('WEB-PANEL-DESIGN-04 配色继承、动态阈值与保存回读', async ({ authPage: page }) => {
  await open(page, [scene('home', '环境监测', dial)]);
  await capture(page, 1);
  await page.setViewportSize({ width: 390, height: 844 });
  await expect(page.locator(canvas)).toBeInViewport();
  expect(await page.evaluate(() => document.documentElement.scrollWidth)).toBeLessThanOrEqual(391);
  await capture(page, 2);
  await page.setViewportSize({ width: 1600, height: 1024 });
  await page.locator('[data-sp-section="sp-component-tools"]').click();
  await capture(page, 3);
  await page.locator('#sp-global-settings').click();
  await palette(page);
  await page.locator('#sp-palette-template').selectOption('ocean');
  await page.locator('#sp-properties-toggle').click();
  await palette(page);
  await edit(page, '#sp-hex-accent', '256,1,2');
  await expect(page.locator('#sp-hex-accent')).toHaveJSProperty('willValidate', true);
  expect(await page.locator('#sp-hex-accent').evaluate(el => (el as HTMLInputElement).checkValidity())).toBeFalsy();
  const { writes } = watchStyle(page);
  await page.locator('#sp-save-config').click();
  await expect(page.locator('#sp-hex-accent')).toHaveValue('256,1,2');
  await expect(page.locator('#sp-dirty-state')).toHaveText('有未保存修改');
  expect(writes).toEqual([]);
  await edit(page, '#sp-hex-accent', '255,184,96');
  await expect(page.locator('#sp-color-accent')).toHaveValue('#ffb860');
  await expect(page.locator('#sp-hex-accent').locator('..')).toHaveCSS('display', 'grid');
  await expect(page.locator('#sp-color-accent')).toHaveCSS('width', '36px');
  await capture(page, 4);
  const first = page.locator('[data-card-id="home_0"]');
  await first.click();
  await palette(page);
  await edit(page, '#sp-hex-accent', '#46ccff');
  await page.getByRole('button', { name: '恢复继承配色' }).click();
  await expect(page.locator('#sp-color-accent')).toHaveValue('#ffb860');
  await edit(page, '#sp-hex-accent', '#46ccff');
  await edit(page, '#sp-high-at', '24.8');
  await edit(page, '#sp-hex-highColor', '#ff7050');
  await expect(first.locator('.sp-card-value')).toHaveCSS('color', 'rgb(255, 112, 80)');
  const png = await page.evaluate(() => {
    const image = document.createElement('canvas');
    image.width = image.height = 16;
    const ctx = image.getContext('2d')!;
    ctx.fillRect(6, 0, 4, 16);
    ctx.fillRect(0, 6, 16, 4);
    return image.toDataURL().split(',')[1];
  });
  await page.locator('#sp-art-file').setInputFiles({ name: 'plus.png', mimeType: 'image/png', buffer: Buffer.from(png, 'base64') });
  await expect(first.locator('canvas')).toHaveCount(1);
  await expect(first.locator('canvas')).toHaveCSS('pointer-events', 'none');
  await expect(first.locator('canvas')).toHaveCSS('image-rendering', 'pixelated');
  await expect(first.locator('canvas')).toHaveCSS('width', '16px');
  await expect(first.locator('canvas')).toHaveCSS('height', '16px');
  await capture(page, 5);
  await page.locator('#sp-colors summary').click();
  await page.locator('#sp-card-source').selectOption(rh);
  await page.locator('#sp-card-source').selectOption(temp);
  await page.locator('#sp-card-source').focus();
  await capture(page, 6);
  await page.locator('#sp-save-config').click();
  await expect(page.locator('#sp-dirty-state')).toHaveText('已保存');
  const { data } = await (await page.request.get('/api/screen-panel/config')).json();
  expect(data.config.settings.palette.accent).toMatch(/^#[0-9a-f]{6}$/i);
  expect(data.config.pages[0].palette.accent.toLowerCase()).toBe('#ffb860');
  const card = data.config.pages[0].cards[0];
  expect(card.palette.accent.toLowerCase()).toBe('#46ccff');
  expect(card.sourceRef).toBe(temp);
  expect(card.highAt).toBe(24.8);
  expect(card.pixelArt).toBe('03C0'.repeat(6) + 'FFFF'.repeat(4) + '03C0'.repeat(6));
  await page.locator('#sp-refresh-btn').click();
  await expect(first.locator('.sp-card-value')).toHaveCSS('color', 'rgb(255, 112, 80)');
});

test('WEB-PANEL-DESIGN-05 多选、对齐、缩放、全屏、粘贴及回退', async ({ authPage: page }) => {
  const start = scene('home', '仪表', dial);
  start.cards[1].rect.y += 8;
  start.cards[1].rect.h -= 8;
  await open(page, [start]);
  const cards = page.locator(canvas + ' .sp-panel-card');
  await cards.first().click();
  await page.locator('#sp-multi').click();
  await cards.nth(1).click();
  await expect(page.locator(canvas + ' .is-selected')).toHaveCount(2);
  await page.locator('[data-sp-align="3"]').click();
  expect(Math.abs((await cards.first().boundingBox())!.y - (await cards.nth(1).boundingBox())!.y)).toBeLessThan(1);
  await capture(page, 7);
  await page.locator('#sp-copy').click();
  await page.locator('#sp-paste').click();
  await expect(cards).toHaveCount(4);
  await expect(page.locator('#sp-layout-error')).toContainText('空间不足');
  await capture(page, 23);
  await page.locator('#sp-page-add').click();
  await page.locator('#sp-paste').click();
  await expect(cards).toHaveCount(2);
  await page.locator('#sp-undo').click();
  await expect(cards).toHaveCount(0);
  await page.locator('#sp-redo').click();
  await expect(cards).toHaveCount(2);
  await page.locator('#sp-page-delete').click();
  await expect(cards).toHaveCount(4);
  const before = (await page.locator(canvas).boundingBox())!.width;
  await page.locator('#sp-zoom').selectOption('1.5');
  await expect.poll(async () => (await page.locator(canvas).boundingBox())!.width).toBeGreaterThan(before);
  await page.locator('#sp-zoom').selectOption('1');
  await page.locator('#sp-fullscreen').click();
  await expect(page.locator('#sp-config')).toHaveClass(/is-preview/);
  await capture(page, 24);
  await page.locator('#sp-fullscreen').click();
  await expect(page.locator('#sp-config')).not.toHaveClass(/is-preview/);
});

test('WEB-PANEL-DESIGN-09 同一数值仅有效读数触发阈值变色', async ({ authPage: page }) => {
  const samples: Widget[] = ['temperature', 'stale', 'offline', 'error'].map((kind, i) => [
    ['设备温度', '过期样本', '离线样本', '读取失败'][i], 'value', 'fixture.' + kind,
    { highAt: 30, highColor: '#ff6941' }
  ]);
  await open(page, [scene('home', '读数状态', samples)]);
  const values = page.locator(canvas + ' .sp-card-value');
  await expect(values.first()).toHaveCSS('color', 'rgb(255, 105, 65)');
  await expect(values).toHaveCount(4);
  for (const value of (await values.all()).slice(1)) {
    await expect(value).not.toHaveCSS('color', 'rgb(255, 105, 65)');
  }
  await expect(page.locator(canvas)).toContainText('数据已过期');
  await capture(page, 28, canvas);
});

test('WEB-PANEL-DESIGN-10 图片仅本地处理，坏图保留背景，支持删除及撤销', async ({ authPage: page }) => {
  const mutations: string[] = [];
  const artPage = scene('home', '实验室', [room[0]]);
  artPage.cards[0].rect = { x: 24, y: 24, w: 212, h: 152 };
  await open(page, [artPage]);
  page.on('request', req => { if (['POST', 'PUT', 'PATCH', 'DELETE'].includes(req.method())) mutations.push(req.method()); });
  await page.locator('#sp-properties-toggle').click();
  await palette(page);
  const png = await page.evaluate(() => {
    const image = document.createElement('canvas');
    image.width = image.height = 16;
    const ctx = image.getContext('2d')!;
    for (let i = 0; i < 16; ++i) {
      ctx.fillRect(i, 13 - Math.round(Math.sin(i / 2) * 2), 1, 1);
      ctx.fillRect(i, 15, 1, 1);
    }
    return image.toDataURL().split(',')[1];
  });
  const picker = page.locator('#sp-art-file');
  await picker.setInputFiles({ name: 'wave.png', mimeType: 'image/png', buffer: Buffer.from(png, 'base64') });
  const art = page.locator(canvas + ' > canvas');
  await expect(art).toHaveCount(1);
  await capture(page, 27);
  const baseline = await page.evaluate(() => JSON.stringify((window as any).AppState._spModel.config));
  await picker.setInputFiles({ name: 'bad.png', mimeType: 'image/png', buffer: Buffer.alloc(32) });
  await expect(page.locator('#sp-page-message')).toContainText('PNG');
  expect(await page.evaluate(() => JSON.stringify((window as any).AppState._spModel.config))).toBe(baseline);
  await page.getByRole('button', { name: /删除点阵图/ }).click();
  await expect(art).toHaveCount(0);
  await page.locator('#sp-undo').click();
  await expect(art).toHaveCount(1);
  expect(mutations).toEqual([]);
});

test('WEB-PANEL-DESIGN-11 三种预设只创建可撤销的草稿页', async ({ authPage: page }) => {
  await open(page);
  const writes: string[] = [];
  page.on('request', req => { if (['POST', 'PUT', 'PATCH', 'DELETE'].includes(req.method())) writes.push(req.method()); });
  const baseline = await page.evaluate(() => JSON.stringify((window as any).AppState._spModel.config));
  const presets = [['ocean', 'gauge', '工业仪表盘'], ['home', 'control', '智慧家居'], ['forest', 'line', '环境监测']];
  for (const [i, [preset, kind, title]] of presets.entries()) {
    await page.locator('#sp-page-preset').selectOption(preset);
    await page.locator('#sp-page-add').click();
    await expect(page.locator('#sp-page-tabs .sp-page-tab')).toHaveCount(2);
    await expect(page.locator('#sp-page-tabs .is-active')).toContainText(title);
    await expect(page.locator(canvas + ' [data-kind="' + kind + '"]').first()).toBeVisible();
    await expect(page.locator(canvas + ' [data-kind="motor"]')).toHaveCount(0);
    await capture(page, 29 + i, canvas);
    await page.locator('#sp-undo').click();
    await expect(page.locator('#sp-page-tabs .sp-page-tab')).toHaveCount(1);
    expect(await page.evaluate(() => JSON.stringify((window as any).AppState._spModel.config))).toBe(baseline);
  }
  expect(writes).toEqual([]);
});

test('WEB-PANEL-DESIGN-14 彩色背景限量上传、回读、撤销及旧设备兼容', async ({ authPage: page }) => {
  const home = scene('home', '实验室', [room[0]]);
  home.cards[0].rect = { x: 24, y: 24, w: 212, h: 152 };
  await open(page, [home]);
  const writes: string[] = [];
  page.on('request', req => {
    if (['POST', 'PUT', 'PATCH', 'DELETE'].includes(req.method())) writes.push(new URL(req.url()).pathname);
  });
  await page.locator('#sp-properties-toggle').click();
  await palette(page);
  const picker = page.locator('#sp-photo');
  const png = await page.evaluate(() => {
    const image = document.createElement('canvas');
    image.width = 200;
    image.height = 80;
    const ctx = image.getContext('2d')!;
    ctx.fillStyle = '#ff0000';
    ctx.fillRect(0, 0, 200, 80);
    ctx.fillStyle = '#0080ff';
    ctx.fillRect(32, 0, 136, 80);
    return image.toDataURL().split(',')[1];
  });
  await picker.setInputFiles({ name: 'scenery.png', mimeType: 'image/png', buffer: Buffer.from(png, 'base64') });
  const preview = page.locator(canvas + ' > canvas[width="48"]');
  await expect(preview).toHaveCount(1);
  expect(await preview.evaluate((el: HTMLCanvasElement) => Array.from(el.getContext('2d')!.getImageData(0,0,1,1).data)))
    .toEqual([0,77,153,255]);
  const expected = Buffer.from([0,128,255]).toString('base64').repeat(48 * 32);
  const photo = () => page.evaluate(() => (window as any).AppState._spModel.config.pages[0].photo);
  expect(await photo()).toBe(expected);
  for (const bytes of [Buffer.alloc(32), Buffer.alloc(1024 * 1024 + 1)]) {
    await picker.setInputFiles({ name: 'bad.png', mimeType: 'image/png', buffer: bytes });
    await expect(page.locator('#sp-page-message')).toContainText('PNG');
    expect(await photo()).toBe(expected);
  }
  await page.getByRole('button', { name: '删除彩色背景' }).click();
  await expect(preview).toHaveCount(0);
  await page.locator('#sp-undo').click();
  await expect(preview).toHaveCount(1);
  const background = page.locator('#sp-page-background');
  await expect(background).toHaveValue('photo');
  await expect(background.locator('option:checked')).toHaveText('自定义图片');
  await background.selectOption('solid');
  await expect(preview).toHaveCount(0);
  await page.locator('#sp-undo').click();
  await expect(background).toHaveValue('photo');
  await background.selectOption('lake');
  await expect(preview).toHaveCount(0);
  await page.locator('#sp-undo').click();
  await expect(preview).toHaveCount(1);
  expect(writes).toEqual([]);
  await page.locator('#sp-save-config').click();
  await expect(page.locator('#sp-dirty-state')).toHaveText('已保存');
  const {data} = await (await page.request.get('/api/screen-panel/config?photo=1')).json();
  expect(data.config.pages[0].photo).toBe(expected);
  const compact = await (await page.request.get('/api/screen-panel/config')).json();
  expect(typeof compact.data.config.pages[0].photo).toBe('number');
  expect(JSON.stringify(compact)).not.toContain(expected);
  const readback = page.waitForResponse(res => {
    const url = new URL(res.url());
    return url.pathname === '/api/screen-panel/config' && url.searchParams.get('photo') === '1';
  });
  await page.locator('#sp-refresh-btn').click();
  await readback;
  await expect(preview).toHaveCount(1);
  expect(writes).toEqual(['/api/screen-panel/config']);
  // Exercise public controls in both the minified build and the source.
  const broken = structuredClone(data.config);
  broken.pages[0].photo = '!' + expected.slice(1);
  const importDraft = (config: unknown) => page.locator('#sp-import-file').setInputFiles({
    name: 'desktop.json', mimeType: 'application/json', buffer: Buffer.from(JSON.stringify(config)),
  });
  await importDraft(broken);
  await expect(page.locator('#sp-page-message')).toContainText('彩色背景');
  await expect(preview).toHaveCount(0);
  await page.locator('#sp-undo').click();
  await expect(preview).toHaveCount(1);
  await page.evaluate(() => { (window as any).AppState._spModel.capabilities.photo = false; });
  await importDraft(data.config);
  await expect(page.locator('#sp-page-message')).toContainText('彩色背景');
  expect(writes).toEqual(['/api/screen-panel/config']);
  await expect(picker).toHaveCount(0);
});

test('WEB-PANEL-DESIGN-21 图片转换期间拦截保存，迟到、失败及离页后恢复', async ({ authPage: page }) => {
  await open(page, [scene('home', '客厅', [room[0]])]);
  const { writes } = watchStyle(page);
  await page.locator('#sp-properties-toggle').click();
  await palette(page);
  const picker = page.locator('#sp-photo'), save = page.locator('#sp-save-config');
  const images = await page.evaluate(() => {
    // Gate the completion of real PNG decodes independently, without timers.
    const native = window.createImageBitmap.bind(window);
    const held = (window as any).heldPhotos = new Map();
    (window as any).createImageBitmap = async (file: File) => {
      const bitmap = await native(file);
      return new Promise<ImageBitmap>((resolve, reject) => {
        held.set(file.name, (fail: boolean) => {
          held.delete(file.name);
          if (fail) { bitmap.close(); reject(new Error('decode')); }
          else resolve(bitmap);
        });
      });
    };
    return ['#ff0000', '#0080ff'].map(color => {
      const c = document.createElement('canvas');
      c.width = c.height = 32;
      const ctx = c.getContext('2d')!;
      ctx.fillStyle = color;
      ctx.fillRect(0, 0, 32, 32);
      return c.toDataURL().split(',')[1];
    });
  });
  const choose = async (name: string, color = 0) => {
    await picker.setInputFiles({ name, mimeType: 'image/png', buffer: Buffer.from(images[color], 'base64') });
    await page.waitForFunction(key => (window as any).heldPhotos.has(key), name);
  };
  const finish = (name: string, fail = false) => page.evaluate(async ({name, fail}) => {
    (window as any).heldPhotos.get(name)(fail);
    await new Promise<void>(resolve => requestAnimationFrame(() => resolve()));
  }, { name, fail });
  const expected = Buffer.from([0,128,255]).toString('base64').repeat(48 * 32);
  const photo = () => page.evaluate(() => (window as any).AppState._spModel.config.pages[0].photo);
  const read = async () => (await (await page.request.get('/api/screen-panel/config?photo=1')).json()).data.config.pages[0];

  await choose('slow.png');
  await save.click();
  await expect(page.locator('#sp-photo:invalid')).toHaveCount(1);
  await expect(page.locator('#sp-page-message')).not.toHaveText('已保存');
  await choose('fast.png', 1);
  await finish('fast.png');
  expect(await photo()).toBe(expected);
  expect(writes).toEqual([]);
  await save.click();
  await expect(page.locator('#sp-dirty-state')).toHaveText('已保存');
  expect((await read()).photo).toBe(expected);
  await finish('slow.png');
  expect(await photo()).toBe(expected);

  await edit(page, '#sp-hex-background', '#293c4e');
  await choose('earlier.png');
  await choose('broken.png');
  await finish('earlier.png');
  await save.click();
  await expect(page.locator('#sp-photo:invalid')).toHaveCount(1);
  expect(writes).toEqual(['/api/screen-panel/config']);
  await finish('broken.png', true);
  await expect(page.locator('#sp-page-message')).toContainText('PNG');
  expect(await photo()).toBe(expected);
  await save.click();
  await expect(page.locator('#sp-dirty-state')).toHaveText('已保存');
  expect(await read()).toMatchObject({photo: expected, palette: {background: '#293c4e'}});

  await choose('left.png');
  await page.locator('.menu-item[data-page="dashboard"]').click();
  await expect(picker).toHaveCount(0);
  await page.waitForFunction(() => (window as any).AppState.currentPage === 'dashboard');
  await page.locator('.menu-item[data-page="screen-panel"]').click();
  await expect(page.locator(canvas + ' > canvas[width="48"]')).toHaveCount(1);
  await page.locator('#sp-properties-toggle').click();
  await palette(page);
  await edit(page, '#sp-hex-accent', '#ef5678');
  await save.click();
  await expect(page.locator('#sp-dirty-state')).toHaveText('已保存');
  await finish('left.png');
  expect(await photo()).toBe(expected);
  expect(await read()).toMatchObject({photo: expected, palette: {accent: '#ef5678'}});
  expect(writes).toEqual(Array(3).fill('/api/screen-panel/config'));
});

for (const [width, height, length] of [[120,72,5760],[144,88,8448],[180,104,12480]]) {
  test('WEB-PANEL-DESIGN-15 按设备预算编码并回读 ' + width, async ({ authPage: page }) => {
    const home = scene('home', '实验室', [room[0]], 800, 480);
    home.cards[0].rect = { x: 24, y: 24, w: 212, h: 152 };
    await open(page, [home], width);
    await page.locator('#sp-properties-toggle').click();
    await palette(page);
    const picker = page.locator('#sp-photo');
    const png = await page.evaluate(() => {
      const c = document.createElement('canvas');
      c.width = 800;
      c.height = 480;
      const ctx = c.getContext('2d')!;
      ctx.fillStyle = '#0080ff';
      ctx.fillRect(0, 0, 800, 480);
      ctx.fillStyle = '#ff0000';
      ctx.fillRect(400, 0, 400, 480);
      return c.toDataURL().split(',')[1];
    });
    await picker.setInputFiles({ name: 'hd.png', mimeType: 'image/png', buffer: Buffer.from(png, 'base64') });
    const preview = page.locator(canvas + ' > canvas[width="' + width + '"][height="' + height + '"]');
    await expect(preview).toHaveCount(1);
    expect(await preview.evaluate((el: HTMLCanvasElement) => {
      const ctx = el.getContext('2d')!;
      return [0, el.width - 1].map(x => Array.from(ctx.getImageData(x, 0, 1, 1).data));
    })).toEqual([[0,76,144,255],[144,0,0,255]]);
    const photo = await page.evaluate(() => (window as any).AppState._spModel.config.pages[0].photo);
    expect(photo).toHaveLength(length);
    await page.locator('#sp-save-config').click();
    await expect(page.locator('#sp-dirty-state')).toHaveText('已保存');
    const {data} = await (await page.request.get('/api/screen-panel/config?photo=1')).json();
    expect(data.config.pages[0].photo).toBe(photo);
    const compact = await (await page.request.get('/api/screen-panel/config')).json();
    expect(typeof compact.data.config.pages[0].photo).toBe('number');
  });
}

test('WEB-PANEL-DESIGN-16 属性栏反复切换后仍能编辑坐标并回读', async ({ authPage: page }) => {
  const home = scene('home', '客厅', [room[0]]);
  home.cards[0].rect = { x: 24, y: 24, w: 224, h: 152 };
  await open(page, [home]);
  for (let i = 0; i < 2; ++i) {
    await page.locator('#sp-properties-toggle').click();
    await page.locator(canvas + ' [data-card-id="home_0"]').click();
    const form = page.locator('#sp-inspector-form');
    await expect(form).toHaveCount(1);
    await expect(form.locator('fieldset.sp-geometry input')).toHaveCount(4);
    for (const key of ['x', 'y', 'w', 'h']) {
      const input = form.locator('#sp-card-' + key);
      await expect(input).toHaveCount(1);
      await expect(input).toHaveAttribute('min', key === 'x' || key === 'y' ? '0' : '1');
    }
  }
  await edit(page, '#sp-card-x', '40');
  await edit(page, '#sp-card-h', '168');
  await page.locator('#sp-save-config').click();
  await expect(page.locator('#sp-dirty-state')).toHaveText('已保存');
  const { data } = await (await page.request.get('/api/screen-panel/config')).json();
  expect(data.config.pages[0].cards[0].rect).toEqual({ x: 40, y: 24, w: 224, h: 168 });
});

function watchStyle(page: Page) {
  const requests: Request[] = [], writes: string[] = [];
  page.on('request', req => {
    if (styleModule.test(req.url())) requests.push(req);
    if (req.method() !== 'GET' && !isDashboardRead(req)) writes.push(new URL(req.url()).pathname);
  });
  return { requests, writes };
}

// Hold only the first attempt. Successful requests use the source route or
// the offline server's actual gzip file, including on retry and re-entry.
async function holdStyle(page: Page, fail = false) {
  let release!: () => void;
  const gate = new Promise<void>(resolve => { release = resolve; });
  await page.route(styleModule, async route => {
    await gate;
    if (fail) await route.fulfill({ status: 503, body: 'busy' });
    else await route.fallback();
  }, { times: 1 });
  return release;
}

test('WEB-PANEL-DESIGN-17 已有背景免加载编辑器，展开合并请求，失败可原地重试', async ({ authPage: page }) => {
  const { requests, writes } = watchStyle(page);
  const photo = Buffer.from([0,128,255]).toString('base64').repeat(48 * 32);
  const home = scene('home', '客厅', [room[0]], 480, 480, { photo });
  home.cards[0].rect = { x: 24, y: 24, w: 212, h: 152 };
  await open(page, [home]);
  const image = page.locator(canvas + ' > canvas[width="48"]');
  await expect(image).toHaveCount(1);
  await page.locator('#sp-preview-toggle').click();
  await expect(page.locator('#sp-config')).toHaveClass(/is-preview/);
  await expect(image).toHaveCount(1);
  await page.locator('#sp-preview-toggle').click();
  await page.locator(canvas + ' [data-card-id="home_0"]').click();
  await expect(page.locator('#sp-card-x')).toHaveValue('24');
  await page.locator('#sp-properties-toggle').click();
  const box = page.locator('#sp-colors'), summary = box.locator('summary');
  await expect(summary).toHaveText('配色与图片');
  await expect(box.locator('input,select')).toHaveCount(0);
  expect(requests).toHaveLength(0);

  const release = await holdStyle(page, true);
  try {
    await summary.click();
    await expect.poll(() => requests.length).toBe(1);
    await expect(box.getByRole('status')).toBeVisible();
    await summary.click();
    await expect(box.getByRole('status', { includeHidden: true })).toHaveCount(0);
    await summary.click();
    await expect(box.getByRole('status')).toBeVisible();
    expect(requests).toHaveLength(1);
  } finally {
    release();
  }
  const retry = box.locator('#sp-style-retry');
  await expect(retry).toBeVisible();
  await expect(box).toContainText('失败');
  await expect(image).toHaveCount(1);
  expect(requests).toHaveLength(1);
  const [response] = await Promise.all([page.waitForResponse(styleModule), retry.click()]);
  expect(response.ok()).toBeTruthy();
  if (!source) expect(response.headers()['content-encoding']).toBe('gzip');
  await expect(box.locator('#sp-color-accent')).toBeVisible();
  await expect(retry).toHaveCount(0);
  await summary.click();
  await expect(box.locator('input,select')).toHaveCount(0);
  await palette(page);
  expect(requests).toHaveLength(2);
  expect(await page.evaluate(() => (window as any).AppState._spModel.config.pages[0].photo)).toBe(photo);
  expect(writes).toEqual([]);
});

test('WEB-PANEL-DESIGN-20 刷新复用壁纸与静态卡片，同一显示值仍响应阈值', async ({ authPage: page }) => {
  const photo = Buffer.from([0, 128, 255]).toString('base64').repeat(48 * 32);
  await open(page, [scene('home', '实时读数', [
    ['设备温度', 'value', 'fixture.temperature', { precision: 1, highAt: 30, highColor: '#ff6941' }],
    room[0],
  ], 480, 480, { photo })]);
  const surface = page.locator(canvas);
  const cards = surface.locator('.sp-panel-card');
  const value = cards.first().locator('.sp-card-value');
  const image = await surface.locator('canvas[width="48"]').elementHandle();
  const footer = await surface.locator('.sp-device-footer').elementHandle();
  const card = await cards.first().elementHandle();
  const unchanged = await cards.last().locator('.sp-card-value').elementHandle();
  const handle = await cards.last().locator('[data-sp-resize="true"]').first().elementHandle();
  await cards.last().focus();
  let sample = '29.99';
  await page.route(/\/api\/screen-panel\/state(?:\?|$)/, async route => {
    const response = await route.fetch(), json = await response.json();
    json.data.items[temp].value = '24.8';
    json.data.items['fixture.temperature'] = { value: sample, quality: 'good', unit: 'C' };
    await route.fulfill({ response, json });
  });
  const refresh = () => page.locator('#sp-preview-refresh-btn').dispatchEvent('click');
  await refresh();
  await expect(value).toHaveText('30.0');
  await expect(value).not.toHaveCSS('color', 'rgb(255, 105, 65)');
  sample = '30.01';
  await refresh();
  await expect(value).toHaveCSS('color', 'rgb(255, 105, 65)');
  await expect(value).toHaveText('30.0');
  await expect(cards.last()).toBeFocused();
  for (const node of [image, footer, card, unchanged, handle]) {
    expect(await node.evaluate(element => element.isConnected)).toBe(true);
  }
});

test('WEB-PANEL-DESIGN-18 配色模块迟到不回写已卸载页面，重入仍可编辑', async ({ authPage: page }) => {
  const { requests, writes } = watchStyle(page);
  await open(page, [scene('home', '客厅', dial)]);
  await page.locator('#sp-properties-toggle').click();
  const box = page.locator('#sp-colors');
  const original = (await box.elementHandle())!;
  const release = await holdStyle(page);
  let detachedMarkup: string;
  try {
    await box.locator('summary').click();
    await expect.poll(() => requests.length).toBe(1);
    await page.locator('.menu-item[data-page="dashboard"]').click();
    await expect(box).toHaveCount(0);
    detachedMarkup = await original.evaluate(el => el.innerHTML);
  } finally {
    release();
  }
  await page.waitForFunction(() => (window as any).ModuleLoader.isLoaded('screen-panel-style'));
  expect(await original.evaluate(el => el.innerHTML)).toBe(detachedMarkup);
  await page.waitForFunction(() => (window as any).AppState.currentPage === 'dashboard');
  await page.locator('.menu-item[data-page="screen-panel"]').click();
  await expect(page.locator(canvas + ' [data-card-id="home_0"]')).toBeVisible();
  await page.locator('#sp-properties-toggle').click();
  await palette(page);
  await edit(page, '#sp-hex-accent', '#ec7614');
  await expect(page.locator('#sp-color-accent')).toHaveValue('#ec7614');
  expect(requests).toHaveLength(1);
  expect(writes).toEqual([]);
});

test('WEB-PANEL-DESIGN-19 配色脚本返回 200 却未注册时可重新加载', async ({ authPage: page }) => {
  const { requests, writes } = watchStyle(page);
  await open(page, [scene('home', '客厅', dial)]);
  await page.route(styleModule, route => route.fulfill({
    status: 200, contentType: 'application/javascript', body: '/* missing module registration */',
  }), { times: 1 });
  await page.locator('#sp-global-settings').click();
  await page.locator('#sp-colors summary').click();
  const retry = page.locator('#sp-style-retry');
  await expect(retry).toBeVisible();
  expect(requests).toHaveLength(1);
  await retry.click();
  await expect(page.locator('#sp-palette-template')).toBeVisible();
  await expect(retry).toHaveCount(0);
  expect(requests).toHaveLength(2);
  expect(writes).toEqual([]);
});

test('WEB-PANEL-DESKTOP 应用桌面可编辑、预览只切页、保存后目标不变', async ({ authPage: page }) => {
  await open(page, [scene('home', '智能家居', room), scene('trend', '环境趋势', dial),
    scene('lights', '灯光控制', []), scene('system', '系统设置', [])]);
  const writes: string[] = [];
  page.on('request', req => {
    if (req.method() !== 'GET' && !isDashboardRead(req)) writes.push(new URL(req.url()).pathname);
  });
  const add = async () => {
    await page.locator('#sp-page-preset').selectOption('desktop');
    await page.locator('#sp-page-add').click();
    await expect(page.locator(canvas + ' .sp-app')).toHaveCount(4);
  };
  await add();
  await page.locator('#sp-undo').click();
  await expect(page.locator('#sp-page-tabs .sp-page-tab')).toHaveCount(4);
  await add();
  const first = page.locator(canvas + ' [data-kind="page-link"]').first();
  await first.click();
  mkdirSync(out, { recursive: true });
  await page.locator(canvas).screenshot({ path: path.join(out, 'desktop.png'), animations: 'disabled' });
  for (const handle of [first, first.locator('.sp-resize-handle')]) {
    const old = (await first.boundingBox())!, box = (await handle.boundingBox())!;
    const x = box.x + box.width / 2, y = box.y + box.height / 2;
    await page.mouse.move(x, y);
    await page.mouse.down();
    await page.mouse.move(x, y - 24, { steps: 8 });
    await page.mouse.up();
    const next = (await first.boundingBox())!;
    expect(handle === first ? old.y - next.y : old.height - next.height).toBeGreaterThan(5);
  }
  await page.locator('#sp-card-display').selectOption('');
  await expect(first.locator('.sp-page-link-preview')).toBeVisible();
  await page.locator('#sp-card-display').selectOption('app-brightness');
  await page.locator('#sp-card-target-page').selectOption('lights');
  await edit(page, '#sp-card-title', '阅读灯');
  await expect(first.locator('.sp-app')).toHaveText('阅读灯');
  await page.locator('#sp-preview-toggle').click();
  await expect(first.locator('.sp-app')).toBeEnabled();
  await expect(page.locator(canvas)).toHaveAttribute('data-background', 'dusk');
  const ridge = await page.locator(canvas).evaluate(el => {
    const style = getComputedStyle(el, '::before');
    return [style.clipPath, style.pointerEvents];
  });
  expect(ridge[0]).toContain('polygon(');
  expect(ridge[1]).toBe('none');
  await page.locator(canvas).screenshot({ path: path.join(out, 'desktop-preview.png'), animations: 'disabled' });
  // 拖动和缩放后的防误触期内，卡片点击会被主动忽略。
  await page.waitForFunction(() => Date.now() >= ((window as any).AppState._spModel.suppressClickUntil || 0),
    undefined, { timeout: 2000 });
  await first.locator('.sp-app').click();
  await expect(page.locator('#sp-page-tabs .is-active')).toContainText('灯光控制');
  await page.locator('#sp-preview-toggle').click();
  await page.locator('#sp-page-tabs .sp-page-tab').last().click();
  await page.locator('#sp-properties-toggle').click();
  const appearance = page.locator('#sp-page-properties');
  const theme = appearance.locator('#sp-page-theme');
  const wallpaper = appearance.locator('#sp-page-background');
  const lake = appearance.getByRole('button', { name: '月湖 · 深色' });
  const dusk = appearance.getByRole('button', { name: '暮山 · 深色' });
  await theme.selectOption('light');
  await wallpaper.selectOption('');
  const globalTheme = await page.locator('#sp-theme-id').inputValue();
  await expect(lake).toHaveCSS('background-image', /radial-gradient/);
  await expect(dusk).toHaveCSS('background-image', /linear-gradient/);
  await lake.focus();
  await page.keyboard.press('Enter');
  await expect(theme).toHaveValue('dark');
  await expect(page.locator(canvas)).toHaveAttribute('data-background', 'lake');
  await expect(page.locator('#sp-theme-id')).toHaveValue(globalTheme);
  await page.locator('#sp-undo').click();
  await expect(theme).toHaveValue('light');
  await expect(wallpaper).toHaveValue('');
  await expect(page.locator(canvas)).toHaveAttribute('data-background', 'solid');
  await dusk.click();
  await expect(theme).toHaveValue('dark');
  await expect(wallpaper).toHaveValue('dusk');
  await appearance.screenshot({ path: path.join(out, 'wallpapers.png'), animations: 'disabled' });
  for (const preset of ['lake', 'gradient', 'dusk', 'lake']) {
    await page.locator('#sp-page-background').selectOption(preset);
    await expect(page.locator(canvas)).toHaveAttribute('data-background', preset);
  }
  await expect(page.locator('#sp-background-id')).toHaveValue('solid');
  expect(writes).toEqual([]);
  await page.locator('#sp-save-config').click();
  await expect(page.locator('#sp-dirty-state')).toHaveText('已保存');
  const {data: {config}} = await (await page.request.get('/api/screen-panel/config')).json();
  expect(config.settings.homePageId).toBe('home');
  expect(config.pages[4].background.presetId).toBe('lake');
  expect(config.pages[4].cards[0]).toMatchObject({kind:'page-link', iconId:'app-brightness',
    title:'阅读灯', visualType:'navigation', pageId:'lights'});
  expect(writes).toEqual(['/api/screen-panel/config']);
  await page.setViewportSize({ width: 390, height: 844 });
  await page.locator('#sp-mobile-properties').click();
  await expect(lake).toBeVisible();
  expect(await appearance.evaluate(el => el.scrollWidth <= el.clientWidth)).toBe(true);
  await page.locator('#sp-properties-close').click();
  await expect(first.locator('.sp-icon')).toBeVisible();
  await expect(page.locator(canvas + ' .sp-app')).toHaveCount(4);
  expect(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth)).toBeTruthy();
});

test('WEB-PANEL-DESIGN-08 导入容量限制保护旧配置', async ({ authPage: page }) => {
  await open(page, [scene('home', '环境监测', dial)]);
  const old = await page.evaluate(() => JSON.stringify((window as any).AppState._spModel.config));
  await page.locator('#sp-import-file').setInputFiles({
    name: 'too-large.json', mimeType: 'application/json', buffer: Buffer.alloc(65537, 32)
  });
  await expect(page.locator('#sp-page-message')).toContainText('文件超过 64 KiB');
  expect(await page.evaluate(() => JSON.stringify((window as any).AppState._spModel.config))).toBe(old);
  await capture(page, 26);
});

test('WEB-PANEL-DESIGN-06 拖入、移动、调整大小与删除', async ({ authPage: page }) => {
  await open(page);
  const surface = page.locator(canvas);
  await page.locator('[data-sp-section="sp-component-tools"]').click();
  await page.locator('[data-sp-add="data"]').dragTo(surface, { targetPosition: { x: 40, y: 48 } });
  const card = surface.locator('.sp-panel-card');
  await expect(card).toHaveCount(1);
  for (const target of [card, card.locator('.sp-resize-handle')]) {
    const old = (await card.boundingBox())!, box = (await target.boundingBox())!;
    const x = box.x + box.width / 2, y = box.y + box.height / 2;
    await page.mouse.move(x, y);
    await page.mouse.down();
    await page.mouse.move(x + 24, y + 32, { steps: 8 });
    await page.mouse.up();
    const next = (await card.boundingBox())!;
    expect(target === card ? next.y - old.y : next.height - old.height).toBeGreaterThan(5);
  }
  await page.locator('#sp-card-delete').click();
  await expect(card).toHaveCount(0);
  await page.locator('#sp-undo').click();
  await expect(card).toHaveCount(1);
});

test('WEB-PANEL-DESIGN-13 单页文件追加为新草稿，重新分配标识并支持撤销', async ({ authPage: page }) => {
  await open(page, [scene('home', '设备概览', dial)]);
  const config = () => page.evaluate(() => (window as any).AppState._spModel.config);
  const before = await config();
  const writes: string[] = [];
  page.on('request', req => { if (['POST', 'PUT', 'PATCH', 'DELETE'].includes(req.method())) writes.push(req.method()); });
  await page.locator('.sp-more summary').click();
  await capture(page, 33);
  const download = page.waitForEvent('download');
  await page.locator('#sp-export-page').click();
  const file = await download;
  expect(file.suggestedFilename()).toBe('screen-page.json');
  const template = JSON.parse(readFileSync(await file.path(), 'utf8'));
  expect(template.pageTemplate.id).toBe(before.pages[0].id);
  expect(template.pages).toBeUndefined();
  expect(template.settings).toBeUndefined();
  writeFileSync(path.join(out, 'screen-page.json'), JSON.stringify(template, null, 2));
  const load = (data: unknown) => page.locator('#sp-import-file').setInputFiles({
    name: 'screen-page.json', mimeType: 'application/json', buffer: Buffer.from(JSON.stringify(data))
  });
  await load({ ...template, pages: [template.pageTemplate] });
  await expect(page.locator('#sp-page-message')).toContainText('单页格式无效');
  expect(await config()).toEqual(before);
  await load({ ...template, pageTemplate: { ...template.pageTemplate, cards: Array(25).fill(template.pageTemplate.cards[0]) } });
  await expect(page.locator('#sp-page-message')).toContainText('超限');
  expect(await config()).toEqual(before);
  await load(template);
  await expect(page.locator('#sp-page-tabs .sp-page-tab')).toHaveCount(2);
  const after = await config();
  expect(after.settings).toEqual(before.settings);
  expect(after.pages[0]).toEqual(before.pages[0]);
  expect(after.pages[1].id).not.toBe(before.pages[0].id);
  expect(after.pages[1].cards[0].id).not.toBe(before.pages[0].cards[0].id);
  expect(after.pages[1].cards[0].sourceRef).toEqual(before.pages[0].cards[0].sourceRef);
  await page.locator('#sp-undo').click();
  expect(await config()).toEqual(before);
  const card = { ...template.pageTemplate.cards[0], kind: 'page-link', visualType: 'navigation' };
  for (const pageId of [template.pageTemplate.id, 'external']) {
    const link = { ...card, pageId };
    await load({ ...template, pageTemplate: { ...template.pageTemplate, cards: [link] } });
    await expect(page.locator('#sp-page-tabs .sp-page-tab')).toHaveCount(2);
    const added = (await config()).pages[1];
    expect(added.cards[0].targetPageId).toBe(pageId === 'external' ? '' : added.id);
    await page.locator('#sp-undo').click();
    expect(await config()).toEqual(before);
  }
  expect(writes).toEqual([]);
});

test.describe('WEB-PANEL-JC 1024 × 600', () => {
  test.beforeAll(() => {
    expect(['127.0.0.1', '127.0.0.2', 'localhost', '[::1]']).toContain(new URL(env.baseURL).hostname);
  });

  test('五页布局导入、编辑、只读预览和离线保存回读', async ({ authPage: page }) => {
    const file = path.resolve(__dirname, '../../../docs/examples/pending/jc1060p470c/screen-layout.json');
    const layout = JSON.parse(readFileSync(file, 'utf8'));
    const dir = process.env.FASTBEE_JC_EVIDENCE || offlineSuiteDir('jc1060p470c');
    mkdirSync(dir, { recursive: true });
    const writes: string[] = [], media: string[] = [];
    page.on('request', request => {
      const url = new URL(request.url());
      if (/^\/api\/(camera|video|voice|audio)(\/|$)/.test(url.pathname)) media.push(url.pathname);
      if (['POST', 'PUT', 'PATCH', 'DELETE'].includes(request.method()) && !isDashboardRead(request))
        writes.push(request.method() + ' ' + url.pathname);
    });
    // Mirror the four built-in sources from ScreenPanelManager::appendChoices.
    // No display ID, user rules, remote sources or camera slot are required.
    await page.route(/\/api\/screen-panel\/choices(?:\?|$)/, route => {
      const items = [['network', '网络状态', ''], ['wifiRssi', '无线信号', 'dBm'],
        ['uptime', '运行时间', 's'], ['freeHeap', '内部可用内存', 'B']].map(([name, label, unit]) => ({
        id: 'system.' + name, sourceRef: 'system.' + name, kind: 'data', label, unit,
        type: unit ? 'number' : 'status', group: 'system', available: true,
      }));
      return route.fulfill({ json: { success: true, data: { items, total: items.length, hasMore: false } } });
    });
    await open(page);
    const before = (await (await page.request.get('/api/screen-panel/config')).json()).data;
    const surface = page.locator(canvas);
    // open() installs the gallery's sampled state. Override it on this page only,
    // then refresh before importing so no gallery values reach the JC captures.
    await page.route(/\/api\/screen-panel\/state(?:\?|$)/, async route => {
      if (route.request().method() !== 'GET') return route.fallback();
      const response = await route.fetch();
      const { data: { revision } } = await response.json();
      const persisted = revision > before.revision;
      const unknown = { quality: 'unknown', value: '', updatedMs: 0 };
      return route.fulfill({ response, json: { success: true, data: {
        revision, available: true, clock: { valid: false, quality: 'unknown' },
        application: { revision, status: persisted ? 'saved' : 'draft', persisted,
          applied: false, restartRequired: false, runtime: { running: false } },
        items: {
          'system.network': { ...unknown, unit: '' },
          'system.wifiRssi': { ...unknown, quality: 'offline', unit: 'dBm' },
          'system.uptime': { ...unknown, unit: 's' },
          'system.freeHeap': { ...unknown, unit: 'B' },
        },
      } } });
    });
    await page.locator('#sp-preview-refresh-btn').click();
    await expect(page.locator('#sp-runtime-badge')).toHaveText('尚未持久化');
    await page.locator('#sp-import-file').setInputFiles(file);
    await expect(page.locator('#sp-page-message')).toContainText('布局已导入为草稿');
    await expect(page.locator('#sp-validation-summary')).toHaveText('5 页 · 20 个组件');
    await expect(surface).toContainText('请配置天气');
    await surface.locator('[data-card-id="home-time"]').click();
    await edit(page, '#sp-card-title', '工作时间');
    await expect(surface).toContainText('工作时间');
    await page.locator('#sp-undo').click();
    await expect(surface).toContainText('设备时间');
    await expect(surface.locator('[data-card-id="home-network"] .sp-card-value')).toHaveText('未知');
    await expect(surface.locator('.sp-clock-value')).toHaveText('时间未同步');
    await page.screenshot({ path: path.join(dir, 'designer-desktop.png'), animations: 'disabled' });
    await page.setViewportSize({ width: 390, height: 844 });
    await page.locator('#sp-properties-close').click();
    await surface.scrollIntoViewIfNeeded();
    await expect(surface).toBeInViewport();
    expect(await page.evaluate(() => document.documentElement.scrollWidth)).toBeLessThanOrEqual(391);
    await page.screenshot({ path: path.join(dir, 'designer-mobile.png'), animations: 'disabled' });

    // Size the preview through the viewport; never replace the editor's CSS or scale the image.
    await page.setViewportSize({ width: 1100, height: 1024 });
    await page.locator('#sp-fullscreen').click();
    await expect(page.locator('#sp-config')).toHaveClass(/is-expanded/);
    const border = 1100 - Math.round((await surface.boundingBox())!.width);
    await page.setViewportSize({ width: 1024 + border, height: 1024 });
    for (const item of layout.pages) {
      const tab = surface.locator('[data-sp-editor-page="' + item.id + '"]');
      await tab.click();
      await expect(tab).toHaveAttribute('aria-current', 'page');
      await expect(surface).toHaveAttribute('data-logical-width', '1024');
      await expect(surface).toHaveAttribute('data-logical-height', '600');
      await expect(surface.locator('.sp-panel-card')).toHaveCount(item.cards.length);
      await expect(surface.locator('.sp-panel-card :is(button,input,select):enabled')).toHaveCount(0);
      await expect(surface.locator('.sp-status-dot.is-on,.sp-gauge-fill,.sp-line-chart')).toHaveCount(0);
      for (const card of item.cards) {
        const view = surface.locator('[data-card-id="' + card.id + '"]');
        if (card.kind === 'page-link') {
          await expect(view.locator('.sp-card-title')).toBeVisible();
          const parent = (await view.boundingBox())!;
          const button = (await view.locator('.sp-page-link-preview button').boundingBox())!;
          expect(button.height).toBeCloseTo(40, 0);
          expect(button.x - parent.x).toBeCloseTo(10, 0);
          expect(button.width).toBeCloseTo(parent.width - 20, 0);
          expect(parent.y + parent.height - button.y - button.height).toBeCloseTo(10, 0);
        } else if (card.kind === 'system') {
          const parent = (await view.boundingBox())!;
          const row = (await view.locator('.sp-system-preview').boundingBox())!;
          const title = (await view.locator('.sp-card-title').boundingBox())!;
          expect(title.y + title.height).toBeLessThanOrEqual(row.y);
          expect(parent.y + parent.height - row.y - row.height).toBeCloseTo(10, 0);
          expect(row.width).toBeCloseTo(parent.width - 20, 0);
          if (card.systemActionId === 'brightness') {
            const slider = (await view.locator('input[type="range"]').boundingBox())!;
            expect(slider.width).toBeGreaterThan(parent.width * .9);
            expect(slider.y + slider.height / 2).toBeCloseTo(row.y + row.height / 2, 0);
          } else {
            const steps = view.locator('.sp-preset-preview button');
            await expect(steps).toHaveCount(2);
            for (const step of await steps.all()) {
              const box = (await step.boundingBox())!;
              expect(box.height).toBeCloseTo(40, 0);
              expect(box.width).toBeCloseTo(44, 0);
            }
          }
        } else if (card.visualType === 'line') {
          await expect(view).toContainText('暂无历史记录');
        } else if (card.sourceRef === 'system.network') {
          await expect(view.locator('.sp-card-value')).toHaveText('未知');
          await expect(view.locator('.sp-status-dot.is-pending')).toHaveCount(1);
        } else if (card.sourceRef || card.kind === 'weather') {
          await expect(view.locator('.sp-card-value')).toHaveText('--');
          if (card.sourceRef === 'system.wifiRssi') await expect(view).toContainText('离线');
        }
      }
      if (item.id === 'jc-camera' || item.id === 'jc-voice') {
        await expect(surface.locator(':scope > canvas')).toHaveCount(1);
        await expect(tab).toContainText('待接入');
      }
      const issues = await surface.evaluate(root => {
        const bounds = root.getBoundingClientRect();
        const rects = Array.from(root.querySelectorAll('.sp-panel-card,.sp-device-footer'), n => n.getBoundingClientRect());
        return rects.filter((r, i) => r.left < bounds.left - 1 || r.top < bounds.top - 1 ||
          r.right > bounds.right + 1 || r.bottom > bounds.bottom + 1 || !r.width || !r.height ||
          rects.slice(i + 1).some(s => Math.min(r.right, s.right) > Math.max(r.left, s.left) + 1 &&
            Math.min(r.bottom, s.bottom) > Math.max(r.top, s.top) + 1)).length;
      });
      expect(issues, item.title).toBe(0);
      const box = (await surface.boundingBox())!;
      expect([box.width, box.height]).toEqual([1024, 600]);
      await page.screenshot({ path: path.join(dir, item.id + '-browser.png'), animations: 'disabled',
        clip: { x: Math.round(box.x), y: Math.round(box.y), width: 1024, height: 600 } });
      const first = surface.locator('.sp-panel-card').first();
      await expect(first).toHaveCSS('pointer-events', 'none');
      const target = (await first.boundingBox())!;
      await page.mouse.click(target.x + target.width / 2, target.y + target.height / 2);
    }
    await page.locator('#sp-fullscreen').click();
    await page.setViewportSize({ width: 1600, height: 1024 });
    expect(writes).toEqual([]);
    await page.locator('#sp-save-config').click();
    await expect(page.locator('#sp-dirty-state')).toHaveText('已保存');
    const after = (await (await page.request.get('/api/screen-panel/config')).json()).data;
    expect(after.revision).toBe(before.revision + 1);
    expect(after.config).toEqual(layout);
    expect(writes).toEqual(['POST /api/screen-panel/config']);
    expect(media).toEqual([]);
    writeFileSync(path.join(dir, 'offline-readback.json'), JSON.stringify({
      environment: 'Chromium loopback mock', assets: source ? 'source' : 'gzip',
      physicalConfirmed: false, writes, media, revision: after.revision, config: after.config,
    }, null, 2));

    // Derive the handoff from the real editor. Never synthesize the downloaded layout from expected values.
    const home = page.locator('#sp-page-tabs [data-page-id="jc-home"]');
    await home.click();
    const network = surface.locator('[data-card-id="home-network"]');
    await network.click();
    const handle = network.locator('.sp-resize-handle');
    await expect(handle).toBeVisible();
    const expected = JSON.parse(JSON.stringify(layout));
    const binding = expected.pages[0].cards.find((item: { id: string }) => item.id === 'home-network');
    expect(binding.sourceRef).toBe('system.network');
    expect(binding.rect).toEqual({ x: 16, y: 352, w: 320, h: 232 });
    const rect = () => page.evaluate(() => (window as any).AppState._spModel.config.pages[0].cards
      .find((card: { id: string }) => card.id === 'home-network').rect);
    const drag = async (target: typeof network, dx: number, dy: number) => {
      // A periodic state refresh replaces the preview. Scroll and sample both
      // boxes in the same frame. Never replay pointer input on a failed read.
      const current = await rect();
      let point!: { x: number; y: number; width: number; height: number };
      await expect.poll(async () => {
        const sample = await page.evaluate(({ canvas, resize }) => {
          const node = document.querySelector(canvas)?.querySelector('[data-card-id="home-network"]');
          const grip = resize ? node?.querySelector('.sp-resize-handle') : node;
          if (!node || !grip) return null;
          node.scrollIntoView({ block: 'nearest', inline: 'nearest', behavior: 'instant' });
          const card = node.getBoundingClientRect(), start = grip.getBoundingClientRect();
          if (!card.width || !card.height || !start.width || !start.height) return null;
          return { x: start.x + start.width / 2, y: start.y + start.height / 2, width: card.width, height: card.height };
        }, { canvas, resize: target === handle });
        if (sample) point = sample;
        return !!sample;
      }, { message: '等待网络卡片与拖动目标同时可见' }).toBe(true);
      const { x, y, width, height } = point;
      await page.mouse.move(x, y);
      await page.mouse.down();
      try {
        await page.mouse.move(x + dx * width / current.w, y + dy * height / current.h, { steps: 8 });
      } finally {
        await page.mouse.up();
      }
    };
    await drag(handle, -64, -48);
    await expect.poll(rect).toEqual({ x: 16, y: 352, w: 256, h: 184 });
    await drag(network, 32, 24);
    binding.rect = { x: 48, y: 376, w: 256, h: 184 };
    await expect.poll(rect).toEqual(binding.rect);
    await expect(page.locator('#sp-validation-summary')).toHaveText('5 页 · 20 个组件');
    expect(writes).toEqual(['POST /api/screen-panel/config']);
    const post = page.waitForRequest(req => req.method() === 'POST' &&
      new URL(req.url()).pathname === '/api/screen-panel/config');
    await page.locator('#sp-save-config').click();
    expect((await post).postDataJSON()).toMatchObject({ expectedRevision: after.revision, config: expected });
    await expect(page.locator('#sp-dirty-state')).toHaveText('已保存');
    const getConfig = async () => {
      const response = await page.request.get('/api/screen-panel/config');
      expect(response.ok()).toBeTruthy();
      const { success, data } = await response.json();
      expect(success).toBe(true);
      expect(data.revision).toBe(after.revision + 1);
      expect(data.config).toEqual(expected);
      return data;
    };
    const saved = await getConfig();
    // Do not call open() again: it resets the loopback device.
    const reload = page.waitForResponse(res => res.request().method() === 'GET' &&
      new URL(res.url()).pathname === '/api/screen-panel/config' && res.ok());
    await page.reload();
    await page.waitForFunction(() => (window as any).AppState?._featureStatusReady);
    if (!await surface.isVisible()) await page.locator('.menu-item[data-page="screen-panel"]').click();
    expect((await (await reload).json()).data.config).toEqual(saved.config);
    await page.waitForFunction(() => (window as any).AppState?._spModel?.loaded);
    await expect(page.locator('#sp-draft-recovery')).toBeHidden();
    await expect(page.locator('#sp-page-tabs .sp-page-tab')).toHaveCount(5);
    await home.click();
    await expect.poll(rect).toEqual(binding.rect);
    await expect(network.locator('.sp-card-value')).toHaveText('未知');
    const exportLayout = async () => {
      await page.locator('.sp-more summary').click();
      const downloading = page.waitForEvent('download');
      await page.locator('#sp-export-config').click();
      const file = await downloading;
      expect(file.suggestedFilename()).toBe('screen-panel-layout.json');
      const bytes = readFileSync(await file.path());
      const body = JSON.parse(bytes.toString('utf8'));
      expect(body.storageVersion).toBe(1);
      expect(body.revision).toBe(saved.revision);
      expect(body.config).toEqual(saved.config);
      return { bytes, body };
    };
    const exported = await exportLayout();
    // A deliberately different local draft prevents a no-op import from passing.
    await network.click();
    await edit(page, '#sp-card-title', '临时名称');
    await expect(network).toContainText('临时名称');
    await page.locator('#sp-import-file').setInputFiles({
      name: 'screen-panel-layout.json', mimeType: 'application/json', buffer: exported.bytes,
    });
    await expect(page.locator('#sp-page-message')).toContainText('布局已导入为草稿');
    await expect(network).toContainText('网络状态');
    await exportLayout();
    await getConfig();
    expect(writes).toEqual(['POST /api/screen-panel/config', 'POST /api/screen-panel/config']);
    expect(media).toEqual([]);
    writeFileSync(path.join(dir, 'screen-panel-layout.json'), exported.bytes, { flag: 'wx' });
    writeFileSync(path.join(dir, 'jc-drag-config.json'), JSON.stringify(exported.body.config) + '\n', { flag: 'wx' });
    writeFileSync(path.join(dir, 'jc-drag-readback.json'), JSON.stringify({
      environment: 'Chromium loopback mock', assets: source ? 'source' : 'gzip',
      physicalConfirmed: false, writes, media, revision: saved.revision, config: saved.config,
    }, null, 2), { flag: 'wx' });
  });
});
