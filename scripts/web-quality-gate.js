'use strict';

const fs = require('fs');
const path = require('path');
const zlib = require('zlib');
const { isDeepStrictEqual } = require('node:util');
const {
    ASSET_CAPABILITY_REQUIREMENTS,
    PLATFORMIO_INI,
    RESOURCE_MANIFEST_NAME,
    parseIni,
    readWebResourceManifest,
    resolveWebBuildContext,
    shouldIncludeAsset
} = require('./web-profile');
const { createWebAssetReport, formatBytes } = require('./web-asset-report');
const { targets: robotTargets } = require('./product-profiles');

const ROOT_DIR = path.resolve(__dirname, '..');
const WWW_DIR = path.join(ROOT_DIR, 'data', 'www');
const WEB_SOURCE_DIRS = [
    path.join(ROOT_DIR, 'web-src', 'js'),
    path.join(ROOT_DIR, 'web-src', 'modules')
];

// esp32s3-F16R8 measured 2026-09-14 with the on-demand 55-item experiment
// catalog: total 285132 B, boot 62038 B, catalog bundle 15537 B.
// 2026-09-30: reserve a bounded 2 KiB for SSE liveness, stale-snapshot and
// serialized relay recovery. The first COM15 repair measured 316.0 KiB total
// and 277.8 KiB base/shared. Keep boot, individual asset, bundle and DOM
// ceilings unchanged; filesystem capacity is checked again before deployment.
// 2026-10-03: the authorized system plan adds transactional migration,
// passive runtime-resource diagnostics, typed templates and quality/status
// handling. The measured r9->r19-r2 increase is about 28 KiB after removing
// unused code. Allocate a bounded 32 KiB common-resource reserve for that
// scope, not a compression claim. Boot/per-asset/DOM limits are unchanged.
// 2026-11-17: Task 13 (self-service device pairing code) grows the four-module
// ai.js bundle to a measured 26955 B gzip on esp32-F4R0; the single-asset
// ceiling moves 26 KiB -> 27 KiB for that measured growth. Boot, runtime-bundle,
// total, DOM and the per-capability combined-allowance rules are unchanged.
// Evidence and acceptance boundaries: docs/system-improvement-web-resource-budget-20261003.md.
const SYSTEM_PLAN_SHARED_RESERVE = 32 * 1024;
// 2026-11-24: serial-provision-v1 capability metadata measures 313099 B
// base/shared on esp32s3-F16R8, 11 B above the previous ceiling. Add only
// 16 B (leaving a 5 B margin); all other resource ceilings are unchanged.
const SERIAL_PROVISION_MANIFEST_RESERVE = 16;
const DEFAULT_WEB_ASSET_BUDGETS = Object.freeze({
    totalGzip: 281 * 1024 + SYSTEM_PLAN_SHARED_RESERVE + SERIAL_PROVISION_MANIFEST_RESERVE,
    bootGzip: 66 * 1024,
    singleAssetGzip: 27 * 1024,
    runtimeBundleGzip: 16 * 1024,
    gzipFiles: 53,
    staticHtmlNodesTotal: 3100,
    singleHtmlNodes: 920
});

// Screen resources are outside boot. Count the stylesheet, page and
// runtime scripts together, even when the palette is never requested.
// resolveWebAssetBudgets redistributes shared space without growing the total.
const CAPABILITY_WEB_ASSET_BUDGETS = Object.freeze({
    screenPanel: Object.freeze({
        assets: Object.freeze([
            'js/modules/screen-panel.js',
            'js/modules/screen-panel-model.js',
            'js/modules/screen-panel-geometry.js',
            'pages/screen-panel.html',
            'css/screen-panel.css',
            'js/modules/screen-panel-style.js'
        ]),
        lazyGzip: 41 * 1024,
        sharedGzip: 0.5 * 1024,
        reallocatedBaseGzip: 5.5 * 1024,
        // One base file slot is assigned to the disclosure, without changing
        // the published file count or the total screen allowance.
        gzipFiles: 6,
        reallocatedBaseFiles: 1,
        deferred: 'js/modules/screen-panel-style.js',
        initialGzip: 53 * 1024,
        staticHtmlNodesTotal: 220
    }),
    // MCP 配置沿用 42 KiB 上限；回调导航额外划转 128 B，总资源额度不增加。
    // 旧 AI 工作台、模型表单与产品包资源不再发布，gzip 文件额度降为两个。
    mcpConfigBridge: Object.freeze({
        assets: Object.freeze(['js/modules/device-mcp.js', 'pages/fragments/device-mcp.html']),
        lazyGzip: 42 * 1024 - 128,
        sharedGzip: 0,
        reallocatedBaseGzip: 2.25 * 1024 - 128,
        gzipFiles: 2,
        staticHtmlNodesTotal: 180
    })
});

