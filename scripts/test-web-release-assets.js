'use strict';

const assert = require('assert');
const fs = require('fs');
const os = require('os');
const path = require('path');
const zlib = require('zlib');
const vm = require('vm');
const { minifyRuntimeJS } = require('./minify-js');
const { transformStaticAssetContent } = require('./build-web-modules');
const { verifyWebReleaseAssets } = require('./verify-web-release-assets');

const ROOT = path.resolve(__dirname, '..');
const platformioText = fs.readFileSync(path.join(ROOT, 'platformio.ini'), 'utf8');
const tempRoot = fs.mkdtempSync(path.join(os.tmpdir(), 'fastbee-web-release-'));

// Verify the two entry pages through the real writer, including the version
// hook used after minification and the globals shared by classic scripts.
const scripts = html => [...html.matchAll(/<script>([\s\S]*?)<\/script>/g)].map(match => match[1]);
for (const [name, count] of [['index.html', 4], ['setup.html', 1]]) {
    const source = fs.readFileSync(path.join(ROOT, 'web-src', name), 'utf8');
    const published = transformStaticAssetContent(name, source);
    const blocks = scripts(published);
    assert.strictEqual(blocks.length, count);
    assert.ok(blocks.join('').length < scripts(source).join('').length, name);
    blocks.forEach(code => new vm.Script(code));
    if (name === 'index.html') {
        const style = text => text.match(/<style>([\s\S]*?)<\/style>/)[1]
            .replace(/\/\*[\s\S]*?\*\//g, '').replace(/\s+/g, ' ').trim();
        assert.strictEqual(style(published), style(source), 'critical CSS must retain every declaration');
        const context = {window: {}, document: {currentScript: {nonce: 'fixture'}}};
        vm.runInNewContext(blocks[0].replace(/window\.__fastbeeAssetVersion\s*=\s*'[^']*';/,
            "window.__fastbeeAssetVersion = 'test-build';"), context);
        assert.strictEqual(context.window.__fastbeeResolveAssetUrl('/app.js'), '/app.js?v=test-build');
        assert.strictEqual(context.window.__fastbeeResolveAssetUrl('/a?b'), '/a?b&v=test-build');
        assert.strictEqual(context.fastbeeBootNonce, 'fixture');
        for (const key of ['QueueStaticAsset','FetchAssetBody','FetchBootScript','LoadImageAsset'])
            assert.strictEqual(typeof context.window['__fastbee' + key], 'function');
    }
}

// Compression must leave the worker's cache identity, precache URLs and
// registered lifecycle handlers intact. No browser network is involved here.
const worker = fs.readFileSync(path.join(ROOT, 'web-src/sw.js.template'), 'utf8')
    .replace('/*CACHE_VERSION*/', 'v-test')
    .replace('/*PRECACHE_URLS*/', '["/","/index.html"]');
for (const script of [worker, minifyRuntimeJS(worker)]) {
    const events = [];
    const context = {self: {addEventListener: name => events.push(name)}};
    const identity = vm.runInNewContext(script + '\n;JSON.stringify([CACHE_NAME,PRECACHE_URLS])', context);
    assert.deepStrictEqual(JSON.parse(identity), ['fastbee-static-v-test', ['/', '/index.html']]);
    assert.deepStrictEqual(events, ['install', 'activate', 'fetch']);
}

// Reusing an ID must read the current node, including after a fragment swap.
{
    const {compactDomLookups} = require('./web-dom-lookups');
    const calls = Array.from({length: 25}, (_, i) => 'document.getElementById("node-' + i + '")').join(',');
    const source = '"use strict";globalThis.lookup=()=>[' + calls + '];';
    const packed = compactDomLookups(source);
    assert.ok(packed.length < source.length);
    let version = 1;
    const context = vm.createContext({document:{getElementById(id) {
        assert.equal(this, context.document);
        return id + '-' + version;
    }}});
    vm.runInContext(packed, context);
    assert.equal(context.lookup()[0], 'node-0-1');
    version++;
    assert.equal(context.lookup()[24], 'node-24-2');
    vm.runInContext(packed, context);
    assert.equal(vm.runInContext('typeof $i', context), 'undefined');
    for (const skipped of [source + 'var other=1;', 'let $i;' + source,
        'globalThis.shadow=document=>[' + calls + '];', 'globalThis.text=' + JSON.stringify(calls) + ';'])
        assert.equal(compactDomLookups(skipped), skipped);
}

