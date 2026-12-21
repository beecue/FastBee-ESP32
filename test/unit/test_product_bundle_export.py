"""Behavior tests for the deterministic product bundle generator (Task 1).

``web-src/modules/ai/product-bundle-export.js`` is shared byte-identical between
the device web page and the online hardware AI. These tests execute the real UMD
module under Node against the ``test/fixtures/product-bundle/`` inputs and pin
the mapping, warning and validation contract; no AI model or network is involved.

The MQTT clientId structure ``prefix&deviceNum&productId&userId`` is anchored by
the existing protocol tests in ``test/test_mqtt_protocol.cpp``
(``MockMQTTClient::buildClientId("S", "FBE100900001", "1070", "1")``), so the
clientId fallback below reuses that exact sample value.
"""

from __future__ import annotations

import os
import shutil
import subprocess
import unittest
import pathlib

ROOT = pathlib.Path(__file__).resolve().parents[2]

SCRIPT = r'''
const fs = require('fs');
const path = require('path');
const vm = require('vm');
const assert = require('assert');
const ROOT = process.cwd();
const MODULE_PATH = path.join(ROOT, 'web-src/modules/ai/product-bundle-export.js');
const FIXTURE_DIR = path.join(ROOT, 'test/fixtures/product-bundle');

function loadModule() {
  const code = fs.readFileSync(MODULE_PATH, 'utf8');
  const sandbox = { window: {}, console };
  vm.createContext(sandbox);
  vm.runInContext(code, sandbox, { filename: MODULE_PATH });
  const raw = sandbox.window.FastBeeProductBundle;
  assert(raw, 'window.FastBeeProductBundle must be exported');
  // vm 跨 realm 对象与 Node 断言的深比较原型不同，统一 JSON 归一到本 realm
  return {
    build: (input) => clone(raw.build(input)),
    validate: (bundle) => clone(raw.validate(bundle)),
    download: (bundle, deviceId) => raw.download(bundle, deviceId)
  };
}

function fixture(name) {
  return JSON.parse(fs.readFileSync(path.join(FIXTURE_DIR, name), 'utf8'));
}

function clone(value) { return JSON.parse(JSON.stringify(value)); }

function warningCodes(result) { return result.warnings.map((w) => w.code); }

function modelById(bundle, identifier) {
  const found = bundle.thingsModels.filter((m) => m.identifier === identifier);
  assert.strictEqual(found.length, 1, 'expected exactly one model ' + identifier);
  return found[0];
}

const PRODUCT_KEYS = ['productName', 'categoryId', 'deviceType', 'protocolCode', 'transport',
  'networkMethod', 'vertificateMethod', 'locationWay', 'firmwareType', 'remark'];
const MODEL_KEYS = ['identifier', 'modelName', 'type', 'datatype', 'specs', 'isChart',
  'isMonitor', 'isHistory', 'isReadonly', 'isSharePerm', 'isApp', 'modelNameEnUs', 'remark'];
const DEVICE_KEYS = ['deviceName', 'serialNumber', 'firmware_version', 'remark'];

const tests = {};

tests.minimal_structure_and_template_keys = () => {
  const api = loadModule();
  const result = api.build(fixture('device-minimal.json'));
  const bundle = result.bundle;
  assert.deepStrictEqual(Object.keys(bundle).sort(), ['devices', 'product', 'thingsModels']);
  assert.deepStrictEqual(Object.keys(bundle.product), PRODUCT_KEYS);
  assert.strictEqual(bundle.product.productName, 'FastBee_Fastbee_温度计');
  assert.strictEqual(bundle.product.deviceType, 1);
  assert.strictEqual(bundle.product.protocolCode, 'ALINK_JSON');
  assert.strictEqual(bundle.product.transport, 'EXTERNAL');
  assert.strictEqual(bundle.product.networkMethod, 1);
  for (const key of ['categoryId', 'vertificateMethod', 'locationWay', 'firmwareType', 'remark']) {
    assert.strictEqual(bundle.product[key], null, key);
  }
  assert.deepStrictEqual(bundle.thingsModels, []);
  assert.strictEqual(bundle.devices.length, 1);
  assert.deepStrictEqual(Object.keys(bundle.devices[0]), DEVICE_KEYS);
  assert.strictEqual(bundle.devices[0].deviceName, 'Fastbee_温度计');
  assert.strictEqual(bundle.devices[0].serialNumber, 'FBE001122334455');
  assert.strictEqual(bundle.devices[0].firmware_version, 1.0);
  assert.strictEqual(typeof bundle.devices[0].firmware_version, 'number');
  assert.deepStrictEqual(result.warnings.map(w => w.code), ['NO_MODELS']);
  assert.deepStrictEqual(api.validate(bundle), []);
  // 序列化结果不得携带脱敏占位或受控字段
  const text = JSON.stringify(bundle);
  assert(!text.includes('********'), text);
  for (const key of ['password', 'mqttSecret', 'authCode', 'token', 'tenantId', 'createBy']) {
    assert(!text.includes('"' + key + '"'), key);
  }
};

tests.dht_relay_mapping_and_visible_warnings = () => {
  const api = loadModule();
  const result = api.build(fixture('device-dht-relay.json'));
  const bundle = result.bundle;
  const codes = warningCodes(result);
  // DHT 只读属性
  const temperature = modelById(bundle, 'temperature');
  assert.deepStrictEqual(Object.keys(temperature), MODEL_KEYS);
  assert.strictEqual(temperature.type, 1);
  assert.strictEqual(temperature.datatype, 'decimal');
  assert.deepStrictEqual(temperature.specs, { type: 'decimal', min: 0, max: 100, step: 1, unit: '°C' });
  assert.strictEqual(temperature.isChart, 1);
  assert.strictEqual(temperature.isMonitor, 1);
  assert.strictEqual(temperature.isHistory, 1);
  assert.strictEqual(temperature.isReadonly, 1);
  assert.strictEqual(temperature.isSharePerm, null);
  const humidity = modelById(bundle, 'humidity');
  assert.strictEqual(humidity.datatype, 'decimal');
  assert.strictEqual(humidity.specs.unit, '%RH');
  // 继电器 $value 控制 → 功能 type=2
  const relay = modelById(bundle, 'relay1');
  assert.strictEqual(relay.type, 2);
  assert.strictEqual(relay.datatype, 'bool');
  assert.deepStrictEqual(relay.specs, { type: 'bool', '0': '关闭', '1': '打开' });
  assert.strictEqual(relay.isReadonly, 0);
  assert.strictEqual(relay.isChart, 0);
  assert.strictEqual(relay.isMonitor, 0);
  assert.strictEqual(relay.isHistory, 0);
  // DEVICE_EVENT 外设 → 事件 type=3，通用 string 载荷
  const event = modelById(bundle, 'alarm_event');
  assert.strictEqual(event.type, 3);
  assert.strictEqual(event.datatype, 'string');
  assert.deepStrictEqual(event.specs, { type: 'string', maxLength: 1024 });
  assert.strictEqual(event.isChart, 0);
  assert.strictEqual(event.isMonitor, 0);
  assert(codes.includes('EVENT_PAYLOAD_GENERIC'), codes.join());
  // 恰好 4 个模型；停用规则不产出模型
  assert.strictEqual(bundle.thingsModels.length, 4);
  assert(!bundle.thingsModels.some((m) => m.identifier === 'ghost'));
  // 数值范围来自默认占位并提示确认，不得声称来自设备
  assert.strictEqual(codes.filter((c) => c === 'RANGE_CONFIRM_REQUIRED').length, 2);
  // OLED 显示动作、LED 固定开关规则、串口自由命令必须可见警告
  assert(codes.includes('UNMAPPED_ACTION'), codes.join());
  assert(codes.filter((c) => c === 'UNMAPPED_RULE').length >= 3, codes.join());
  // serialNumber 回退到 clientId 第二段（deviceNum 为空）
  assert.strictEqual(bundle.devices[0].serialNumber, 'FBEDHT00001');
  assert.strictEqual(bundle.devices[0].firmware_version, 2.1);
  assert(!codes.includes('FIRMWARE_VERSION_AMBIGUOUS'), codes.join());
  assert.deepStrictEqual(api.validate(bundle), []);
};

tests.modbus_mapping_secret_mask_and_ambiguous_firmware = () => {
  const api = loadModule();
  const result = api.build(fixture('device-modbus.json'));
  const bundle = result.bundle;
  const codes = warningCodes(result);
  const leak = modelById(bundle, 'water_leak');
  assert.strictEqual(leak.type, 1);
  assert.strictEqual(leak.datatype, 'integer');
  assert(!Object.prototype.hasOwnProperty.call(leak.specs, 'unit'), 'empty unit must be omitted');
  const tvoc = modelById(bundle, 'modbus_tvoc');
  assert.strictEqual(tvoc.datatype, 'decimal');
  assert.strictEqual(tvoc.specs.unit, 'ppb');
  // 停用任务不产出模型
  assert(!bundle.thingsModels.some((m) => m.identifier === 'ghost_value'));
  assert.strictEqual(bundle.thingsModels.length, 2);
  // 蜂窝网络 → networkMethod 2
  assert.strictEqual(bundle.product.networkMethod, 2);
  // 脱敏 deviceNum 视为不可得，回退 clientId 第二段，与 deviceId 一致无冲突
  assert.strictEqual(bundle.devices[0].serialNumber, 'FBEMODBUS01');
  assert(!codes.includes('DEVICE_NUMBER_CONFLICT'), codes.join());
  // 2.10 歧义版本：警告并保持数值 2.1，绝不默认 1.0
  assert(codes.includes('FIRMWARE_VERSION_AMBIGUOUS'), codes.join());
  assert.strictEqual(bundle.devices[0].firmware_version, 2.1);
  // 秘密与受控字段绝不进入输出
  const text = JSON.stringify(bundle);
  assert(!text.includes('********'), text);
  for (const key of ['password', 'mqttSecret', 'authCode', 'token', 'username', 'secret']) {
    assert(!text.includes('"' + key + '"'), key);
  }
  assert.deepStrictEqual(api.validate(bundle), []);
};

tests.network_method_mapping = () => {
  const api = loadModule();
  const base = fixture('device-minimal.json');
  for (const [networkType, expected] of [[0, 1], [2, 2], [1, 3], [7, 4]]) {
    const input = clone(base);
    input.network = { networkType };
    assert.strictEqual(api.build(input).bundle.product.networkMethod, expected,
      'networkType ' + networkType);
  }
  const missing = clone(base);
  delete missing.network;
  assert.strictEqual(api.build(missing).bundle.product.networkMethod, 4);
  // 用户确认值优先于自动映射
  const override = clone(base);
  override.product = { networkMethod: 3 };
  assert.strictEqual(api.build(override).bundle.product.networkMethod, 3);
};

tests.existing_product_uses_target_id = () => {
  const api = loadModule();
  const input = fixture('device-minimal.json');
  input.targetProductId = 1070;
  const result = api.build(input);
  assert.strictEqual(result.bundle.targetProductId, 1070);
  assert(!Object.prototype.hasOwnProperty.call(result.bundle, 'product'), 'product must be omitted');
  assert.deepStrictEqual(result.warnings.map(w => w.code), ['NO_MODELS']);
  assert.deepStrictEqual(api.validate(result.bundle), []);
  for (const invalid of [0, -3, 1.5, '1070', true]) {
    const bad = fixture('device-minimal.json');
    bad.targetProductId = invalid;
    const badResult = api.build(bad);
    assert(warningCodes(badResult).includes('TARGET_PRODUCT_INVALID'), String(invalid));
    assert(badResult.bundle.product, 'fallback must emit product for ' + invalid);
  }
};

tests.device_number_precedence_and_conflict = () => {
  const api = loadModule();
  // 显式 deviceNum 优先，但与 deviceId 不一致必须显示冲突
  const input = fixture('device-minimal.json');
  input.protocol.mqtt.deviceNum = 'FBE111111111';
  input.device.deviceId = 'FBE222222222';
  input.protocol.mqtt.clientId = '';
  const conflict = api.build(input);
  assert.strictEqual(conflict.bundle.devices[0].serialNumber, 'FBE111111111');
  assert(warningCodes(conflict).includes('DEVICE_NUMBER_CONFLICT'));
  // clientId 第二段与 deviceId 不一致也显示冲突
  const second = fixture('device-minimal.json');
  second.protocol.mqtt.deviceNum = '';
  second.protocol.mqtt.clientId = 'S&FBE333333333&1070&1';
  second.device.deviceId = 'FBE444444444';
  const conflict2 = api.build(second);
  assert.strictEqual(conflict2.bundle.devices[0].serialNumber, 'FBE333333333');
  assert(warningCodes(conflict2).includes('DEVICE_NUMBER_CONFLICT'));
  // 全部缺失时 deviceId 兜底且无冲突
  const fallback = fixture('device-minimal.json');
  fallback.protocol.mqtt.deviceNum = '';
  fallback.protocol.mqtt.clientId = '';
  fallback.device.deviceId = 'FBE555555555';
  const single = api.build(fallback);
  assert.strictEqual(single.bundle.devices[0].serialNumber, 'FBE555555555');
  assert(!warningCodes(single).includes('DEVICE_NUMBER_CONFLICT'));
};

tests.clientid_structure_anchor = () => {
  const api = loadModule();
  // 与 test_mqtt_protocol.cpp 的 buildClientId("S","FBE100900001","1070","1") 同结构
  const input = fixture('device-minimal.json');
  input.protocol.mqtt.deviceNum = '';
  input.protocol.mqtt.clientId = 'S&FBE100900001&1070&1';
  input.device.deviceId = '';
  assert.strictEqual(api.build(input).bundle.devices[0].serialNumber, 'FBE100900001');
  const encrypted = fixture('device-minimal.json');
  encrypted.protocol.mqtt.deviceNum = '';
  encrypted.protocol.mqtt.clientId = 'E&DEV002&2000&9';
  encrypted.device.deviceId = 'DEV002';
  assert.strictEqual(api.build(encrypted).bundle.devices[0].serialNumber, 'DEV002');
  // 非 FastBee 结构 clientId 不得猜测，直接回退 deviceId
  const malformed = fixture('device-minimal.json');
  malformed.protocol.mqtt.deviceNum = '';
  malformed.protocol.mqtt.clientId = 'random-client';
  malformed.device.deviceId = 'FBEFALLBACK01';
  assert.strictEqual(api.build(malformed).bundle.devices[0].serialNumber, 'FBEFALLBACK01');
};

tests.serial_number_charset = () => {
  const api = loadModule();
  for (const bad of ['FBE/001', 'FBE 001', '设备001', '']) {
    const input = fixture('device-minimal.json');
    input.protocol.mqtt.deviceNum = bad;
    input.protocol.mqtt.clientId = '';
    input.device.deviceId = bad;
    const result = api.build(input);
    assert(warningCodes(result).includes('SERIAL_NUMBER_INVALID'), JSON.stringify(bad));
    assert(api.validate(result.bundle).includes('SERIAL_NUMBER_INVALID'), JSON.stringify(bad));
  }
  const ok = fixture('device-minimal.json');
  ok.protocol.mqtt.deviceNum = 'FBE.001:xyz-02_ok';
  ok.protocol.mqtt.clientId = '';
  ok.device.deviceId = 'FBE.001:xyz-02_ok';
  const result = api.build(ok);
  assert.deepStrictEqual(api.validate(result.bundle), []);
};

tests.duplicate_identifier_case_insensitive = () => {
  const api = loadModule();
  const input = fixture('device-dht-relay.json');
  const action = JSON.parse(input.rules[0].actions[1].actionValue);
  action.dataField = 'Temperature';
  input.rules[0].actions[1].actionValue = JSON.stringify(action);
  const result = api.build(input);
  assert(warningCodes(result).includes('DUPLICATE_IDENTIFIER'));
  // 两个模型都保留在预览中，validate 拒绝导出
  assert(api.validate(result.bundle).includes('DUPLICATE_IDENTIFIER'));
  const manual = api.build(fixture('device-minimal.json')).bundle;
  const base = { modelName: 'x', type: 1, datatype: 'integer',
    specs: { type: 'integer', min: 0, max: 10, step: 1 },
    isChart: 0, isMonitor: 0, isHistory: 1, isReadonly: 1,
    isSharePerm: null, isApp: null, modelNameEnUs: null, remark: null };
  manual.thingsModels = [Object.assign({ identifier: 'Temp' }, base),
    Object.assign({ identifier: 'temp' }, base)];
  assert(api.validate(manual).includes('DUPLICATE_IDENTIFIER'));
};

tests.sensor_identifier_uses_reported_data_field = () => {
  const api = loadModule();
  const input = fixture('device-dht-relay.json');
  const action = JSON.parse(input.rules[0].actions[0].actionValue);
  action.sensorLabel = 'Air temperature';
  action.dataField = 'air_temperature';
  input.rules[0].actions[0].actionValue = JSON.stringify(action);
  const result = api.build(input);
  const model = result.bundle.thingsModels.find((item) => item.identifier === 'air_temperature');
  assert(model, JSON.stringify(result.bundle.thingsModels));
  assert.strictEqual(model.modelName, 'Air temperature');
  assert.deepStrictEqual(api.validate(result.bundle), []);
};

tests.identifier_invalid_kept_visible_no_rename = () => {
  const api = loadModule();
  for (const label of ['温度', '1abc', 'a-b']) {
    const input = fixture('device-dht-relay.json');
    const action = JSON.parse(input.rules[0].actions[0].actionValue);
    action.dataField = label;
    input.rules[0].actions[0].actionValue = JSON.stringify(action);
    const result = api.build(input);
    assert(warningCodes(result).includes('IDENTIFIER_INVALID'), JSON.stringify(label));
    // 不得静默改名：原样保留并交由 validate 拒绝
    const errors = api.validate(result.bundle);
    assert(errors.includes('IDENTIFIER_INVALID'), JSON.stringify(label));
    assert(result.bundle.thingsModels.some((m) => m.identifier === label),
      'identifier must stay verbatim: ' + JSON.stringify(label));
  }
  // 空 sensorLabel 属于无效元数据：跳过并显示 SENSOR_ACTION_INVALID，不产出空 identifier 模型
  const empty = fixture('device-dht-relay.json');
  empty.rules[0].actions[0].actionValue = empty.rules[0].actions[0].actionValue
    .replace('"temperature"', '""');
  const emptyResult = api.build(empty);
  assert(warningCodes(emptyResult).includes('SENSOR_ACTION_INVALID'));
  assert(!emptyResult.bundle.thingsModels.some((m) => m.identifier === ''));
  assert.deepStrictEqual(api.validate(emptyResult.bundle), []);
};

tests.unmapped_array_object_free_and_script_items = () => {
  const api = loadModule();
  const input = fixture('device-dht-relay.json');
  // RGB 灯效（JSON 对象/数组参数）与规则脚本不可映射，只能警告
  input.peripherals.push({ id: 'rgb', name: 'RGB', type: 45, enabled: true, pins: [38], params: {} });
  input.rules.push({
    id: 'platform_rgb', name: '平台控制 RGB', enabled: true, execMode: 0,
    triggers: [{ triggerType: 0, triggerPeriphId: 'rgb', operatorType: 1, compareValue: '' }],
    actions: [{ targetPeriphId: 'rgb', actionType: 11, actionValue: '$value',
      useReceivedValue: false, syncDelayMs: 0, execMode: 0 }],
    protocolType: 0, reportAfterExec: false
  });
  input.rules.push({
    id: 'script_rule', name: '脚本规则', enabled: true, execMode: 0,
    triggers: [{ triggerType: 5, triggerPeriphId: '', operatorType: 0, compareValue: '', intervalSec: 60 }],
    actions: [{ targetPeriphId: 'dht11', actionType: 15, actionValue: 'delay(1)',
      useReceivedValue: false, syncDelayMs: 0, execMode: 0 }],
    protocolType: 0, scriptContent: 'return 1', reportAfterExec: false
  });
  const result = api.build(input);
  const codes = warningCodes(result);
  assert(!result.bundle.thingsModels.some((m) => m.identifier === 'rgb'),
    'RGB array/object value must not be invented');
  assert(codes.filter((c) => c === 'UNMAPPED_RULE').length >= 5, codes.join());
  // array/object datatype 在 validate 中一律拒绝
  const bundle = api.build(fixture('device-minimal.json')).bundle;
  for (const datatype of ['array', 'object']) {
    const model = { identifier: 'weird', modelName: 'weird', type: 1, datatype,
      specs: { type: datatype }, isChart: 0, isMonitor: 0, isHistory: 1, isReadonly: 1,
      isSharePerm: null, isApp: null, modelNameEnUs: null, remark: null };
    const candidate = clone(bundle);
    candidate.thingsModels = [model];
    assert(api.validate(candidate).includes('DATATYPE_UNSUPPORTED'), datatype);
  }
};

tests.explicit_range_used_without_confirmation = () => {
  const api = loadModule();
  const input = fixture('device-dht-relay.json');
  input.rules[0].actions[0].actionValue = JSON.stringify({
    periphId: 'dht11', sensorCategory: 'dht11', scaleFactor: 1, offset: 0,
    decimalPlaces: 1, sensorLabel: 'temperature', unit: '℃', dataField: 'temperature',
    min: -40, max: 125, step: 0.1
  });
  const result = api.build(input);
  const temperature = modelById(result.bundle, 'temperature');
  assert.deepStrictEqual(temperature.specs, { type: 'decimal', min: -40, max: 125, step: 0.1, unit: '℃' });
  const tempWarnings = result.warnings.filter((w) => w.code === 'RANGE_CONFIRM_REQUIRED');
  assert.strictEqual(tempWarnings.length, 1, 'only humidity keeps the default range');
  assert.deepStrictEqual(api.validate(result.bundle), []);
};

tests.specs_and_identifier_validation = () => {
  const api = loadModule();
  const bundle = api.build(fixture('device-minimal.json')).bundle;
  const property = () => ({ identifier: 'temp', modelName: '温度', type: 1, datatype: 'decimal',
    specs: { type: 'decimal', min: 0, max: 100, step: 1 }, isChart: 1, isMonitor: 1,
    isHistory: 1, isReadonly: 1, isSharePerm: null, isApp: null, modelNameEnUs: null, remark: null });
  const withModel = (mutate) => {
    const candidate = clone(bundle);
    const model = property();
    mutate(model);
    candidate.thingsModels = [model];
    return api.validate(candidate);
  };
  assert(withModel((m) => { m.specs.min = 200; }).includes('SPECS_RANGE_INVALID'));
  assert(withModel((m) => { m.specs.step = 0; }).includes('SPECS_RANGE_INVALID'));
  assert(withModel((m) => { m.specs = null; }).includes('SPECS_REQUIRED'));
  assert(withModel((m) => { delete m.specs; }).includes('SPECS_REQUIRED'));
  assert(withModel((m) => { m.specs.type = 'integer'; }).includes('SPECS_TYPE_MISMATCH'));
  assert(withModel((m) => { m.identifier = ''; }).includes('IDENTIFIER_INVALID'));
  assert(withModel((m) => { m.identifier = 'has space'; }).includes('IDENTIFIER_INVALID'));
  assert(withModel((m) => { m.modelName = ''; }).includes('MODEL_NAME_INVALID'));
  assert(withModel((m) => { m.type = 9; }).includes('MODEL_TYPE_INVALID'));
  assert(withModel((m) => { m.extra = 1; }).includes('MODEL_FIELD_INVALID'));
};

tests.chart_monitor_gating = () => {
  const api = loadModule();
  const bundle = api.build(fixture('device-minimal.json')).bundle;
  const base = { identifier: 'm', modelName: 'm', type: 1, datatype: 'integer',
    specs: { type: 'integer', min: 0, max: 100, step: 1 }, isChart: 1, isMonitor: 1,
    isHistory: 1, isReadonly: 1, isSharePerm: null, isApp: null, modelNameEnUs: null, remark: null };
  const withModel = (mutate) => {
    const candidate = clone(bundle);
    candidate.thingsModels = [Object.assign(clone(base), {})];
    mutate(candidate.thingsModels[0]);
    return api.validate(candidate);
  };
  assert.deepStrictEqual(withModel(() => {}), []);
  // 功能、事件、非只读、bool/enum/string 一律不得 isChart=1
  assert(withModel((m) => { m.type = 2; }).includes('CHART_NOT_ALLOWED'));
  assert(withModel((m) => { m.type = 3; m.datatype = 'string'; m.specs = { type: 'string', maxLength: 1024 }; }).includes('CHART_NOT_ALLOWED'));
  assert(withModel((m) => { m.isReadonly = 0; }).includes('CHART_NOT_ALLOWED'));
  assert(withModel((m) => { m.datatype = 'bool'; m.specs = { type: 'bool', '0': '关', '1': '开' }; }).includes('CHART_NOT_ALLOWED'));
  assert(withModel((m) => { m.datatype = 'string'; m.specs = { type: 'string', maxLength: 64 }; }).includes('CHART_NOT_ALLOWED'));
  // isMonitor=1 必须同时 isChart=1
  assert(withModel((m) => { m.isChart = 0; }).includes('MONITOR_REQUIRES_CHART'));
  assert.deepStrictEqual(withModel((m) => { m.isChart = 0; m.isMonitor = 0; }), []);
};

tests.firmware_version_handling = () => {
  const api = loadModule();
  // 缺失/不可解析：警告并留空，validate 拒绝，禁止默认 1.0
  for (const version of [undefined, '', 'abc', '2', '********']) {
    const input = fixture('device-minimal.json');
    input.system = version === undefined ? {} : { firmwareVersion: version };
    const result = api.build(input);
    const codes = warningCodes(result);
    assert(codes.includes('FIRMWARE_VERSION_INVALID'), String(version));
    assert.strictEqual(result.bundle.devices[0].firmware_version, null);
    assert(api.validate(result.bundle).includes('FIRMWARE_VERSION_INVALID'));
  }
  const twoNine = fixture('device-minimal.json');
  twoNine.system = { firmwareVersion: '2.9' };
  assert.strictEqual(api.build(twoNine).bundle.devices[0].firmware_version, 2.9);
  const twoTen = fixture('device-minimal.json');
  twoTen.system = { firmwareVersion: '2.10.1' };
  const ambiguous = api.build(twoTen);
  assert(warningCodes(ambiguous).includes('FIRMWARE_VERSION_AMBIGUOUS'));
  assert.strictEqual(ambiguous.bundle.devices[0].firmware_version, 2.1);
  // MCP 快照 capabilities 同样支持
  const viaCaps = fixture('device-minimal.json');
  delete viaCaps.system;
  viaCaps.capabilities = { firmwareVersion: '1.2.3' };
  assert.strictEqual(api.build(viaCaps).bundle.devices[0].firmware_version, 1.2);
  // 手工构造字符串 firmware_version 必须被拒绝
  const bundle = api.build(fixture('device-minimal.json')).bundle;
  bundle.devices[0].firmware_version = '1.0';
  assert(api.validate(bundle).includes('FIRMWARE_VERSION_INVALID'));
};

tests.controlled_fields_and_secret_mask_rejected = () => {
  const api = loadModule();
  const bundle = api.build(fixture('device-minimal.json')).bundle;
  const withInject = (mutate) => {
    const candidate = clone(bundle);
    mutate(candidate);
    return api.validate(candidate);
  };
  for (const key of ['password', 'mqttSecret', 'authCode', 'token', 'apiKey', 'tenantId',
    'tenantName', 'createBy', 'status', 'id', 'warnings']) {
    assert(withInject((b) => { b.product[key] = 'x'; }).includes('CONTROLLED_FIELD_NOT_ALLOWED'), key);
    assert(withInject((b) => { b[key] = 'x'; }).includes('CONTROLLED_FIELD_NOT_ALLOWED'), key + ' root');
  }
  assert(withInject((b) => { b.devices[0].productId = 1070; }).includes('CONTROLLED_FIELD_NOT_ALLOWED'));
  assert(withInject((b) => { b.product.productName = '********'; }).includes('SECRET_VALUE_NOT_ALLOWED'));
  assert(withInject((b) => { b.thingsModels.push({ nested: [{ secretValue: '********' }] }); })
    .includes('SECRET_VALUE_NOT_ALLOWED'));
  // product 与 targetProductId 必须且只能有一个
  assert(withInject((b) => { b.targetProductId = 1070; }).includes('PRODUCT_CONFLICT'));
  const noProduct = clone(bundle);
  delete noProduct.product;
  assert(api.validate(noProduct).includes('PRODUCT_REQUIRED'));
  assert(withInject((b) => { b.devices = []; }).includes('DEVICE_COUNT_INVALID'));
  assert(withInject((b) => { b.devices.push(clone(b.devices[0])); }).includes('DEVICE_COUNT_INVALID'));
  assert(withInject((b) => { b.product.productName = ''; }).includes('PRODUCT_FIELD_INVALID'));
  assert(withInject((b) => { b.product.networkMethod = 9; }).includes('PRODUCT_FIELD_INVALID'));
};

tests.redacted_cloud_mask_treated_as_masked = () => {
  const api = loadModule();
  const input = fixture('device-modbus.json');
  // 云端 MCP 脱敏使用 [REDACTED]（fastbee-admin DeviceReadTools.maskSecrets），
  // 与设备侧 ******** 一样：不得作为可用值、不得进入输出，validate/download 必须拦截或剔除
  input.protocol.mqtt.deviceNum = '[REDACTED]';
  input.protocol.mqtt.password = '[REDACTED]';
  const result = api.build(input);
  const bundle = result.bundle;
  // deviceNum 被掩码后回退 clientId 第二段（clientId 与 deviceId 一致，无冲突警告）
  assert.strictEqual(bundle.devices[0].serialNumber, 'FBEMODBUS01');
  const codes = warningCodes(result);
  assert(!codes.includes('DEVICE_NUMBER_CONFLICT'), codes.join(','));
  assert(!codes.includes('SERIAL_NUMBER_INVALID'), codes.join(','));
  const text = JSON.stringify(bundle);
  assert(!text.includes('[REDACTED]'), text);
  // validate 拒绝注入的 [REDACTED] 值（与 ******** 同等对待）
  const injected = clone(bundle);
  injected.product.productName = '[REDACTED]';
  assert(api.validate(injected).includes('SECRET_VALUE_NOT_ALLOWED'));
  const injectedNested = clone(bundle);
  injectedNested.thingsModels.push({ nested: ['[REDACTED]'] });
  assert(api.validate(injectedNested).includes('SECRET_VALUE_NOT_ALLOWED'));
  // 可用值不受影响：正常 deviceNum 不被误判为掩码
  const usable = api.build(input);
  usable.bundle.devices[0].serialNumber = 'FBEMODBUS02';
  assert(!api.validate(usable.bundle).includes('SECRET_VALUE_NOT_ALLOWED'));
};

tests.download_boundary_excludes_warnings_and_controlled_fields = async () => {
  const code = fs.readFileSync(MODULE_PATH, 'utf8');
  const captured = { blob: null, name: '' };
  const anchor = { href: '', download: '', clicked: false,
    click() { this.clicked = true; captured.name = this.download; } };
  const sandbox = {
    console,
    window: {
      document: {
        createElement: (tag) => (tag === 'a' ? anchor : {}),
        body: { appendChild() {}, removeChild() {} }
      },
      URL: {
        createObjectURL: (blob) => { captured.blob = blob; return 'blob:mock'; },
        revokeObjectURL() {}
      },
      Blob
    }
  };
  vm.createContext(sandbox);
  vm.runInContext(code, sandbox, { filename: MODULE_PATH });
  const api = sandbox.window.FastBeeProductBundle;
  const bundle = api.build(fixture('device-dht-relay.json')).bundle;
  // 手工注入 warnings 与受控字段，download 必须剔除
  bundle.warnings = ['preview-only'];
  bundle.product.password = 'x';
  bundle.devices[0].productId = 1070;
  bundle.thingsModels.push({ identifier: 'masked', modelName: 'm', type: 1, datatype: 'string',
    specs: '********', isChart: 0, isMonitor: 0, isHistory: 1, isReadonly: 1,
    isSharePerm: null, isApp: null, modelNameEnUs: null, remark: null });
  bundle.thingsModels.push({ identifier: 'redacted', modelName: 'm', type: 1, datatype: 'string',
    specs: '[REDACTED]', isChart: 0, isMonitor: 0, isHistory: 1, isReadonly: 1,
    isSharePerm: null, isApp: null, modelNameEnUs: null, remark: null });
  api.download(bundle, 'FBE001122334455');
  assert(anchor.clicked, 'download must trigger the anchor');
  assert.strictEqual(captured.name, 'fastbee-product-bundle-FBE001122334455.json');
  const text = await captured.blob.text();
  assert.strictEqual(text.charCodeAt(0), 0x7B, 'must start with { and carry no BOM');
  const parsed = JSON.parse(text);
  assert(!('warnings' in parsed), 'warnings must not be downloaded');
  assert(!('password' in parsed.product), 'controlled field must be stripped');
  assert(!('productId' in parsed.devices[0]), 'controlled field must be stripped');
  assert(!JSON.stringify(parsed).includes('********'), 'masked values must be stripped');
  assert(!JSON.stringify(parsed).includes('[REDACTED]'), 'cloud-redacted values must be stripped');
  assert.strictEqual(parsed.devices[0].serialNumber, 'FBEDHT00001');
  // 文件名安全化
  captured.name = '';
  api.download(api.build(fixture('device-minimal.json')).bundle, 'dev/ice 01');
  assert.strictEqual(captured.name, 'fastbee-product-bundle-dev_ice_01.json');
};

tests.api_surface_is_pure_and_bounded = () => {
  const api = loadModule();
  assert.deepStrictEqual(Object.keys(api).sort(), ['build', 'download', 'validate']);
  for (const key of ['build', 'validate', 'download']) {
    assert.strictEqual(typeof api[key], 'function', key);
  }
  const source = fs.readFileSync(MODULE_PATH, 'utf8');
  for (const forbidden of ['fetch(', 'XMLHttpRequest', 'WebSocket', 'setInterval',
    'setTimeout', 'localStorage', 'sessionStorage']) {
    assert(!source.includes(forbidden), 'generator must stay pure: ' + forbidden);
  }
};

tests.event_model_requires_string_specs_shape = () => {
  const api = loadModule();
  const bundle = api.build(fixture('device-dht-relay.json')).bundle;
  // 正例：事件输出 string/maxLength 形状且整包通过 validate
  const event = modelById(bundle, 'alarm_event');
  assert.strictEqual(event.type, 3);
  assert.strictEqual(event.datatype, 'string');
  assert.deepStrictEqual(event.specs, { type: 'string', maxLength: 1024 });
  assert.deepStrictEqual(api.validate(bundle), []);
  // 反例：null、非 string datatype、非法 maxLength 均拒绝
  const withEvent = (mutate) => {
    const candidate = clone(bundle);
    const target = candidate.thingsModels.find((m) => m.identifier === 'alarm_event');
    mutate(target);
    return api.validate(candidate);
  };
  assert(withEvent((m) => { m.datatype = null; m.specs = null; }).includes('SPECS_TYPE_MISMATCH'));
  assert(withEvent((m) => { m.datatype = 'integer'; }).includes('SPECS_TYPE_MISMATCH'));
  assert(withEvent((m) => { m.specs = { type: 'string', maxLength: 0 }; }).includes('SPECS_TYPE_MISMATCH'));
  assert(withEvent((m) => { m.specs = { type: 'string' }; }).includes('SPECS_TYPE_MISMATCH'));
  assert(withEvent((m) => { m.specs = null; }).includes('SPECS_TYPE_MISMATCH'));
  assert(withEvent((m) => { m.specs = { type: 'string', maxLength: 64, extra: 1 }; }).includes('SPECS_FIELD_INVALID'));
};

tests.command_fanout = () => {
  const api = loadModule();
  const rule = { id: 'lights', enabled: true, triggers: [{triggerType: 0, triggerPeriphId: 'group'}],
    actions: ['a', 'b'].map(targetPeriphId => ({targetPeriphId, actionType: 10, useReceivedValue: true})) };
  const result = api.build({rules:[rule]});
  assert.deepStrictEqual(result.bundle.thingsModels.map(m => m.identifier), ['group']);
  assert.ok(api.build({rules:[rule, {...rule, id:'other'}]}).warnings.some(w => w.code === 'DUPLICATE_IDENTIFIER'));
  const pending = api.build({rules:[{...rule, enabled:false}]});
  assert.strictEqual(pending.bundle.thingsModels.length, 0);
  assert.ok(pending.warnings.some(w => w.code === 'PENDING_RULE'));
};

tests.bundle_root_key_whitelist = () => {
  const api = loadModule();
  const bundle = api.build(fixture('device-minimal.json')).bundle;
  assert.deepStrictEqual(api.validate(bundle), []);
  const extra = clone(bundle);
  extra.unexpectedRoot = { anything: true };
  assert(api.validate(extra).includes('BUNDLE_STRUCTURE_INVALID'));
  // 已有产品形态同样只允许这四个根键
  const withTarget = fixture('device-minimal.json');
  withTarget.targetProductId = 1070;
  const target = api.build(withTarget).bundle;
  assert.deepStrictEqual(api.validate(target), []);
  target.extra = 1;
  assert(api.validate(target).includes('BUNDLE_STRUCTURE_INVALID'));
};

tests.specs_inner_key_whitelist_by_datatype = () => {
  const api = loadModule();
  const bundle = api.build(fixture('device-minimal.json')).bundle;
  const property = (specs, datatype) => ({ identifier: 'm', modelName: 'm', type: 1, datatype,
    specs, isChart: 0, isMonitor: 0, isHistory: 1, isReadonly: 1,
    isSharePerm: null, isApp: null, modelNameEnUs: null, remark: null });
  const validateSpecsOf = (specs, datatype) => {
    const candidate = clone(bundle);
    candidate.thingsModels = [property(specs, datatype)];
    return api.validate(candidate);
  };
  // 正例：各 datatype 的合法内层键
  assert.deepStrictEqual(validateSpecsOf({ type: 'decimal', min: 0, max: 1, step: 0.1, unit: '℃' }, 'decimal'), []);
  assert.deepStrictEqual(validateSpecsOf({ type: 'integer', min: 0, max: 100, step: 1 }, 'integer'), []);
  assert.deepStrictEqual(validateSpecsOf({ type: 'bool', '0': '关', '1': '开' }, 'bool'), []);
  assert.deepStrictEqual(validateSpecsOf({ type: 'string', maxLength: 64 }, 'string'), []);
  assert.deepStrictEqual(validateSpecsOf({ type: 'enum', enumList: { a: '甲' } }, 'enum'), []);
  // 反例：多余内层键按 datatype 拒绝
  assert(validateSpecsOf({ type: 'integer', min: 0, max: 1, step: 1, foo: 1 }, 'integer').includes('SPECS_FIELD_INVALID'));
  assert(validateSpecsOf({ type: 'bool', '0': '关', '1': '开', min: 0 }, 'bool').includes('SPECS_FIELD_INVALID'));
  assert(validateSpecsOf({ type: 'string', maxLength: 64, max: 64 }, 'string').includes('SPECS_FIELD_INVALID'));
  assert(validateSpecsOf({ type: 'enum', enumList: { a: '甲' }, unit: 'x' }, 'enum').includes('SPECS_FIELD_INVALID'));
  // unit 只允许字符串
  assert(validateSpecsOf({ type: 'integer', min: 0, max: 1, step: 1, unit: 5 }, 'integer').includes('SPECS_FIELD_INVALID'));
};

tests.product_and_device_field_type_gates = () => {
  const api = loadModule();
  const bundle = api.build(fixture('device-minimal.json')).bundle;
  const withProduct = (mutate) => { const c = clone(bundle); mutate(c.product); return api.validate(c); };
  // 正例：模板默认与用户确认值
  assert.deepStrictEqual(withProduct(() => {}), []);
  assert.deepStrictEqual(withProduct((p) => { p.categoryId = 5; }), []);
  assert.deepStrictEqual(withProduct((p) => { p.remark = '备注'; }), []);
  assert.deepStrictEqual(withProduct((p) => { p.deviceType = 2; p.vertificateMethod = 1; p.locationWay = '1'; p.firmwareType = '2'; }), []);
  // 反例：字段类型与取值域
  assert(withProduct((p) => { p.protocolCode = 1; }).includes('PRODUCT_FIELD_INVALID'));
  assert(withProduct((p) => { p.protocolCode = ''; }).includes('PRODUCT_FIELD_INVALID'));
  assert(withProduct((p) => { p.transport = ''; }).includes('PRODUCT_FIELD_INVALID'));
  assert(withProduct((p) => { p.transport = null; }).includes('PRODUCT_FIELD_INVALID'));
  assert(withProduct((p) => { p.categoryId = '5'; }).includes('PRODUCT_FIELD_INVALID'));
  assert(withProduct((p) => { p.deviceType = 0; }).includes('PRODUCT_FIELD_INVALID'));
  assert(withProduct((p) => { p.deviceType = 4; }).includes('PRODUCT_FIELD_INVALID'));
  assert(withProduct((p) => { p.deviceType = 1.5; }).includes('PRODUCT_FIELD_INVALID'));
  assert(withProduct((p) => { p.vertificateMethod = 'x'; }).includes('PRODUCT_FIELD_INVALID'));
  assert(withProduct((p) => { p.locationWay = 1; }).includes('PRODUCT_FIELD_INVALID'));
  assert(withProduct((p) => { p.firmwareType = 1; }).includes('PRODUCT_FIELD_INVALID'));
  assert(withProduct((p) => { p.remark = 1; }).includes('PRODUCT_FIELD_INVALID'));
  const withDevice = (mutate) => { const c = clone(bundle); mutate(c.devices[0]); return api.validate(c); };
  assert.deepStrictEqual(withDevice((d) => { d.remark = '备注'; }), []);
  assert(withDevice((d) => { d.remark = 1; }).includes('DEVICE_FIELD_INVALID'));
};

const name = process.env.PRODUCT_BUNDLE_CASE || process.argv[1];
if (!tests[name]) {
  console.error('unknown case: ' + name);
  process.exit(2);
}
Promise.resolve(tests[name]()).then(() => {
  console.log('OK ' + name);
}).catch((error) => {
  console.error(error && error.stack ? error.stack : String(error));
  process.exit(1);
});
'''