// The measurement tools share existing modules. Only generic S3 builds with
// the 1,984 KiB filesystem can claim this reserve, once for the whole set.
const MEASUREMENT_SHARED_RESERVE = 8 * 1024;
function hasMeasurementReserve(manifest, context) {
    const { environment, compiledCapabilities: caps, resources } = manifest;
    if (!caps || !['esp32s3-F16R0', 'esp32s3-F16R8'].includes(environment)) return false;
    const required = [];
    if (caps.wifiMap === true || caps.wifiCsi === true) required.push('pages/network.html', 'js/modules/network.js');
    if (caps.sensorTrends === true) required.push('js/modules/device-control.js', 'js/modules/device-control-view.js');
    if (caps.engineeringPreview === true) required.push('js/modules/periph-exec-sensor.js');
    if (!required.length || !required.every(asset => resources.includes(asset))) return false;

    const ini = fs.readFileSync(PLATFORMIO_INI, 'utf8');
    const sections = parseIni(ini);
    const section = sections.get('env:' + environment);
    const r8 = environment === 'esp32s3-F16R8';
    const setting = key => section?.get(key)?.join();
    const filesystem = setting('board_build.filesystem');
    const fsType = filesystem === '${esp32_base.board_build.filesystem}'
        ? sections.get('esp32_base')?.get('board_build.filesystem')?.join() : filesystem;
    if (fsType !== 'littlefs' || (r8 && setting('board_build.psram') !== 'enabled') ||
        setting('board') !== (r8 ? 'esp32-s3-devkitc1-n16r8' : 'esp32-s3-devkitc-1') ||
        setting('board_build.flash_size') !== '16MB' ||
        setting('board_build.partitions') !== 'partitions/16MB.csv') return false;
    // A smaller data partition under the same filename must not inherit the tier.
    const table = fs.readFileSync(path.join(ROOT_DIR, 'partitions/16MB.csv'), 'utf8');
    const rows = table.split(/\r?\n/).filter(line => /^\s*spiffs\s*,/.test(line));
    if (rows.length !== 1) return false;
    const [, type, subtype, offset, size] = rows[0].split(',').map(field => field.trim());
    if (type !== 'data' || subtype !== 'spiffs' || Number(offset) !== 0xe10000 || Number(size) !== 0x1f0000) return false;

    // PIO passes resolved flags. Standalone checks can reconstruct the INI
    // context, but must not grant extra space from a stale manifest alone.
    const active = context || resolveWebBuildContext({ environment, platformioText: ini });
    const defs = active.definitions;
    return active.environment === environment && active.capabilityFingerprint === manifest.capabilityFingerprint &&
        isDeepStrictEqual(active.compiledCapabilities, caps) &&
        defs?.FASTBEE_USE_PSRAM === (r8 ? '1' : '0') &&
        !Object.keys(defs).some(name => name.startsWith('FASTBEE_BOARD_') && defs[name] !== '0');
}

