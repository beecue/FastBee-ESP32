'use strict';

const assert = require('assert');
const fs = require('fs');
const os = require('os');
const path = require('path');
const {
    CAPABILITY_WEB_ASSET_BUDGETS,
    DEFAULT_WEB_ASSET_BUDGETS,
    collectPublishedHtmlDomStats,
    countStaticHtmlNodes,
    evaluateStaticHtmlDomStats,
    evaluateWebAssetReport,
    resolveWebAssetBudgets,
    runWebQualityGate,
    validateLifecycleContracts,
    validateResourceManifest
} = require('./web-quality-gate');
const { PAGE_BUNDLES } = require('./web-asset-report');
const { CAPABILITY_MACROS, resolveWebBuildContext } = require('./web-profile');
assert.strictEqual(CAPABILITY_WEB_ASSET_BUDGETS.screenPanel.lazyGzip -
    CAPABILITY_WEB_ASSET_BUDGETS.screenPanel.reallocatedBaseGzip, 35.5 * 1024,
    'Panel allocation must not increase the combined publish allowance');
assert.strictEqual(DEFAULT_WEB_ASSET_BUDGETS.runtimeBundleGzip, 16 * 1024);
assert.deepStrictEqual(CAPABILITY_WEB_ASSET_BUDGETS.mcpConfigBridge.assets,
    ['js/modules/device-mcp.js', 'pages/fragments/device-mcp.html']);
assert.strictEqual(CAPABILITY_WEB_ASSET_BUDGETS.mcpConfigBridge.lazyGzip, 42 * 1024 - 128);
assert.strictEqual(CAPABILITY_WEB_ASSET_BUDGETS.mcpConfigBridge.reallocatedBaseGzip, 2.25 * 1024 - 128,
    'MCP callback navigation reallocates 128 B without increasing the combined allowance');
assert.strictEqual(CAPABILITY_WEB_ASSET_BUDGETS.mcpConfigBridge.lazyGzip +
    CAPABILITY_WEB_ASSET_BUDGETS.mcpConfigBridge.sharedGzip -
    CAPABILITY_WEB_ASSET_BUDGETS.mcpConfigBridge.reallocatedBaseGzip, 39.75 * 1024,
    'MCP configuration keeps the existing combined allowance');
assert.strictEqual(CAPABILITY_WEB_ASSET_BUDGETS.mcpConfigBridge.gzipFiles, 2);
assert.strictEqual(CAPABILITY_WEB_ASSET_BUDGETS.mcpConfigBridge.staticHtmlNodesTotal, 180);

[
    'js/modules/periph-exec.js',
    'js/modules/periph-exec-form.js',
    'js/modules/periph-exec-templates.js',
    'js/modules/periph-exec-sensor.js',
    'js/modules/periph-exec-effects.js',
    'js/modules/periph-exec-modbus.js',
    'js/modules/robot.js',
    'js/modules/robot-axes.js',
    'js/modules/robot-video.js',
    'js/modules/peripheral-save.js',
    'js/modules/device-config-transfer.js',
    'js/modules/peripheral-io.js'
].forEach((asset) => {
    assert.ok(PAGE_BUNDLES.includes(asset), `${asset} must be covered by the runtime bundle budget`);
});

function report(overrides = {}) {
    return {
        totals: { gzip: 1000, missingGzip: 0, files: 2, ...(overrides.totals || {}) },
        boot: { gzip: 500, files: ['index.html'], ...(overrides.boot || {}) },
        assets: overrides.assets || [{ path: 'index.html', raw: 1000, gzip: 500, hasGzip: true }],
        largest: overrides.assets || [{ path: 'index.html', raw: 1000, gzip: 500, hasGzip: true }],
        pageBundles: overrides.pageBundles || []
    };
}

