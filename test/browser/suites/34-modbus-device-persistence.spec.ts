import { test, expect, Page } from '@playwright/test';
import { readFileSync } from 'node:fs';
import path from 'node:path';

const root = path.resolve(__dirname, '../../..');
const fragment = readFileSync(path.join(root, 'web-src/pages/fragments/protocol-modbus-rtu.html'), 'utf8');
const source = ['common', 'protocol-config', 'modbus-config'].map(name => readFileSync(path.join(root, `web-src/modules/runtime/protocol/${name}.js`), 'utf8')).join('\n');
const controlSource = ['modbus-control', 'modbus-relay-motor'].map(name => readFileSync(path.join(root, `web-src/modules/runtime/protocol/${name}.js`), 'utf8')).join('\n');
const stateUiSource = readFileSync(path.join(root, 'web-src/js/state-ui.js'), 'utf8');
const task = (i: number) => ({ name: `Sensor ${i}`, slaveAddress: i + 1, functionCode: 3, startAddress: 0, quantity: 1, mappings: [] });
const relay = { name: 'Relay 6', deviceType: 'relay', slaveAddress: 6, channelCount: 2 };

async function setup(page: Page, tasks: object[], devices: object[]) {
  const saved = { modbusRtu: { enabled: false, master: { tasks, devices } } };
  let failure = '';
  const posts: Record<string, string>[] = [];
  await page.route('http://modbus.test/**', async route => {
    const request = route.request();
    const url = new URL(request.url());
    if (url.pathname === '/api/protocol/modbus-rtu/config') {
      const body = request.postDataJSON();
      posts.push(body);
      if (failure) return route.fulfill({ status: 409, json: { success: false, message: failure } });
      saved.modbusRtu.master = { tasks: JSON.parse(body.modbusRtu_master_tasks), devices: JSON.parse(body.modbusRtu_master_devices) };
      return route.fulfill({ json: { success: true, data: { modbusRestarted: true } } });
    }
    if (url.pathname === '/api/protocol/config') return route.fulfill({ json: { success: true, data: saved } });
    if (url.pathname.startsWith('/api/')) return route.fulfill({ json: { success: true, data: [] } });
    await route.fulfill({ contentType: 'text/html', body: `<!doctype html><meta charset="utf-8">${fragment}<script>
      window.notifications = [];
      window.Notification = Object.fromEntries(['error','warning','success'].map(k => [k, m => notifications.push({ kind:k, message:m })]));
      window.FBConfirm = async () => true;
      window.AppState = {
        guardDeveloperModeAction: () => true, isDeveloperModeEnabled: () => true,
        applyDeveloperModeState: () => {}, hideElement: () => {}, showElement: () => {},
        ensureModal: id => document.getElementById(id),
        _setValue: (id, value) => { const el = document.getElementById(id); if(el) el.value = value; },
        _setText: (id, value) => { const el = document.getElementById(id); if(el) el.textContent = String(value); },
        _setCheckbox: (id, value) => { const el = document.getElementById(id); if(el) el.checked = value; }
      };
      window.t = (key, text) => text;
      window.escapeHtml = text => { const el = document.createElement('span'); el.textContent = String(text); return el.innerHTML; };
      window.apiGet = window.apiGetFresh = url => fetch(url).then(r => r.json());
      window.apiPost = (url, body) => fetch(url, { method: 'POST', headers: {'Content-Type':'application/json'}, body: JSON.stringify(body) }).then(r => r.json());
      window.apiInvalidateCache = () => {};
      ${stateUiSource}
      ${source}
      ${controlSource}
      AppState._startMasterStatusRefresh = () => {};
      AppState.setupProtocolEvents();
      localStorage.setItem('modbus_devices', JSON.stringify([{ name:'Stale local relay', type:'relay' }]));
      AppState._loadProtocolConfigData('modbus-rtu', {noCache:true}).then(() => window.ready = true);
    </script>` });
  });
  page.on('dialog', dialog => dialog.accept());
  await page.goto('http://modbus.test/');
  await page.waitForFunction(() => (window as any).ready);
  return { posts, saved, fail: (message: string) => { failure = message; } };
}

async function clickDelete(page: Page, source: string, index: number) {
  await page.locator(`[data-protocol-action="delete-device"][data-source="${source}"][data-index="${index}"]`).click();
  await page.waitForFunction(() => !(window as any).AppState._modbusDeletePending);
}

async function reload(page: Page) {
  await page.reload();
  await page.waitForFunction(() => (window as any).ready);
}