function resolveWebAssetBudgets(manifest, baseBudgets = DEFAULT_WEB_ASSET_BUDGETS, context = null) {
    const budgets = { ...baseBudgets, capabilityAllocations: [] };
    // Runtime settings and loose truthy values must never grant publish space.
    // Missing/invalid manifests retain the base limits and fail manifest checks.
    if (!manifest || manifest.schemaVersion !== 1 ||
        manifest.runtimeConfigurationAffectsResources !== false ||
        !manifest.environment || !manifest.capabilityFingerprint ||
        !Array.isArray(manifest.resources)) return budgets;
    if (hasMeasurementReserve(manifest, context)) {
        budgets.measurementSharedReserve = MEASUREMENT_SHARED_RESERVE;
        budgets.totalGzip += MEASUREMENT_SHARED_RESERVE;
    }
    Object.entries(CAPABILITY_WEB_ASSET_BUDGETS).forEach(([capability, allocation]) => {
        const compiled = manifest.compiledCapabilities && manifest.compiledCapabilities[capability] === true;
        if (!compiled || !allocation.assets.every((asset) => manifest.resources.includes(asset))) return;
        budgets.capabilityAllocations.push({ capability, ...allocation });
        budgets.totalGzip += allocation.lazyGzip + allocation.sharedGzip - (allocation.reallocatedBaseGzip || 0);
        budgets.gzipFiles += allocation.gzipFiles - (allocation.reallocatedBaseFiles || 0);
        budgets.staticHtmlNodesTotal += allocation.staticHtmlNodesTotal;
    });
    // The initial page and optional style editor share one budget.
    // Transfer 14 KiB from the bridge allocation (or base without a bridge).
    // Keep combined, boot, per-file, file count and DOM limits unchanged.
    const panel = budgets.capabilityAllocations.find(item => item.capability === 'screenPanel');
    const bridge = budgets.capabilityAllocations.find(item => item.capability === 'mcpConfigBridge');
    if (panel) {
        panel.lazyGzip += 14 * 1024;
        panel.staticHtmlNodesTotal += 32;
        if (bridge) {
            bridge.lazyGzip -= 14 * 1024 + 512;
            bridge.staticHtmlNodesTotal -= 32;
        }
    }
    // Robot navigation, axis controls and the image parser load on demand.
    // Reassign existing slots only. The bridge retains at least 16000 bytes.
    // A preview has no console and stays in the ordinary shared allowance.
    const caps = manifest.compiledCapabilities;
    if (bridge && caps.robotConsole === true && caps.robotPreview === true &&
        robotTargets.includes(manifest.environment) &&
        (!context || (context.environment === manifest.environment &&
            context.capabilityFingerprint === manifest.capabilityFingerprint &&
            isDeepStrictEqual(context.compiledCapabilities, caps)))) {
        const paths = ['pages/robot.html', 'js/modules/robot.js', 'js/modules/robot-axes.js', 'js/modules/robot-video.js'];
        const assets = paths.filter(asset => shouldIncludeAsset(asset, manifest));
        if (paths.every(asset => manifest.resources.includes(asset) === assets.includes(asset))) {
            // The screenless kit can reassign unused bridge bytes to the
            // wizard. No change to the combined or base/shared allowance.
            const kit = !panel && caps.screenPanel === false && manifest.environment === 'esp32s3-F16R8' &&
                caps.chassis === true && caps.microRos === true && caps.microRosMotion === true;
            const transfer = kit ? 6 * 1024 : 0;
            bridge.lazyGzip -= 12032 + transfer;
            // The split editor now ships exclusively on the peripheral page.
            // Ring-fence its entire module, taking 14.125 KiB from shared
            // and 1.25 KiB from the console. Neither pool nor total grows.
            const editor = 'js/modules/peripherals.js';
            const split = panel && caps.microRos === true && caps.chassis === true &&
                [caps.dcMotor, caps.pcnt, caps.pidControl].includes(true) && manifest.resources.includes(editor);
            const moved = split ? 1280 : 0;
            if (split) budgets.capabilityAllocations.push({
                capability: 'robotAxisEditor', assets: [editor],
                lazyGzip: 14464 + moved, gzipFiles: 1, staticHtmlNodesTotal: 0
            });
            budgets.capabilityAllocations.push({
                capability: 'robotConsole', assets,
                lazyGzip: (caps.chassis === true || caps.dcMotor === true || caps.pidControl === true ||
                    caps.pcnt === true ? 24 : 20) * 1024 + transfer - moved,
                gzipFiles: assets.length, staticHtmlNodesTotal: 192
            });
        }
    }
    return budgets;
}

