'use strict';

const assert = require('assert');
const fs = require('fs');
const path = require('path');
const { auditRepository, validateManifest } = require('./audit-repository-retention');

const REMOVED_LEGACY_SCRIPTS = Object.freeze([
    'scripts/web-test-lightweight.js',
    'scripts/web-browser-test.ps1',
    'scripts/web-browser-test.js',
    'scripts/web-access-check.js',
    'scripts/check-api-health.ps1',
    'scripts/net-check.ps1',
    'scripts/net-discovery.ps1',
    'scripts/serial_capture.py',
    'scripts/serial_monitor.py',
    'scripts/test-esp32c3.ps1',
    'scripts/compare-test-timing.js',
    'scripts/test-boot-script-transport.cjs',
    'scripts/test-device-login-stack.mjs',
    'scripts/test-panel-history-device.mjs',
    'scripts/audit-mdns-observation.py',
    'scripts/recommend-env.ps1',
    'scripts/test-motor-travel-settings-browser.cjs'
]);

const REMOVED_UNUSED_ASSETS = Object.freeze([
    'test/browser/artifacts/screen-panel',
    'images/case-device-modbus.png',
    'images/device.png',
    'images/device_01.png',
    'images/device_02.png',
    'images/device_03.png',
    'images/device_04.png',
    'images/device_05.png',
    'images/device_06.png',
    'images/device_07.png',
    'images/device_08.png',
    'images/device_09.png',
    'images/device_10.png',
    'images/device_11.png',
    'images/device_12.png',
    'images/qq.jpg'
]);

function checkOutputInventory(status, files) {
    const issues = [];
    validateManifest({ schemaVersion: 1, entries: [{
        path: 'dist', owner: 'release-engineering', classification: 'generated-release',
        status, tracked: false
    }] }, files, issues, path.join(__dirname, 'absent-checkout'));
    return issues;
}

assert.deepStrictEqual(checkOutputInventory('retain-generated', ['dist-tools/build.js']), []);
assert.deepStrictEqual(checkOutputInventory('retain', []), ['dist: manifest target is missing']);
assert.deepStrictEqual(checkOutputInventory('retain-generated', ['dist/firmware/app.bin']),
    ['dist: tracked=false does not match Git inventory (true)']);

const report = auditRepository();

assert.deepStrictEqual(report.issues, [], 'repository retention manifest must match the live inventory');
assert(report.references['docs/driver-reliability/purchase.xlsx'].includes('docs/driver-reliability/purchase.md'),
    'the test bench budget must be linked from the purchasing guide');
assert.strictEqual(report.images.length, 8, 'all tracked and committable repository images must be audited');
assert(report.references['docs/examples/pending/jc1060p470c/dawn.png'].includes('docs/examples/pending/jc1060p470c/README.md'),
    'the JC7 source wallpaper must remain linked from its example');
assert.deepStrictEqual(report.duplicates, [], 'duplicate image assets must be removed after quarantine');
for (const image of ['images/screen-desktop-1024.png', 'images/screen-lake-480.png']) {
    assert(report.references[image].includes('README.md'), image + ' must retain its README consumer');
}
assert.deepStrictEqual(report.unreferenced, [], 'no unreferenced image assets may remain');
assert.deepStrictEqual(report.invalidScripts, [],
    'no invalid JavaScript may remain after the legacy script quarantine removal');

const manifest = JSON.parse(fs.readFileSync(
    path.join(__dirname, '..', 'docs', 'repository-retention-manifest.json'), 'utf8'));
// A local copy may exist. It must still fail the audit if force-added to Git.
const demoPath = 'pelican-ride.html';
const ignoreRules = fs.readFileSync(path.join(__dirname, '..', '.gitignore'), 'utf8').split(/\r?\n/);
assert(ignoreRules.includes('/' + demoPath), 'only the root copy of the retired demo should be ignored');
const demo = manifest.entries.find((entry) => entry.path === demoPath);
assert(demo && demo.status === 'removed' && demo.tracked === false);
const demoIssues = [];
validateManifest({ schemaVersion: 1, entries: [demo] }, [demoPath], demoIssues);
assert.deepStrictEqual(demoIssues, [`${demoPath}: tracked=false does not match Git inventory (true)`]);

const removedEntries = new Set(
    manifest.entries.filter((entry) => entry.status === 'removed').map((entry) => entry.path));
[...REMOVED_LEGACY_SCRIPTS, ...REMOVED_UNUSED_ASSETS].forEach((asset) => {
    assert(removedEntries.has(asset), `${asset} must be registered as removed in the retention manifest`);
    assert(!fs.existsSync(path.join(__dirname, '..', asset)),
        `${asset} must be deleted from the working tree`);
});

console.log('Repository retention audit contract OK');
