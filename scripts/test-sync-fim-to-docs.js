'use strict';

// Contract test for scripts/sync-fim-to-docs.js. Uses generated sparse firmware
// images and an isolated fake FastBee-doc fim directory so the sync logic is
// exercised without touching either real repository.
const assert = require('assert');
const fs = require('fs');
const os = require('os');
const path = require('path');
const crypto = require('crypto');
const { spawnSync } = require('child_process');

const ROOT = path.resolve(__dirname, '..');
const SYNC = path.join(__dirname, 'sync-fim-to-docs.js');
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

function runSync(sourceDir, fimDir, extraArgs = []) {
    return spawnSync(process.execPath, [
        SYNC,
        `--source=${sourceDir}`,
        `--fim-dir=${fimDir}`,
        ...extraArgs
    ], { cwd: ROOT, encoding: 'utf8' });
}

function makeSparseImage(filePath, sizeBytes) {
    fs.closeSync(fs.openSync(filePath, 'w'));
    fs.truncateSync(filePath, sizeBytes);
    return crypto.createHash('sha256').update(fs.readFileSync(filePath)).digest('hex');
}

const tempRoot = fs.mkdtempSync(path.join(os.tmpdir(), 'fastbee-fim-sync-'));
try {
    const sourceDir = path.join(tempRoot, 'all-latest');
    const fimDir = path.join(tempRoot, 'FastBee-doc', 'docs', 'device', 'fim');
    fs.mkdirSync(sourceDir, { recursive: true });
    fs.mkdirSync(fimDir, { recursive: true });

    const entries = ENVIRONMENTS.map((environment) => {
        const match = environment.match(/^(esp32(?:c3|c6|s3)?)-F(4|8|16)R(0|8)$/);
        if (!match) throw new Error(`Invalid test environment: ${environment}`);
        const flashMb = Number(match[2]);
        const psramMb = Number(match[3]);
        const releaseFile = `fastbee-${environment}.bin`;
        const sha = makeSparseImage(path.join(sourceDir, releaseFile), flashMb * 1024 * 1024);
        return { environment, chip: match[1], flashMb, psramMb, releaseFile, sha };
    });
    fs.writeFileSync(path.join(sourceDir, 'manifest.json'), `${JSON.stringify({
        generatedAt: new Date().toISOString(),
        gitSha: 'testsha',
        environments: entries.map((entry) => ({
            environment: entry.environment,
            chip: entry.chip,
            flashMB: entry.flashMb,
            psramMB: entry.psramMb,
            releaseFile: entry.releaseFile,
            files: { 'factory-with-fs.bin': entry.releaseFile },
            sizes: { [entry.releaseFile]: entry.flashMb * 1024 * 1024 },
            sha256: { [entry.releaseFile]: entry.sha }
        }))
    }, null, 2)}\n`, 'utf8');

    // Pre-existing state in the fake docs checkout: one orphan to clean, one keeper.
    fs.writeFileSync(path.join(fimDir, '.gitkeep'), '', 'utf8');
    fs.writeFileSync(path.join(fimDir, 'fastbee-esp32-legacy.bin'), Buffer.from('stale'));

    const ok = runSync(sourceDir, fimDir);
    assert.strictEqual(ok.status, 0,
        `sync should succeed:\n${ok.stdout}${ok.stderr}`);

    const manifest = JSON.parse(fs.readFileSync(path.join(fimDir, 'manifest.json'), 'utf8'));
    assert.strictEqual(manifest.files.length, ENVIRONMENTS.length,
        'flasher manifest must list every release environment');
    const byEnv = new Map(manifest.files.map((file) => [file.env, file]));
    entries.forEach((entry) => {
        const file = byEnv.get(entry.environment);
        assert.ok(file, `manifest missing ${entry.environment}`);
        assert.strictEqual(file.role, 'merged');
        assert.strictEqual(file.variant, entry.chip);
        assert.strictEqual(file.path, `./fim/${entry.releaseFile}`);
        assert.strictEqual(file.address, '0x0');
        assert.strictEqual(file.flashMb, entry.flashMb);
        assert.strictEqual(file.psramMb, entry.psramMb);
        assert.strictEqual(
            file.name,
            `FastBee ${entry.chip === 'esp32' ? 'ESP32' : `ESP32-${entry.chip.replace(/^esp32/, '').toUpperCase()}`} F${entry.flashMb}R${entry.psramMb}`
        );
        const synced = path.join(fimDir, entry.releaseFile);
        assert.strictEqual(fs.statSync(synced).size, entry.flashMb * 1024 * 1024,
            `${entry.releaseFile} must be copied with full flash size`);
    });
    assert.ok(!fs.existsSync(path.join(fimDir, 'fastbee-esp32-legacy.bin')),
        'orphaned .bin must be removed');
    assert.ok(fs.existsSync(path.join(fimDir, '.gitkeep')),
        'sync must not touch non-.bin files such as .gitkeep');

    // sha256 mismatch between release manifest and image must be rejected.
    const tampered = entries[0];
    const tamperedPath = path.join(sourceDir, tampered.releaseFile);
    const tamperedSize = tampered.flashMb * 1024 * 1024;
    makeSparseImage(tamperedPath, tamperedSize);
    const fd = fs.openSync(tamperedPath, 'r+');
    fs.writeSync(fd, Buffer.from('X'), 0, 1, 0);
    fs.closeSync(fd);
    assert.strictEqual(fs.statSync(tamperedPath).size, tamperedSize);
    const badSha = runSync(sourceDir, fimDir);
    assert.notStrictEqual(badSha.status, 0, 'sha256 mismatch must fail the sync');
    assert.ok(`${badSha.stdout}${badSha.stderr}`.includes('sha256'),
        'sha256 mismatch must be reported');

    // Missing release manifest must be rejected.
    fs.rmSync(path.join(sourceDir, 'manifest.json'));
    const missingManifest = runSync(sourceDir, fimDir);
    assert.notStrictEqual(missingManifest.status, 0, 'missing release manifest must fail');
    fs.writeFileSync(path.join(sourceDir, 'manifest.json'), '{}');
    const emptyManifest = runSync(sourceDir, fimDir);
    assert.notStrictEqual(emptyManifest.status, 0, 'empty release manifest must fail');

    // Missing fim directory must be rejected.
    const missingFim = runSync(sourceDir, path.join(tempRoot, 'no-such-fim'));
    assert.notStrictEqual(missingFim.status, 0, 'missing fim directory must fail');

    // --dry-run must leave the target untouched (restore a valid release manifest first).
    fs.writeFileSync(path.join(sourceDir, 'manifest.json'), `${JSON.stringify({
        environments: entries.map((entry) => ({
            environment: entry.environment,
            chip: entry.chip,
            flashMB: entry.flashMb,
            psramMB: entry.psramMb,
            releaseFile: entry.releaseFile,
            sizes: { [entry.releaseFile]: entry.flashMb * 1024 * 1024 }
        }))
    }, null, 2)}\n`, 'utf8');
    const before = fs.readdirSync(fimDir).sort();
    const dry = runSync(sourceDir, fimDir, ['--dry-run']);
    assert.strictEqual(dry.status, 0, `dry-run should succeed:\n${dry.stdout}${dry.stderr}`);
    assert.ok(`${dry.stdout}`.includes('dry-run'), 'dry-run must announce itself');
    assert.deepStrictEqual(fs.readdirSync(fimDir).sort(), before,
        'dry-run must not modify the fim directory');

    console.log('FIM sync contract OK: happy path, orphan cleanup, sha/missing-input guards, dry-run');
} finally {
    const resolvedTemp = path.resolve(tempRoot);
    const resolvedOsTemp = path.resolve(os.tmpdir());
    if (resolvedTemp.startsWith(`${resolvedOsTemp}${path.sep}`)) {
        fs.rmSync(resolvedTemp, { recursive: true, force: true });
    }
}