assert.deepStrictEqual(evaluateWebAssetReport(report()), []);
assert.ok(evaluateWebAssetReport(report({
    totals: { gzip: DEFAULT_WEB_ASSET_BUDGETS.totalGzip + 1 }
})).some((issue) => issue.includes('total gzip')));
assert.ok(evaluateWebAssetReport(report({
    boot: { gzip: DEFAULT_WEB_ASSET_BUDGETS.bootGzip + 1 }
})).some((issue) => issue.includes('boot gzip')));
assert.ok(evaluateWebAssetReport(report({
    assets: [{ path: 'large.css', raw: 1, gzip: DEFAULT_WEB_ASSET_BUDGETS.singleAssetGzip + 1 }]
})).some((issue) => issue.includes('oversized asset')));
assert.ok(evaluateWebAssetReport(report({
    pageBundles: [{ path: 'js/modules/large.js', raw: 1, gzip: DEFAULT_WEB_ASSET_BUDGETS.runtimeBundleGzip + 1 }]
})).some((issue) => issue.includes('oversized runtime bundle')));
assert.ok(evaluateWebAssetReport(report({
    totals: { missingGzip: 1 }
})).some((issue) => issue.includes('missing gzip')));
assert.ok(evaluateWebAssetReport(report({
    assets: Array.from({ length: DEFAULT_WEB_ASSET_BUDGETS.gzipFiles + 1 }, (_, index) => ({
        path: `asset-${index}.js`, raw: 1, gzip: 1, hasGzip: true
    }))
})).some((issue) => issue.includes('gzip file count')));

assert.strictEqual(countStaticHtmlNodes(
    '<!doctype html><html><body><div><span>x</span></div>' +
    '<script>const fake = "<section><p>not DOM</p></section>";</script></body></html>'
), 5, 'script strings must not inflate the static DOM count');
assert.deepStrictEqual(evaluateStaticHtmlDomStats({
    totalNodes: 10,
    files: [{ path: 'index.html', nodes: 10 }]
}), []);
assert.ok(evaluateStaticHtmlDomStats({
    totalNodes: DEFAULT_WEB_ASSET_BUDGETS.staticHtmlNodesTotal + 1,
    files: []
}).some((issue) => issue.includes('static HTML DOM nodes')));
assert.ok(evaluateStaticHtmlDomStats({
    totalNodes: 1,
    files: [{ path: 'large.html', nodes: DEFAULT_WEB_ASSET_BUDGETS.singleHtmlNodes + 1 }]
}).some((issue) => issue.includes('oversized HTML DOM')));

const panelAllocation = CAPABILITY_WEB_ASSET_BUDGETS.screenPanel;
const panelManifest = {
    schemaVersion: 1,
    environment: 'esp32s3-F16R8',
    capabilityFingerprint: 'fixture',
    runtimeConfigurationAffectsResources: false,
    compiledCapabilities: { screenPanel: true },
    resources: [...panelAllocation.assets]
};
const panelBudgets = resolveWebAssetBudgets(panelManifest);
assert.strictEqual(panelBudgets.totalGzip,
    DEFAULT_WEB_ASSET_BUDGETS.totalGzip + panelAllocation.lazyGzip + panelAllocation.sharedGzip - panelAllocation.reallocatedBaseGzip);
