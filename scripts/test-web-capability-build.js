'use strict';

const assert = require('assert');
const fs = require('fs');
const os = require('os');
const path = require('path');
const vm = require('vm');
const zlib = require('zlib');
const { spawnSync } = require('child_process');
const {
    ASSET_CAPABILITY_REQUIREMENTS,
    MENU_CAPABILITY_REQUIREMENTS,
    MODAL_CAPABILITY_REQUIREMENTS,
    PAGE_ROOT_CAPABILITY_REQUIREMENTS,
    PROTOCOL_TAB_CAPABILITY_REQUIREMENTS,
    capabilitiesFromBuildFlags,
    capabilityRuleSatisfied,
    resolveWebBuildContext,
    shouldIncludeMenu,
    shouldIncludeAsset
} = require('./web-profile');
const { compiledModuleSequences } = require('./build-web-modules');
const { collectPublishedLogicalResources } = require('./web-quality-gate');

const ROOT_DIR = path.resolve(__dirname, '..');
const WWW_DIR = path.join(ROOT_DIR, 'data', 'www');
const BUILD_SCRIPT = path.join(ROOT_DIR, 'scripts', 'build-web-assets.js');
const SMOKE_SCRIPT = path.join(ROOT_DIR, 'scripts', 'web-smoke-test.js');
assert.strictEqual(shouldIncludeAsset('pages/fragments/device-mcp.html', {
    compiledCapabilities: { aiAssistant: false, mcpConfigBridge: true }
}), true, 'MCP-only firmware must include the device MCP configuration fragment');
assert.strictEqual(shouldIncludeAsset('js/modules/device-mcp.js', {
    compiledCapabilities: { aiAssistant: false, mcpConfigBridge: true }
}), true, 'MCP-only firmware must include the device MCP configuration runtime');
assert.strictEqual(shouldIncludeMenu('ai', {
    compiledCapabilities: { aiAssistant: false, mcpConfigBridge: true }
}), false, 'The retired AI workspace must not expose a sidebar menu');

// A saved, uncompiled LCD is not a generic I2C probe. Protect this even
// when an old snapshot says 'implemented' and no catalog is available.
{
    const {selectSource} = require('./optional-device-features');
    const cases = [['rfid', 0, 'MFRC522', 'Rfid'], ['ds1302', 50, 'DS1302', 'Ds1302'],
        ['lcd1602', 52, 'I2C LCD1602', 'Lcd1602']];
    const sources = ['peripherals.js', 'peripheral-io.js'].map(name =>
        fs.readFileSync(path.join(ROOT_DIR, 'web-src/modules/runtime', name), 'utf8'));
    for (let mask = -1; mask < 8; mask++) {
        const caps = mask < 0 ? {} : Object.fromEntries(cases.map(([key], bit) => [key, !!(mask & (1 << bit))]));
        const app = {};
        const AppState = { registerModule(name, methods) { Object.assign(app, methods); } };
        for (const source of sources) vm.runInNewContext(selectSource(source, caps), {AppState});
        cases.forEach(([key, type, typeName, method]) => {
            const enabled = caps[key] !== false;
            const item = {type, typeName, implemented: true};
            assert.strictEqual(app._getPeripheralDiagnosticKind(item), enabled ? key : '');
            assert.strictEqual(app._canOpenPeripheralDiagnostics(item), enabled);
            assert.strictEqual(app._canOpenPeripheralDiagnostics({...item, implemented: false}), false);
            assert.strictEqual(typeof app['runPeripheral' + method + 'Operation'] === 'function', enabled);
        });
        assert.strictEqual(app._getPeripheralDiagnosticKind({type: 2}), 'i2c-sensor');
        assert.strictEqual(app._getPeripheralDiagnosticKind({type: 57}), 'pca9685');
    }
}

// Unprofiled BLE must be rejected before any publish step.
const unprofiledBleFlags = [
    '-DFASTBEE_ENABLE_WEB_SERVER=1',
    '-DFASTBEE_ENABLE_WEB_STATIC=1',
    '-DFASTBEE_ENABLE_WEB_API=1',
    '-DFASTBEE_ENABLE_BLE=1'
];
assert.throws(() => capabilitiesFromBuildFlags(unprofiledBleFlags, 'synthetic-ble-only'),
    /设备扩展要求独立通用板/);