test('mixed legacy sensors render once and retain original control/task indices', async ({ page }) => {
  const tasks = Array.from({length: 5}, (_, i) => task(i));
  const state = await setup(page, tasks, [...tasks.map(x => ({ ...x, deviceType: 'sensor' })), relay]);
  await expect(page.locator('#all-devices-body tr')).toHaveCount(6);
  await expect(page.locator('[data-protocol-action="open-control-modal"]')).toHaveAttribute('data-index', '5');
  await expect(page.locator('[data-protocol-action="open-mapping"]').last()).toHaveAttribute('data-index', '4');
  expect(await page.evaluate(() => (window as any).AppState.saveProtocolConfig('modbus-rtu-form'))).toBe(true);
  expect(JSON.parse(state.posts[0].modbusRtu_master_devices)).toHaveLength(6);
});

test('delete saves immediately and an empty control list survives refresh and reload', async ({ page }) => {
  const state = await setup(page, [], [relay]);
  await clickDelete(page, 'control', 0);
  expect(state.posts).toHaveLength(1);
  expect(state.saved.modbusRtu.master.devices).toEqual([]);
  await expect(page.locator('#all-devices-body')).toContainText('暂无子设备');
  await page.evaluate(() => (window as any).AppState._loadProtocolConfigData('modbus-rtu', {noCache:true}));
  await reload(page);
  await expect(page.locator('#all-devices-body')).toContainText('暂无子设备');
  await expect(page.locator('#all-devices-body')).not.toContainText('Stale local relay');
});

test('delete task persists new indices without modifying control devices', async ({ page }) => {
  const state = await setup(page, [task(0), task(1)], [relay]);
  await clickDelete(page, 'sensor', 0);
  expect(state.saved.modbusRtu.master.tasks).toEqual([task(1)]);
  expect(state.saved.modbusRtu.master.devices).toEqual([relay]);
  await reload(page);
  await expect(page.locator('[data-protocol-action="open-mapping"]')).toHaveAttribute('data-index', '0');
  await expect(page.locator('#all-devices-body')).toContainText('Sensor 1');
  await expect(page.locator('#all-devices-body')).not.toContainText('Sensor 0');
});

for (const message of ['删除会改变外设执行规则的 Modbus 索引，请先调整规则：Relay rule (exec1)', 'Modbus tasks/devices must be a JSON array']) {
  test(`rejected save restores deleted row: ${message}`, async ({ page }) => {
    const state = await setup(page, [task(0)], [relay]);
    state.fail(message);
    await clickDelete(page, 'control', 0);
    await expect(page.locator('#all-devices-body tr')).toHaveCount(2);
    expect(state.saved.modbusRtu.master.devices).toEqual([relay]);
    expect(await page.evaluate(() => (window as any).notifications.some((n: any) => n.kind === 'error'))).toBe(true);
    expect(await page.locator('#modbus-rtu-form').evaluate(el => (el as HTMLElement).inert)).toBe(false);
    await reload(page);
    await expect(page.locator('[data-protocol-action="open-control-modal"]')).toHaveAttribute('data-index', '0');
  });
}

test('network rejection restores original task and cached server configuration', async ({ page }) => {
  await setup(page, [task(0)], []);
  await page.evaluate(() => { (window as any).apiPost = () => Promise.reject(new TypeError('Failed to fetch')); });
  await clickDelete(page, 'sensor', 0);
  await expect(page.locator('#all-devices-body')).toContainText('Sensor 0');
  expect(await page.evaluate(() => (window as any).AppState._protocolConfig.modbusRtu.master.tasks.length)).toBe(1);
});

test('motor control button opens the control modal without script errors', async ({ page }) => {
  const errors: string[] = [];
  page.on('pageerror', error => errors.push(error.message));
  await setup(page, [], [{
    name: 'Motor 8', deviceType: 'motor', slaveAddress: 8, enabled: true,
    motorRegs: [0, 1, 2, 5, 7], motorDecimals: 0
  }]);
  await page.evaluate(() => (window as any).AppState.hideElement('modbus-device-ctrl-modal'));
  await page.locator('[data-protocol-action="open-control-modal"]').click();
  await expect(page.locator('#modbus-ctrl-modal-title')).toHaveText('Motor 8 - 设备控制');
  await expect(page.locator('#modbus-device-ctrl-modal')).toBeVisible();
  await expect(page.locator('#modbus-motor-panel')).toBeVisible();
  expect(errors).toEqual([]);
});

const ctrl = '#modbus-device-ctrl-modal';
const pwm = { name: 'PWM', deviceType: 'pwm', slaveAddress: 1, enabled: true, channelCount: 2, pwmResolution: 8 };
const pid = { name: 'PID', deviceType: 'pid', slaveAddress: 2, enabled: true, pidAddrs: [0, 1, 2, 3, 4, 5] };