assert.strictEqual(panelBudgets.totalGzip, 349 * 1024 + 16, 'combined ceiling includes the measured 32 KiB system-plan reserve and 16 B serial-provisioning manifest growth');
assert.strictEqual(panelBudgets.gzipFiles, 58);
assert.strictEqual(panelBudgets.staticHtmlNodesTotal, 3320);
['bootGzip', 'singleAssetGzip', 'runtimeBundleGzip', 'singleHtmlNodes'].forEach((key) => {
    assert.strictEqual(panelBudgets[key], DEFAULT_WEB_ASSET_BUDGETS[key], `${key} must not be relaxed`);
});
assert.strictEqual(DEFAULT_WEB_ASSET_BUDGETS.totalGzip, 313 * 1024 + 16, 'base ceiling includes bounded recovery and system-plan reserves plus measured serial-provisioning manifest growth');
const combinedBudgets = resolveWebAssetBudgets({
    ...panelManifest,
    compiledCapabilities: { screenPanel: true, mcpConfigBridge: true },
    resources: [...panelAllocation.assets, ...CAPABILITY_WEB_ASSET_BUDGETS.mcpConfigBridge.assets]
});
assert.strictEqual(combinedBudgets.totalGzip, 388.75 * 1024 + 16);
assert.strictEqual(combinedBudgets.capabilityAllocations.find(a => a.capability === 'screenPanel').lazyGzip, 55 * 1024);
assert.strictEqual(combinedBudgets.capabilityAllocations.find(a => a.capability === 'mcpConfigBridge').lazyGzip, 27.5 * 1024 - 128);
assert.strictEqual(panelBudgets.capabilityAllocations[0].lazyGzip, 55 * 1024);
assert.strictEqual(combinedBudgets.staticHtmlNodesTotal, 3500);
assert.strictEqual(combinedBudgets.capabilityAllocations.reduce((n, a) => n - a.staticHtmlNodesTotal, 3500), 3100);
const combinedBaseCeiling = combinedBudgets.capabilityAllocations.reduce((n, a) => n - a.lazyGzip, combinedBudgets.totalGzip);
assert.strictEqual(combinedBaseCeiling, 313088 + 16 + 128 + 512, 'base/shared includes the editor loader and manifest');
assert.ok(313259 <= combinedBaseCeiling, 'measured combined base/shared size fits');
[
    null,
    { ...panelManifest, compiledCapabilities: { screenPanel: false } },
    { ...panelManifest, compiledCapabilities: { screenPanel: 'true' } },
    { ...panelManifest, compiledCapabilities: {}, features: { screenPanel: { enabled: true } } },
    { ...panelManifest, schemaVersion: 2 },
    { ...panelManifest, runtimeConfigurationAffectsResources: true },
    { ...panelManifest, capabilityFingerprint: '' },
    { ...panelManifest, resources: panelAllocation.assets.slice(1) }
].forEach((manifest) => {
    const budgets = resolveWebAssetBudgets(manifest);
    assert.strictEqual(budgets.totalGzip, DEFAULT_WEB_ASSET_BUDGETS.totalGzip);
    assert.strictEqual(budgets.gzipFiles, DEFAULT_WEB_ASSET_BUDGETS.gzipFiles);
    assert.strictEqual(budgets.staticHtmlNodesTotal, DEFAULT_WEB_ASSET_BUDGETS.staticHtmlNodesTotal);
    assert.deepStrictEqual(budgets.capabilityAllocations, []);
});

const panelBase = panelBudgets.totalGzip - panelBudgets.capabilityAllocations[0].lazyGzip;

