'use strict';

// Run under the workspace firmware lock, just like build-web-assets.js.
// node scripts/build-web-locales.js --env=esp32c3-F4R0 --out=artifacts/i18n/c3
const fs = require('node:fs');
const path = require('node:path');
const { execFileSync } = require('node:child_process');
const { createHash } = require('node:crypto');
const { resolveWebBuildContext, readWebResourceManifest } = require('./web-profile');
const root = path.resolve(__dirname, '..');
const sha = bytes => createHash('sha256').update(bytes).digest('hex');

function capture(www, context, locale) {
    const manifest = readWebResourceManifest(www);
    if (locale !== manifest.locale || manifest.environment !== context.environment ||
        manifest.capabilityFingerprint !== context.capabilityFingerprint) throw new Error('Locale build identity mismatch');
    const files = {};
    for (const name of fs.readdirSync(www, { recursive: true }).sort()) {
        const file = path.join(www, name);
        if (!fs.statSync(file).isFile()) continue;
        if (/\.(html|js|css)$|(?:^|[\\/])(?:locales?|i18n)(?:[\\/.-]|$)/i.test(name))
            throw new Error('Unexpected Web asset ' + name);
        const bytes = fs.readFileSync(file);
        files[name.split(path.sep).join('/')] = { bytes: bytes.length, sha256: sha(bytes) };
    }
    const html = require('node:zlib').gunzipSync(fs.readFileSync(path.join(www, 'index.html.gz'))).toString();
    const version = html.match(/__fastbeeAssetVersion\s*=\s*['"]([^'"]+)['"]/);
    if (!html.includes('lang="' + locale + '"') || !version) throw new Error('Missing language or version');
    return { version: version[1], files };
}

function buildLocales(environment, output) {
    const context = resolveWebBuildContext({ environment });
    if (!environment || environment !== context.environment || !output) throw new Error('Specify --env and --out');
    const out = path.resolve(root, output);
    if (!/^(artifacts|tmp)[\\/].+/.test(path.relative(root, out)) || fs.existsSync(out))
        throw new Error('Use a new output directory inside artifacts/ or tmp/');
    const parent = path.dirname(out);
    fs.mkdirSync(parent, { recursive: true });
    const realParent = fs.realpathSync(parent);
    if (!/^(artifacts|tmp)(?:[\\/]|$)/.test(path.relative(fs.realpathSync(root), realParent)))
        throw new Error('Output must stay inside the checkout');
    const stage = fs.mkdtempSync(path.join(parent, 'fastbee-locales-'));
    const result = path.join(stage, 'result');
    const receipt = { environment, capabilityFingerprint: context.capabilityFingerprint, node: process.version, builds: {} };
    try {
        for (const item of ['web-src', 'scripts', 'platformio.ini', 'package.json', 'data/www/assets/logo.png',
            'data/www/assets/favicon.ico', 'partitions/16MB.csv']) {
            fs.cpSync(path.join(root, item), path.join(stage, item), { recursive: true });
        }
        for (const locale of ['zh-CN', 'en']) {
            const code = 'require("./scripts/build-web-assets").runBuild({locale:process.argv[1]})' +
                '.catch(e=>{console.error(e);process.exitCode=1})';
            execFileSync(process.execPath, ['-e', code, locale, '--env=' + environment],
                { cwd: stage, stdio: 'inherit' });
            const www = path.join(stage, 'data/www');
            receipt.builds[locale] = capture(www, context, locale);
            fs.cpSync(www, path.join(result, locale, 'www'), { recursive: true });
        }
        const { 'zh-CN': zh, en } = receipt.builds;
        if (zh.version === en.version || JSON.stringify(Object.keys(zh.files)) !== JSON.stringify(Object.keys(en.files)))
            throw new Error('Locale version collision or resource set mismatch');
        fs.writeFileSync(path.join(result, 'receipt.json'), JSON.stringify(receipt, null, 2) + '\n');
        fs.renameSync(result, out);
    } finally {
        fs.rmSync(stage, { recursive: true, force: true, maxRetries: 3 });
    }
}

if (require.main === module) {
    const args = process.argv.slice(2);
    const get = prefix => args.find(arg => arg.startsWith(prefix))?.slice(prefix.length);
    if (args.length !== 2) throw new Error('Expected --env=<environment> --out=<new directory>');
    buildLocales(get('--env='), get('--out='));
}
module.exports = { buildLocales };