// Exercise published runtime semantics, not merely the minifier's byte count.
const runtimeFixture = [
    'globalThis.AppState = { publicAction: function publicAction(longParameter) {',
    '  const readableLocal = longParameter + 1;',
    '  return { publicValue: readableLocal, url: "https://host/a//b", marker: "/*keep*/",',
    '    literal: `value // ${readableLocal}`, regex: /a[\\/]b/.test("a/b"), name: publicAction.name };',
    '} };',
    'globalThis.answer = AppState["publicAction"](41);'
].join(String.fromCharCode(10));
const originalContext = {}, minifiedContext = {};
vm.runInNewContext(runtimeFixture, originalContext);
const runtimeMinified = minifyRuntimeJS(runtimeFixture);
vm.runInNewContext(runtimeMinified, minifiedContext);
assert.deepStrictEqual(JSON.parse(JSON.stringify(minifiedContext.answer)),
    JSON.parse(JSON.stringify(originalContext.answer)));
assert.strictEqual(minifiedContext.answer.name, 'publicAction');
assert.ok(runtimeMinified.includes('publicAction') && runtimeMinified.includes('publicValue'));
assert.ok(!runtimeMinified.includes('readableLocal'), 'Local bindings should be reduced');
assert.strictEqual(minifyRuntimeJS(runtimeFixture), runtimeMinified, 'Publish output must be deterministic');
// Boot-only private state must be usable across separately emitted chunks.
// Public action names, wire keys and version strings must be unchanged.
{
    const context = vm.createContext({});
    const chunks = [
        'globalThis.loader = {_moduleLoadingCount: 1, getStatus() {return {count:this._moduleLoadingCount};}};',
        'loader._moduleLoadingCount++; globalThis.status = loader.getStatus();'
    ].map(source => minifyRuntimeJS(source, true));
    const key = require('./web-private-properties').MAPPING._moduleLoadingCount;
    assert.ok(key && chunks.every(code => code.includes(key) && !code.includes('_moduleLoadingCount')));
    chunks.forEach(code => vm.runInContext(code, context));
    assert.strictEqual(context.status.count, 2);
    const marker = "window.__fastbeeAssetVersion = '20261227-2042-0afe3287';";
    vm.runInNewContext(minifyRuntimeJS(marker, true), {window: context});
    assert.strictEqual(context.__fastbeeAssetVersion, '20261227-2042-0afe3287');
}
assert.throws(() => minifyRuntimeJS('function broken('), { name: 'SyntaxError' },
    'Malformed source must fail the build instead of publishing a partial script');

// Core chunks execute as separate classic scripts, sharing top-level lexical
// bindings and public properties. Local renaming must not break that boundary.
const chunkFixtures = [
    'const chunkSharedConfig = { publicLimit: 2 }; var chunkSharedState = { calls: 0 };' +
        'function chunkPublicAction(readableArgument) { const readableLocal = readableArgument + chunkSharedConfig.publicLimit;' +
        ' chunkSharedState.calls++; return readableLocal; }',
    'const chunkPublicApi = { invoke: chunkPublicAction };' +
        'globalThis.chunkListener = function stableListenerName(eventValue) { return chunkPublicApi.invoke(eventValue); };',
    'globalThis.chunkResult = { value: chunkListener(40), count: chunkSharedState.calls,' +
        ' name: chunkPublicAction.name, listenerName: chunkListener.name,' +
        ' sameReference: chunkPublicApi.invoke === chunkPublicAction };'
];
const originalChunks = vm.createContext({}), publishedChunks = vm.createContext({});
for (const source of chunkFixtures) {
    vm.runInContext(source, originalChunks);
    vm.runInContext(minifyRuntimeJS(source, true), publishedChunks);
}
assert.deepStrictEqual(JSON.parse(JSON.stringify(publishedChunks.chunkResult)),
    JSON.parse(JSON.stringify(originalChunks.chunkResult)));