// Robot resources must come entirely from the existing combined allowance.
const bridgeAssets = CAPABILITY_WEB_ASSET_BUDGETS.mcpConfigBridge.assets;
const robotAssets = ['pages/robot.html', 'js/modules/robot.js', 'js/modules/robot-axes.js', 'js/modules/robot-video.js'];
const robotManifest = {
    ...panelManifest,
    compiledCapabilities: {screenPanel: true, mcpConfigBridge: true, robotPreview: true, robotConsole: true, dcMotor: true, chassis: true},
    resources: [...panelAllocation.assets, ...bridgeAssets, ...robotAssets]
};
const robotBudgets = resolveWebAssetBudgets(robotManifest);
const robotAllocation = robotBudgets.capabilityAllocations.find(a => a.capability === 'robotConsole');
assert.deepStrictEqual(robotAllocation.assets, robotAssets);
assert.strictEqual(robotAllocation.lazyGzip, 24 * 1024);
assert.strictEqual(robotAllocation.staticHtmlNodesTotal, 192);
assert.strictEqual(robotAllocation.gzipFiles, 4);
for (const key of Object.keys(DEFAULT_WEB_ASSET_BUDGETS)) {
    assert.strictEqual(robotBudgets[key], combinedBudgets[key], 'unchanged robot ceiling ' + key);
}
assert.strictEqual(robotBudgets.capabilityAllocations.find(a => a.capability === 'mcpConfigBridge').lazyGzip, 16000);
const robotBase = robotBudgets.capabilityAllocations.reduce((n, a) => n - a.lazyGzip, robotBudgets.totalGzip);
assert.strictEqual(robotBase, combinedBaseCeiling - 12544);
const telemetry = resolveWebAssetBudgets({
    ...robotManifest,
    compiledCapabilities: {...robotManifest.compiledCapabilities, dcMotor: false, chassis: false, microRos: true},
    resources: robotManifest.resources.slice(0, -1)
}).capabilityAllocations.find(a => a.capability === 'robotConsole');
assert.deepStrictEqual(telemetry.assets, robotAssets.slice(0, 3));
assert.strictEqual(telemetry.lazyGzip, 20 * 1024);
assert.strictEqual(telemetry.gzipFiles, 3);
for (const kit of [false, true]) {
    const manifest = {...robotManifest,
        resources: [...bridgeAssets, ...robotAssets],
        compiledCapabilities: {...robotManifest.compiledCapabilities, screenPanel: false, microRos: true,
            microRosMotion: kit}};
    const withoutRobot = resolveWebAssetBudgets({...manifest, resources: [...bridgeAssets]});
    const limits = resolveWebAssetBudgets(manifest);
    const wizard = limits.capabilityAllocations.find(a => a.capability === 'robotConsole');
    assert.deepStrictEqual(wizard.assets, robotAssets);
    assert.strictEqual(wizard.lazyGzip, (kit ? 30 : 24) * 1024);
    for (const key of Object.keys(DEFAULT_WEB_ASSET_BUDGETS)) assert.strictEqual(limits[key], withoutRobot[key]);
    const base = limits.capabilityAllocations.reduce((n, a) => n - a.lazyGzip, limits.totalGzip);
    assert.strictEqual(base, withoutRobot.totalGzip - CAPABILITY_WEB_ASSET_BUDGETS.mcpConfigBridge.lazyGzip - 12544);
}
for (const override of [
    {environment: 'esp32c3-F4R0'},
    {compiledCapabilities: {...robotManifest.compiledCapabilities, robotConsole: 'true'}},
    {compiledCapabilities: {...robotManifest.compiledCapabilities, robotPreview: false}},
    {compiledCapabilities: {...robotManifest.compiledCapabilities, robotConsole: false, dcMotor: false},
        resources: robotManifest.resources.slice(0, -2)},
    ...robotAssets.map(file => ({resources: robotManifest.resources.filter(item => item !== file)}))
]) {
    assert.deepStrictEqual(resolveWebAssetBudgets({...robotManifest, ...override}), combinedBudgets);
}
assert.deepStrictEqual(resolveWebAssetBudgets(robotManifest, DEFAULT_WEB_ASSET_BUDGETS,
    {...robotManifest, capabilityFingerprint: 'stale'}), combinedBudgets);
assert.deepStrictEqual(resolveWebAssetBudgets({...robotManifest,
    compiledCapabilities: {...robotManifest.compiledCapabilities, mcpConfigBridge: false}}), panelBudgets);

function robotReport(shared = robotBase, html = 5120) {
    const data = panelReport({baseGzip: shared, baseFiles: 48});
    [...bridgeAssets, ...robotAssets].forEach((file, i) => {
        const gzip = [14500, 1500, html, 16384, 2048, 1024][i];
        data.assets.push({path: file, gzip, hasGzip: true});
        data.totals.gzip += gzip;
        data.totals.files++;
    });
    data.pageBundles = data.assets.filter(item => PAGE_BUNDLES.includes(item.path));
    return data;
}
assert.deepStrictEqual(evaluateWebAssetReport(robotReport(), robotBudgets), []);
const editorPath = 'js/modules/peripherals.js';
const splitLimits = resolveWebAssetBudgets({...robotManifest,
    compiledCapabilities: {...robotManifest.compiledCapabilities, microRos: true},
    resources: [...robotManifest.resources, editorPath]});
