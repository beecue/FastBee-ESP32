'use strict';

// Exercise the FIM validator with generated sparse firmware images so CI does
// not silently pass just because the external documentation repository is
// unavailable. The files have the real logical flash sizes but consume almost
// no physical disk space on filesystems that support sparse files.
const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawnSync } = require('child_process');
const assert = require('node:assert/strict');
const { identity, targets, official, environmentFor } = require('./lib/firmware-identity');

assert.equal(official.length, 10);
assert.ok(identity('esp32s3-F4R0').known && !identity('esp32s3-F4R0').approved);
assert.throws(() => environmentFor('esp32s3', 4, 0));
for (const candidate of ['esp32s3-F4R0-ros', 'esp32s3-F4R2-ros']) {
    assert.throws(() => identity(candidate));
}
assert.equal(targets.length, 12);
assert.equal(new Set(targets).size, 12);
assert.equal(new Set(targets.map(env => identity(env).chip)).size, 5);
for (const target of targets) {
    const id = identity(target);
    assert.equal(environmentFor(id.chip, id.flashMb, id.psramMb), target);
    assert.equal(id.approved, official.includes(target));
}
const osptek = identity('esp32s3-F16R8', 'osptek-touch-lcd-4-pro');
assert.deepEqual(identity('esp32s3-F16R8-osptek4pro'), osptek);
assert.equal(osptek.imageId, 'esp32s3-F16R8/osptek4pro');
assert.equal(osptek.approved, false);
assert.throws(() => identity('esp32s3-F16R8-osptek4pro', 'screen'));
assert.throws(() => identity('esp32s3-F16R8', ''));
assert.throws(() => identity('esp32p4-F16R32', 'waveshare-p4-touch-7b'));
assert.throws(() => environmentFor('esp32p4', 8, 32));
assert.throws(() => environmentFor('esp32p4', '16', 32));
assert.equal(identity('esp32p4-F16R32', 'hiwonder-p4c5-cam').approved, false);
const kits = ['waveshare-p4-touch-7b', 'waveshare-p4-touch-7b-c'].map(key => identity('esp32p4-F32R32', key));
assert.notEqual(kits[0].imageId, kits[1].imageId);
assert.ok(kits.every(id => id.known && !id.approved));

const boardImages = new Set(['screen', 'rgb-xip40-v12', 'osptek4pro'].map(suffix => {
    const id = identity('esp32s3-F16R8-' + suffix);
    assert.equal(id.env, 'esp32s3-F16R8');
    assert.equal(id.approved, false);
    return id.imageId;
}));
assert.equal(boardImages.size, 3);
for (const env of ['esp32p4-F16R32', 'esp32p4-F32R32', 'esp32s3-F8R4']) {
    assert.equal(identity(env).approved, false);
}
assert.equal(identity('esp32p4-F32R32').flashMb, 32);
assert.throws(() => identity('esp32s3-F16R8-unknown'));

const ROOT = path.resolve(__dirname, '..');
const VALIDATOR = path.join(__dirname, 'validate-fim-manifest.js');
const ENVIRONMENTS = [
    'esp32-F4R0',
    'esp32-F8R0',
    'esp32-F8R8',
    'esp32c3-F4R0',
    'esp32c6-F4R0',
    'esp32c6-F8R0',
    'esp32s3-F8R0',
    'esp32s3-F8R8',
    'esp32s3-F16R0',
    'esp32s3-F16R8'
];

function runValidator(fimDir) {
    return spawnSync(process.execPath, [VALIDATOR, `--fim-dir=${fimDir}`, '--require'], {
        cwd: ROOT,
        encoding: 'utf8'
    });
}

const tempRoot = fs.mkdtempSync(path.join(os.tmpdir(), 'fastbee-fim-validator-'));
try {
    const entries = ENVIRONMENTS.map((environment) => {
        const match = environment.match(/-F(4|8|16)R(?:0|8)$/);
        if (!match) throw new Error(`Invalid test environment: ${environment}`);
        const flashMb = Number(match[1]);
        const fileName = `fastbee-${environment}.bin`;
        fs.closeSync(fs.openSync(path.join(tempRoot, fileName), 'w'));
        fs.truncateSync(path.join(tempRoot, fileName), flashMb * 1024 * 1024);
        return { env: environment, name: environment, path: fileName, flashMb };
    });
    fs.writeFileSync(
        path.join(tempRoot, 'manifest.json'),
        `${JSON.stringify({ environments: entries }, null, 2)}\n`,
        'utf8'
    );

    const valid = runValidator(tempRoot);
    if (valid.status !== 0) {
        throw new Error(`valid online-flasher manifest was rejected:\n${valid.stdout}${valid.stderr}`);
    }

    const online = entries.map(entry => ({ ...entry, role: 'merged', address: '0x0',
        variant: entry.env.split('-')[0], psramMb: Number(entry.env.split('R')[1]) }));
    fs.writeFileSync(path.join(tempRoot, 'manifest.json'), JSON.stringify({ files: online }));
    assert.equal(runValidator(tempRoot).status, 0);
    for (const change of [
        files => files.push(files[0]),
        files => { files[0].psramMb = 4; },
        files => { files[0].sha256 = '0'.repeat(64); },
        files => { files[0].variant = 'esp32p4'; },
        files => { files[0].path = files[3].path; },
        files => { files[0].role = 'app'; },
        files => { files[0].address = '0x10000'; }
    ]) {
        const files = structuredClone(online);
        change(files);
        fs.writeFileSync(path.join(tempRoot, 'manifest.json'), JSON.stringify({ files }));
        if (runValidator(tempRoot).status === 0) throw new Error('Accepted invalid manifest ' + change);
    }
    const releaseEntries = entries.map((entry) => ({
        environment: entry.env,
        releaseFile: entry.path,
        flashMB: entry.flashMb,
        files: { 'factory-with-fs.bin': entry.path },
        sizes: { [entry.path]: entry.flashMb * 1024 * 1024 }
    }));
    fs.writeFileSync(
        path.join(tempRoot, 'manifest.json'),
        `${JSON.stringify({ environments: releaseEntries }, null, 2)}\n`,
        'utf8'
    );
    const validRelease = runValidator(tempRoot);
    if (validRelease.status !== 0) {
        throw new Error(`valid release manifest was rejected:\n${validRelease.stdout}${validRelease.stderr}`);
    }

    const firstImage = path.join(tempRoot, entries[0].path);
    fs.truncateSync(firstImage, entries[0].flashMb * 1024 * 1024 - 1);
    const invalidSize = runValidator(tempRoot);
    if (invalidSize.status === 0 || !`${invalidSize.stdout}${invalidSize.stderr}`.includes('size')) {
        throw new Error('wrong-size firmware image was not rejected with a size error');
    }

    const missingInput = runValidator(path.join(tempRoot, 'missing'));
    if (missingInput.status === 0 || !`${missingInput.stdout}${missingInput.stderr}`.includes('not found')) {
        throw new Error('required missing FIM directory was not rejected');
    }

    console.log('FIM manifest validator contract OK: flasher/release schemas, wrong-size, and missing-input cases covered');
} finally {
    const resolvedTemp = path.resolve(tempRoot);
    const resolvedOsTemp = path.resolve(os.tmpdir());
    if (resolvedTemp.startsWith(`${resolvedOsTemp}${path.sep}`)) {
        fs.rmSync(resolvedTemp, { recursive: true, force: true });
    }
}