assert.deepStrictEqual(JSON.parse(JSON.stringify(publishedChunks.chunkResult)),
    { value: 42, count: 1, name: 'chunkPublicAction', listenerName: 'stableListenerName', sameReference: true });
const pressureFixture = '(function(){const WEB_PROFILE_REQUEST_LIMITS=Object.freeze({maxConcurrent:1,maxWeight:1});' +
    'if(false){globalThis.deadBranch="not-in-boot"}globalThis.pressure=WEB_PROFILE_REQUEST_LIMITS;})();';
const pressureMinified = minifyRuntimeJS(pressureFixture, true);
assert.ok(pressureMinified.includes('WEB_PROFILE_REQUEST_LIMITS=Object.freeze({maxConcurrent:1,maxWeight:1})'),
    'Target-specific pressure constants must remain inspectable by the release verifier');
assert.ok(!pressureMinified.includes('not-in-boot'), 'The profile marker must not disable core compression');
const pressureContext = {};
vm.runInNewContext(pressureMinified, pressureContext);
assert.deepStrictEqual(JSON.parse(JSON.stringify(pressureContext.pressure)), {maxConcurrent:1,maxWeight:1});

// Compression must preserve observable reads, short-circuit guards and the
// order of callbacks; control/configuration code relies on all three.
const effectsFixture = `(function(){
    const calls=[];
    const source={get value(){calls.push('read');return -0;}};
    function read(){return source.value;}
    function rejected(){calls.push('unexpected');throw new Error('must not run');}
    const absent=null;
    const skipped=absent && rejected();
    const first=read(), second=read();
    const zero=Object.is(first,-0) && Object.is(second,-0);
    const fallback=(0 ?? rejected());
    try { (()=>{calls.push('throw');throw new Error('kept');})(); }
    catch(error){calls.push(error.message);}
    finally{calls.push('finally');}
    globalThis.effects={calls,skipped,zero,fallback};
})();`;
const originalEffects={}, publishedEffects={};
vm.runInNewContext(effectsFixture, originalEffects);
vm.runInNewContext(minifyRuntimeJS(effectsFixture), publishedEffects);
assert.deepStrictEqual(JSON.parse(JSON.stringify(publishedEffects.effects)),
    JSON.parse(JSON.stringify(originalEffects.effects)));

function writeFixture(environment, maxConcurrent, maxWeight) {
    const wwwDir = path.join(tempRoot, environment, 'www');
    fs.mkdirSync(path.join(wwwDir, 'js'), { recursive: true });
    fs.writeFileSync(path.join(wwwDir, 'web-resource-manifest.json'), JSON.stringify({
        environment,
        requestGovernor: { maxConcurrent, maxWeight, maxHeavy: 1 }
    }));
    const source = `const WEB_PROFILE_REQUEST_LIMITS = Object.freeze({\n` +
        `  maxConcurrent: ${maxConcurrent},\n  maxWeight: ${maxWeight}\n});\n`;
    fs.writeFileSync(path.join(wwwDir, 'js', 'chunk-1-core.js.gz'), zlib.gzipSync(source));
    fs.mkdirSync(path.join(wwwDir, 'assets'), { recursive: true });
    ['logo.png', 'favicon.ico'].forEach((name) => {
        fs.copyFileSync(path.join(ROOT, 'data', 'www', 'assets', name), path.join(wwwDir, 'assets', name));
    });
    fs.writeFileSync(path.join(wwwDir, 'index.html.gz'), zlib.gzipSync(
        '<link rel="icon" href="/assets/favicon.ico"><img src="/assets/logo.png?v=fixture">' +
        '<img data-lazy-src="/assets/logo.png">'
    ));
    return wwwDir;
}

