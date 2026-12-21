'use strict';

// Only these static fragments have been reviewed for comment-node independence.
// Source pages stay intact. The publisher can also omit indentation in
// whitespace-only gaps between tags, preserving line breaks and inline spacing.
const REVIEWED_FRAGMENTS = new Set([
    'pages/dashboard.html', 'pages/fullscreen.html', 'pages/fragments/device-mcp.html',
    'pages/modals.html', 'pages/network.html', 'pages/admin.html',
    'pages/features.html', 'pages/peripheral.html', 'pages/peripheral-modals.html', 'pages/protocol.html',
    'pages/rule-script.html', 'pages/fragments/device-ota.html',
    'pages/device.html', 'pages/fragments/protocol-mqtt.html',
    'pages/fragments/protocol-modbus-rtu.html'
]);

function stripReviewedHtmlComments(relativePath, source, compactIndent = false) {
    if (!REVIEWED_FRAGMENTS.has(relativePath.replace(/\\/g, '/'))) return source;
    const compact = compactIndent && !/<(?:pre|listing)\b|white-space\s*:\s*(?:pre|break-spaces)/i.test(source);
    const removals = [];
    let index = 0;
    while (index < source.length) {
        const start = source.indexOf('<', index);
        if (start < 0) break;
        if (compact && index && source[index - 1] === '>' && /^([\t ]*\r?\n)+[\t ]+$/.test(source.slice(index, start))) {
            // Only the final, horizontal indent. No tag contents, values or
            // non-whitespace text nodes are rewritten.
            removals.push([source.lastIndexOf('\n', start) + 1, start]);
        }
        if (source.startsWith('<!--', start)) {
            const end = source.indexOf('-->', start + 4);
            // Malformed or directive comments require a fresh review.
            if (end < 0) return source;
            const body = source.slice(start + 4, end).trim();
            if (!/^(?:[\[!#/@$]|ko(?:\s|$))/i.test(body)) removals.push([start, end + 3]);
            index = end + 3;
            continue;
        }
        // Do not reason about raw text, foreign markup or declarations here.
        // If a future edit introduces one, keep the complete fragment unchanged.
        if (/^<(?:script|style|title|xmp|iframe|noembed|noframes|plaintext|svg|math)\b/i.test(source.slice(start)) ||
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
        }
        if (end === source.length) return source;
        index = end + 1;
        // Device and MQTT use empty textarea controls. Never scan their contents.
        if (/^<textarea\b/i.test(source.slice(start))) {
            if (!/^<\/textarea>/i.test(source.slice(index))) return source;
            index += '</textarea>'.length;
        }
    }
    let result = '', cursor = 0;
    for (const [start, end] of removals) { result += source.slice(cursor, start); cursor = end; }
    return result + source.slice(cursor);
}

module.exports = {stripReviewedHtmlComments};
