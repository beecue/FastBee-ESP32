'use strict';

const {parse} = require('acorn');

// A block local to the published classic script avoids a new boot dependency
// and can be loaded again without leaking a binding to another lazy module.
function compactDomLookups(source) {
    if (source.split('document.getElementById(').length <= 20 || source.includes('$i')) return source;
    const tree = parse(source, {ecmaVersion: 'latest'});
    const start = tree.body.findIndex(node => node.type === 'ExpressionStatement' && !node.directive);
    if (start < 0 || tree.body.slice(start).some(n => n.type !== 'ExpressionStatement')) return source;
    const offset = tree.body[start].start;
    const edits = [];
    let unsafe = false;
    function visit(node, parent) {
        if (!node || typeof node !== 'object') return;
        if (node.type === 'Identifier' && (node.name === '$i' ||
            (node.name === 'document' && !(parent?.type === 'MemberExpression' && parent.object === node)))) {
            unsafe = true;
        }
        if (node.type === 'CallExpression' && node.start >= offset && !node.optional &&
            node.arguments.length === 1 && node.arguments[0].type !== 'SpreadElement' &&
            source.slice(node.callee.start, node.callee.end) === 'document.getElementById') {
            edits.push(node.callee);
        }
        for (const value of Object.values(node)) {
            if (Array.isArray(value)) value.forEach(child => visit(child, node));
            else if (value && typeof value.type === 'string') visit(value, node);
        }
    }
    visit(tree);
    if (unsafe || edits.length < 20) return source;
    const parts = [source.slice(0, offset), '{const $i=id=>document.getElementById(id);'];
    let cursor = offset;
    for (const edit of edits) {
        parts.push(source.slice(cursor, edit.start), '$i');
        cursor = edit.end;
    }
    return parts.join('') + source.slice(cursor) + '}';
}

module.exports = {compactDomLookups};
