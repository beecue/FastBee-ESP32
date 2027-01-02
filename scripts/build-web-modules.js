/**
 * Build publish-time web assets from editable source files.
 *
 * Responsibilities:
 * 1. Sync static assets (HTML, CSS, JS) from web-src/ to data/www/.
 * 2. Sync runtime modules from web-src/modules/runtime to data/www/js/modules.
 * 3. Generate data/www/sw.js from web-src/sw.js.template (single source of the service worker).
 * 4. Build publish-ready admin module files from web-src/modules/admin source files.
 * 5. Validate that all output modules trace back to web-src/ sources.
 *
 * Usage:
 *   node scripts/build-web-modules.js
 */

const fs = require('fs');
const path = require('path');
const zlib = require('zlib');
const {
    buildAdminBundle,
    getSourceFiles: getAdminSourceFiles
} = require('./build-admin-bundle');
const {
    MENU_CAPABILITY_REQUIREMENTS,
    MODAL_CAPABILITY_REQUIREMENTS,
    PAGE_ROOT_CAPABILITY_REQUIREMENTS,
    PROTOCOL_TAB_CAPABILITY_REQUIREMENTS,
    capabilityRuleSatisfied,
    getWebProfile,
    hasDeviceControl,
    resolveRequestGovernorLimits,
    resolveWebBuildContext,
    shouldIncludeAsset,
    shouldIncludeMenu,
    writeWebResourceManifest
} = require('./web-profile');
const {
    buildAppBundle,
    BUNDLE_SOURCES: APP_BUNDLE_SOURCES,
    CHUNK_GROUPS: APP_CHUNK_GROUPS,
} = require('./build-app-bundle');
const { minifyJS, minifyRuntimeJS } = require('./minify-js');
const { minifyPrivateBundleJS, minifyPrivateRuntimeJS, isPrivateRuntimeModule, selectCameraSlotSource,
    selectScreenTouchSource, selectMeasurementSource, selectNetworkSource, selectRemotePanelSource } = require('./web-private-properties');
const { minify_sync } = require('terser');
const { compactDomLookups } = require('./web-dom-lookups');
const { withWebPublishLock } = require('./web-publish-lock');
const { generateManifest } = require('./generate-sw-manifest');
const { stripReviewedHtmlComments } = require('./web-html-comments');
const { selectVoiceSource } = require('./web-voice-source');

function minifyCSS(css) {
    return css
        .replace(/\/\*[\s\S]*?\*\//g, '')    // 删除注释
        .replace(/\s+/g, ' ')                 // 多空白合并
        .replace(/\s*([{};,>~+])\s*/g, '$1')
        // A space before a pseudo-class is a descendant combinator.
        // Removing it turns ".card :disabled" into ".card:disabled".
        .replace(/:\s+/g, ':')
        .replace(/;}/g, '}')                  // 末尾分号
        .replace(/^\s+|\s+$/gm, '')           // 行首尾空白
        .trim();
}

const ROOT_DIR = path.join(__dirname, '..');
const WEB_SRC_DIR = path.join(ROOT_DIR, 'web-src');
const WWW_DIR = path.join(ROOT_DIR, 'data', 'www');
const RUNTIME_SOURCE_DIR = path.join(WEB_SRC_DIR, 'modules', 'runtime');
const PUBLISH_MODULE_DIR = path.join(WWW_DIR, 'js', 'modules');
const BUILD_CONTEXT = resolveWebBuildContext();
/* ===== Runtime module manifest：新增 runtime 模块在此单点声明 =====
 * - 直接发布的顶层模块：登记到 RUNTIME_DIRECT_MODULES。能力裁剪沿用
 *   web-profile.js 的 ASSET_CAPABILITY_REQUIREMENTS（按发布路径声明），
 *   device-control.js 另有 hasDeviceControl 编译期守卫。
 * - 合并发布的 bundle：登记到 RUNTIME_BUNDLES（entry/subDir/order/siblings）。
 *   派生集合（DIRECT_RUNTIME_MODULES、BUNDLED_*）与 source-coverage 校验自动跟随。 */
const RUNTIME_DIRECT_MODULES = [
    'protocol.js',
    'periph-exec.js',
    'periph-exec-form.js',
    'periph-exec-templates.js',
    'periph-exec-sensor.js',
    'periph-exec-effects.js',
    'periph-exec-modbus.js',
    'screen-panel-model.js',
    'screen-panel-geometry.js',
    'screen-panel.js',
    'screen-panel-style.js',
    'jc-monitor.js',
    'camera.js',
    'robot.js',
    'robot-axes.js',
    'robot-video.js',
    'peripherals.js',
    'peripheral-save.js',
    'peripheral-io.js',
    'ir-remote.js',
    'rf-remote.js',
    'dashboard.js',
    'dashboard-fullscreen.js',
    'device-config.js',
    'device-config-transfer.js',
    'device-ota.js',
    'network.js',
    'feature-config.js',
    'device-control.js',
    'device-mcp.js'
];
const DIRECT_RUNTIME_MODULES = RUNTIME_DIRECT_MODULES.filter((fileName) => {
    if (fileName === 'device-control.js' && !hasDeviceControl(BUILD_CONTEXT)) return false;
    return shouldIncludeAsset(`js/modules/${fileName}`, BUILD_CONTEXT);
});

// Sub-directory bundles: 把入口 + 子模块合并为单文件 bundle，避免 ESP32 多次 HTTP 连接。
// 拼接顺序：[按 order 拼接的子模块] + [入口文件内容]，
// 入口文件已重写为合并模式（不再运行时动态加载子模块）。
const RUNTIME_BUNDLES = [
    {
        outName: 'protocol.js',
        entry: 'protocol.js',
        subDir: 'protocol',
        order: [
            'common.js',
            { file: 'mqtt-config.js', requirements: ['mqtt'] },
            'protocol-lite-config.js'
        ]
    },
    {
        outName: 'protocol-full-config.js',
        entry: null,
        subDir: 'protocol',
        order: ['protocol-config.js']
    },
    {
        outName: 'protocol-modbus-rtu.js',
        entry: null,
        subDir: 'protocol',
        order: ['modbus-config.js', 'modbus-instruments.js']
    },
    {
        outName: 'protocol-modbus-control.js',
        entry: null,
        subDir: 'protocol',
        order: ['modbus-control.js', 'modbus-relay-motor.js']
    },
    {
        outName: 'device-control.js',
        entry: 'device-control.js',
        subDir: 'device-control',
        order: ['core.js'],
        skipWithoutDC: true
    },
    {
        outName: 'device-control-view.js',
        entry: null,
        subDir: 'device-control',
        order: ['render.js', 'layout.js'],
        skipWithoutDC: true
    },
    {
        outName: 'device-control-modbus.js',
        entry: null,
        subDir: 'device-control',
        order: ['modbus-ops.js', 'modbus-ctrl.js'],
        skipWithoutDC: true
    },
    {
        outName: 'device-mcp.js',
        entry: 'device-mcp.js',
        subDir: null,
        order: [],
        siblings: ['../ai/ai-mcp-connector.js']
    },
    {
        outName: 'periph-exec.js',
        entry: 'periph-exec.js',
        subDir: null
    }
];

function activeRuntimeBundles() {
    return RUNTIME_BUNDLES.filter((bundle) => {
        if (bundle.skipWithoutDC && !hasDeviceControl(BUILD_CONTEXT)) return false;
        return shouldIncludeAsset(`js/modules/${bundle.outName}`, BUILD_CONTEXT);
    });
}

// 已被 bundle 包含、在独立同步与 source-coverage 中需要跳过的文件
const BUNDLED_ENTRY_FILES = new Set(activeRuntimeBundles().map(b => b.entry).filter(Boolean));
const BUNDLED_SIBLING_FILES = new Set();
activeRuntimeBundles().forEach(b => (b.siblings || []).forEach(s => BUNDLED_SIBLING_FILES.add(s)));
const BUNDLED_SUBDIRS = new Set(RUNTIME_BUNDLES.filter(b => b.subDir).map(b => b.subDir));
const APP_CHUNK_FILES = new Set(APP_CHUNK_GROUPS.map((chunk) => chunk.outName));

function readUtf8(filePath, preserveOriginal = false) {
    if (BUILD_CONTEXT.compiledCapabilities.robotConsole && filePath === path.join(WEB_SRC_DIR, 'pages', 'robot.html')) {
        filePath = path.join(WEB_SRC_DIR, 'pages', 'robot-console.html');
    }
    const jcGb = BUILD_CONTEXT.compiledCapabilities.jcGb;
    if (jcGb && filePath === path.join(WEB_SRC_DIR, 'pages', 'camera.html')) {
        filePath = path.join(WEB_SRC_DIR, 'boards', 'jc7', 'camera.html');
    }
    let content = fs.readFileSync(filePath, 'utf8').replace(/^\uFEFF/, '');
    // Share one lazy file, including for the CSS reference scan. Neither
    // module starts a session when its sibling is loaded.
    if (jcGb && filePath === path.join(RUNTIME_SOURCE_DIR, 'jc-monitor.js')) {
        content += '\n;\n' + readUtf8(path.join(WEB_SRC_DIR, 'boards', 'jc7', 'camera.js'));
    }
    if (preserveOriginal) return content;
    return require('./optional-device-features').selectSource(content, BUILD_CONTEXT.compiledCapabilities);
}