function robotCase(mode = 'preview') {
    const kit = mode === 'udp' || mode === 'serial';
    const ros = mode === 'telemetry' || mode === 'plus' || kit;
    const environment = ros ? 'esp32s3-F16R8' : 'esp32s3-F8R0';
    const { plan } = require('./configure-build-features');
    const { resolveBuildFlagsFromIni, PLATFORMIO_INI } = require('./web-profile');
    const original = plan(fs.readFileSync(PLATFORMIO_INI, 'utf8'), [environment, '--reset']).text;
    const product = plan(original, [environment, '--product']).text;
    const local = 'dcMotor,pcnt,pidControl,motorClosedLoop,chassis,odometry';
    const telemetry = 'microRos,microRosUdp,microRosScalar';
    const plus = local + ',imuIcm42670p,robotBattery,lidarMs200,lidarFullScan,' + telemetry + ',microRosOdometry';
    const options = kit ? ['--robot-dev', '--robot-kit', mode] : ros ? ['--robot-dev', '--on', mode === 'plus' ? plus : telemetry] :
        ['--on', mode === 'preview' ? 'robotPreview' : local];
    const preview = plan(kit ? original : product, [environment, ...options]).text;
    return { environment, buildFlags: resolveBuildFlagsFromIni(preview, environment).buildFlags,
        expected: {robotPreview: true, modbus: true, logViewer: false,
            ...(mode === 'preview' ? {} : {robotConsole: true, [ros ? 'microRos' : 'chassis']: true}),
            ...(mode === 'plus' || mode === 'udp' ? {chassis: true, lidarFullScan: true, microRosOdometry: true} : {}),
            ...(kit ? {chassis: true, screenPanel: false, microRosSensors: true, microRosMotion: true,
                [mode === 'udp' ? 'microRosScan' : 'microRosSerial']: true} : {})},
        expectedRequestConcurrency: ros ? 2 : 1 };
}

const CASES = [
    robotCase(),
    robotCase('local'),
    robotCase('telemetry'),
    robotCase('plus'),
    robotCase('udp'),
    robotCase('serial'),
    {
        environment: 'esp32s3-F16R8',
        expected: { ota: true, irRemote: true, rfLearn: true,
            wifiMap: true, sensorTrends: true, engineeringPreview: true, wifiCsi: false, espNow: false },
        expectedRequestConcurrency: 2
    },
    {
        environment: 'esp32-F4R0',
        expected: { ota: false, ethernet: false, cellular: false },
        expectedRequestConcurrency: 1
    },
    {
        environment: 'esp32c3-F4R0',
        expected: { ota: false, configTransfer: true },
        expectedRequestConcurrency: 1,
        runSmoke: true
    },
    {
        environment: 'synthetic-mqtt-only',
        expected: {
            mqtt: true,
            modbus: false,
            periphExec: false
        },
        buildFlags: [
            '-DFASTBEE_ENABLE_WEB_SERVER=1',
            '-DFASTBEE_ENABLE_WEB_STATIC=1',
            '-DFASTBEE_ENABLE_WEB_API=1',
            '-DFASTBEE_ENABLE_MQTT=1'
        ],
        expectedRequestConcurrency: 1
    },
    {
        environment: 'synthetic-modbus-only',
        expected: { mqtt: false, modbus: true, periphExec: false },
        buildFlags: [
            '-DFASTBEE_ENABLE_WEB_SERVER=1',
            '-DFASTBEE_ENABLE_WEB_STATIC=1',
            '-DFASTBEE_ENABLE_WEB_API=1',
            '-DFASTBEE_ENABLE_MODBUS=1'
        ],
        expectedRequestConcurrency: 1
    },
    {
        environment: 'synthetic-periph-exec-only',
        expected: { mqtt: false, modbus: false, periphExec: true },
        buildFlags: [
            '-DFASTBEE_ENABLE_WEB_SERVER=1',
            '-DFASTBEE_ENABLE_WEB_STATIC=1',
            '-DFASTBEE_ENABLE_WEB_API=1',
            '-DFASTBEE_ENABLE_PERIPH_EXEC=1'
        ],
        expectedRequestConcurrency: 1
    },
    {
        environment: 'synthetic-periph-exec-modbus',
        expected: { mqtt: false, modbus: true, periphExec: true },
        buildFlags: [
            '-DFASTBEE_ENABLE_WEB_SERVER=1',
            '-DFASTBEE_ENABLE_WEB_STATIC=1',
            '-DFASTBEE_ENABLE_WEB_API=1',
            '-DFASTBEE_ENABLE_PERIPH_EXEC=1',
            '-DFASTBEE_ENABLE_MODBUS=1'
        ],
        expectedRequestConcurrency: 1
    },
    {
        environment: 'synthetic-remote-resources-only',
        expected: { mqtt: false, modbus: false, screenPanel: false, remoteResources: true },
        buildFlags: [
            '-DFASTBEE_ENABLE_WEB_SERVER=1',
            '-DFASTBEE_ENABLE_WEB_STATIC=1',
            '-DFASTBEE_ENABLE_WEB_API=1',
            '-DFASTBEE_ENABLE_REMOTE_RESOURCES=1'
        ],
        expectedRequestConcurrency: 1
    },
    {
        environment: 'synthetic-camera',
        expected: { mqtt: false, modbus: false, camera: true, periphExec: true },
        buildFlags: [
            '-DFASTBEE_ENABLE_WEB_SERVER=1',
            '-DFASTBEE_ENABLE_WEB_STATIC=1',
            '-DFASTBEE_ENABLE_WEB_API=1',
            '-DFASTBEE_ENABLE_CAMERA=1',
            '-DFASTBEE_ENABLE_PERIPH_EXEC=1'
        ],
        expectedRequestConcurrency: 1
    },
    {
        environment: 'esp32s3-F16R8',
        expected: {
            ble: true, auth: true, session: true, webServer: true, webStatic: true, webApi: true,
            mqtt: false, modbus: false, periphExec: false, wifiCsi: false, espNow: false
        },
        buildFlags: [
            ...unprofiledBleFlags,
            '-DFASTBEE_ENABLE_AUTH=1',
            '-DFASTBEE_ENABLE_SESSION=1',
            '-DFASTBEE_USE_PSRAM=1',
            '-DFASTBEE_CUSTOM_FEATURES=1',
            '-DFASTBEE_EXT_PROFILE=3',
            '-DCORE_DEBUG_LEVEL=1'
        ],
        expectedRequestConcurrency: 2
    },
    {
        environment: 'synthetic-measurements',
        expected: { wifiMap: true, sensorTrends: true, engineeringPreview: true },
        buildFlags: [
            '-DFASTBEE_CUSTOM_FEATURES=1', '-DFASTBEE_ENABLE_WEB_SERVER=1',
            '-DFASTBEE_ENABLE_WEB_STATIC=1', '-DFASTBEE_ENABLE_WEB_API=1',
            '-DFASTBEE_ENABLE_DEVICE_CONTROL=1', '-DFASTBEE_ENABLE_PERIPH_EXEC=1',
            '-DFASTBEE_ENABLE_MODBUS=1', '-DFASTBEE_ENABLE_WIFI_MAP=1',
            '-DFASTBEE_ENABLE_SENSOR_TRENDS=1', '-DFASTBEE_ENABLE_SENSOR_DRIVER=1',
            '-DFASTBEE_ENABLE_ENGINEERING_PREVIEW=1'
        ],
        expectedRequestConcurrency: 1
    },
    {
        environment: 'synthetic-no-optional-protocol',
        expected: { mqtt: false, modbus: false, periphExec: false },
        buildFlags: [
            '-DFASTBEE_ENABLE_WEB_SERVER=1',
            '-DFASTBEE_ENABLE_WEB_STATIC=1',
            '-DFASTBEE_ENABLE_WEB_API=1'
        ],
        expectedRequestConcurrency: 1
    },
    {
        environment: 'esp32s3-F8R8',
        expected: { ota: true, irRemote: false, rfLearn: false },
        expectedRequestConcurrency: 2
    },
    // Leave data/www in the maximum-capability state for subsequent smoke and
    // browser layout checks.
    {
        environment: 'esp32s3-F16R8',
        expected: { ota: true, irRemote: true, rfLearn: true },
        expectedRequestConcurrency: 2,
        runSmoke: true
    }
];

