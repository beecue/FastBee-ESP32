'use strict';

// Host only. Run on the pruned tree before versioning and gzip. Never load a
// catalog into a device, or evaluate a page, template expression or API value.
const acorn = require('acorn');
const fs = require('node:fs');
const path = require('node:path');
const han = /[\u3400-\u9fff]/;
const parse = source => acorn.parse(source, { ecmaVersion: 'latest' });
const normalize = text => text.trim().replace(/\s+/g, ' ');
const slots = text => (text.match(/\{[\w.]+(?::\w+)?\}|%[dfs]|&\w+;/g) || []).sort().join('|');

function readCatalog(text, file, target = new Map()) {
    // JSON.parse silently accepts duplicate object keys. Inspect the original
    // property list too, including escaped Unicode and whitespace aliases.
    const values = JSON.parse(text);
    const node = parse('(' + text + ')').body[0].expression;
    if (node.type !== 'ObjectExpression') throw new Error(file + ': expected an object');
    for (const prop of node.properties) {
        const original = prop.key.value;
        const key = normalize(original);
        const value = values[original];
        const where = file + ': ' + key;
        if (target.has(key)) throw new Error('Duplicate locale key ' + where);
        if (!key || typeof value !== 'string' || !value.trim() || han.test(value) ||
            /[<>"'\x60\\\x00-\x1f]|\$\{/.test(value)) throw new Error('Invalid locale text ' + where);
        if (slots(key) !== slots(value)) throw new Error('Locale placeholder mismatch ' + where);
        target.set(key, value);
    }
    return target;
}

function catalogs(directory = path.join(__dirname, '../web-src/locales')) {
    const load = (file, map) => readCatalog(fs.readFileSync(path.join(directory, file + '.json'), 'utf8'), file, map);
    const js = new Map();
    for (const name of ['common', 'config', 'execution', 'io']) load(name, js);
    const text = fs.readFileSync(path.join(directory, 'messages.json'), 'utf8');
    const messages = JSON.parse(text);
    const properties = parse('(' + text + ')').body[0].expression.properties;
    if (properties.length !== Object.keys(messages).length) throw new Error('Duplicate semantic message');
    for (const [name, pair] of Object.entries(messages)) {
        if (!Array.isArray(pair) || pair.length !== 2 || !han.test(pair[0])) throw new Error(name);
        readCatalog(JSON.stringify({ [pair[0]]: pair[1] }), name, js);
    }
    return { js, html: load('pages'), setup: load('setup') };
}

function lookup(map, key, file) {
    const value = map.get(normalize(key));
    if (!value) throw new Error(file + ': missing en text ' + JSON.stringify(key));
    return value;
}

// These are wire values and persistent user data, even in an English UI.
// Object keys, regexps, expressions and identifiers are never translated.
function dataLiteral(node, parent, owner, sensor) {
    if (sensor) {
        // The sensor form saves these field defaults as part of actionValue.
        // Terser can inline both lookup tables into a member expression.
        if (parent.type === 'Property' && owner?.type === 'ObjectExpression' &&
            ['temperature', 'humidity', 'accelX', 'rpm'].every(key =>
                owner.properties.some(p => (p.key?.name || p.key?.value) === key))) return true;
        const assignment = parent.type === 'ConditionalExpression' ? owner : parent;
        if (assignment?.type === 'AssignmentExpression' && assignment.left.property?.name === 'value') return true;
    }
    if (parent.type === 'Property' && ['数据源', 'Modbus子设备', '按键'].includes(node.value) &&
        ['source', 'modbus', 'button'].includes(parent.key.name || parent.key.value)) return true;
    return parent.key === node || (node.type === 'Literal' &&
        parent.type === 'BinaryExpression' && ['===', '!==', '==', '!='].includes(parent.operator) &&
        ['摄像头', '首页', '温度', '湿度'].includes(node.value));
}

function translateScript(source, dict, file) {
    const edits = [];
    const sensor = /(^|[\\/])periph-exec-sensor\.js$/.test(file);
    const punct = { '。': '. ', '，': ', ', '：': ': ', '！': '! ', '？': '? ', '、': ', ',
        '（': ' (', '）': ')', '；': '. ', '“': '“', '”': '”' };
    function replace(value) {
        if (file === 'setup.html') {
            // The minifier can fold the two adjacent literals for the success link.
            const suffix = value.endsWith('http://fastbee.local') ? 'http://fastbee.local' : '';
            return lookup(dict.setup, value.slice(0, value.length - suffix.length), file) + suffix;
        }
        const key = normalize(value);
        const full = dict.js.get(key) || dict.html.get(key);
        if (full) {
            // A numeric value, SSID or configuration name may be concatenated
            // immediately before/after this literal. Keep its separators.
            const left = value.match(/^\s+/)?.[0] || full.match(/^\s+/)?.[0] || '';
            const right = value.match(/\s+$/)?.[0] || full.match(/\s+$/)?.[0] || '';
            return left + full.trim() + right;
        }
        return value.replace(/[\u3400-\u9fff]+|[。，：！？、（）；]/g, (word, i) => {
            if (punct[word]) return punct[word];
            const left = /[a-z0-9]/i.test(value.charAt(i - 1)) ? ' ' : '';
            const right = /[a-z0-9]/i.test(value.charAt(i + word.length)) ? ' ' : '';
            return left + lookup(dict.js, word, file) + right;
        });
    }
    function visit(node, parent, owner) {
        if (!node || typeof node !== 'object') return;
        if (node.type === 'Literal' || node.type === 'TemplateElement') {
            const template = node.type === 'TemplateElement';
            const value = template ? node.value.cooked : node.value;
            // A separator between two expressions has no Han of its own.
            const separator = template && value === '：' &&
                parent.quasis.some(part => han.test(part.value.cooked));
            if (typeof value !== 'string' || (!separator && !han.test(value)) ||
                dataLiteral(node, parent, owner, sensor)) return;
            const translated = replace(value);
            const literal = JSON.stringify(translated);
            const code = template ? literal.slice(1, -1).replace(/\x60|\$\{/g, '\\$&') : literal.replace(/<\//g, '<\\/');
            edits.push({ start: node.start, end: node.end, code });
            return;
        }
        for (const child of Object.values(node)) {
            if (Array.isArray(child)) child.forEach(item => visit(item, node, parent));
            else if (child && child.type) visit(child, node, parent);
        }
    }
    visit(parse(source), {});
    let cursor = 0, result = '';
    for (const edit of edits.sort((a, b) => a.start - b.start)) {
        if (edit.start < cursor) continue; // shorthand property visited twice
        result += source.slice(cursor, edit.start) + edit.code;
        cursor = edit.end;
    }
    result += source.slice(cursor);
    parse(result);
    return result;
}

function translateHtml(source, dict, file, locale) {
    const words = file === 'setup.html' ? dict.setup : dict.html;
    const translate = text => han.test(text) ? text.replace(/\S[\s\S]*\S|\S/, part => lookup(words, part, file)) : text;
    // Match comments and complete raw-text elements first. The quoted-tag
    // branch keeps e.g. title="x > y" and attribute boundaries intact.
    const tokens = /<!--[\s\S]*?-->|<(script|style)\b[^>]*>[\s\S]*?<\/\1\s*>|<(?:[^>"']|"[^"]*"|'[^']*')*>|[^<]+/gi;
    return source.replace(tokens, (token, raw) => {
        if (/^<html\b/i.test(token)) return token.replace(/\s+lang=["'][^"']*["']/i, '')
            .replace(/^<html/i, '<html lang="' + locale + '"');
        // Leave room for gzip size variation in the versioned Chinese entry.
        // Drop just the reviewed CSS note, never inline scripts or CSS rules.
        if (locale === 'zh-CN' && file === 'index.html' && raw?.toLowerCase() === 'style') {
            return token.replace(/^[ \t]*\/\* 单一中文界面，不显示语言选择器 \*\/[ \t]*\r?\n/m, '');
        }
        if (locale === 'zh-CN' || token.startsWith('<!--')) return token;
        if (raw) return raw.toLowerCase() === 'style' ? token :
            token.replace(/^(<script\b[^>]*>)([\s\S]*?)(<\/script\s*>)$/i,
                (_, open, js, close) => open + translateScript(js, dict, file) + close);
        if (!token.startsWith('<')) return translate(token);
        return token.replace(/([\w-]+)(\s*=\s*)(["'])([\s\S]*?)\3/g, (whole, name, eq, q, text) => {
            if (!han.test(text)) return whole;
            if (!/^(?:placeholder|title|label|aria-label|alt|data-(?:label-[\w-]+|ai-prompt|disabled-hint|ready-hint|confirm|off|ready|learning|listening|awake|failed|retry|invalid))$/.test(name))
                throw new Error(file + ': unclassified attribute ' + name);
            return name + eq + q + translate(text) + q;
        });
    });
}

// Private palette entries reviewed across the device UI and both editor hosts.
// An exact value change, another definition or any textual use keeps the entry.
const optionalRootStyles = new Set([
    '--primary-darker:#003eb3', '--success-hover:#73d13d', '--warning-hover:#ffc53d', '--danger-hover:#ff7875',
    '--gray-8:#595959', '--gray-9:#434343', '--gray-10:#262626', '--gray-11:#1f1f1f',
    '--gray-12:#141414', '--gray-13:#000000', '--slate-900:#141414', '--space-10:40px',
    '--sidebar-grad-top:color-mix(in srgb,var(--bg-sidebar) 86%,var(--primary-hover) 14%)',
    '--sidebar-grad-bottom:color-mix(in srgb,var(--bg-sidebar) 90%,var(--primary-active) 10%)'
]);

function compactLocaleStyle(css, consumers) {
    // Restrict edits to simple, semicolon-terminated declarations at the start
    // of the first :root. Never parse strings, comments, URLs or nested rules.
    const prefix = /^:root\{((?:--[\w-]+:[^;{}"'\\]+;)+)/.exec(css);
    if (!prefix || css.includes('/*')) return css;
    const text = css + '\n' + consumers;
    // A computed name or unreviewed CSSOM access makes static lookup unsafe.
    // The existing dynamic screen keys are confined to the --sp- namespace.
    if (/getPropertyValue|styleSheets|cssRules|computedStyleMap|attributeStyleMap/.test(text) ||
        /\bvar\((?!\s*--[\w-]+\s*[,)])|--(?!sp-)[\w-]*(?:["'\x60]\s*\+|\$\{)|&#(?:0*45|x0*2d);/i.test(text) ||
        /\b(?:set|remove)Property\s*\(\s*(?!["'](?:--sp-|--dc-|--notification-|display["']))/.test(text)) return css;
    const keep = prefix[1].split(';').filter(declaration => {
        if (!optionalRootStyles.has(declaration)) return true;
        const name = declaration.split(':', 1)[0];
        return text.indexOf(name) !== text.lastIndexOf(name);
    });
    return ':root{' + keep.join(';') + css.slice(prefix[0].length);
}

function compileTree(root, locale) {
    if (!['zh-CN', 'en'].includes(locale)) throw new Error('Unsupported build locale');
    const dict = locale === 'en' ? catalogs() : {};
    const files = fs.readdirSync(root, { recursive: true });
    for (const file of files) {
        if (!/\.(html|js)$/.test(file)) continue;
        const full = path.join(root, file);
        const source = fs.readFileSync(full, 'utf8');
        const output = file.endsWith('.html') ? translateHtml(source, dict, file, locale) :
            locale === 'en' ? translateScript(source, dict, file) : source;
        if (output !== source) fs.writeFileSync(full, output);
    }
    // Both explicit languages use the same rule. The default build never
    // enters compileTree. Scan all published modules, including lazy screens.
    const main = path.join(root, 'css', 'main.css');
    if (fs.existsSync(main)) {
        const consumers = files.filter(file => /\.(?:html|css|m?js|svg|json)$/i.test(file) && path.join(root, file) !== main)
            .map(file => fs.readFileSync(path.join(root, file), 'utf8')).join('\n');
        const css = fs.readFileSync(main, 'utf8');
        const output = compactLocaleStyle(css, consumers);
        if (output !== css) fs.writeFileSync(main, output);
    }
}

module.exports = { compileTree, readCatalog, catalogs, translateScript, translateHtml, compactLocaleStyle };