// In the combined display/ROS profile, put the motor, encoder and PID form
// with its only caller. The console still loads its protocol editor lazily.
// Register the form first so a peripheral page opened before the console
// never needs a second fetch or marks the protocol module as already loaded.
function selectRobotEditors(fileName, raw, caps, noMinify) {
    if (!caps.screenPanel || !caps.microRos || !caps.chassis || !caps.robotConsole ||
        !(caps.dcMotor || caps.pcnt || caps.pidControl) ||
        !['peripherals.js', 'robot-axes.js'].includes(fileName)) return raw;
    const { selectSource } = require('./optional-device-features');
    const source = readUtf8(path.join(RUNTIME_SOURCE_DIR, 'robot-axes.js'), true);
    if (fileName === 'robot-axes.js')
        return selectSource(source, {...caps, dcMotor: false, pcnt: false, pidControl: false});
    const editor = selectSource(source, {...caps, microRos: false, chassis: false});
    const registration = "AppState.registerModule('robot-axes'";
    const request = /\._loadModule\(["']robot-axes["']/g;
    if (editor.split(registration).length !== 2 || raw.match(request)?.length !== 1)
        throw new Error('Unexpected robot axis editor registration or loader');
    // Keep public robot methods out of the peripheral private-name mangler.
    const named = editor.replace(registration, "AppState.registerModule('robot-axis-editor'");
    const form = noMinify ? named : minify_sync(named, { compress: { passes: 2 }, mangle: true }).code;
    return form + '\n' + raw.replace(request, "._loadModule('robot-axis-editor'");
}

function writeUtf8(filePath, content) {
    fs.mkdirSync(path.dirname(filePath), { recursive: true });
    fs.writeFileSync(filePath, content, 'utf8');
}

function removeGeneratedFile(filePath) {
    [filePath, `${filePath}.gz`].forEach((targetPath) => {
        if (!fs.existsSync(targetPath)) return;
        try {
            fs.chmodSync(targetPath, 0o666);
        } catch (_) {
            // Best effort on Windows locked/read-only generated files.
        }
        try {
            fs.rmSync(targetPath, { force: true });
        } catch (error) {
            console.warn(`  generated file kept: ${path.relative(ROOT_DIR, targetPath)} (${error.code || error.message})`);
        }
    });
}

function cleanGeneratedPublishTree() {
    const removed = [];
    const generatedExtensions = new Set(['.html', '.js', '.css']);
    const walk = (directory) => {
        if (!fs.existsSync(directory)) return;
        fs.readdirSync(directory, { withFileTypes: true }).forEach((entry) => {
            const filePath = path.join(directory, entry.name);
            if (entry.isDirectory()) {
                walk(filePath);
                if (filePath !== WWW_DIR && fs.existsSync(filePath) && fs.readdirSync(filePath).length === 0) {
                    fs.rmdirSync(filePath);
                }
                return;
            }
            const logicalName = entry.name.endsWith('.gz') ? entry.name.slice(0, -3) : entry.name;
            const generated = generatedExtensions.has(path.extname(logicalName).toLowerCase()) ||
                entry.name === 'web-resource-manifest.json';
            if (!generated) return;
            fs.rmSync(filePath, { force: true });
            removed.push(path.relative(WWW_DIR, filePath).replace(/\\/g, '/'));
        });
    };
    walk(WWW_DIR);
    return removed.sort();
}

function shouldSkipStaticAsset(relPath) {
    return !shouldIncludeAsset(relPath, BUILD_CONTEXT);
}

function stripSection(content, startMarker, endMarker) {
    const start = content.indexOf(startMarker);
    if (start < 0) return content;
    if (!endMarker) return content.slice(0, start);

    const end = content.indexOf(endMarker, start + startMarker.length);
    if (end < 0) return content.slice(0, start);
    return content.slice(0, start) + content.slice(end);
}

function escapeRegExp(value) {
    return String(value).replace(/[.*+?^${}()|[\]\\]/g, '\\$&');
}

function findElementByAttribute(content, attribute, value, fromIndex = 0) {
    const attr = escapeRegExp(attribute);
    const val = escapeRegExp(value);
    const openingPattern = new RegExp(
        `<([A-Za-z][\\w:-]*)\\b[^>]*\\b${attr}\\s*=\\s*(?:"${val}"|'${val}')[^>]*>`,
        'gi'
    );
    openingPattern.lastIndex = fromIndex;
    const opening = openingPattern.exec(content);
    if (!opening) return null;

    const tagName = opening[1];
    const openStart = opening.index;
    const openEnd = openingPattern.lastIndex;
    if (/\/\s*>$/.test(opening[0])) {
        return { start: openStart, end: openEnd, openStart, openEnd, tagName };
    }

    const tokenPattern = new RegExp(`<!--[\\s\\S]*?-->|<\\/?${escapeRegExp(tagName)}\\b[^>]*>`, 'gi');
    tokenPattern.lastIndex = openEnd;
    let depth = 1;
    let token;
    while ((token = tokenPattern.exec(content))) {
        if (token[0].startsWith('<!--')) continue;
        if (new RegExp(`^<\\/${escapeRegExp(tagName)}\\b`, 'i').test(token[0])) {
            depth -= 1;
            if (depth === 0) {
                return {
                    start: openStart,
                    end: tokenPattern.lastIndex,
                    openStart,
                    openEnd,
                    tagName
                };
            }
        } else if (!/\/\s*>$/.test(token[0])) {
            depth += 1;
        }
    }
    throw new Error(`Unclosed <${tagName}> with ${attribute}="${value}"`);
}

function removeElementsByAttribute(content, attribute, value) {
    let result = content;
    let match = findElementByAttribute(result, attribute, value);
    while (match) {
        result = result.slice(0, match.start) + result.slice(match.end);
        match = findElementByAttribute(result, attribute, value, match.start);
    }
    return result;
}

function setElementActive(content, attribute, value, active) {
    const match = findElementByAttribute(content, attribute, value);
    if (!match) return content;
    const opening = content.slice(match.openStart, match.openEnd);
    let updated;
    if (/\bclass\s*=\s*(?:"[^"]*"|'[^']*')/i.test(opening)) {
        updated = opening.replace(/\bclass\s*=\s*("([^"]*)"|'([^']*)')/i, (whole, quoted, doubleValue, singleValue) => {
            const quote = quoted[0];
            const classes = String(doubleValue === undefined ? singleValue : doubleValue)
                .split(/\s+/)
                .filter(Boolean)
                .filter((name) => name !== 'active');
            if (active) classes.push('active');
            return `class=${quote}${classes.join(' ')}${quote}`;
        });
    } else if (active) {
        updated = opening.replace(/>$/, ' class="active">');
    } else {
        updated = opening;
    }
    return content.slice(0, match.openStart) + updated + content.slice(match.openEnd);
}

function stripSelectById(content, id) {
    const escaped = id.replace(/[.*+?^${}()|[\]\\]/g, '\\$&');
    return content.replace(
        new RegExp(`\\s*<select\\b[^>]*id="${escaped}"[\\s\\S]*?<\\/select>`, 'g'),
        ''
    );
}

function stripDivByClass(content, className) {
    const escaped = className.replace(/[.*+?^${}()|[\]\\]/g, '\\$&');
    return content.replace(
        new RegExp(`\\s*<div\\b[^>]*class="[^"]*\\b${escaped}\\b[^"]*"[^>]*>[\\s\\S]*?<\\/div>`, 'g'),
        ''
    );
}

// ---------------------------------------------------------------------------
// Unused CSS rule stripping (B7 stage 1).
//
// A rule is removed only when every complex selector in its selector list has
// at least one class/id anchor and every anchor is provably unreferenced in
// the published reference corpus:
//   - root HTML (always published) and capability-gated pages only when the
//     page ships in this build (shouldIncludeAsset), so classes used solely
//     by capability-excluded pages are trimmed per capability;
//   - web-src/js (always bundled) and modules/admin (always bundled);
//   - modules/runtime entry and sub-directory files gated by the same
//     capability rules used for publishing.
// Class fragments assembled at runtime ('pfx-' + x, `pfx-${x}`) are collected
// as dynamic prefixes; any class starting with such a prefix is always kept.
// Element/attribute-only selectors and selector lists mixing live and dead
// selectors are kept whole (stage 1 never trims inside a selector list).
// ---------------------------------------------------------------------------
const RUNTIME_SUB_DIR_CAPABILITY_RULES = Object.freeze({
    protocol: Object.freeze({ anyOf: Object.freeze(['mqtt', 'modbus']) }),
    'device-control': Object.freeze(['deviceControl']),
    ai: Object.freeze(['aiAssistant'])
});