function build(testCase, capabilityInput = '') {
    const args = [BUILD_SCRIPT];
    if (capabilityInput) args.push(`--capability-input=${capabilityInput}`);
    else args.push(`--env=${testCase.environment}`);
    const result = spawnSync(process.execPath, args, {
        cwd: ROOT_DIR,
        encoding: 'utf8',
        maxBuffer: 16 * 1024 * 1024
    });
    if (result.status !== 0) {
        process.stderr.write(result.stdout || '');
        process.stderr.write(result.stderr || '');
        throw new Error(`Web capability build failed for ${testCase.environment} (exit ${result.status})`);
    }
}

function runSmoke(testCase) {
    const result = spawnSync(process.execPath, [SMOKE_SCRIPT], {
        cwd: ROOT_DIR,
        encoding: 'utf8',
        maxBuffer: 16 * 1024 * 1024
    });
    if (result.status !== 0) {
        process.stderr.write(result.stdout || '');
        process.stderr.write(result.stderr || '');
        throw new Error(`Web smoke test failed for ${testCase.environment} (exit ${result.status})`);
    }
}

function readGzipText(relPath) {
    return zlib.gunzipSync(fs.readFileSync(path.join(WWW_DIR, `${relPath}.gz`))).toString('utf8');
}

function extractMenuPages(html) {
    return (html.match(/<a\b[^>]*>/gi) || [])
        .filter((tag) => /\bclass\s*=\s*['"][^'"]*\bmenu-item\b/i.test(tag))
        .map((tag) => (tag.match(/\bdata-page\s*=\s*['"]([^'"]+)['"]/i) || [])[1])
        .filter(Boolean);
}

function parseBuiltSequenceMap(source) {
    const match = source.match(/_sequenceMap:(\{[\s\S]*?\})\s*,\s*_resolveAssetUrl/);
    assert.ok(match, 'built ModuleLoader sequence map must be discoverable');
    return Function(`"use strict"; return (${match[1]});`)();
}

function parseBuiltPreloadPages(source) {
    // Local callback bindings can be renamed by the parser-based minifier.
    // The public call, mapping property and bounded delay remain the contract.
    const match = source.match(/PageLoader\.preloadPages\((\[[^\]]*\])\s*,\s*[A-Za-z_$][\w$]*\._pageMapping\s*,\s*\{delayMs:1200\}\)/);
    assert.ok(match, 'built page preload list must be discoverable');
    return JSON.parse(match[1].replace(/'/g, '"'));
}

function verifyCase({ environment, expected, buildFlags, expectedRequestConcurrency }) {
    const manifest = JSON.parse(fs.readFileSync(
        path.join(WWW_DIR, 'web-resource-manifest.json'),
        'utf8'
    ).replace(/^\uFEFF/, ''));
    assert.strictEqual(manifest.environment, environment);
    assert.strictEqual(
        manifest.capabilitySource,
        buildFlags ? 'platformio-resolved-build-flags' : 'platformio.ini'
    );
    assert.strictEqual(manifest.runtimeConfigurationAffectsResources, false);
    Object.entries(expected).forEach(([name, value]) => {
        assert.strictEqual(manifest.compiledCapabilities[name], value, `${environment}: ${name}`);
    });
    assert.deepStrictEqual(manifest.requestGovernor, {
        maxConcurrent: expectedRequestConcurrency,
        maxWeight: expectedRequestConcurrency,
        maxHeavy: 1,
        memoryProfile: expectedRequestConcurrency === 2 ? 'psram' : 'internal-dram'
    }, `${environment}: manifest request governor profile`);

    const chunk1 = readGzipText('js/chunk-1-core.js');
    for (const method of ['apiGetFresh', 'apiGet', 'apiPostJson']) {
        assert(chunk1.includes('window.' + method + '='), environment + ': missing boot API ' + method);
    }
    const builtLimits = chunk1.match(
        /WEB_PROFILE_REQUEST_LIMITS\s*=\s*Object\.freeze\(\{\s*maxConcurrent\s*:\s*(\d+)\s*,\s*maxWeight\s*:\s*(\d+)\s*\}\)/
    );
    assert.ok(builtLimits, `${environment}: built request governor limits must be discoverable`);
    assert.deepStrictEqual(
        builtLimits.slice(1).map(Number),
        [expectedRequestConcurrency, expectedRequestConcurrency],
        `${environment}: built request governor limits`
    );

    const resources = collectPublishedLogicalResources(WWW_DIR);
    assert.deepStrictEqual(resources, manifest.resources,
        `${environment}: manifest and published resource sets must match`);
    const context = { compiledCapabilities: manifest.compiledCapabilities };
    Object.keys(ASSET_CAPABILITY_REQUIREMENTS).forEach((relPath) => {
        assert.strictEqual(
            manifest.resources.includes(relPath),
            shouldIncludeAsset(relPath, context),
            `${environment}: ${relPath}`
        );
    });

    const indexHtml = readGzipText('index.html');
    const expectedMenus = Object.keys(MENU_CAPABILITY_REQUIREMENTS)
        .filter((pageName) => shouldIncludeMenu(pageName, context));
    assert.deepStrictEqual(extractMenuPages(indexHtml), expectedMenus,
        `${environment}: sidebar menus must match compiled capabilities`);

    const networkHtml = readGzipText('pages/network.html');
    const networkJs = readGzipText('js/modules/network.js');
    const ble = manifest.compiledCapabilities.ble;
    assert.strictEqual(networkHtml.includes('id="ble-provision-card"'), ble, `${environment}: BLE provisioning card`);
    for (const token of ['setupBleProvision', '/api/ble/provision/status', '/api/ble/provision/start', '/api/ble/provision/stop']) {
        assert.strictEqual(networkJs.includes(token), ble, `${environment}: BLE provisioning ${token}`);
    }
    assert.ok(networkHtml.includes('id="wifi-measure"') && networkJs.includes('wifi-measure'),
        `${environment}: missing signal comparison`);
    assert.ok(networkHtml.includes('id="wifi-channels"') && networkJs.includes('wifi-channels'),
        `${environment}: missing scan channel chart`);
    const { wifiMap, wifiCsi, sensorTrends, deviceControl } = manifest.compiledCapabilities;
    assert.strictEqual(networkHtml.includes('id="wifi-csi"'), wifiCsi, environment + ': CSI panel');
    assert.strictEqual(networkHtml.includes('id="wifi-csi-assist"'), wifiCsi, environment + ': CSI idle assist');
    assert.strictEqual(networkJs.includes('wifi-csi-assist'), wifiCsi, environment + ': CSI assist handlers');
    assert.strictEqual(networkJs.includes('/api/network/csi'), wifiCsi, environment + ': CSI actions');
    assert.strictEqual(networkHtml.includes('id="wifi-map"'), wifiMap, `${environment}: map panel`);
    assert.strictEqual(networkJs.includes('wifi-points'), wifiMap, `${environment}: map handlers`);
    if (deviceControl) {
        for (const moduleId of ['device-control', 'device-control-view']) {
            const script = readGzipText(`js/modules/${moduleId}.js`);
            assert.strictEqual(script.includes('_dcBindTrends'), sensorTrends, `${environment}: trends in ${moduleId}`);
        }
    }

    const peripheralHtml = readGzipText('pages/peripheral.html');
    const { definitions } = resolveWebBuildContext({ environment, buildFlags, argv: [] });
    assert.strictEqual(peripheralHtml.includes('id="peripheral-resources-btn"'),
        definitions.FASTBEE_BOARD_JC1060P470C !== '1',
        `${environment}: resource snapshot availability`);
    const bindings = peripheralHtml.indexOf('id="robot-axes"');
    const hasAxes = ['dcMotor', 'pcnt', 'pidControl'].some(key => manifest.compiledCapabilities[key]);
    assert.strictEqual(bindings >= 0, hasAxes, environment + ': robot axes require a compiled driver');
    assert.strictEqual(shouldIncludeAsset('js/modules/robot-axes.js', context),
        hasAxes || !!manifest.compiledCapabilities.microRos, environment + ': console setup module');
    if (bindings >= 0) {
        const list = peripheralHtml.indexOf('id="periph-pagination"');
        const nextPage = peripheralHtml.indexOf('id="periph-exec-page"');
        assert(list >= 0 && list < bindings && (nextPage < 0 || bindings < nextPage),
            environment + ': keep robot bindings after the ordinary peripheral list');
    }
    Object.entries(PAGE_ROOT_CAPABILITY_REQUIREMENTS).forEach(([rootId, rule]) => {
        assert.strictEqual(
            peripheralHtml.includes(`id="${rootId}"`),
            capabilityRuleSatisfied(rule, context),
            `${environment}: #${rootId} page root`
        );
    });
    const peripheralsCore = readGzipText('js/modules/peripherals.js');
    const peripheralSave = readGzipText('js/modules/peripheral-save.js');
    const peripheralIo = readGzipText('js/modules/peripheral-io.js');
    const ioPanels = readGzipText('pages/fragments/peripheral-io.html');
    for (const [key, method] of [['rfid', 'Rfid'], ['ds1302', 'Ds1302'], ['lcd1602', 'Lcd1602']]) {
        const enabled = manifest.compiledCapabilities[key] !== false;
        assert.strictEqual(ioPanels.includes('id="peripheral-' + key + '-panel"'), enabled,
            environment + ': diagnostic panel ' + key);
        assert.strictEqual(peripheralIo.includes('peripheral-' + key + '-'), enabled,
            environment + ': diagnostic bindings ' + key);
        assert.strictEqual(peripheralIo.includes('runPeripheral' + method + 'Operation'), enabled,
            environment + ': diagnostic operation ' + key);
    }
    assert(ioPanels.includes('id="peripheral-i2c-sensor-panel"') && peripheralIo.includes('peripheral-i2c-scan-btn'),
        environment + ': independent I2C diagnostics');
    ['peripheral-board-resources', 'peripheral-automation', 'peripheral-experiments'].forEach((removedId) => {
        assert.ok(!peripheralHtml.includes(removedId),
            `${environment}: peripheral workspace must not expose #${removedId}`);
    });
    ['js/modules/peripheral-board.js', 'js/modules/peripheral-experiments.js'].forEach((removedAsset) => {
        assert.ok(!manifest.resources.includes(removedAsset),
            `${environment}: removed peripheral workspace asset must not be published: ${removedAsset}`);
    });
    assert.ok(!peripheralsCore.includes('/api/boards/profiles') && !peripheralsCore.includes('/api/peripherals/resources'),
        `${environment}: board/resource APIs must stay out of the peripherals core`);
    assert.ok(/ModuleLoader\.loadModule\(["']peripheral-save["'],[A-Za-z_$][\w$]*\)/.test(peripheralsCore),
        `${environment}: save/preflight code must stay in an on-demand module`);
    assert.ok(/ModuleLoader\.loadModule\(["']peripheral-io["'],[A-Za-z_$][\w$]*\)/.test(peripheralsCore),
        `${environment}: diagnostics code must stay in an on-demand module`);
    assert.ok(/registerModule\(["']peripheral-save["']\s*,/.test(peripheralSave) && peripheralSave.includes('/api/peripherals/preflight'),
        `${environment}: peripheral save/preflight module contract`);
    assert.ok(/registerModule\(["']peripheral-io["']\s*,/.test(peripheralIo) &&
        /loadFragment\(["']["']\s*,\s*["']peripheral-io["']\)/.test(peripheralIo),
        `${environment}: peripheral diagnostics module contract`);

    const modalsHtml = readGzipText('pages/modals.html');
    assert.ok(!modalsHtml.includes('config-transfer-modal') && !modalsHtml.includes('config-board-migration-modal'),
        `${environment}: transfer dialogs must not be eagerly retained in shared modals`);
    if (manifest.compiledCapabilities.configTransfer) {
        const transfer = readGzipText('js/modules/device-config-transfer.js');
        assert.ok(transfer.includes('config-transfer-modal') && transfer.includes('config-board-migration-modal') &&
            transfer.includes('_cacheModalTemplates'), `${environment}: compiled transfer tools must retain both lazy dialog templates`);
    }
    for (const [modalId, moduleId, capability] of [
        ['rule-script-modal', 'rule-script', 'ruleScript'],
        ['add-user-modal', 'users', 'userAdmin']
    ]) {
        assert.ok(!modalsHtml.includes(modalId), `${environment}: #${modalId} must follow its lazy module`);
        if (manifest.compiledCapabilities[capability]) {
            const module = readGzipText(`js/modules/${moduleId}.js`);
            assert.ok(module.includes(modalId) && module.includes('_cacheModalTemplates'),
                `${environment}: #${modalId} must remain available in its compiled module`);
        }
    }
    Object.entries(MODAL_CAPABILITY_REQUIREMENTS).forEach(([modalId, rule]) => {
        assert.strictEqual(
            modalsHtml.includes(`id="${modalId}"`),
            capabilityRuleSatisfied(rule, context),
            `${environment}: #${modalId} modal`
        );
    });

    const protocolPublished = manifest.resources.includes('pages/protocol.html');
    assert.strictEqual(protocolPublished, manifest.compiledCapabilities.mqtt || manifest.compiledCapabilities.modbus,
        `${environment}: shared protocol page uses MQTT or Modbus semantics`);
    if (protocolPublished) {
        const protocolHtml = readGzipText('pages/protocol.html');
        const enabledTabs = Object.entries(PROTOCOL_TAB_CAPABILITY_REQUIREMENTS)
            .filter(([, rule]) => capabilityRuleSatisfied(rule, context))
            .map(([tabId]) => tabId);
        enabledTabs.forEach((tabId, index) => {
            assert.ok(protocolHtml.includes(`data-tab="${tabId}"`), `${environment}: ${tabId} tab missing`);
            const tabTag = (protocolHtml.match(new RegExp(`<div[^>]*data-tab="${tabId}"[^>]*>`)) || [])[0] || '';
            assert.strictEqual(/\bactive\b/.test(tabTag), index === 0,
                `${environment}: first compiled protocol tab must be active`);
        });
        Object.entries(PROTOCOL_TAB_CAPABILITY_REQUIREMENTS).forEach(([tabId, rule]) => {
            if (!capabilityRuleSatisfied(rule, context)) {
                assert.ok(!protocolHtml.includes(`data-tab="${tabId}"`),
                    `${environment}: unavailable ${tabId} tab must be removed`);
            }
        });
    }

    const deviceHtml = readGzipText('pages/device.html');
    assert.strictEqual(deviceHtml.includes('data-tab="dev-ota"'), manifest.compiledCapabilities.ota === true,
        `${environment}: OTA tab must match the compiled OTA capability`);

    const chunk2 = readGzipText('js/chunk-2-app.js');
    const moduleSequences = compiledModuleSequences(context);
    assert.strictEqual(chunk2.includes('loadOptional'), manifest.compiledCapabilities.screenPanel,
        'Only builds with the screen editor need its optional module entry');
    assert.deepStrictEqual(parseBuiltSequenceMap(chunk2), moduleSequences,
        `${environment}: runtime module sequences must not reference omitted assets`);
    assert.deepStrictEqual(moduleSequences['screen-panel'], manifest.compiledCapabilities.screenPanel
        ? ['screen-panel-model', 'screen-panel-geometry', 'screen-panel'] : undefined,
    `${environment}: screen panel must load its model first only when compiled`);
    if (manifest.compiledCapabilities.screenPanel) {
        // Run all three editor modules with the production property mapping before DOM or API access.
        const app = {};
        const context = vm.createContext({ AppState: app });
        const loader = path.join(ROOT_DIR, 'web-src/js/module-loader.js');
        vm.runInContext(fs.readFileSync(loader, 'utf8'), context, { filename: loader });
        app.registerModule = (name, methods) => context.ModuleLoader.registerModule(name, methods, app);
        for (const name of moduleSequences['screen-panel']) {
            const editor = readGzipText(`js/modules/${name}.js`);
            if (name === 'screen-panel') {
                assert.strictEqual((editor.match(/stopJcMonitor/g) || []).length,
                    manifest.compiledCapabilities.jcMonitor ? 2 : 0, environment + ': monitor shutdown hooks');
            }
            if (name !== 'screen-panel-geometry') {
                assert.strictEqual(editor.includes('robot.hold'), !!manifest.compiledCapabilities.chassis,
                    environment + ': dedicated drive card must follow chassis selection');
            }
            vm.runInContext(editor, context, { filename: name });
            assert.ok(context.ModuleLoader.isLoaded(name), environment + ': editor module did not register ' + name);
            if (name === 'screen-panel-model') {
                app._screenPanelModelHelpers = new Proxy(app._screenPanelModelHelpers, {
                    get(target, key) {
                        assert.ok(Object.hasOwn(target, key), `${environment}: missing editor helper ${String(key)}`);
                        return target[key];
                    }
                });
            }
        }
        // The optional editor is compiled against the same private names but
        // must never be included in the page's startup sequence.
        vm.runInContext(readGzipText('js/modules/screen-panel-style.js'), context);
        assert.ok(context.ModuleLoader.isLoaded('screen-panel-style'), environment + ': style module did not register');
        const stop = new Error('reached event setup');
        assert.strictEqual(typeof app._spSetupEvents, 'function');
        app._spSetupEvents = () => { throw stop; };
        assert.throws(() => app.loadScreenPanelPage(), error => error === stop);
        assert.ok(app._spModel.config.pages.length > 0);
    }
    assert.deepStrictEqual(moduleSequences['ai-mcp'], manifest.compiledCapabilities.mcpConfigBridge ? [] : undefined,
        `${environment}: MCP initialization must use the scripts already bundled with device-mcp.js`);
    if (manifest.compiledCapabilities.periphExec) {
        assert.strictEqual(readGzipText('js/modules/periph-exec-sensor.js').includes('pe-engineering-preview'),
            manifest.compiledCapabilities.engineeringPreview, environment + ': engineering preview');
        const editorSequence = moduleSequences['periph-exec-editor'] || [];
        assert.ok(editorSequence.includes('periph-exec-form'),
            `${environment}: periph exec editor must load the core form`);
        assert.ok(editorSequence.includes('periph-exec-templates'),
            `${environment}: periph exec editor must load the read-only draft wizard`);
        assert.ok(readGzipText('js/modules/periph-exec-templates.js').includes('applyPeriphExecTemplate'),
            `${environment}: draft wizard must be packaged, not only referenced`);
        assert.strictEqual(readGzipText('js/modules/periph-exec-templates.js').includes('/api/features/voice'),
            manifest.compiledCapabilities.voiceChat === true, `${environment}: voice draft capability mismatch`);
        assert.ok(!editorSequence.includes('periph-exec-sensor') && !editorSequence.includes('periph-exec-effects'),
            `${environment}: sensor/effects modules must remain on demand`);
        const periphExecCore = readGzipText('js/modules/periph-exec.js');
        assert.strictEqual(periphExecCore.includes('openCameraRuleDraft'), environment === 'synthetic-camera',
            environment + ': camera draft must follow the compiled camera capability');
        assert.ok(periphExecCore.includes('periph-exec-sensor') && periphExecCore.includes('periph-exec-effects'),
            `${environment}: periph exec core must route lazy action modules`);
        assert.ok(/registerModule\(["']periph-exec-sensor["']\s*,/.test(readGzipText('js/modules/periph-exec-sensor.js')),
            `${environment}: sensor extension must register with ModuleLoader`);
        assert.ok(/registerModule\(["']periph-exec-effects["']\s*,/.test(readGzipText('js/modules/periph-exec-effects.js')),
            `${environment}: effects extension must register with ModuleLoader`);
    }
    const chunk3 = readGzipText('js/chunk-3-state.js');
    const robot = manifest.compiledCapabilities.robotPreview === true;
    assert.strictEqual(chunk3.includes('robot-page'), robot, environment + ': robot route');
    assert.strictEqual(readGzipText('index.html').includes('data-page="robot"'), robot);
    const consoleEnabled = manifest.compiledCapabilities.robotConsole === true;
    assert.strictEqual(chunk3.includes('loadRobotPage'), consoleEnabled);
    const setup = manifest.compiledCapabilities.chassis || manifest.compiledCapabilities.microRos;
    const robotSequence = setup ? ['robot-axes', 'robot'] : ['robot'];
    assert.deepStrictEqual(moduleSequences.robot, consoleEnabled ? robotSequence : undefined);
    assert(!fs.existsSync(path.join(WWW_DIR, 'pages/robot-console.html.gz')));
    if (consoleEnabled) {
        const html = readGzipText('pages/robot.html');
        const js = readGzipText('js/modules/robot.js');
        assert(html.includes('id="robot-page"') && html.includes('id="rb-manage"'));
        assert.strictEqual(html.includes('id="rb-acquire"'), !!manifest.compiledCapabilities.chassis);
        assert.strictEqual(html.includes('id="rb-agent"'), !!manifest.compiledCapabilities.microRos);
        assert(js.includes('loadRobotPage'));
        // Evaluate the published scripts without a DOM, clock, fetch or firmware.
        // Registration must preserve both public methods and defer all device work.
        const hooks = new Map(), modules = new Map();
        const sandbox = vm.createContext({
            window: {addEventListener() {}},
            AppState: {
                registerModule(name, methods) { modules.set(name, methods); },
                onPageHide(name, fn) { hooks.set(name, fn); }
            }
        });
        vm.runInContext(js, sandbox);
        assert.strictEqual(typeof modules.get('robot')?.loadRobotPage, 'function');
        assert.strictEqual(typeof hooks.get('robot'), 'function');
        assert.strictEqual(modules.has('robot-axes'), false);
        assert.strictEqual(modules.has('robot-video'), false);
        const video = 'js/modules/robot-video.js';
        assert.strictEqual(manifest.resources.includes(video), !!manifest.compiledCapabilities.chassis);
        if (manifest.compiledCapabilities.chassis) {
            vm.runInContext(readGzipText(video), sandbox);
            assert.strictEqual(typeof modules.get('robot-video')?.robotJpegSize, 'function');
            assert.strictEqual(typeof modules.get('robot-video')?.readRobotMultipart, 'function');
        }
        if (shouldIncludeAsset('js/modules/robot-axes.js', context)) {
            const c = manifest.compiledCapabilities;
            const split = !!(hasAxes && c.screenPanel && c.microRos && c.chassis);
            if (split) {
                const peripheral = readGzipText('js/modules/peripherals.js');
                assert(/_loadModule\(["']robot-axis-editor["']/.test(peripheral));
                vm.runInContext(peripheral, sandbox);
                assert.strictEqual(typeof modules.get('robot-axis-editor')?.openRobotAxes, 'function');
                assert.strictEqual(modules.has('robot-axes'), false);
                assert.strictEqual(modules.get('robot-axis-editor').robotProtocol, undefined);
            }
            const axisSource = readGzipText('js/modules/robot-axes.js');
            if (c.microRos && !c.microRosSensors && !c.microRosMotion && !c.microRosScan) {
                assert(!axisSource.includes('multiMapping') && !axisSource.includes('robotTopicPlan'),
                    environment + ': single publisher must not select the multi-topic plan');
            }
            vm.runInContext(axisSource, sandbox);
            const config = modules.get('robot-axes');
            assert.strictEqual(typeof config.openRobotAxes === 'function', hasAxes && !split);
            assert.strictEqual(typeof (split ? modules.get('robot-axis-editor') : config).openRobotAxes === 'function', hasAxes);
            assert.strictEqual(typeof hooks.get('robot-axes') === 'function', hasAxes);
            assert.strictEqual(typeof config.createRobotCalibrationForm === 'function', !!c.chassis);
            assert.strictEqual(typeof config.robotBoard === 'function', !!c.chassis && !c.screenPanel);
            assert.strictEqual(typeof config.robotProtocol === 'function', !!c.microRos);
            assert.strictEqual(typeof config.robotTopicPlan === 'function',
                !!(c.microRos && (c.microRosSensors || c.microRosMotion || c.microRosScan)));
        }
    } else if (robot) {
        const html = readGzipText('pages/robot.html');
        assert(html.includes('id="robot-page"') && html.includes('只读预览') && html.includes('运动状态未知'));
        assert(!/(?:<button|<script|<input|<form|data-action|\/api\/|on(?:click|load)=)/i.test(html));
    }
    const camera = environment === 'synthetic-camera';
    assert.strictEqual(manifest.compiledCapabilities.camera, camera);
    assert.deepStrictEqual(moduleSequences.camera, camera ? ['camera'] : undefined);
    for (const token of ['camera-page', 'confirmCameraLeave', 'loadCameraPage', 'updateCameraDeveloperMode']) {
        assert.strictEqual(chunk3.includes(token), camera, environment + ': ' + token);
    }
    if (camera) {
        assert.ok(readGzipText('pages/camera.html').includes('camera-page'));
        assert.ok(readGzipText('js/modules/camera.js').includes('loadCameraPage'));
    }
    assert.ok(!chunk3.includes('peripheral-experiments'),
        `${environment}: state bundle must not reference the removed experiment workspace`);
    const expectedPreloads = ['device-page', 'network-page', 'peripheral-page'];
    if (protocolPublished) expectedPreloads.push('protocol-page');
    assert.deepStrictEqual(parseBuiltPreloadPages(chunk3), expectedPreloads,
        `${environment}: page preloads must not request omitted pages`);
    if (!manifest.compiledCapabilities.mqtt && protocolPublished) {
        const expectedDefaultTab = 'modbus-rtu';
        assert.ok(["'", '"'].some(quote => chunk3.includes(`this.loadProtocolConfig(${quote}${expectedDefaultTab}${quote})`)),
            `${environment}: protocol-only build must open its first compiled tab`);
    }
}

const tempDir = fs.mkdtempSync(path.join(os.tmpdir(), 'fastbee-web-capability-build-'));
try {
    CASES.forEach((testCase) => {
        let capabilityInput = '';
        if (testCase.buildFlags) {
            capabilityInput = path.join(tempDir, `${testCase.environment}.json`);
            fs.writeFileSync(capabilityInput, JSON.stringify({
                environment: testCase.environment,
                buildFlags: testCase.buildFlags
            }), 'utf8');
        }
        build(testCase, capabilityInput);
        verifyCase(testCase);
        if (testCase.runSmoke) runSmoke(testCase);
    });
} finally {
    fs.rmSync(tempDir, { recursive: true, force: true });
}

console.log(`Web capability build contract OK: ${CASES.length} clean builds`);