async function controls(page: Page, devices?: object[]) {
  if (devices) await setup(page, [], devices);
  await page.evaluate(selector => {
    const w = window as any;
    const template = document.querySelector(selector)!.cloneNode(true);
    // state-ui removes a closed modal. Recreate it as the page loader would.
    w.AppState.ensureModal = (id: string) => document.getElementById(id) || document.body.appendChild(template.cloneNode(true));
    w.AppState.hideElement(selector.slice(1));
    w.reads = [];
    w.apiGetSilent = (url: string, params: object) => new Promise((resolve, reject) =>
      w.reads.push({ url, params, resolve, reject }));
  }, ctrl);
  return {
    open: (index: number) => page.locator(`#all-devices-body [data-protocol-action="open-control-modal"][data-index="${index}"]`).click(),
    close: async () => {
      await page.keyboard.press('Escape');
      await expect(page.locator(ctrl)).toBeHidden();
    },
    reply: (response: unknown, index = -1) => page.evaluate(({ response, index }) => {
      const read = (window as any).reads.at(index);
      if (!read || read.done) throw new Error('Expected a new register read');
      read.done = true;
      if (response === 'network') read.reject(new TypeError('Failed to fetch'));
      else read.resolve(response);
      return { url: read.url, ...read.params };
    }, { response, index })
  };
}

async function expectUnknown(page: Page, type: string) {
  await expect(page.locator(ctrl)).toHaveClass(/modbus-ctrl-offline/);
  if (type === 'pwm') {
    await expect(page.locator('#pwm-channel-grid .pwm-pct')).toHaveText(['--', '--']);
    await expect(page.locator('#pwm-channel-grid .pwm-slider, #pwm-channel-grid .pwm-num-input')).toHaveCount(0);
  } else {
    await expect(page.locator('#pid-data-grid .pid-card-value')).toHaveText(Array(6).fill('--'));
    await expect(page.locator('#pid-data-grid .pid-input:disabled')).toHaveCount(4);
    for (const input of await page.locator('#pid-data-grid .pid-input').all()) await expect(input).toHaveValue('');
  }
}

test('disabled PWM/PID and PID spans above 32 registers stay unknown without bus reads', async ({ page }) => {
  const ui = await controls(page, [{ ...pwm, enabled: false }, { ...pid, enabled: false },
    { ...pid, slaveAddress: 3, pidAddrs: [0, 1, 2, 3, 4, 32] }]);
  for (const [index, type] of ['pwm', 'pid', 'pid'].entries()) {
    await ui.open(index);
    await expectUnknown(page, type);
    await ui.close();
  }
  expect(await page.evaluate(() => (window as any).reads.length)).toBe(0);
});

test('PID preserves SV register zero and zero decimal places across edit, reload and control', async ({ page }) => {
  const state = await setup(page, [], [pid]);
  const edit = page.locator('#all-devices-body [data-protocol-action="edit-device"]');
  const fields = ['pv', 'sv', 'out', 'p', 'i', 'd'];
  const pidAddrs = [5, 0, 1, 2, 3, 4];
  await edit.click();
  for (const [i, key] of fields.entries()) await page.locator('#mdev-edit-pid-' + key).fill(String(pidAddrs[i]));
  await page.locator('#mdev-edit-pid-decimals').selectOption('0');
  expect(await page.evaluate(() => (window as any).AppState._saveEditModalToDevice())).toBe(true);
  expect(state.saved.modbusRtu.master.devices[0]).toMatchObject({ pidAddrs, pidDecimals: 0 });
  await reload(page);
  await edit.click();
  await expect(page.locator('#mdev-edit-pid-sv')).toHaveValue('0');
  await expect(page.locator('#mdev-edit-pid-decimals')).toHaveValue('0');
  await page.keyboard.press('Escape');

  const ui = await controls(page);
  await ui.open(0);
  expect(await ui.reply({ success: true, data: { values: [0, 23, 0, 15, 84, 7] } }))
    .toMatchObject({ startAddress: 0, quantity: 6 });
  await expect(page.locator('.pid-card-value')).toHaveText(['7', '0', '23%', '0', '15', '84']);
  const sv = page.locator('.pid-input[data-param="sv"]');
  await expect(sv).toHaveAttribute('step', '1');
  await page.evaluate(() => {
    const w = window as any;
    w.apiPostPriority = async (url: string, body: object) => {
      w.mockWrite = { url, ...body };
      return { success: true };
    };
  });
  await sv.fill('42');
  await page.locator('.pid-set-btn[data-param="sv"]').click();
  expect(await page.evaluate(() => (window as any).mockWrite)).toEqual({
    url: '/api/modbus/register/write', slaveAddress: 2, registerAddress: 0, value: 42
  });
});