for (const key of Object.keys(DEFAULT_WEB_ASSET_BUDGETS)) assert.strictEqual(splitLimits[key], robotBudgets[key]);
const axisLimit = splitLimits.capabilityAllocations.find(a => a.capability === 'robotAxisEditor');
assert.deepStrictEqual(axisLimit.assets, [editorPath]);
const consoleLimit = splitLimits.capabilityAllocations.find(a => a.capability === 'robotConsole');
assert.strictEqual(consoleLimit.lazyGzip, 23296);
assert.strictEqual(axisLimit.lazyGzip + consoleLimit.lazyGzip, robotAllocation.lazyGzip + 14464);
const oversized = robotReport(robotBase - 14464, 3840);
oversized.assets.push({path: editorPath, gzip: axisLimit.lazyGzip + 1, hasGzip: true});
oversized.totals.gzip += axisLimit.lazyGzip + 1;
oversized.totals.files++;
assert(evaluateWebAssetReport(oversized, splitLimits).some(issue => issue.includes('robotAxisEditor lazy gzip')));
oversized.boot.files = [editorPath];
assert(evaluateWebAssetReport(oversized, splitLimits).some(issue => issue.includes('outside the boot resource set')));
assert.ok(evaluateWebAssetReport(robotReport(robotBase + 1), robotBudgets)
    .some(issue => issue.includes('base/shared gzip')));
assert.ok(evaluateWebAssetReport(robotReport(robotBase, 5121), robotBudgets)
    .some(issue => issue.includes('robotConsole lazy gzip')));
for (const file of robotAssets) {
    const eager = robotReport();
    eager.boot.files.push(file);
    assert.ok(evaluateWebAssetReport(eager, robotBudgets).some(issue => issue.includes('outside the boot resource set')));
}
assert.ok(evaluateStaticHtmlDomStats({totalNodes: 193, files: [{path: robotAssets[0], nodes: 193}]}, robotBudgets)
    .some(issue => issue.includes('robotConsole static HTML DOM nodes')));

// Keep the exact boot, DOM, file count, bundle and lazy limits. The tools
// add at most 8 KiB to the shared portion, even with all four selected.
function toolBudget(environment, tools, { override = {}, flags = [], bridge = false, custom = true } = {}) {
    const features = ['webServer', 'webStatic', 'webApi', 'screenPanel', 'auth', 'session', 'serialProvision',
        'deviceControl', 'periphExec', 'sensorDriver', 'modbus', ...tools];
    if (bridge) features.push('mcpConfigBridge');
    const context = resolveWebBuildContext({ environment, buildFlags: [
        ...(custom ? ['-DFASTBEE_CUSTOM_FEATURES=1'] : []),
        '-DFASTBEE_USE_PSRAM=' + Number(environment.endsWith('R8')),
        ...features.map(key => '-D' + CAPABILITY_MACROS[key] + '=1'),
        ...(tools.includes('wifiCsi') ? ['-DFASTBEE_CSI_S3_F16R8=1'] : []),
        ...(tools.includes('espNow') ? ['-DFASTBEE_ESPNOW_S3_F16R8=1'] : []),
        ...flags
    ] });
    return resolveWebAssetBudgets({
        ...panelManifest, environment,
        capabilityFingerprint: context.capabilityFingerprint,
        compiledCapabilities: context.compiledCapabilities,
        resources: [...panelAllocation.assets, 'js/modules/network.js', 'pages/network.html',
            'js/modules/device-control.js', 'js/modules/device-control-view.js', 'js/modules/periph-exec-sensor.js',
            ...(bridge ? CAPABILITY_WEB_ASSET_BUDGETS.mcpConfigBridge.assets : [])],
        ...override
    }, DEFAULT_WEB_ASSET_BUDGETS, context);
}
const r8 = 'esp32s3-F16R8';
const tools = ['wifiMap', 'sensorTrends', 'engineeringPreview', 'wifiCsi'];
const toolPanel = { ...panelBudgets, totalGzip: panelBudgets.totalGzip + 8192, measurementSharedReserve: 8192 };
for (const tool of tools) assert.deepStrictEqual(toolBudget(r8, [tool]), toolPanel);
assert.deepStrictEqual(toolBudget('esp32s3-F16R0', tools.slice(0, 3)), toolPanel);
assert.deepStrictEqual(toolBudget(r8, tools.slice(0, 3), { bridge: true, custom: false }),
    { ...combinedBudgets, totalGzip: 406288, measurementSharedReserve: 8192 });
