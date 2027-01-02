'use strict';

// Only these static fragments have been reviewed for comment-node independence.
// Source pages stay intact. The publisher can also omit indentation in
// whitespace-only gaps between tags, retaining a line break and inline spacing.
const REVIEWED_FRAGMENTS = new Set([
    'pages/dashboard.html', 'pages/fullscreen.html', 'pages/fragments/device-mcp.html',
    'pages/modals.html', 'pages/network.html', 'pages/admin.html',
    'pages/features.html', 'pages/peripheral.html', 'pages/peripheral-modals.html', 'pages/protocol.html',
    'pages/rule-script.html', 'pages/fragments/device-ota.html',
    'pages/device.html', 'pages/fragments/protocol-mqtt.html',
    'pages/fragments/protocol-modbus-rtu.html', 'index.html', 'setup.html',
    '404.html', 'pages/logs.html', 'pages/fragments/peripheral-io.html'
]);

function stripReviewedHtmlComments(relativePath, source, compactIndent = false) {
    const name = relativePath.replace(/\\/g, '/');
    if (!REVIEWED_FRAGMENTS.has(name)) return source;
    const dashboard = name === 'pages/dashboard.html' || name === 'pages/fullscreen.html';
    const entryPage = ['index.html', 'setup.html', '404.html'].includes(name);
    const plainPre = ['pages/logs.html', 'pages/fragments/peripheral-io.html'].includes(name);
    const compact = compactIndent && !/<listing\b|white-space\s*:\s*(?:pre|break-spaces)/i.test(source) &&
        (plainPre || !/<pre\b/i.test(source));
    const removals = [];
    let index = 0, previousTag = -1;
    while (index < source.length) {
        const start = source.indexOf('<', index);
        if (start < 0) break;
        if (source.startsWith('<!--', start)) {
            const end = source.indexOf('-->', start + 4);
            // Malformed or directive comments require a fresh review.
            if (end < 0) return source;
            const body = source.slice(start + 4, end).trim();
            if (!/^(?:[\[!#/@$]|ko(?:\s|$))/i.test(body)) removals.push([start, end + 3]);
            // This static end marker survives trimming the Ethernet and cellular panels.
            else if (name === 'pages/network.html' && body === '/wifi-panel') previousTag = end + 3;
            else previousTag = -1;
            index = end + 3;
            continue;
        }
        if (compact && previousTag >= 0) {
            // Adjacent removed comments can leave multiple blank lines.
            const gap = source.slice(previousTag, start).replace(/<!--[\s\S]*?-->/g, '');
            if (gap.includes('\n') && !/[^\t \r\n]/.test(gap)) {
                while (removals.length && removals.at(-1)[0] >= previousTag) removals.pop();
                removals.push([previousTag, start, '\n']);
            }
        }
        previousTag = -1;
        if (entryPage) {
            // Inline scripts and critical CSS are published by their own writers.
            const entry = source.slice(start).match(/^<!DOCTYPE html>|^<(script|style|title|noscript)>[\s\S]*?<\/\1>/i);
            if (entry) {
                index = start + entry[0].length;
                previousTag = index;
                continue;
            }
        }
        // The two reviewed dashboards contain single-line outline icons. Pass
        // them and the standalone header/loader through byte-for-byte. A new
        // shape, nested markup or inline script still triggers the bailout below.
        if (dashboard) {
            const literal = source.slice(start).match(/^<svg [^<>\r\n]+>(?:<(?:path|ellipse|rect|circle|polyline) [^<>\r\n]+\/>)+<\/svg>/)
                || (name === 'pages/fullscreen.html' && source.slice(start).match(
                    /^(?:<!DOCTYPE html>|<title>[^<>]*<\/title>|<script src="\.\.\/js\/modules\/dashboard-fullscreen\.js"><\/script>)/));
            if (literal) {
                index = start + literal[0].length;
                previousTag = index;
                continue;
            }
        }
        // Do not reason about raw text, foreign markup or declarations here.
        // If a future edit introduces one, keep the complete fragment unchanged.
        if (/^<(?:script|style|title|xmp|iframe|noembed|noframes|noscript|plaintext|svg|math)\b/i.test(source.slice(start)) ||
            source.startsWith('<!', start) || source.startsWith('<?', start)) return source;
        if (!/^<\/?[a-z][\w:-]*(?:\s|\/?\s*>)/i.test(source.slice(start))) {
            index = start + 1;
            continue;
        }
        // Consume a complete tag without interpreting comment-like attribute
        // values, including quoted values containing > or either quote style.
        let quote = '', end = start + 1;
        for (; end < source.length; end += 1) {
            const character = source[end];
            if (quote) { if (character === quote) quote = ''; }
            else if (character === '"' || character === "'") quote = character;
            else if (character === '>') break;
            // Use a single separator outside quoted attributes only.
            else if (compact && character === '\n') {
                const newline = source[end - 1] === '\r' ? end - 1 : end;
                while (source[end + 1] === ' ' || source[end + 1] === '\t') end++;
                removals.push([newline, end + 1, ' ']);
            }
        }
        if (end === source.length) return source;
        index = end + 1;
        // Device and MQTT use empty textarea controls. Never scan their contents.
        if (/^<textarea\b/i.test(source.slice(start))) {
            if (!/^<\/textarea>/i.test(source.slice(index))) return source;
            index += '</textarea>'.length;
        }
        if (plainPre && /^<pre\b/i.test(source.slice(start))) {
            const literal = source.slice(index).match(/^[^<]*<\/pre>/i);
            if (!literal) return source;
            index += literal[0].length;
        }
        previousTag = index;
    }
    let result = '', cursor = 0;
    for (const [start, end, replacement = ''] of removals) {
        result += source.slice(cursor, start) + replacement;
        cursor = end;
    }
    return result + source.slice(cursor);
}

module.exports = {stripReviewedHtmlComments};