let cssReferenceCorpusCache = null;

function walkSourceFiles(dir, filter, out = []) {
    if (!fs.existsSync(dir)) return out;
    fs.readdirSync(dir, { withFileTypes: true }).forEach((entry) => {
        const filePath = path.join(dir, entry.name);
        if (entry.isDirectory()) walkSourceFiles(filePath, filter, out);
        else if (entry.isFile() && filter(entry.name)) out.push(filePath);
    });
    return out;
}

function collectDynamicClassPrefixes(jsText) {
    const prefixes = new Set();
    let match;
    const concatPattern = /(['"])([A-Za-z][A-Za-z0-9_-]*-)\1\s*\+/g;
    while ((match = concatPattern.exec(jsText))) prefixes.add(match[2]);
    const templatePattern = /`[^`]*?\b([A-Za-z][A-Za-z0-9_-]*-)\$\{/g;
    while ((match = templatePattern.exec(jsText))) prefixes.add(match[1]);
    return [...prefixes];
}

function getCssReferenceCorpus(context = BUILD_CONTEXT) {
    if (cssReferenceCorpusCache) return cssReferenceCorpusCache;
    const parts = [];
    const pushFile = (filePath) => {
        if (fs.existsSync(filePath)) parts.push(readUtf8(filePath));
    };

    ['index.html', 'setup.html', '404.html'].forEach((name) => pushFile(path.join(WEB_SRC_DIR, name)));

    walkSourceFiles(path.join(WEB_SRC_DIR, 'pages'), (name) => name.endsWith('.html'))
        .forEach((filePath) => {
            const relPath = normalizePath(path.relative(WEB_SRC_DIR, filePath));
            if (shouldIncludeAsset(relPath, context)) pushFile(filePath);
        });

    walkSourceFiles(path.join(WEB_SRC_DIR, 'js'), (name) => name.endsWith('.js')).forEach(pushFile);
    walkSourceFiles(path.join(WEB_SRC_DIR, 'modules', 'admin'), (name) => name.endsWith('.js')).forEach(pushFile);
    // ai 目录下的 connector sibling 合并进 js/modules/device-mcp.js，
    // 其动态创建的元素类名同样是 CSS 引用。
    walkSourceFiles(path.join(WEB_SRC_DIR, 'modules', 'ai'), (name) => name.endsWith('.js')).forEach(pushFile);

    if (fs.existsSync(RUNTIME_SOURCE_DIR)) {
        fs.readdirSync(RUNTIME_SOURCE_DIR, { withFileTypes: true }).forEach((entry) => {
            const entryPath = path.join(RUNTIME_SOURCE_DIR, entry.name);
            if (entry.isFile() && entry.name.endsWith('.js')) {
                if (shouldIncludeAsset(`js/modules/${entry.name}`, context)) pushFile(entryPath);
                return;
            }
            if (!entry.isDirectory()) return;
            const rule = RUNTIME_SUB_DIR_CAPABILITY_RULES[entry.name];
            if (!rule || !capabilityRuleSatisfied(rule, context)) return;
            walkSourceFiles(entryPath, (name) => name.endsWith('.js')).forEach(pushFile);
        });
    }

    const text = parts.join('\n');
    cssReferenceCorpusCache = Object.freeze({
        text,
        dynamicPrefixes: Object.freeze(collectDynamicClassPrefixes(text))
    });
    return cssReferenceCorpusCache;
}

function isCssAnchorReferenced(name, corpus) {
    if (corpus.dynamicPrefixes.some((prefix) => name.startsWith(prefix))) return true;
    const boundary = new RegExp(`(^|[^A-Za-z0-9_-])${escapeRegExp(name)}([^A-Za-z0-9_-]|$)`);
    return boundary.test(corpus.text);
}

function splitCssSelectorList(selectorText) {
    const parts = [];
    let depth = 0;
    let quote = '';
    let start = 0;
    for (let index = 0; index < selectorText.length; index += 1) {
        const char = selectorText[index];
        if (quote) {
            if (char === quote) quote = '';
            continue;
        }
        if (char === '"' || char === "'") quote = char;
        else if (char === '(' || char === '[') depth += 1;
        else if (char === ')' || char === ']') depth -= 1;
        else if (char === ',' && depth === 0) {
            parts.push(selectorText.slice(start, index));
            start = index + 1;
        }
    }
    parts.push(selectorText.slice(start));
    return parts.map((part) => part.trim()).filter(Boolean);
}

function extractCssSelectorAnchors(complexSelector) {
    const cleaned = complexSelector
        .replace(/\[[^\]]*\]/g, ' ')      // attribute selectors may hold '#'/'.'
        .replace(/"[^"]*"|'[^']*'/g, ' ');
    const classes = [];
    const ids = [];
    let match;
    const classPattern = /\.(-?[_a-zA-Z]+[_a-zA-Z0-9-]*)/g;
    while ((match = classPattern.exec(cleaned))) classes.push(match[1]);
    const idPattern = /#([_a-zA-Z]+[_a-zA-Z0-9-]*)/g;
    while ((match = idPattern.exec(cleaned))) ids.push(match[1]);
    return { classes, ids };
}

function isCssRuleRemovable(selectorText, corpus) {
    const selectors = splitCssSelectorList(selectorText);
    if (selectors.length === 0) return false;
    return selectors.every((complexSelector) => {
        const { classes, ids } = extractCssSelectorAnchors(complexSelector);
        if (classes.length + ids.length === 0) return false;
        return classes.every((name) => !isCssAnchorReferenced(name, corpus)) &&
            ids.every((name) => !isCssAnchorReferenced(name, corpus));
    });
}

function parseCssNodes(text, base = 0) {
    const nodes = [];
    let cursor = 0;
    while (cursor < text.length) {
        while (cursor < text.length && /\s/.test(text[cursor])) cursor += 1;
        if (cursor >= text.length) break;
        if (text[cursor] === '}') { cursor += 1; continue; }
        const brace = text.indexOf('{', cursor);
        const semicolon = text.indexOf(';', cursor);
        if (brace < 0) {
            nodes.push({ type: 'raw', start: base + cursor, end: base + text.length });
            break;
        }
        if (semicolon >= 0 && semicolon < brace) {
            // Top-level declaration or stray statement: keep verbatim.
            nodes.push({ type: 'raw', start: base + cursor, end: base + semicolon + 1 });
            cursor = semicolon + 1;
            continue;
        }
        let depth = 1;
        let end = brace + 1;
        while (end < text.length && depth > 0) {
            if (text[end] === '{') depth += 1;
            else if (text[end] === '}') depth -= 1;
            end += 1;
        }
        if (depth > 0) {
            nodes.push({ type: 'raw', start: base + cursor, end: base + text.length });
            break;
        }
        const prelude = text.slice(cursor, brace).trim();
        const body = text.slice(brace + 1, end - 1);
        if (/^@(media|supports)\b/i.test(prelude)) {
            nodes.push({
                type: 'atBlock', prelude,
                start: base + cursor, openBrace: base + brace, end: base + end,
                children: parseCssNodes(body, base + brace + 1)
            });
        } else if (/^@keyframes\b/i.test(prelude)) {
            nodes.push({ type: 'keyframes', name: prelude.replace(/^@keyframes\s+/i, '').trim(), start: base + cursor, end: base + end });
        } else if (prelude.startsWith('@')) {
            nodes.push({ type: 'atOther', start: base + cursor, end: base + end });
        } else if (prelude) {
            nodes.push({ type: 'rule', selector: prelude, start: base + cursor, end: base + end });
        } else {
            nodes.push({ type: 'raw', start: base + cursor, end: base + end });
        }
        cursor = end;
    }
    return nodes;
}

function stripUnreferencedCssRules(cssText, corpus) {
    const removed = [];
    const withoutComments = cssText.replace(/\/\*[\s\S]*?\*\//g, '');

    const filterNodes = (nodes) => nodes.map((node) => {
        if (node.type === 'rule') {
            if (isCssRuleRemovable(node.selector, corpus)) {
                removed.push({ kind: 'rule', selector: node.selector.replace(/\s+/g, ' '), bytes: node.end - node.start });
                return null;
            }
            return node;
        }
        if (node.type === 'atBlock') {
            const children = filterNodes(node.children);
            if (children.length === 0) {
                removed.push({ kind: 'at-block', selector: node.prelude.replace(/\s+/g, ' '), bytes: node.end - node.start });
                return null;
            }
            return { ...node, children };
        }
        return node;
    }).filter(Boolean);

    const renderNodes = (nodes) => nodes.map((node) => {
        if (node.type === 'atBlock') {
            return withoutComments.slice(node.start, node.openBrace + 1) + renderNodes(node.children) + '}';
        }
        return withoutComments.slice(node.start, node.end);
    }).join('\n');

    const filtered = filterNodes(parseCssNodes(withoutComments));
    const keptCss = renderNodes(filtered);

    // Keyframes referenced only by removed rules must not survive; names used
    // from JS/HTML or by surviving animation declarations are kept.
    const finalNodes = filtered.filter((node) => {
        if (node.type !== 'keyframes') return true;
        const animationUse = new RegExp(
            'animation(?:-name)?\\s*:[^;}]*\\b' + escapeRegExp(node.name) + '\\b'
        );
        if (isCssAnchorReferenced(node.name, corpus) || animationUse.test(keptCss)) return true;
        removed.push({ kind: 'keyframes', selector: `@keyframes ${node.name}`, bytes: node.end - node.start });
        return false;
    });

    return { css: renderNodes(finalNodes), removed };
}

function stripCssForPublish(relPath, content) {
    const result = stripUnreferencedCssRules(content, getCssReferenceCorpus());
    if (result.removed.length > 0) {
        const bytes = result.removed.reduce((sum, item) => sum + item.bytes, 0);
        console.log(`CSS strip (${relPath}): removed ${result.removed.length} unused rule(s)/block(s), ~${bytes} B raw before minify:`);
        result.removed.forEach((item) => {
            const label = item.selector.length > 110 ? `${item.selector.slice(0, 107)}...` : item.selector;
            console.log(`  - [${item.kind}] ${label} (${item.bytes} B)`);
        });
    }
    return result.css;
}

// Only the standalone, attribute-free classic scripts in the two entry pages.
// Keep each script boundary and the exact version assignment rewritten by
// generate-sw-manifest.js. Terser escapes inline closing tags by default.
function minifyEntryScripts(html, boot) {
    return html.replace(/^    <script>\r?\n([\s\S]*?)^    <\/script>$/gm, (_, source) => {
        const marker = source.match(/^\s*window\.__fastbeeAssetVersion\s*=\s*'[^']*';/);
        const prefix = marker ? marker[0] : '';
        const code = minifyRuntimeJS(source.slice(prefix.length), boot);
        return '    <script>' + prefix + code + '</script>';
    });
}

// The same capacity profile can be built with or without a board audio driver.
// Select by the resolved macro before both minified and debug publishing.
function selectFeatureAudioSource(source, enabled) {
    const block = /^ *\/\* feature-audio:start \*\/[\s\S]*?\/\* feature-audio:end \*\/\r?\n/gm;
    if (source.match(block)?.length !== 8 || source.match(/\/\* feature-audio:/g)?.length !== 16)
        throw new Error('Invalid feature audio markers');
    return enabled ? source : source.replace(block, '');
}

// Learning dialogs require their matching lazy module. RF transmit settings
// are a separate capability and stay in the peripheral form on every build.
function selectRemotePanelHtml(html, capabilities) {
    if (capabilities.irRemote === false) html = removeElementsByAttribute(html, 'id', 'ir-manage-section');
    if (capabilities.rfLearn === false) html = removeElementsByAttribute(html, 'id', 'rf-manage-section');
    return html;
}

function selectPanelMedia(file, source, context = BUILD_CONTEXT) {
    const flags = context.definitions;
    const still = context.environment === 'esp32p4-F16R32' &&
        flags.FASTBEE_BOARD_JC1060P470C === '1' && flags.FASTBEE_JC_P4_DISPLAY === '1' &&
        flags.FASTBEE_JC_V3_APP === '1' && context.compiledCapabilities.screenPanel;
    if (file === 'pages/screen-panel.html')
        return still ? source : removeElementsByAttribute(
            removeElementsByAttribute(source, 'data-sp-add', 'jc-snapshot'), 'id', 'sp-monitor');
    const regions = { 'screen-panel-model.js': 7, 'screen-panel-geometry.js': 2, 'screen-panel.js': 7 };
    if (Object.hasOwn(regions, file)) {
        const marker = /\/\* jc-still:start \*\/([\s\S]*?)\/\* jc-still:end \*\//g;
        if (source.match(marker)?.length !== regions[file]) throw new Error('Unexpected JC regions: ' + file);
        source = source.replace(marker, still ? '$1' : '');
        if (!still && source.includes('jc-snapshot')) throw new Error('Unexpected JC action: ' + file);
    }
    if (file === 'screen-panel-model.js' || file === 'css/screen-panel.css') {
        const marker = /\/\* voice-illustration:start \*\/([\s\S]*?)\/\* voice-illustration:end \*\//g;
        if (source.match(marker)?.length !== 1) throw new Error('Missing voice illustration: ' + file);
        // The JC screen has a dedicated full-size voice UI on the device.
        // Use the same compact, inert editor preview as its other hardware actions.
        source = source.replace(marker, still ? '' : '$1');
        if (still && context.compiledCapabilities.voiceChat && file === 'screen-panel-model.js')
            source = source.replace("'voice-chat': '当前设备不支持 AI 语音'", "'voice-chat': '按住说话 · 松开上传'");
    }
    return source;
}

function transformStaticAssetContent(relPath, content) {
    const normalized = normalizePath(relPath);
    let transformed = selectPanelMedia(normalized, content);
    if (normalized === 'pages/fragments/device-mcp.html') {
        transformed = selectVoiceSource(normalized, transformed, BUILD_CONTEXT.compiledCapabilities.voiceChat);
    }

    if (normalized === 'index.html') {
        if (BUILD_CONTEXT.compiledCapabilities.jcGb)
            transformed = transformed.replace('id="menu-camera">摄像头', 'id="menu-camera">平台监控');
        Object.keys(MENU_CAPABILITY_REQUIREMENTS).forEach((pageName) => {
            if (!shouldIncludeMenu(pageName, BUILD_CONTEXT)) {
                transformed = removeElementsByAttribute(transformed, 'data-page', pageName);
            }
        });
    }

    if (normalized === 'pages/peripheral.html') {
        // JC1060P470C has no active planner profile in compiledBoardProfileSupported().
        // Only the snapshot requires that profile. Keep editing and its preflight checks.
        if (BUILD_CONTEXT.definitions.FASTBEE_BOARD_JC1060P470C === '1') {
            transformed = removeElementsByAttribute(transformed, 'id', 'peripheral-resources-btn');
        }
        Object.entries(PAGE_ROOT_CAPABILITY_REQUIREMENTS).forEach(([rootId, rule]) => {
            if (!capabilityRuleSatisfied(rule, BUILD_CONTEXT)) {
                transformed = removeElementsByAttribute(transformed, 'id', rootId);
            }
        });
    }

    if (normalized === 'pages/peripheral-modals.html') {
        transformed = selectRemotePanelHtml(transformed, BUILD_CONTEXT.compiledCapabilities);
    }

    if (normalized === 'pages/modals.html') {
        Object.entries(MODAL_CAPABILITY_REQUIREMENTS).forEach(([modalId, rule]) => {
            if (!capabilityRuleSatisfied(rule, BUILD_CONTEXT)) {
                transformed = removeElementsByAttribute(transformed, 'id', modalId);
            }
        });
    }

    if (normalized === 'pages/device.html' && !BUILD_CONTEXT.compiledCapabilities.ota) {
        transformed = removeElementsByAttribute(transformed, 'data-tab', 'dev-ota');
        transformed = removeElementsByAttribute(transformed, 'id', 'dev-ota');
    }

    if (normalized === 'pages/features.html' && !BUILD_CONTEXT.compiledCapabilities.audio) {
        transformed = removeElementsByAttribute(transformed, 'id', 'feature-audio');
    }

    if (normalized === 'pages/network.html') {
        transformed = selectMeasurementSource(transformed, 'wifi-map', 1, BUILD_CONTEXT.compiledCapabilities.wifiMap);
        transformed = selectMeasurementSource(transformed, 'wifi-csi', 1, BUILD_CONTEXT.compiledCapabilities.wifiCsi);
        if (BUILD_CONTEXT.compiledCapabilities.ble === false)
            transformed = removeElementsByAttribute(transformed, 'id', 'ble-provision-card');
        for (const feature of ['ethernet', 'cellular']) {
            if (BUILD_CONTEXT.compiledCapabilities[feature] !== false) continue;
            for (const suffix of ['option', 'panel', 'status-panel']) {
                transformed = removeElementsByAttribute(transformed, 'id', feature + '-' + suffix);
            }
        }
    }

    if (normalized === 'pages/protocol.html') {
        const enabledTabs = Object.entries(PROTOCOL_TAB_CAPABILITY_REQUIREMENTS)
            .filter(([, rule]) => capabilityRuleSatisfied(rule, BUILD_CONTEXT))
            .map(([tabId]) => tabId);
        Object.entries(PROTOCOL_TAB_CAPABILITY_REQUIREMENTS).forEach(([tabId, rule]) => {
            if (capabilityRuleSatisfied(rule, BUILD_CONTEXT)) return;
            transformed = removeElementsByAttribute(transformed, 'data-tab', tabId);
            transformed = removeElementsByAttribute(transformed, 'id', tabId);
        });
        enabledTabs.forEach((tabId, index) => {
            transformed = setElementActive(transformed, 'data-tab', tabId, index === 0);
            transformed = setElementActive(transformed, 'id', tabId, index === 0);
        });
    }

    if (normalized === 'pages/screen-panel.html' && !process.argv.includes('--no-minify')) {
        // Inter-element line breaks between flex/grid children carry no text.
        transformed = transformed.replace(/>\s*\n\s*</g, '><');
    }
    if (normalized === 'pages/robot.html' && BUILD_CONTEXT.compiledCapabilities.robotConsole &&
        !process.argv.includes('--no-minify') && !/<(?:pre|textarea|script)\b/i.test(transformed)) {
        // Keep the inline control text and the line breaks in status messages.
        transformed = transformed.replace(/^[ \t]+/gm, '').replace(/>\r?\n</g, '><');
    }
    if ((normalized === 'index.html' || normalized === 'setup.html') && !process.argv.includes('--no-minify')) {
        const boot = normalized === 'index.html';
        // Only the reviewed head style. Preserve tokens, separators, rules
        // and declarations. Standalone comments and indentation can go.
        if (boot) transformed = transformed.replace(/<style>([\s\S]*?)<\/style>/, (tag, css) => {
            if (/\\|url\s*\(|[;{]\s*content\s*:/i.test(css)) return tag;
            return '<style>' + css.replace(/^[ \t]*\/\*[^*\r\n]*\*\/[ \t]*$/gm, '')
                .replace(/\r?\n[ \t]*/g, ' ').trim() + '</style>';
        });
        return stripReviewedHtmlComments(normalized, minifyEntryScripts(transformed, boot), true);
    }
    return stripReviewedHtmlComments(normalized, transformed, true);
}

function normalizePath(relPath) {
    return relPath.replace(/\\/g, '/').replace(/^\.\//, '');
}

function compiledModuleSequences(context = BUILD_CONTEXT) {
    const capabilities = context.compiledCapabilities;
    const sequences = {};
    if (capabilities.mqtt || capabilities.modbus) {
        sequences.protocol = ['protocol'];
    }
    if (capabilities.modbus) {
        sequences['protocol-full-config'] = ['protocol-full-config'];
        sequences['protocol-modbus-rtu'] = ['protocol-full-config', 'protocol-modbus-rtu'];
        sequences['protocol-modbus-control'] = ['protocol-modbus-control'];
    }
    if (capabilities.deviceControl) {
        sequences['device-control'] = ['device-control'];
        sequences['device-control-runtime'] = ['device-control-view'];
        if (capabilities.modbus) sequences['device-control-runtime'].push('device-control-modbus');
    }
    if (capabilities.periphExec) {
        sequences['periph-exec'] = ['periph-exec'];
        sequences['periph-exec-editor'] = ['periph-exec'];
        if (capabilities.modbus) sequences['periph-exec-editor'].push('periph-exec-modbus');
        sequences['periph-exec-editor'].push('periph-exec-form');
        sequences['periph-exec-editor'].push('periph-exec-templates');
    }
    if (capabilities.screenPanel) {
        sequences['screen-panel'] = ['screen-panel-model', 'screen-panel-geometry', 'screen-panel'];
    }
    if (capabilities.camera) sequences.camera = ['camera'];
    if (capabilities.jcGb) sequences.camera = ['jc-monitor'];
    if (capabilities.robotConsole)
        sequences.robot = capabilities.chassis || capabilities.microRos ? ['robot-axes', 'robot'] : ['robot'];
    if (capabilities.mcpConfigBridge) {
        sequences['ai-mcp'] = [];
    }
    return sequences;
}

function replaceRequiredBlock(content, startMarker, endMarker, replacement, label) {
    const start = content.indexOf(startMarker);
    const end = start < 0 ? -1 : content.indexOf(endMarker, start + startMarker.length);
    if (start < 0 || end < 0) {
        throw new Error(`Unable to apply ${label} build transform`);
    }
    return content.slice(0, start) + replacement + content.slice(end);
}

function transformAppSourceContent(fileName, content) {
    if (fileName === 'state.js') {
        content = require('./optional-device-features').selectSource(content, BUILD_CONTEXT.compiledCapabilities);
    }
    if (fileName === 'state.js' && !shouldIncludeMenu('camera', BUILD_CONTEXT)) {
        content = content.replace(/^ +\/\/ FASTBEE_CAMERA_LEAVE_BEGIN\r?\n[\s\S]*?^ +\/\/ FASTBEE_CAMERA_LEAVE_END\r?\n/m, '')
            .replace(/^[^\n]*\/\/ FASTBEE_CAMERA\r?\n/gm, '');
        if (/camera/i.test(content)) throw new Error('Untrimmed camera route in state.js');
    }
    if (fileName === 'request-governor.js') {
        const limits = resolveRequestGovernorLimits(BUILD_CONTEXT);
        const replacement = [
            '    // Generated from the firmware memory profile by build-web-modules.js.',
            '    const WEB_PROFILE_REQUEST_LIMITS = Object.freeze({',
            `        maxConcurrent: ${limits.maxConcurrent},`,
            `        maxWeight: ${limits.maxWeight}`,
            '    });',
            '    '
        ].join('\n');
        return replaceRequiredBlock(
            content,
            '    // FASTBEE_WEB_PROFILE_REQUEST_LIMITS_START',
            '// FASTBEE_WEB_PROFILE_REQUEST_LIMITS_END',
            replacement,
            'request governor memory profile'
        );
    }

    if (fileName === 'module-loader.js') {
        if (!BUILD_CONTEXT.compiledCapabilities.screenPanel) {
            content = replaceRequiredBlock(content, '    // FASTBEE_SCREEN_OPTIONAL',
                '    _startSequenceLoad(name)', '', 'optional screen loader');
        }
        const sequenceMap = JSON.stringify(compiledModuleSequences(BUILD_CONTEXT), null, 4)
            .split('\n')
            .map((line, index) => index === 0 ? line : `    ${line}`)
            .join('\n');
        return replaceRequiredBlock(
            content,
            '    _sequenceMap: {',
            '\n\n    _resolveAssetUrl(path) {',
            `    _sequenceMap: ${sequenceMap},`,
            'ModuleLoader sequence map'
        );
    }

    if (fileName === 'state-session.js') {
        const preloadPages = ['device-page', 'network-page', 'peripheral-page'];
        if (BUILD_CONTEXT.compiledCapabilities.mqtt || BUILD_CONTEXT.compiledCapabilities.modbus) {
            preloadPages.push('protocol-page');
        }
        const replacement = `PageLoader.preloadPages(${JSON.stringify(preloadPages)}, self._pageMapping, { delayMs: 1200 })`;
        const pattern = /PageLoader\.preloadPages\(\[[\s\S]*?\], self\._pageMapping, \{ delayMs: 1200 \}\)/;
        if (!pattern.test(content)) throw new Error('Unable to apply page preload build transform');
        return content.replace(pattern, replacement);
    }

    if (fileName === 'state.js' && !BUILD_CONTEXT.compiledCapabilities.mqtt &&
        BUILD_CONTEXT.compiledCapabilities.modbus) {
        const mqttDefault = "this.loadProtocolConfig('mqtt');";
        if (!content.includes(mqttDefault)) {
            throw new Error('Unable to select the protocol default tab');
        }
        const defaultTab = BUILD_CONTEXT.compiledCapabilities.modbus ? 'modbus-rtu' : 'mqtt';
        return content.replace(mqttDefault, `this.loadProtocolConfig('${defaultTab}');`);
    }

    return content;
}


function syncDirectRuntimeModules() {
    const results = [];
    const noMinify = process.argv.includes('--no-minify');
    const capabilities = BUILD_CONTEXT.compiledCapabilities;
    const jcDisplayPreview = capabilities.screenPanel && BUILD_CONTEXT.environment === 'esp32p4-F16R32' &&
        BUILD_CONTEXT.definitions.FASTBEE_BOARD_JC1060P470C === '1' &&
        BUILD_CONTEXT.definitions.FASTBEE_JC_P4_DISPLAY === '1';
    const { definitions } = BUILD_CONTEXT;
    const rgb800 = capabilities.screenPanel && BUILD_CONTEXT.environment.startsWith('esp32s3-') &&
        definitions.FASTBEE_USE_PSRAM === '1' && definitions.FASTBEE_BOARD_OSPTEK_4PRO !== '1' &&
        definitions.FASTBEE_ENABLE_SCREEN_UI !== '0' && definitions.FASTBEE_ENABLE_RGB_800X480 !== '0';
    const panelNameCache = {};
    // Only the lazy editor modules use these helper keys. Keep API, draft and DOM fields out.
    const panelHelperKeys = [
        'SOURCE_KINDS', 'SYSTEM_ACTION_KINDS', 'CARD_LABELS', 'CARD_DEFAULTS', 'isSupportedCardInput',
        'finiteNumber', 'normalizeBottomNavPageIds', 'defaultConfig', 'normalizeConfig', 'sanitizeConfig',
        'configEqual', 'mergeConfig', 'minimumCardSize', 'layoutTemplatePage', 'ensurePageRects',
        'validateConfig', 'isNumericChoice', 'choiceRef', 'choiceLabel', 'unwrapList', 'isControlChoice',
        'isWeatherChoice', 'buildThreeScreenTemplate', 'buildPageTemplate', 'rectsOverlap', 'displayStateMeta',
        'rotationDegrees', 'rotatedSize', 'rotateRect', 'unrotateRect', 'navLimit', 'navIds',
        'isMotorChoice', 'referenceSize', 'templatePageNeedsLayout', 'designCatalog',
        // Editor-local state only. Keep historyDraft, deviceMac and other wire/storage keys intact.
        'weatherDirty', 'historyDirty', 'configConflict', 'orderPointer', 'propertyMode', 'flushDraft',
        'layoutSaving', 'recoverableDraft', 'inspectorEdit', 'suppressClickUntil', 'toolSection', 'loadId',
        'appIcons', 'pageIcon', 'displayParams', 'photoSizes', 'layoutBytes', 'validPhoto', 'hasScreenStyle', 'validHex', 'colorKeys', 'parseColor', 'checkStyle', 'safeId',
        'freePixels', 'cardClipboard', 'historyFrame', 'stateRequest', 'autoSleepDelaySeconds',
        // Only the in-memory editor and gestures. preview and blocked also occur in weather responses.
        'choices', 'weatherStatus', 'saving', 'guides', 'peers', 'cleanup',
        'groupIds', 'groupPage', 'marquee', 'rowSpan', 'colSpan', 'rowHeight', 'contentHeight',
        'isApp', 'multi', 'expanded', 'original', 'changes', 'element', 'ratio',
        // Drag ordering state only. The browser's pointerId and page IDs stay public.
        'highlight', 'pinPage', 'sourceId', 'targetId'
    ];
    const panelPropertyRegex = new RegExp('^(?:_sp|_screenPanel|(?:' + panelHelperKeys.join('|') +
        '|savedConfig|historyConfig|historyStatus|choiceCapabilities|previewPageId' +
        '|draftTimer|stateTimer|dirty|pointer|undo|redo|histories|startX|startY|startRect|startDisplayRect|snapshot|moved)$)');

    // 1. Sync top-level entry files
    // 统一架构：始终发布所有顶层模块

    DIRECT_RUNTIME_MODULES.forEach((fileName) => {
        if (BUNDLED_ENTRY_FILES.has(fileName) || BUNDLED_SIBLING_FILES.has(fileName)) {
            return;
        }

        const sourceFile = path.join(RUNTIME_SOURCE_DIR, fileName);
        const publishFile = path.join(PUBLISH_MODULE_DIR, fileName);

        if (!fs.existsSync(sourceFile)) {
            throw new Error(`Missing runtime module source: ${sourceFile}`);
        }

        let raw = readUtf8(sourceFile, !noMinify && isPrivateRuntimeModule(fileName));
        if (fileName === 'robot-axes.js') raw = selectRobotEditors(fileName, raw, capabilities, noMinify);
        if (fileName === 'feature-config.js')
            raw = selectFeatureAudioSource(raw, BUILD_CONTEXT.compiledCapabilities.audio);
        // The private minifier must see the complete audited file before trimming.
        if (noMinify) raw = selectRemotePanelSource(fileName, raw, capabilities);
        if (noMinify && fileName === 'periph-exec-sensor.js')
            raw = selectMeasurementSource(raw, 'engineering-preview', 2, capabilities.engineeringPreview);
        if (noMinify && fileName === 'network.js') raw = selectNetworkSource(raw, capabilities);
        if (noMinify || !isPrivateRuntimeModule(fileName))
            raw = selectScreenTouchSource(fileName, raw, capabilities.screenPanel, jcDisplayPreview, rgb800);
        const panelModule = ['screen-panel-model.js', 'screen-panel-geometry.js', 'screen-panel.js', 'screen-panel-style.js'].includes(fileName);
        if (panelModule) {
            raw = selectPanelMedia(fileName, raw);
            // Device modules always run in ModuleLoader. The standalone editor
            // and headless consumers still use the unmodified fallback paths.
            if (!noMinify) raw = raw
                .replace("if (typeof AppState === 'undefined') return;", '')
                .replace("typeof AppState.registerModule === 'function'", 'true')
                .replace("typeof apiGetFresh === 'function' ? apiGetFresh : apiGet", 'apiGetFresh');
        }
        // Panel modules share a cache so private editor properties keep the same
        // names across the model and view. Cross-module/public entry points stay stable.
        const emitted = noMinify ? selectCameraSlotSource(fileName, raw, BUILD_CONTEXT.compiledCapabilities.camera) : isPrivateRuntimeModule(fileName) ? minifyPrivateRuntimeJS(fileName, raw,
                { ...capabilities, jcDisplayPreview, rgb800 }) : ([
            'periph-exec-form.js', 'peripherals.js', 'peripheral-io.js',
            // Both robot scripts register public AppState properties from an IIFE.
            // Only their local names may be shortened.
            'feature-config.js', 'camera.js', 'robot.js', 'robot-axes.js', 'robot-video.js'
        ].includes(fileName) || panelModule || (capabilities.jcGb && fileName === 'jc-monitor.js')
            ? minify_sync(raw, panelModule ? {
                // Only the screen modules use this profile. Their anonymous callbacks
                // are never used as constructors or accessed through .prototype.
                ecma: 2020,
                // Keeping shared locals in the layout model reduces repetition after gzip.
                compress: { passes: 3, inline: false, hoist_funs: true, unsafe_arrows: true, reduce_vars: fileName !== 'screen-panel-model.js' },
                // A fixed quote style compresses this model better; JS values stay identical.
                format: fileName === 'screen-panel-model.js' ? { quote_style: 1 } : {},
                mangle: { properties: {
                    regex: panelPropertyRegex,
                    reserved: ['_spModel', '_screenPanelModelHelpers', '_spSetupEvents', '_spSwitchTopTab']
                } },
                nameCache: panelNameCache
            } : { compress: { passes: 2 }, mangle: true }).code
            : minifyRuntimeJS(raw));
        const selected = fileName === 'peripherals.js' ? selectRobotEditors(fileName, emitted, capabilities, noMinify) : emitted;
        const content = noMinify || panelModule ? selected : compactDomLookups(selected);
        writeUtf8(publishFile, content);

        results.push({
            fileName,
            sourceFile,
            publishFile,
            size: Buffer.byteLength(content, 'utf8')
        });
    });

    return results;
}


// Sync static assets (HTML pages, CSS) from web-src/ to data/www/.
function syncStaticAssets() {
    const results = [];

    // Mapping: source sub-path under web-src/ -> destination sub-path under data/www/
    const syncMappings = [
        // Root-level files
        { src: 'index.html', dest: 'index.html' },
        { src: 'setup.html', dest: 'setup.html' },
        { src: '404.html', dest: '404.html' },
    ];

    // Copy individual root-level files
    syncMappings.forEach(({ src, dest }) => {
        const sourceFile = path.join(WEB_SRC_DIR, src);
        const destFile = path.join(WWW_DIR, dest);

        if (!fs.existsSync(sourceFile)) {
            console.warn(`  Skip: ${src} not found in web-src/`);
            return;
        }

        const dir = path.dirname(destFile);
        if (!fs.existsSync(dir)) {
            fs.mkdirSync(dir, { recursive: true });
        }

        const raw = readUtf8(sourceFile);
        const transformed = transformStaticAssetContent(src, raw);
        writeUtf8(destFile, transformed);
        const size = Buffer.byteLength(transformed, 'utf8');
        results.push({ src, dest, size });
    });

    // Sync entire directories (pages/, css/)
    const syncDirs = ['pages', 'css'];
    syncDirs.forEach((dirName) => {
        const srcDir = path.join(WEB_SRC_DIR, dirName);
        const destDir = path.join(WWW_DIR, dirName);

        if (!fs.existsSync(srcDir)) {
            console.warn(`  Skip: ${dirName}/ not found in web-src/`);
            return;
        }

        if (!fs.existsSync(destDir)) {
            fs.mkdirSync(destDir, { recursive: true });
        }

        // Recursive sync helper for pages/ subdirectories (e.g. fragments/)
        const syncDirRecursive = (src, dest, relPrefix) => {
            fs.readdirSync(src).forEach((entry) => {
                const srcFile = path.join(src, entry);
                const dstFile = path.join(dest, entry);
                const relPath = `${relPrefix}/${entry}`;
                if (fs.statSync(srcFile).isDirectory()) {
                    if (!fs.existsSync(dstFile)) {
                        fs.mkdirSync(dstFile, { recursive: true });
                    }
                    syncDirRecursive(srcFile, dstFile, relPath);
                } else {
                    if (shouldSkipStaticAsset(relPath)) {
                        removeGeneratedFile(dstFile);
                        return;
                    }
                    // Strip provably unreferenced rules, then minify non-.min.css files
                    const noMinify = process.argv.includes('--no-minify');
                    const raw = readUtf8(srcFile);
                    const transformed = transformStaticAssetContent(relPath, raw);
                    const isPlainCss = entry.endsWith('.css') && !entry.endsWith('.min.css');
                    const stripped = isPlainCss ? stripCssForPublish(relPath, transformed) : transformed;
                    if (!noMinify && isPlainCss) {
                        const minified = minifyCSS(stripped);
                        writeUtf8(dstFile, minified);
                        const size = Buffer.byteLength(minified, 'utf8');
                        results.push({ src: relPath, dest: relPath, size, cssMinified: true });
                    } else {
                        writeUtf8(dstFile, stripped);
                        const size = Buffer.byteLength(stripped, 'utf8');
                        results.push({ src: relPath, dest: relPath, size });
                    }
                }
            });
        };
        syncDirRecursive(srcDir, destDir, dirName);
    });


    return results;
}

// Quality gate: ensure every .js file in data/www/js/modules/ traces back to web-src/
function validateSourceCoverage() {
    if (!fs.existsSync(PUBLISH_MODULE_DIR)) {
        throw new Error(`Publish module directory is missing: ${PUBLISH_MODULE_DIR}`);
    }

    // Build the set of expected output files
    const expectedFiles = new Set();
    DIRECT_RUNTIME_MODULES.forEach((f) => {
        expectedFiles.add(f);
    });
    activeRuntimeBundles().forEach((bundle) => {
        expectedFiles.add(bundle.outName);
    });
    getAdminSourceFiles(BUILD_CONTEXT).forEach((f) => expectedFiles.add(f));

    // Entry points and sub-modules merged into an active bundle are represented
    // by that bundle's output, not by separate publish files. Entry names that
    // double as the bundle output name stay expected: the merged bundle is
    // published under that same file name.
    const activeBundleOutNames = new Set(activeRuntimeBundles().map((bundle) => bundle.outName));
    BUNDLED_ENTRY_FILES.forEach((fileName) => {
        if (!activeBundleOutNames.has(fileName)) expectedFiles.delete(fileName);
    });
    BUNDLED_SIBLING_FILES.forEach((fileName) => expectedFiles.delete(fileName));

    const actualFiles = [];
    const collect = (directory, prefix = '') => {
        fs.readdirSync(directory, { withFileTypes: true }).forEach((entry) => {
            const relPath = prefix ? `${prefix}/${entry.name}` : entry.name;
            const fullPath = path.join(directory, entry.name);
            if (entry.isDirectory()) {
                collect(fullPath, relPath);
            } else if (entry.isFile() && entry.name.endsWith('.js') && !entry.name.endsWith('.gz')) {
                actualFiles.push(relPath);
            }
        });
    };
    collect(PUBLISH_MODULE_DIR);
    actualFiles.sort();

    const missing = Array.from(expectedFiles).filter((fileName) => !actualFiles.includes(fileName)).sort();
    const orphaned = actualFiles.filter((fileName) => !expectedFiles.has(fileName));
    if (missing.length > 0 || orphaned.length > 0) {
        const details = [];
        if (missing.length > 0) details.push(`missing: ${missing.join(', ')}`);
        if (orphaned.length > 0) details.push(`unexpected: ${orphaned.join(', ')}`);
        throw new Error(`Web module source coverage failed (${details.join('; ')})`);
    }

    console.log(`  Source coverage: ${actualFiles.length} capability-selected module(s) traced to web-src/`);
    return { expectedFiles: Array.from(expectedFiles).sort(), actualFiles };
}

function buildSubdirBundles() {
    const noMinify = process.argv.includes('--no-minify');
    const results = [];

    activeRuntimeBundles().forEach((bundle) => {
        const parts = [];

        const originals = [];
        const readPart = file => {
            const text = readUtf8(file, true);
            originals.push([file, text]);
            if (!noMinify && !bundle.subDir && isPrivateRuntimeModule(bundle.outName)) return text;
            return require('./optional-device-features').selectSource(text, BUILD_CONTEXT.compiledCapabilities);
        };

        // 1. 子目录下的按顺序子模块
        if (bundle.subDir) {
            const srcDir = path.join(RUNTIME_SOURCE_DIR, bundle.subDir);
            if (!fs.existsSync(srcDir)) {
                throw new Error(`Missing subdir for bundle ${bundle.outName}: ${srcDir}`);
            }
            bundle.order.forEach((source) => {
                const f = typeof source === 'string' ? source : source.file;
                const requirements = typeof source === 'string' ? [] : source.requirements;
                if (!capabilityRuleSatisfied(requirements, BUILD_CONTEXT)) return;
                const fp = path.join(srcDir, f);
                if (!fs.existsSync(fp)) {
                    throw new Error(`Missing sub-module ${bundle.subDir}/${f} for bundle ${bundle.outName}`);
                }
                parts.push(`/* ===== ${bundle.subDir}/${f} ===== */`);
                let sourceText = readPart(fp);
                if (bundle.subDir === 'device-control' && (f === 'core.js' || f === 'render.js')) {
                    sourceText = selectMeasurementSource(sourceText, 'sensor-trends', f === 'core.js' ? 4 : 2,
                        BUILD_CONTEXT.compiledCapabilities.sensorTrends);
                }
                parts.push(sourceText.trim());
            });
        }

        // 2. 同级 sibling 子模块（如 periph-exec-modbus.js / periph-exec-form.js）
        if (bundle.siblings) {
            bundle.siblings.forEach((f) => {
                const fp = path.join(RUNTIME_SOURCE_DIR, f);
                if (!fs.existsSync(fp)) {
                    throw new Error(`Missing sibling ${f} for bundle ${bundle.outName}`);
                }
                parts.push(`/* ===== ${f} ===== */`);
                const raw = readPart(fp);
                const selected = f === '../ai/ai-mcp-connector.js'
                    ? selectVoiceSource('ai-mcp-connector.js', raw, BUILD_CONTEXT.compiledCapabilities.voiceChat)
                    : raw;
                parts.push(selected.trim());
            });
        }

        // 3. 入口文件（已重写为合并模式，不再动态加载子模块）
        if (bundle.entry) {
            const entryPath = path.join(RUNTIME_SOURCE_DIR, bundle.entry);
            if (!fs.existsSync(entryPath)) {
                throw new Error(`Missing entry ${bundle.entry} for bundle ${bundle.outName}`);
            }
            parts.push(`/* ===== ${bundle.entry} (entry) ===== */`);
            const raw = readPart(entryPath);
            const selected = bundle.entry === 'device-mcp.js'
                ? selectVoiceSource(bundle.entry, raw, BUILD_CONTEXT.compiledCapabilities.voiceChat)
                : raw;
            parts.push(selected.trim());
        }

        const header = `/* AUTO-GENERATED bundle: ${bundle.outName} (entry + sub-modules merged). DO NOT EDIT. */\n`;
        let raw = header + parts.join('\n\n') + '\n';
        // Only the device bundle loads after the request governor in chunk 1.
        // Keep standalone connector fallbacks and the dedicated config read.
        if (!noMinify && bundle.outName === 'device-mcp.js') {
            for (const method of ['apiGet', 'apiPostJson']) {
                const guard = `if (typeof window.${method} === 'function')`;
                if (raw.split(guard).length !== 2) throw new Error('Unexpected connector guard: ' + method);
                raw = raw.replace(guard, 'if (true)');
            }
        }
        // Verify whole source files before shortening the same private members
        // across lazy chunks, including chunks selected by capability flags.
        const emitted = noMinify ? selectCameraSlotSource(bundle.outName, raw, BUILD_CONTEXT.compiledCapabilities.camera === true)
            : bundle.subDir ? minifyPrivateBundleJS(bundle.subDir, originals, raw)
            : isPrivateRuntimeModule(bundle.outName) ? minifyPrivateRuntimeJS(bundle.outName, raw, BUILD_CONTEXT.compiledCapabilities)
            : bundle.outName === 'device-mcp.js' ? minify_sync(raw, { compress: { passes: 2 }, mangle: true }).code
            : minifyRuntimeJS(raw);

        const outPath = path.join(PUBLISH_MODULE_DIR, bundle.outName);
        const content = noMinify ? emitted : compactDomLookups(emitted);
        writeUtf8(outPath, content);

        results.push({
            outName: bundle.outName,
            outPath,
            size: Buffer.byteLength(content, 'utf8'),
            sourceCount: parts.filter(p => !p.startsWith('/*')).length
        });
    });

    return results;
}

// 清理已被 bundle 取代的遗留产物：子目录 + 独立 sibling 文件（含 .gz）
function cleanBundledArtifacts() {
    const removed = [];
    const skipped = [];

    function forceRemovePath(targetPath) {
        if (!fs.existsSync(targetPath)) return;
        const stat = fs.lstatSync(targetPath);
        if (stat.isDirectory()) {
            fs.readdirSync(targetPath).forEach((entry) => {
                forceRemovePath(path.join(targetPath, entry));
            });
            fs.rmdirSync(targetPath);
            return;
        }
        try {
            fs.chmodSync(targetPath, 0o666);
        } catch (error) {
            // Best effort for Windows EPERM cleanup.
        }
        fs.unlinkSync(targetPath);
    }

    function tryRemove(targetPath, label, options) {
        try {
            fs.rmSync(targetPath, options || { force: true });
            removed.push(label);
        } catch (error) {
            try {
                forceRemovePath(targetPath);
                removed.push(label);
            } catch (fallbackError) {
                skipped.push(`${label} (${fallbackError.code || fallbackError.message || error.code || error.message})`);
            }
        }
    }

    // 删除子目录
BUNDLED_SUBDIRS.forEach((dirName) => {
        const dirPath = path.join(PUBLISH_MODULE_DIR, dirName);
        if (fs.existsSync(dirPath)) {
            tryRemove(dirPath, `modules/${dirName}/ (recursive)`, { recursive: true, force: true });
        }
    });

    // 删除独立 sibling 文件 + .gz
    BUNDLED_SIBLING_FILES.forEach((f) => {
        [path.join(PUBLISH_MODULE_DIR, f), path.join(PUBLISH_MODULE_DIR, f + '.gz')].forEach((fp) => {
            if (fs.existsSync(fp)) {
                tryRemove(fp, `modules/${path.basename(fp)}`, { force: true });
            }
        });
    });

    // 删除 entry bundle 的过时 .gz（入口文件已被 buildSubdirBundles 重生成，
    // 旧 .gz 会被 ESP32 .gz 优先路径返回造成代码不一致）
    BUNDLED_ENTRY_FILES.forEach((f) => {
        const gzPath = path.join(PUBLISH_MODULE_DIR, f + '.gz');
        if (fs.existsSync(gzPath)) {
            tryRemove(gzPath, `modules/${path.basename(gzPath)} (stale)`, { force: true });
        }
    });

    return { removed, skipped };
}

function cleanObsoleteRootJs() {
    const removed = [];
    const skipped = [];
    const jsDir = path.join(WWW_DIR, 'js');
    if (!fs.existsSync(jsDir)) return { removed, skipped };

    // Root js/ 只保留 app chunk 产物；notification.js 已并入 chunk-2-app.js，
    // 不单独发布，白名单之外的 root JS 一律清理。
    const allowed = new Set(APP_CHUNK_FILES);

    fs.readdirSync(jsDir).forEach((entry) => {
        const fullPath = path.join(jsDir, entry);
        if (!fs.statSync(fullPath).isFile()) return;

        const isGz = entry.endsWith('.gz');
        const baseName = isGz ? entry.slice(0, -3) : entry;
        if (!baseName.endsWith('.js')) return;
        if (allowed.has(baseName)) return;

        try {
            fs.unlinkSync(fullPath);
            removed.push(entry);
        } catch (error) {
            skipped.push(`${entry} (${error.code || error.message})`);
        }
    });

    return { removed, skipped };
}


function buildWebModules({ locale } = {}) {
    console.log(`Web profile: ${getWebProfile(BUILD_CONTEXT)}`);
    console.log(`Compiled capability source: ${BUILD_CONTEXT.source}`);
    const removedGeneratedAssets = cleanGeneratedPublishTree();
    fs.mkdirSync(PUBLISH_MODULE_DIR, { recursive: true });
    const staticAssets = syncStaticAssets();
    const syncedModules = syncDirectRuntimeModules();
    const adminBundle = buildAdminBundle(BUILD_CONTEXT);
    const appBundle = buildAppBundle({ transformSource: transformAppSourceContent });
    const subdirBundles = buildSubdirBundles();
    const bundledCleanup = cleanBundledArtifacts();
    const removedRootJs = cleanObsoleteRootJs();

    validateSourceCoverage();
    if (locale) require('./web-locale').compileTree(WWW_DIR, locale);
    // sw.js 只由 web-src/sw.js.template 生成（不再有 web-src/sw.js 开发副本）。
    // 须在资源清单遍历 data/www 之前落盘，否则清单会漏掉 sw.js。
    generateManifest({ locale });
    const resourceManifest = writeWebResourceManifest(WWW_DIR, BUILD_CONTEXT, locale);

    return {
        context: BUILD_CONTEXT,
        removedGeneratedAssets,
        staticAssets,
        syncedModules,
        adminBundle,
        appBundle,
        subdirBundles,
        bundledCleanup,
        removedRootJs,
        resourceManifest
    };
}

if (require.main === module) {
    const result = withWebPublishLock(buildWebModules, { label: 'build-web-modules' });
    console.log(`Synced ${result.staticAssets.length} static assets from web-src/`);
    result.staticAssets.forEach((item) => {
        console.log(`  Copied: ${item.src} -> data/www/${item.dest} (${item.size} bytes)`);
    });
    console.log(`Synced ${result.syncedModules.length} direct runtime modules`);
    result.syncedModules.forEach((item) => {
        console.log(`  Synced: ${path.relative(ROOT_DIR, item.publishFile)} (${item.size} bytes)`);
    });
    console.log(`Built admin bundle: ${path.relative(ROOT_DIR, result.adminBundle.outputFile)} (${result.adminBundle.size} bytes)`);
    console.log(`Built app bundle: ${path.relative(ROOT_DIR, result.appBundle.outputFile)} (${result.appBundle.size} bytes${result.appBundle.minified ? ', minified' : ''})`);
    if (result.subdirBundles.length > 0) {
        console.log(`Built ${result.subdirBundles.length} merged runtime bundle(s):`);
        result.subdirBundles.forEach((item) => {
            console.log(`  Built: ${path.relative(ROOT_DIR, item.outPath)} (${item.size} bytes, ${item.sourceCount} source files)`);
        });
    }
    if (result.bundledCleanup.removed.length > 0) {
        console.log(`Cleaned ${result.bundledCleanup.removed.length} bundled runtime artifact(s):`);
        result.bundledCleanup.removed.forEach((p) => console.log(`  Removed: ${p}`));
    }
    if (result.bundledCleanup.skipped.length > 0) {
        console.log(`Skipped ${result.bundledCleanup.skipped.length} locked bundled runtime artifact(s):`);
        result.bundledCleanup.skipped.forEach((p) => console.log(`  Skip: ${p}`));
    }
    if (result.removedRootJs.removed.length > 0) {
        console.log(`Cleaned ${result.removedRootJs.removed.length} obsolete root JS artifact(s):`);
        result.removedRootJs.removed.forEach((p) => console.log(`  Removed: data/www/js/${p}`));
    }
    if (result.removedRootJs.skipped.length > 0) {
        console.log(`Skipped ${result.removedRootJs.skipped.length} locked root JS artifact(s):`);
        result.removedRootJs.skipped.forEach((p) => console.log(`  Skip: data/www/js/${p}`));
    }
}

module.exports = {
    buildWebModules,
    compiledModuleSequences,
    syncStaticAssets,
    syncDirectRuntimeModules,
    buildSubdirBundles,
    validateSourceCoverage,
    minifyCSS,
    selectPanelMedia,
    stripUnreferencedCssRules,
    getCssReferenceCorpus,
    selectFeatureAudioSource,
    selectRemotePanelHtml,
    transformAppSourceContent,
    transformStaticAssetContent,
    RUNTIME_DIRECT_MODULES,
    RUNTIME_BUNDLES,
    DIRECT_RUNTIME_MODULES,
    RUNTIME_SOURCE_DIR,
    PUBLISH_MODULE_DIR,
    WEB_SRC_DIR,
    WWW_DIR
};