assert.deepStrictEqual(toolBudget(r8, tools, { bridge: true }),
    { ...combinedBudgets, totalGzip: 406288, measurementSharedReserve: 8192 });
assert.deepStrictEqual(toolBudget(r8, []), panelBudgets);
assert.deepStrictEqual(toolBudget(r8, ['espNow']), panelBudgets);
assert.deepStrictEqual(toolBudget(r8, ['espNow', ...tools.slice(0, 3)]), toolPanel);
assert.deepStrictEqual(toolBudget(r8, ['wifiMap'], { flags: ['-DFASTBEE_USE_PSRAM=0'] }), panelBudgets);
for (const env of ['esp32-F4R0', 'esp32-F8R0', 'esp32-F8R8', 'esp32c3-F4R0', 'esp32c6-F4R0',
    'esp32c6-F8R0', 'esp32s3-F8R0', 'esp32s3-F8R8', 'esp32p4-F16R32', 'esp32p4-F32R32']) {
    assert.deepStrictEqual(toolBudget(env, ['wifiMap']), panelBudgets);
}
for (const override of [
    { environment: 'esp32s3-F16R0' }, { capabilityFingerprint: 'outdated' },
    { resources: [...panelAllocation.assets, 'js/modules/network.js'] },
    { compiledCapabilities: { screenPanel: true, wifiMap: 'true' } },
    { compiledCapabilities: { screenPanel: true, wifiMap: true, sensorTrends: false } }
]) {
    assert.deepStrictEqual(toolBudget(r8, ['wifiMap'], { override }), panelBudgets);
}
assert.deepStrictEqual(toolBudget(r8, ['wifiMap'], { flags: ['-DFASTBEE_BOARD_OSPTEK_4PRO=1'] }), panelBudgets);
assert.deepStrictEqual(toolBudget(r8, ['wifiMap'], { override: { runtimeConfigurationAffectsResources: true } }),
    resolveWebAssetBudgets(null));

function panelReport({ baseGzip = panelBase,
    baseFiles = DEFAULT_WEB_ASSET_BUDGETS.gzipFiles - 1,
    sizes = [16 * 1024, 4 * 1024, 4 * 1024, 4 * 1024, 4 * 1024, 3 * 1024] } = {}) {
    const base = Array.from({ length: baseFiles }, (_, index) => ({
        path: index === 0 ? 'index.html' : `base-${index}.js`,
        gzip: Math.floor(baseGzip / baseFiles) + (index < baseGzip % baseFiles ? 1 : 0),
        hasGzip: true
    }));
    const lazy = panelAllocation.assets.map((asset, index) => ({
        path: asset, gzip: sizes[index], hasGzip: true
    }));
    const assets = [...base, ...lazy];
    return report({
        assets,
        totals: { gzip: assets.reduce((sum, item) => sum + item.gzip, 0), files: assets.length }
    });
}
const boundaryReport = panelReport({
    baseGzip: panelBase
});
const toolBoundary = panelReport({ baseGzip: panelBase + 8192 });
const comparison = [];
assert.deepStrictEqual(evaluateWebAssetReport(toolBoundary, toolPanel, line => comparison.push(line)), []);
assert.match(comparison[0], /originalSharedMargin=-8192 .*tierSharedMargin=0$/);
assert.ok(evaluateWebAssetReport(toolBoundary, panelBudgets).some(issue => issue.includes('base/shared gzip')));
assert.ok(evaluateWebAssetReport(panelReport({ baseGzip: panelBase + 8193 }), toolPanel)
    .some(issue => issue.includes('base/shared gzip')));
