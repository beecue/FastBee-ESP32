'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');

// Exercise the production closures without publishing a new browser API.
function load(name, exported) {
    const src = fs.readFileSync('web-src/modules/ai/ai-mcp-' + name + '.js', 'utf8');
    const ctx = { window: {}, TextEncoder, URL, AbortController, document: { addEventListener() {} } };
    ctx.window.addEventListener = () => {};
    vm.runInNewContext(src.replace(/\}\)\(\);\s*$/, 'window.test = ' + exported + '; })();'), ctx);
    return ctx.window.test;
}
const { check, configure } = load('tools', '({check: validateModelCall, configure})');
const caps = load('connector', '_buildCapabilities');
const validate = (type, pins, params) => check({
    name: 'upsert_peripheral', toolCallId: 'c',
    arguments: { draftId: 'd', expectedVersion: 1, peripheral: { name: 'demo', type, pins, params } }
});
const display = { backend: 'spi_tft', driver: 'st7789', pins: { mosi: 4, sclk: 5, cs: 6, dc: 7 } };
const slotId = 'test-board/csi0';
assert.throws(() => validate(12, [], {}));
assert.throws(() => validate(12, [55], {}));
validate(56, [], display);
validate(39, [], { slotId });
validate(38, [], { busPeripheralId: 'i2c_0' });
validate(55, [], { busPeripheralId: 'i2c_0' });
for (const params of [{}, { slotId: 'abc' }, { slotId, pin: 1 }, { slotId: 'a/b/c' }])
    assert.throws(() => validate(39, [], params));
assert.throws(() => validate(39, [1], { slotId }));
assert.throws(() => validate(56, [4], display));
assert.throws(() => validate(56, [], { ...display, pins: { mosi: 1 } }));
assert.throws(() => validate(56, [], { ...display, pins: { ...display.pins, dc: 55 } }));
assert.throws(() => validate(56, [], { ...display, touchBackend: 'gt911' }));
assert.throws(() => validate(56, [], { ...display, touchBackend: 'xpt2046' }));
const xpt = { ...display, touchBackend: 'xpt2046', touchSwapXY: 0,
    touchXMin: 250, touchXMax: 3900, touchYMin: 3700, touchYMax: 300,
    pins: { ...display.pins, touchCs: 8, touchMiso: 9 } };
validate(56, [], xpt);
assert.throws(() => validate(56, [], { ...display, width: 320, height: 320 }));
assert.throws(() => validate(56, [], { ...display, pins: { ...display.pins, touchMiso: 8 } }));
assert.throws(() => validate(56, [], { ...display, pins: { ...display.pins, typo: -1 } }));
const rgb = { backend: 'rgb', driver: 'st7701', rgbInitProfile: 'osptek_395_st7701s',
    controlBackend: 'pca9557', touchBackend: 'ft6336u', pins: {
        rgbDataPins: Array.from({ length: 16 }, (_, i) => i), mosi: 16, sclk: 17,
        rgbDe: 18, rgbHsync: 19, rgbVsync: 20, rgbPclk: 21,
        touchSda: 22, touchScl: 23, controlSda: 22, controlScl: 23 } };
validate(56, [], rgb);
assert.throws(() => validate(56, [], { ...rgb, pins: { ...rgb.pins, controlScl: 24 } }));
assert.throws(() => validate(56, [], { ...rgb, controlBackend: 'ch32v003' }));
assert.throws(() => validate(56, [], { ...xpt, pins: { ...xpt.pins, touchCs: 6 } }));
assert.throws(() => validate(56, [], { ...xpt, touchXMax: 300 }));
assert.throws(() => validate(56, [], { ...display, touchBackend: 'ft6336u',
    pins: { ...display.pins, touchSda: 8, touchScl: 9 } }));
const catalog = { hardware: { chip: 'ESP32-P4', maxGpio: 54, inputPins: [51], outputPins: [52],
    reservedPins: [6] }, data: { devices: [
    { value: 39, slotId, fixedPins: [1, 2], featureKey: 'camera' },
    { value: 56, featureActive: false, maxPages: 8, maxCards: 24, palette: true, pixelArt: true,
        driverOptions: [{ driver: 'st7789', backend: 'spi_tft', label: 'ignored' }],
        touchOptions: [{ backend: 'none' }], requiredNamedPins: ['mosi', 'sclk'] }
] } };
const size = value => Buffer.byteLength(JSON.stringify(value));
const result = pad => caps({ pad }, catalog);
const pad = 'x'.repeat(15360 - size(result('')));
const exact = result(pad);
assert.equal(size(exact), 15360);
assert.equal(exact.peripheralCatalog.data.devices[0].slotId, slotId);
assert.equal(exact.peripheralCatalog.data.devices[1].driverOptions[0].driver, 'st7789');
assert.equal(exact.peripheralCatalog.data.devices[1].driverOptions[0].label, undefined);
assert.equal(exact.peripheralCatalog.data.devices[1].maxCards, 24);
assert.equal(exact.peripheralCatalog.data.devices[1].maxPages, 8);
assert.equal(exact.peripheralCatalog.data.devices[1].palette, true);
assert.equal(exact.peripheralCatalog.data.devices[1].pixelArt, true);
assert.equal(exact.peripheralCatalog.data.devices[1].featureActive, false);
assert.equal(exact.peripheralCatalog.data.devices[0].featureActive, undefined);
assert.equal(exact.peripheralCatalog.hardware.outputPins[0], 52);
const over = result(pad + 'x');
assert.ok(size(over) <= 15360);
assert.equal(over.peripheralCatalog.data.devices[1].value, 56);
assert.equal(over.peripheralCatalog.data.devices[1].driverOptions, undefined);
assert.equal(caps({}, null).peripheralCatalogAvailable, false);
assert.ok(size(result('电'.repeat(16000))) <= 15360);
const refresh = caps({ pad }, catalog, null, null, { device: { firmwareVersion: 'v1' } }, true);
assert.ok(size(refresh) <= 15360);
assert.equal(refresh.firmwareVersion, 'v1');
const bind = (chip, extra = {}) => configure({ cloudBase: 'https://example.invalid', deviceId: 'a',
    oauthToken: 'fixture', getDeviceHardware: id => id === 'a' && { ...catalog.hardware, chip, ...extra } });
assert.throws(() => validate(12, [51], {}));
bind('ESP32-P4');
validate(12, [51], {});
for (const key of ['reservedPins', 'maxGpio', 'inputPins', 'outputPins']) {
    bind('ESP32-P4', { [key]: undefined });
    assert.throws(() => validate(12, [51], {}));
}
const outputs = Array.from({ length: 24 }, (_, i) => i);
bind('ESP32-S3', { reservedPins: [], inputPins: [22], outputPins: outputs });
assert.throws(() => validate(56, [], rgb));
bind('ESP32-S3', { reservedPins: [], inputPins: [22, 23], outputPins: outputs });
validate(56, [], rgb);
bind('ESP32-P4');
assert.throws(() => validate(12, [54], {}));
bind('ESP32-P4', { reservedPins: [51] });
assert.throws(() => validate(12, [51], {}));
for (const chip of ['ESP32-C3', 'ESP32-C6', 'ESP32-S3']) {
    bind(chip);
    assert.throws(() => validate(12, [51], {}));
}
bind('ESP32-C3', { inputPins: [22] });
assert.throws(() => validate(12, [22], {}));
bind('ESP32-C6', { inputPins: [24] });
assert.throws(() => validate(12, [24], {}));
console.log('MCP bindings and 15 KiB capability boundary passed');