try {
    const classic = writeFixture('esp32-F4R0', 1, 1);
    const c3 = writeFixture('esp32c3-F4R0', 1, 1);
    const s3 = writeFixture('esp32s3-F16R8', 2, 2);

    const classicResult = verifyWebReleaseAssets(classic, 'esp32-F4R0', { platformioText });
    const c3Result = verifyWebReleaseAssets(c3, 'esp32c3-F4R0', { platformioText });
    const s3Result = verifyWebReleaseAssets(s3, 'esp32s3-F16R8', { platformioText });
    assert.deepStrictEqual(classicResult.requestGovernor, {
        maxConcurrent: 1, maxWeight: 1, memoryProfile: 'internal-dram'
    });
    assert.deepStrictEqual(c3Result.requestGovernor, {
        maxConcurrent: 1, maxWeight: 1, memoryProfile: 'internal-dram'
    });
    assert.deepStrictEqual(s3Result.requestGovernor, {
        maxConcurrent: 2, maxWeight: 2, memoryProfile: 'psram'
    });
    assert.notStrictEqual(classicResult.treeSha256, s3Result.treeSha256,
        'PSRAM and no-PSRAM Web archives must not collapse to one tree');
    assert.deepStrictEqual(c3Result.htmlAssetReferences, ['assets/favicon.ico', 'assets/logo.png']);

    fs.unlinkSync(path.join(c3, 'assets', 'logo.png'));
    assert.throws(
        () => verifyWebReleaseAssets(c3, 'esp32c3-F4R0', { platformioText }),
        /references missing assets\/logo\.png/,
        'A snapshot which omits tracked data/www/assets must fail before deployment'
    );
    fs.copyFileSync(path.join(ROOT, 'data', 'www', 'assets', 'logo.png'), path.join(c3, 'assets', 'logo.png'));
    fs.unlinkSync(path.join(c3, 'assets', 'favicon.ico'));
    assert.throws(
        () => verifyWebReleaseAssets(c3, 'esp32c3-F4R0', { platformioText }),
        /references missing assets\/favicon\.ico/
    );
    fs.copyFileSync(path.join(ROOT, 'data', 'www', 'assets', 'favicon.ico'), path.join(c3, 'assets', 'favicon.ico'));
    fs.writeFileSync(path.join(c3, 'pages-lazy.html'), '<img data-lazy-src="/assets/lazy-only.png">');
    assert.throws(
        () => verifyWebReleaseAssets(c3, 'esp32c3-F4R0', { platformioText }),
        /references missing assets\/lazy-only\.png/,
        'Uncompressed pages and lazy references must also be covered'
    );
    fs.unlinkSync(path.join(c3, 'pages-lazy.html'));
    assert.strictEqual(verifyWebReleaseAssets(c3, 'esp32c3-F4R0', { platformioText }).treeSha256,
        c3Result.treeSha256, 'Restoring the exact assets must restore the archive digest');

    assert.throws(
        () => verifyWebReleaseAssets(classic, 'esp32s3-F16R8', { platformioText }),
        /manifest belongs to esp32-F4R0/
    );
    const invalid = writeFixture('esp32s3-F16R8-invalid', 1, 1);
    const invalidManifest = JSON.parse(fs.readFileSync(path.join(invalid, 'web-resource-manifest.json'), 'utf8'));
    invalidManifest.environment = 'esp32s3-F16R8';
    fs.writeFileSync(path.join(invalid, 'web-resource-manifest.json'), JSON.stringify(invalidManifest));
    assert.throws(
        () => verifyWebReleaseAssets(invalid, 'esp32s3-F16R8', { platformioText }),
        /manifest Request Governor is 1\/1, expected 2\/2/
    );
} finally {
    fs.rmSync(tempRoot, { recursive: true, force: true });
}

console.log('Web release archive contract OK: target profiles and HTML asset references verified');