function normalizeRel(value) {
    return String(value || '').replace(/\\/g, '/').replace(/^\.\//, '');
}

function walkFiles(directory, files = []) {
    if (!fs.existsSync(directory)) return files;
    fs.readdirSync(directory, { withFileTypes: true }).forEach((entry) => {
        const filePath = path.join(directory, entry.name);
        if (entry.isDirectory()) walkFiles(filePath, files);
        else if (entry.isFile()) files.push(filePath);
    });
    return files;
}

function evaluateWebAssetReport(report, budgets = DEFAULT_WEB_ASSET_BUDGETS, logComparison = null) {
    const issues = [];
    if (!report || !report.totals || !report.boot) return ['Web asset report is incomplete'];

    if (report.totals.missingGzip > 0) {
        issues.push(`${report.totals.missingGzip} HTML/JS/CSS asset(s) are missing gzip output`);
    }
    if (report.totals.gzip > budgets.totalGzip) {
        issues.push(`total gzip ${formatBytes(report.totals.gzip)} exceeds ${formatBytes(budgets.totalGzip)}`);
    }
    if (report.boot.gzip > budgets.bootGzip) {
        issues.push(`boot gzip ${formatBytes(report.boot.gzip)} exceeds ${formatBytes(budgets.bootGzip)}`);
    }

    const gzipFiles = (report.assets || []).filter((item) => item.hasGzip).length;
    if (gzipFiles > budgets.gzipFiles) {
        issues.push(`gzip file count ${gzipFiles} exceeds ${budgets.gzipFiles}`);
    }

    const oversizedAssets = (report.assets || report.largest || []).filter((item) =>
        (item.gzip || item.raw || 0) > budgets.singleAssetGzip);
    if (oversizedAssets.length > 0) {
        issues.push(`oversized asset(s): ${oversizedAssets.map((item) =>
            `${item.path}=${formatBytes(item.gzip || item.raw || 0)}`).join(', ')}`);
    }

    const oversizedRuntimeBundles = (report.pageBundles || []).filter((item) =>
        (item.gzip || item.raw || 0) > budgets.runtimeBundleGzip);
    if (oversizedRuntimeBundles.length > 0) {
        issues.push(`oversized runtime bundle(s): ${oversizedRuntimeBundles.map((item) =>
            `${item.path}=${formatBytes(item.gzip || item.raw || 0)}`).join(', ')}`);
    }
    let lazyGzip = 0;
    let lazyGzipLimit = 0;
    let lazyFiles = 0;
    let lazyFileLimit = 0;
    (budgets.capabilityAllocations || []).forEach((allocation) => {
        const assets = (report.assets || []).filter((item) => allocation.assets.includes(item.path));
        const size = assets.reduce((sum, item) => sum + (item.gzip || item.raw || 0), 0);
        const files = assets.filter((item) => item.hasGzip).length;
        if (assets.length !== allocation.assets.length) {
            issues.push(`${allocation.capability} lazy asset set is incomplete`);
        }
        if (allocation.deferred) {
            const deferred = assets.find(item => item.path === allocation.deferred);
            const extra = (report.assets || []).filter(item =>
                /(^|\/)screen-panel[.-]/.test(item.path) && !allocation.assets.includes(item.path));
            if (extra.length) issues.push('Undeclared screen assets: ' + extra.map(item => item.path).join(', '));
            const initial = size - (deferred?.gzip || 0);
            if (initial > allocation.initialGzip) {
                issues.push(`${allocation.capability} initial gzip ${formatBytes(initial)} exceeds ${formatBytes(allocation.initialGzip)}`);
            }
        }
        if (size > allocation.lazyGzip) {
            issues.push(`${allocation.capability} lazy gzip ${formatBytes(size)} exceeds ${formatBytes(allocation.lazyGzip)}`);
        }
        if (files > allocation.gzipFiles) {
            issues.push(`${allocation.capability} lazy gzip file count ${files} exceeds ${allocation.gzipFiles}`);
        }
        if ((report.boot.files || []).some((asset) => allocation.assets.includes(asset))) {
            issues.push(`${allocation.capability} assets must remain outside the boot resource set`);
        }
        lazyGzip += size;
        lazyGzipLimit += allocation.lazyGzip;
        lazyFiles += files;
        lazyFileLimit += allocation.gzipFiles;
    });
    // Unused lazy-page space cannot hide growth in unrelated/shared assets.
    const shared = report.totals.gzip - lazyGzip;
    const limit = budgets.totalGzip - lazyGzipLimit;
    if (logComparison && budgets.measurementSharedReserve) {
        const reserve = budgets.measurementSharedReserve;
        const totalMargin = budgets.totalGzip - report.totals.gzip;
        logComparison(`Web gzip bytes: total=${report.totals.gzip} shared=${shared} ` +
            `originalTotalMargin=${totalMargin - reserve} originalSharedMargin=${limit - reserve - shared} ` +
            `tierTotalMargin=${totalMargin} tierSharedMargin=${limit - shared}`);
    }
    if (lazyGzipLimit && shared > limit) {
        issues.push(`base/shared gzip ${formatBytes(shared)} exceeds ${formatBytes(limit)}`);
    }
    if (lazyFileLimit && gzipFiles - lazyFiles > budgets.gzipFiles - lazyFileLimit) {
        issues.push(`base gzip file count ${gzipFiles - lazyFiles} exceeds ${budgets.gzipFiles - lazyFileLimit}`);
    }
    return issues;
}

function findHtmlTagEnd(source, start) {
    let quote = '';
    for (let index = start; index < source.length; index += 1) {
        const char = source[index];
        if (quote) {
            if (char === quote) quote = '';
            continue;
        }
        if (char === '"' || char === "'") {
            quote = char;
        } else if (char === '>') {
            return index;
        }
    }
    return -1;
}

// Count markup elements without executing the page. Script/style text is raw
// text in HTML and may contain strings such as "<div>"; skip it so the budget
// tracks actual static DOM rather than JavaScript templates.
function countStaticHtmlNodes(source) {
    const html = String(source || '');
    let count = 0;
    let index = 0;
    while (index < html.length) {
        const start = html.indexOf('<', index);
        if (start < 0) break;
        if (html.startsWith('<!--', start)) {
            const commentEnd = html.indexOf('-->', start + 4);
            index = commentEnd < 0 ? html.length : commentEnd + 3;
            continue;
        }
        const end = findHtmlTagEnd(html, start + 1);
        if (end < 0) break;
        const opening = html.slice(start, end + 1);
        const match = opening.match(/^<\s*([A-Za-z][\w:-]*)\b/);
        if (!match) {
            index = end + 1;
            continue;
        }
        count += 1;
        const tagName = match[1].toLowerCase();
        if ((tagName === 'script' || tagName === 'style') && !/\/\s*>$/.test(opening)) {
            const closePattern = new RegExp(`<\\/\\s*${tagName}\\s*>`, 'ig');
            closePattern.lastIndex = end + 1;
            const close = closePattern.exec(html);
            index = close ? closePattern.lastIndex : end + 1;
        } else {
            index = end + 1;
        }
    }
    return count;
}

function collectPublishedHtmlDomStats(wwwDir = WWW_DIR) {
    const files = collectPublishedLogicalResources(wwwDir)
        .filter((relPath) => relPath.endsWith('.html'))
        .map((relPath) => {
            const rawPath = path.join(wwwDir, relPath);
            const gzipPath = `${rawPath}.gz`;
            let content;
            if (fs.existsSync(rawPath)) {
                content = fs.readFileSync(rawPath, 'utf8');
            } else if (fs.existsSync(gzipPath)) {
                content = zlib.gunzipSync(fs.readFileSync(gzipPath)).toString('utf8');
            } else {
                throw new Error(`published HTML is missing: ${relPath}`);
            }
            return { path: relPath, nodes: countStaticHtmlNodes(content) };
        })
        .sort((left, right) => left.path.localeCompare(right.path));
    return {
        files,
        totalNodes: files.reduce((sum, item) => sum + item.nodes, 0),
        maxNodes: files.reduce((max, item) => Math.max(max, item.nodes), 0)
    };
}

function evaluateStaticHtmlDomStats(stats, budgets = DEFAULT_WEB_ASSET_BUDGETS) {
    const issues = [];
    if (!stats || !Array.isArray(stats.files)) return ['Static HTML DOM report is incomplete'];
    if (stats.totalNodes > budgets.staticHtmlNodesTotal) {
        issues.push(`static HTML DOM nodes ${stats.totalNodes} exceed ${budgets.staticHtmlNodesTotal}`);
    }
    const oversized = stats.files.filter((item) => item.nodes > budgets.singleHtmlNodes);
    if (oversized.length > 0) {
        issues.push(`oversized HTML DOM file(s): ${oversized.map((item) =>
            `${item.path}=${item.nodes}`).join(', ')}`);
    }
    let lazyNodes = 0;
    let lazyNodeLimit = 0;
    (budgets.capabilityAllocations || []).forEach((allocation) => {
        const nodes = stats.files.filter((item) => allocation.assets.includes(item.path))
            .reduce((sum, item) => sum + item.nodes, 0);
        if (nodes > allocation.staticHtmlNodesTotal) {
            issues.push(`${allocation.capability} static HTML DOM nodes ${nodes} exceed ${allocation.staticHtmlNodesTotal}`);
        }
        lazyNodes += nodes;
        lazyNodeLimit += allocation.staticHtmlNodesTotal;
    });
    if (lazyNodeLimit && stats.totalNodes - lazyNodes > budgets.staticHtmlNodesTotal - lazyNodeLimit) {
        issues.push(`base static HTML DOM nodes ${stats.totalNodes - lazyNodes} exceed ` +
            `${budgets.staticHtmlNodesTotal - lazyNodeLimit}`);
    }
    return issues;
}

function collectPublishedLogicalResources(wwwDir = WWW_DIR) {
    const resources = new Set();
    walkFiles(wwwDir).forEach((filePath) => {
        let relPath = normalizeRel(path.relative(wwwDir, filePath));
        if (relPath === RESOURCE_MANIFEST_NAME) return;
        if (relPath.endsWith('.gz')) relPath = relPath.slice(0, -3);
        resources.add(relPath);
    });
    return Array.from(resources).sort();
}

function validateResourceManifest(wwwDir = WWW_DIR, expectedContext = null) {
    const issues = [];
    const manifestPath = path.join(wwwDir, RESOURCE_MANIFEST_NAME);
    if (!fs.existsSync(manifestPath)) return [`missing ${RESOURCE_MANIFEST_NAME}`];

    let manifest;
    try {
        manifest = JSON.parse(fs.readFileSync(manifestPath, 'utf8').replace(/^\uFEFF/, ''));
    } catch (error) {
        return [`invalid ${RESOURCE_MANIFEST_NAME}: ${error.message}`];
    }

    if (manifest.schemaVersion !== 1) issues.push('resource manifest schemaVersion must be 1');
    if (manifest.runtimeConfigurationAffectsResources !== false) {
        issues.push('runtime configuration must not affect compiled Web resources');
    }
    if (!manifest.environment || !manifest.capabilityFingerprint || !manifest.compiledCapabilities) {
        issues.push('resource manifest is missing environment/capability metadata');
    }
    if (expectedContext) {
        if (manifest.environment !== expectedContext.environment) {
            issues.push(`manifest environment ${manifest.environment} does not match ${expectedContext.environment}`);
        }
        if (manifest.capabilityFingerprint !== expectedContext.capabilityFingerprint) {
            issues.push('manifest capability fingerprint does not match the active build context');
        }
    }

    const declared = Array.isArray(manifest.resources)
        ? manifest.resources.map(normalizeRel).sort()
        : [];
    const actual = collectPublishedLogicalResources(wwwDir);
    if (JSON.stringify(declared) !== JSON.stringify(actual)) {
        const declaredSet = new Set(declared);
        const actualSet = new Set(actual);
        const missing = declared.filter((item) => !actualSet.has(item));
        const undeclared = actual.filter((item) => !declaredSet.has(item));
        if (missing.length > 0) issues.push(`manifest resource(s) missing on disk: ${missing.join(', ')}`);
        if (undeclared.length > 0) issues.push(`published resource(s) missing from manifest: ${undeclared.join(', ')}`);
    }

    const manifestContext = { compiledCapabilities: manifest.compiledCapabilities || {} };
    Object.keys(ASSET_CAPABILITY_REQUIREMENTS).sort().forEach((relPath) => {
        const expected = shouldIncludeAsset(relPath, manifestContext);
        const published = declared.includes(relPath);
        if (expected !== published) {
            issues.push(`${relPath} must be ${expected ? 'included' : 'excluded'} for compiled capabilities`);
        }
    });
    return issues;
}

function sliceMethod(source, marker, nextMarker) {
    const start = source.indexOf(marker);
    if (start < 0) return '';
    const end = nextMarker ? source.indexOf(nextMarker, start + marker.length) : -1;
    return source.slice(start, end < 0 ? source.length : end);
}

function validateLifecycleContracts(rootDir = ROOT_DIR) {
    const issues = [];
    const statePath = path.join(rootDir, 'web-src', 'js', 'state.js');
    if (!fs.existsSync(statePath)) return ['missing web-src/js/state.js'];
    const stateSource = fs.readFileSync(statePath, 'utf8');
    const changePage = sliceMethod(stateSource, 'async changePage(page)', '\n    _getPageModuleMap()');
    const hideIndex = changePage.indexOf("_firePageLifecycle(this._pageHideHandlers, 'page-hide')");
    const loadIndex = changePage.indexOf('await this.loadPage(');
    const currentIndex = changePage.indexOf('this.currentPage = normalizedPage');
    const showIndex = changePage.indexOf("_firePageLifecycle(this._pageShowHandlers, 'page-show')");
    if (!(hideIndex >= 0 && loadIndex > hideIndex && currentIndex > loadIndex && showIndex > currentIndex)) {
        issues.push('changePage must hide the old page before loading and show the new page after currentPage changes');
    }

    [
        ['onPageHide(name, fn)', '_pageHideHandlers'],
        ['onPageShow(name, fn)', '_pageShowHandlers']
    ].forEach(([marker, collection]) => {
        const method = sliceMethod(stateSource, marker, '\n    },');
        const replaceIndex = method.indexOf(`${collection}.filter(`);
        const appendIndex = method.indexOf(`${collection}.push(`);
        if (!(replaceIndex >= 0 && appendIndex > replaceIndex && method.includes('h.name !== name'))) {
            issues.push(`${marker} must replace a same-name lifecycle handler before registering it`);
        }
    });

    WEB_SOURCE_DIRS.map((directory) => path.relative(ROOT_DIR, directory)).forEach((relativeDir) => {
        const directory = path.join(rootDir, relativeDir);
        walkFiles(directory).filter((filePath) => filePath.endsWith('.js')).forEach((filePath) => {
            const source = fs.readFileSync(filePath, 'utf8');
            const relPath = normalizeRel(path.relative(rootDir, filePath));
            if (/\bsetInterval\s*\(/.test(source) && !/\bclearInterval\s*\(/.test(source)) {
                issues.push(`${relPath} creates an interval without a clearInterval cleanup path`);
            }
            if (/\bnew\s+EventSource\s*\(/.test(source) && !/\.close\s*\(/.test(source)) {
                issues.push(`${relPath} creates an EventSource without a close cleanup path`);
            }
        });
    });
    return issues;
}

function runWebQualityGate(options = {}) {
    const report = options.report || createWebAssetReport({ topN: 9999 });
    const domStats = options.domStats || collectPublishedHtmlDomStats(options.wwwDir || WWW_DIR);
    let manifest = null;
    try { manifest = readWebResourceManifest(options.wwwDir || WWW_DIR); } catch (_) {
        // validateResourceManifest below supplies the actionable parse error.
    }
    const budgets = options.budgets || resolveWebAssetBudgets(manifest, DEFAULT_WEB_ASSET_BUDGETS, options.context);
    const issues = []
        .concat(evaluateWebAssetReport(report, budgets, console.log))
        .concat(evaluateStaticHtmlDomStats(domStats, budgets))
        .concat(validateResourceManifest(options.wwwDir || WWW_DIR, options.context || null))
        .concat(validateLifecycleContracts(options.rootDir || ROOT_DIR));
    if (issues.length > 0) {
        throw new Error(`Web quality gate failed:\n- ${issues.join('\n- ')}`);
    }
    console.log(
        `Web quality gate OK: total=${formatBytes(report.totals.gzip)}/${formatBytes(budgets.totalGzip)}, ` +
        `boot=${formatBytes(report.boot.gzip)}, assets=${report.totals.files}, ` +
        `gzipFiles=${(report.assets || []).filter((item) => item.hasGzip).length}, ` +
        `staticDom=${domStats.totalNodes}, ` +
        `capabilityBudgets=${(budgets.capabilityAllocations || []).map((item) => item.capability).join(',') || 'base'}`
    );
    return { report, domStats, budgets, issues };
}

if (require.main === module) {
    try {
        runWebQualityGate();
    } catch (error) {
        console.error(error.message || error);
        process.exitCode = 1;
    }
}

module.exports = {
    CAPABILITY_WEB_ASSET_BUDGETS,
    DEFAULT_WEB_ASSET_BUDGETS,
    collectPublishedHtmlDomStats,
    collectPublishedLogicalResources,
    countStaticHtmlNodes,
    evaluateStaticHtmlDomStats,
    evaluateWebAssetReport,
    resolveWebAssetBudgets,
    runWebQualityGate,
    validateLifecycleContracts,
    validateResourceManifest
};