class ProductBundleExportTests(unittest.TestCase):
    def run_case(self, name):
        node = shutil.which('node')
        if not node:
            self.skipTest('Node.js required')
        # Windows CreateProcess 命令行上限 32767 字符：用例脚本已超出，改为落盘执行
        tmp_dir = ROOT / 'tmp'
        tmp_dir.mkdir(exist_ok=True)
        script_path = tmp_dir / 'test_product_bundle_export_case.cjs'
        script_path.write_text(SCRIPT, encoding='utf-8')
        env = {**os.environ, 'PRODUCT_BUNDLE_CASE': name}
        result = subprocess.run([node, str(script_path)], cwd=ROOT,
                                capture_output=True, text=True, encoding='utf-8',
                                errors='replace', timeout=30, env=env)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


for _name in (
    'minimal_structure_and_template_keys',
    'dht_relay_mapping_and_visible_warnings',
    'modbus_mapping_secret_mask_and_ambiguous_firmware',
    'network_method_mapping',
    'existing_product_uses_target_id',
    'device_number_precedence_and_conflict',
    'clientid_structure_anchor',
    'serial_number_charset',
    'duplicate_identifier_case_insensitive',
    'sensor_identifier_uses_reported_data_field',
    'identifier_invalid_kept_visible_no_rename',
    'unmapped_array_object_free_and_script_items',
    'explicit_range_used_without_confirmation',
    'specs_and_identifier_validation',
    'chart_monitor_gating',
    'firmware_version_handling',
    'controlled_fields_and_secret_mask_rejected',
    'redacted_cloud_mask_treated_as_masked',
    'event_model_requires_string_specs_shape',
    'command_fanout',
    'bundle_root_key_whitelist',
    'specs_inner_key_whitelist_by_datatype',
    'product_and_device_field_type_gates',
    'download_boundary_excludes_warnings_and_controlled_fields',
    'api_surface_is_pure_and_bounded',
):
    setattr(ProductBundleExportTests, 'test_' + _name,
            lambda self, name=_name: self.run_case(name))


if __name__ == '__main__':
    unittest.main()