assert.deepStrictEqual(evaluateWebAssetReport(boundaryReport, panelBudgets), []);
assert.ok(evaluateWebAssetReport(boundaryReport).some((issue) => issue.includes('total gzip')),
    'the same published size must fail without a compiled capability allocation');
assert.ok(evaluateWebAssetReport(panelReport({
    baseGzip: 1000,
    sizes: [16 * 1024, 16 * 1024, 11 * 1024, 5 * 1024, 5 * 1024, 2 * 1024 + 1]
}), panelBudgets).some((issue) => issue.includes('screenPanel lazy gzip')),
    'lazy resources cannot spend unused base space');
assert.ok(evaluateWebAssetReport(panelReport({
    baseGzip: panelBase + 1,
    sizes: [1000, 1000, 1000, 1000, 1000, 1000]
}), panelBudgets).some((issue) => issue.includes('base/shared gzip')),
    'base growth cannot spend unused lazy-page space');
assert.ok(evaluateWebAssetReport(panelReport({ baseFiles: 53 }), panelBudgets)
    .some((issue) => issue.includes('base gzip file count')));
assert.ok(evaluateWebAssetReport(panelReport({
    sizes: [16 * 1024, 16 * 1024, 11 * 1024, 5 * 1024, 5 * 1024 + 1, 1024]
}), panelBudgets).some(issue => issue.includes('screenPanel initial gzip')));
const unexpectedPanel = panelReport({ baseFiles: 51 });
unexpectedPanel.assets.push({ path: 'js/modules/screen-panel-extra.js', gzip: 1, hasGzip: true });
assert.ok(evaluateWebAssetReport(unexpectedPanel, panelBudgets)
    .some(issue => issue.includes('Undeclared screen assets')));
const missingPanel = panelReport();
missingPanel.assets = missingPanel.assets.filter((item) => item.path !== 'css/screen-panel.css');
assert.ok(evaluateWebAssetReport(missingPanel, panelBudgets)
    .some((issue) => issue.includes('lazy asset set is incomplete')));
const eagerPanel = panelReport();
eagerPanel.boot.files.push('js/modules/screen-panel.js');
assert.ok(evaluateWebAssetReport(eagerPanel, panelBudgets)
    .some((issue) => issue.includes('outside the boot resource set')));
const oversizedBoot = panelReport();
oversizedBoot.boot.gzip = DEFAULT_WEB_ASSET_BUDGETS.bootGzip + 1;
assert.ok(evaluateWebAssetReport(oversizedBoot, panelBudgets)
    .some((issue) => issue.includes('boot gzip')));
const oversizedRuntime = panelReport();
oversizedRuntime.pageBundles = [{ path: 'js/modules/peripherals.js',
    gzip: DEFAULT_WEB_ASSET_BUDGETS.runtimeBundleGzip + 1 }];
assert.ok(evaluateWebAssetReport(oversizedRuntime, panelBudgets)
    .some((issue) => issue.includes('oversized runtime bundle')));
