'use strict';

const assert = require('assert');
const fs = require('fs');
const path = require('path');
const zlib = require('zlib');
const { gzipAsync } = require('@gfx/zopfli');
const { gzipWebAsset } = require('./web-gzip');

// Real generator inputs. Inject into the source template in memory, before minification.
// Do not depend on a previous build, the current clock, or a particular output directory.
const { minifyRuntimeJS } = require('./minify-js');
const sourceText = (name) => fs.readFileSync(path.join(__dirname, '..', 'web-src', name), 'utf8');
const swTemplate = sourceText('sw.js.template');
const indexTemplate = sourceText('index.html');
const urls = ['/', '/assets/logo.png', '/css/main.css', '/index.html',
    '/js/chunk-1-core.js', '/js/chunk-2-app.js', '/js/chunk-3-state.js'];
const versions = [
    'v20261228-0555-7cddca28', 'v20261228-0555-e2351451', 'v20261228-0555-f6dcfd7e',
    'v20261228-0556-4230d31f', 'v20261228-0557-e9c2d785', 'v20261228-0557-1cdafbd5',
    'v20270101-0000-7cddca28', 'v20270909-2359-00000000'
];

function worker(version) {
    const list = '[\n' + urls.map((url) => "    '" + url + "'").join(',\n') + '\n]';
    return minifyRuntimeJS(swTemplate.replace("'/*CACHE_VERSION*/'", "'" + version + "'")
        .replace('/*PRECACHE_URLS*/', list));
}

function page(locale, version) {
    return indexTemplate.replace('<html lang="zh-CN">', '<html lang="' + locale + '">')
        .replace(/window\.__fastbeeAssetVersion\s*=\s*'[^']*';/,
            "window.__fastbeeAssetVersion = '" + version.slice(1) + "';");
}

async function checkVersions(name, render, samples) {
    const lengths = [];
    let normalized;
    for (const version of samples) {
        const text = render(version);
        const token = name === 'sw.js' ? version : version.slice(1);
        assert.strictEqual(text.split(token).length, 2, name + ' fixture must contain one real version');
        const masked = text.replace(token, '<VERSION>');
        if (normalized === undefined) normalized = masked;
        assert.strictEqual(masked, normalized, 'only the version may change within one asset');
        const input = Buffer.from(text);
        const compressed = await gzipWebAsset(input, name, version);
        assert.deepStrictEqual(input, Buffer.from(text), 'must not replace the version in the input');
        assert.deepStrictEqual(zlib.gunzipSync(compressed), input, name + ' must retain the real version');
        assert.ok(compressed.length < input.length, 'versioned text should still compress');
        assert.strictEqual(compressed.readUInt32LE(compressed.length - 4), input.length, 'full gzip ISIZE');
        if (!lengths.length) {
            assert.deepStrictEqual(await gzipWebAsset(input, name, version), compressed, name + ' deterministic');
        }
        lengths.push(compressed.length);
    }
    assert.strictEqual(new Set(lengths).size, 1,
        name + ' gzip size changed with an equal-width version: ' + lengths.join(', '));
}

async function versionRegression() {
    // The original one-argument implementation ignores the extra arguments. The first
    // two cases then reproduce the real SW regression before any rejection tests run.
    await checkVersions('sw.js', worker, versions);
    await checkVersions('index.html', (v) => page('zh-CN', v), versions);
    await checkVersions('index.html', (v) => page('en', v), [versions[5], versions[6], versions[7]]);

    for (const [name, render] of [['sw.js', worker], ['index.html', (v) => page('zh-CN', v)]]) {
        const version = versions[0];
        const text = render(version);
        const token = name === 'sw.js' ? version : version.slice(1);
        const malformed = 'v20261228-0555-7cddca2g';
        for (const [source, claimed] of [
            [text, versions[1]], [text.replace(token, token.slice(0, -1) + 'g'), malformed],
            [text.replace(token, ''), version], [text + '\n' + text, version]
        ]) {
            await assert.rejects(() => gzipWebAsset(Buffer.from(source), name, claimed),
                name + ' must reject a missing, malformed, stale or ambiguous version');
        }
        const ordinary = Buffer.from('const message = "20261228-0555-7cddca28";');
        assert.deepStrictEqual(await gzipWebAsset(ordinary, name), await gzipWebAsset(ordinary),
            'missing manifest version must preserve the original compression path');
        assert.deepStrictEqual(await gzipWebAsset(text, 'js/modules/example.js', version),
            await gzipWebAsset(text), 'other assets must not opt into version handling');
    }
}

async function main() {
    await versionRegression();
    const fixtures = [
        Buffer.alloc(0),
        Buffer.from('x'),
        Buffer.from('<p>土壤湿度 --</p>\n<script>const url="https://host/fw.bin";</script>'),
        Buffer.from(Array.from({ length: 4096 }, (_, i) => (i * 37 + (i >> 3)) & 255)),
        fs.readFileSync(path.join(__dirname, '..', 'web-src', 'modules', 'runtime', 'screen-panel.js'))
    ];
    for (const input of fixtures) {
        const before = Buffer.from(input);
        const compressed = await gzipWebAsset(input);
        assert.deepStrictEqual(zlib.gunzipSync(compressed), input, 'gzip must decode byte-for-byte');
        assert.deepStrictEqual(input, before, 'compression must not mutate source bytes');
        assert.ok(compressed.length <= zlib.gzipSync(input, { level: 9 }).length,
            'optimized output must never exceed the previous level-9 gzip');
        for (const numiterations of [15, 60]) {
            const alternative = await gzipAsync(input, {numiterations});
            assert.ok(compressed.length <= alternative.length, 'missed Zopfli candidate ' + numiterations);
        }
        assert.deepStrictEqual(await gzipWebAsset(input), compressed, 'gzip output must be deterministic');
    }
    assert.deepStrictEqual(zlib.gunzipSync(await gzipWebAsset('温度 24.3℃')).toString(), '温度 24.3℃');
    console.log('Web gzip regression OK: lossless, deterministic, ordinary size bounds, stable versioned lengths');
}

main().catch((error) => { console.error(error); process.exitCode = 1; });