for (const device of [pwm, pid]) {
  const isPwm = device === pwm;
  const values = isPwm ? [0, 255] : [0, 23, 0, 15, 84, 65535];
  const valid = { success: true, data: { values, startAddress: 0, count: values.length } };

  test(`${device.name} shows real zeroes and discards stale or invalid readings`, async ({ page }) => {
    const ui = await controls(page, [device]);
    await ui.open(0);
    await expect(page.locator(isPwm ? '.pwm-loading-placeholder' : '.pid-loading-placeholder')).toBeVisible();
    expect(await ui.reply(valid)).toEqual({ url: '/api/modbus/register/read', slaveAddress: device.slaveAddress,
      startAddress: 0, quantity: values.length, functionCode: 3, _t: expect.any(Number) });
    await expect(page.locator(ctrl)).not.toHaveClass(/modbus-ctrl-offline/);
    if (isPwm) {
      await expect(page.locator('.pwm-pct')).toHaveText(['0%', '100%']);
      await expect(page.locator('.pwm-num-input').first()).toHaveValue('0');
      await expect(page.locator('.pwm-num-input').last()).toHaveValue('255');
    } else {
      await expect(page.locator('.pid-card-value')).toHaveText(['0.0', '2.3', '0.0%', '1.5', '8.4', '6553.5']);
    }
    // Two requests on the same open device. A late success must not undo a newer failure.
    const refresh = () => page.evaluate(method => { (window as any).AppState[method](); }, isPwm ? 'refreshPwmStatus' : 'refreshPidStatus');
    await refresh();
    await refresh();
    await ui.reply({ success: false, data: { values } });
    await expectUnknown(page, device.deviceType);
    await ui.reply(valid, 1);
    await expectUnknown(page, device.deviceType);
    const invalid = [values.slice(1), [...values, 1], ...[null, '0', -1, 0.5, isPwm ? 256 : 65536].map(v => [v, ...values.slice(1)])];
    const mismatched = [{ ...valid.data, count: values.length + 1 }, { ...valid.data, startAddress: 1 }];
    for (const response of ['network', { success: true },
      ...mismatched.map(data => ({ success: true, data })),
      ...invalid.map(values => ({ success: true, data: { values } }))]) {
      await ui.close();
      await ui.open(0);
      await ui.reply(response);
      await expectUnknown(page, device.deviceType);
    }
    await ui.close();
    await ui.open(0);
    await ui.reply({ success: true, data: { values } });
    await expect(page.locator(ctrl)).not.toHaveClass(/modbus-ctrl-offline/);
    await expect(page.locator(isPwm ? '.pwm-pct' : '.pid-card-value').first()).toHaveText(isPwm ? '0%' : '0.0');
  });

  test(`${device.name} ignores responses after closing and switching devices`, async ({ page }) => {
    const ui = await controls(page, [device, { ...device, name: 'Other', slaveAddress: 3 }]);
    await ui.open(0);
    await ui.close();
    await ui.reply(valid, 0);
    expect(await page.evaluate(() => {
      const app = (window as any).AppState;
      return [app._pwmStates.length, Object.keys(app._pidValues).length];
    })).toEqual([0, 0]);
    await ui.open(0);
    await ui.close();
    await ui.open(1);
    expect((await ui.reply({ success: false }, 2)).slaveAddress).toBe(3);
    await expectUnknown(page, device.deviceType);
    await ui.reply(valid, 1);
    await expect(page.locator('#modbus-ctrl-modal-title')).toHaveText('Other - 设备控制');
    await expectUnknown(page, device.deviceType);
  });

  test(`${device.name} reopening the same device bypasses in-flight GET deduplication`, async ({ page }) => {
    const ui = await controls(page, [device]);
    // Use the real governor so identical requests would share the original promise.
    await page.addScriptTag({ path: path.join(root, 'web-src/js/request-governor.js') });
    const generations: (string | null)[] = [];
    let release!: () => void;
    const pending = new Promise<void>(resolve => { release = resolve; });
    await page.route('http://modbus.test/api/modbus/register/read**', async route => {
      const n = generations.push(new URL(route.request().url()).searchParams.get('_t'));
      if (n === 1) await pending;
      const data = n === 1 ? { ...valid.data, values: values.map(() => 100) } : valid.data;
      await route.fulfill({ json: { success: true, data } });
    });
    try {
      await ui.open(0);
      await expect.poll(() => generations.length).toBe(1);
      await ui.close();
      await ui.open(0);
    } finally { release(); }
    await expect(page.locator(isPwm ? '.pwm-pct' : '.pid-card-value').first()).toHaveText(isPwm ? '0%' : '0.0');
    expect(generations).toHaveLength(2);
    expect(generations[1]).not.toBe(generations[0]);
  });
}