panelAllocation.assets.filter((asset) => asset.endsWith('.js')).forEach((asset) => {
    const oversizedPanel = panelReport();
    oversizedPanel.pageBundles = [{ path: asset,
        gzip: DEFAULT_WEB_ASSET_BUDGETS.runtimeBundleGzip + 1 }];
    assert.ok(evaluateWebAssetReport(oversizedPanel, panelBudgets)
        .some((issue) => issue.includes('oversized runtime bundle')),
    `${asset} must keep the same runtime module limit`);
});
const oversizedAsset = panelReport();
oversizedAsset.assets[0].gzip = DEFAULT_WEB_ASSET_BUDGETS.singleAssetGzip + 1;
assert.ok(evaluateWebAssetReport(oversizedAsset, panelBudgets)
    .some((issue) => issue.includes('oversized asset')));

function panelDom(baseNodes, panelNodes) {
    return { totalNodes: baseNodes + panelNodes, files: [
        // Split base nodes across pages so the independent single-page limit holds.
        ...Array.from({ length: 4 }, (_, index) => ({ path: `page-${index}.html`,
            nodes: Math.floor(baseNodes / 4) + (index < baseNodes % 4 ? 1 : 0) })),
        { path: 'pages/screen-panel.html', nodes: panelNodes }
    ] };
}
assert.deepStrictEqual(evaluateStaticHtmlDomStats(panelDom(3068, 252), panelBudgets), []);
assert.ok(evaluateStaticHtmlDomStats(panelDom(3100, 220))
    .some((issue) => issue.includes('static HTML DOM nodes')));
assert.ok(evaluateStaticHtmlDomStats(panelDom(100, 253), panelBudgets)
    .some((issue) => issue.includes('screenPanel static HTML DOM nodes')));
assert.ok(evaluateStaticHtmlDomStats(panelDom(3069, 100), panelBudgets)
    .some((issue) => issue.includes('base static HTML DOM nodes')));
const oversizedPage = panelDom(100, 200);
oversizedPage.files[0].nodes = DEFAULT_WEB_ASSET_BUDGETS.singleHtmlNodes + 1;
assert.ok(evaluateStaticHtmlDomStats(oversizedPage, panelBudgets)
    .some((issue) => issue.includes('oversized HTML DOM')));

assert.deepStrictEqual(validateLifecycleContracts(), [],
    'the checked-in page lifecycle must provide replacement and cleanup paths');

const tempDir = fs.mkdtempSync(path.join(os.tmpdir(), 'fastbee-web-quality-'));
try {
    fs.writeFileSync(path.join(tempDir, 'index.html.gz'), 'fixture', 'utf8');
    const capabilities = Object.fromEntries([
        'deviceControl', 'modbus', 'ota', 'ruleScript', 'logViewer', 'userAdmin', 'irRemote', 'rfLearn'
    ].map((name) => [name, false]));
    fs.writeFileSync(path.join(tempDir, 'web-resource-manifest.json'), JSON.stringify({
        schemaVersion: 1,
        environment: 'test',
        capabilityFingerprint: 'fixture',
        runtimeConfigurationAffectsResources: false,
        compiledCapabilities: capabilities,
        resources: ['index.html']
    }), 'utf8');
    assert.deepStrictEqual(validateResourceManifest(tempDir), []);
    fs.writeFileSync(path.join(tempDir, 'undeclared.png'), 'fixture', 'utf8');
    assert.ok(validateResourceManifest(tempDir).some((issue) => issue.includes('missing from manifest')));
} finally {
    fs.rmSync(tempDir, { recursive: true, force: true });
}

const domTempDir = fs.mkdtempSync(path.join(os.tmpdir(), 'fastbee-web-dom-'));
try {
    fs.writeFileSync(path.join(domTempDir, 'page.html'), '<main><p>one</p><p>two</p></main>', 'utf8');
    const stats = collectPublishedHtmlDomStats(domTempDir);
    assert.strictEqual(stats.totalNodes, 3);
    assert.deepStrictEqual(stats.files, [{ path: 'page.html', nodes: 3 }]);
} finally {
    fs.rmSync(domTempDir, { recursive: true, force: true });
}

runWebQualityGate();
console.log('Web quality gate tests OK');
