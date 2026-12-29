'use strict';

// The connector is shared verbatim with the desktop assistant. Only rewrite
// these two function bodies in the device build, retaining signatures, exports
// and the cancellation hooks used during logout and page transitions.
function withoutConnectorVoice(source) {
    const ast = require('acorn').parse(source, {ecmaVersion: 'latest'});
    const body = ast.body[0]?.expression?.callee?.body?.body;
    const functions = body?.filter(node => node.type === 'FunctionDeclaration' &&
        ['canStartVoiceTrial', 'startVoiceTrial'].includes(node.id.name));
    const [can, start] = functions || [];
    if (ast.body.length !== 1 || functions?.length !== 2 ||
        can.id.name !== 'canStartVoiceTrial' || can.async || can.params.length !== 1 ||
        start.id.name !== 'startVoiceTrial' || !start.async || start.params.length !== 4 ||
        !source.slice(start.body.start, start.body.end).includes('/connector/v1/voice/authorize'))
        throw new Error('Unexpected MCP voice connector functions');
    const result = source.slice(0, can.body.start) + '{ return false; }' +
        source.slice(can.body.end, start.body.start) + '{ return false; }' + source.slice(start.body.end);
    if (/\/api\/features\/voice|\/connector\/v1\/voice\//.test(result))
        throw new Error('Unexpected MCP voice endpoint outside authorization');
    return result;
}

function selectVoiceSource(fileName, source, enabled) {
    if (typeof enabled !== 'boolean') throw new Error('Expected compiled voiceChat boolean');
    if (fileName === 'ai-mcp-connector.js') return enabled ? source : withoutConnectorVoice(source);
    const html = fileName === 'pages/fragments/device-mcp.html';
    if (!html && fileName !== 'device-mcp.js') throw new Error('Unknown MCP voice source: ' + fileName);
    const section = html
        ? /^ *<!-- mcp-voice:start -->\r?\n([\s\S]*?)^ *<!-- mcp-voice:end -->\r?\n/gm
        : /^ *\/\* mcp-voice:start \*\/\r?\n([\s\S]*?)^ *\/\* mcp-voice:end \*\/\r?\n/gm;
    const count = html ? 1 : 12;
    if (source.match(section)?.length !== count || source.split('mcp-voice:').length !== count * 2 + 1)
        throw new Error('Invalid MCP voice markers in ' + fileName);
    return source.replace(section, enabled ? '$1' : '');
}

module.exports = {selectVoiceSource};
