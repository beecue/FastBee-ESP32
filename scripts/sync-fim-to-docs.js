'use strict';

/**
 * Sync release firmware images to the FastBee-doc online-flasher directory.
 *
 * Copies the merged release images from dist/firmware/all-latest (produced by
 * scripts/build-all-artifacts.ps1) into the FastBee-doc docs/device/fim
 * checkout, rewrites the flasher-facing manifest.json, removes orphaned .bin
 * files, and re-runs the WP-95 validator so a partial or stale sync fails
 * loudly instead of shipping a broken online-flasher payload.
 *
 * The script stages beside fim, then updates only *.bin and manifest.json.
 * committing, rebuilding and deploying FastBee-doc remain manual steps there.
 *
 * Usage:
 *   node scripts/sync-fim-to-docs.js [--source=<dir>] [--fim-dir=<dir>] [--dry-run]
 *
 * Defaults: --source=dist/firmware/all-latest,
 *           --fim-dir=%FASTBEE_FIM_DIR% or ../FastBee-doc/docs/device/fim
 */

const fs = require('fs');
const path = require('path');
const crypto = require('crypto');
const { official, checkRelease, checkEntry } = require('./lib/firmware-identity');
const { spawnSync } = require('child_process');

const ROOT_DIR = path.resolve(__dirname, '..');

function parseArgs() {
    const args = { source: null, fimDir: null, dryRun: false };
    process.argv.slice(2).forEach((arg) => {
        if (arg === '--dry-run') args.dryRun = true;
        else if (arg.startsWith('--source=')) args.source = arg.split('=').slice(1).join('=');
        else if (arg.startsWith('--fim-dir=')) args.fimDir = arg.split('=').slice(1).join('=');
        else throw new Error(`Unknown argument: ${arg}`);
    });
    args.source = path.resolve(ROOT_DIR, args.source || 'dist/firmware/all-latest');
    args.fimDir = path.resolve(args.fimDir || process.env.FASTBEE_FIM_DIR ||
        path.join(ROOT_DIR, '..', 'FastBee-doc', 'docs', 'device', 'fim'));
    return args;
}

function fail(message) {
    console.error(`✗ ${message}`);
    process.exit(1);
}

function sha256(filePath) {
    return crypto.createHash('sha256').update(fs.readFileSync(filePath)).digest('hex');
}

function loadReleaseManifest(sourceDir) {
    const manifestPath = path.join(sourceDir, 'manifest.json');
    if (!fs.existsSync(manifestPath)) {
        fail(`release manifest not found: ${manifestPath} (run scripts/build-all-artifacts.ps1 first)`);
    }
    let manifest;
    try {
        manifest = JSON.parse(fs.readFileSync(manifestPath, 'utf8'));
    } catch (err) {
        fail(`release manifest is not valid JSON: ${err.message}`);
    }
    checkRelease(manifest);
    if (!Array.isArray(manifest.environments) || manifest.environments.length === 0) {
        fail('release manifest has no environments array');
    }
    return manifest;
}

function validate(dir) {
    const result = spawnSync(process.execPath, [
        path.join(__dirname, 'validate-fim-manifest.js'), `--fim-dir=${dir}`, '--require'
    ], { cwd: ROOT_DIR, encoding: 'utf8' });
    if (result.status !== 0) throw new Error('WP-95 validation failed\n' + result.stdout + result.stderr);
    return result.stdout;
}

function install(fimDir, entries, orphans, manifest) {
    // One writer per destination. After an interrupted process, preserve the
    // previous images for manual recovery instead of silently reusing them.
    const staging = path.join(path.dirname(fimDir), 'fastbee-' + path.basename(fimDir) + '-sync');
    const next = path.join(staging, 'next');
    const saved = path.join(staging, 'previous');
    const moved = [], installed = [];
    let canClean = true;
    fs.mkdirSync(staging);
    try {
        fs.mkdirSync(next);
        fs.mkdirSync(saved);
        for (const row of entries)
            fs.copyFileSync(row.fullPath, path.join(next, row.releaseFile), fs.constants.COPYFILE_EXCL);
        fs.writeFileSync(path.join(next, 'manifest.json'), manifest, { flag: 'wx' });
        validate(next);
        const files = [...entries.map(row => row.releaseFile), 'manifest.json'];
        for (const name of [...orphans, ...files]) {
            const dest = path.join(fimDir, name);
            if (fs.existsSync(dest)) {
                fs.renameSync(dest, path.join(saved, name));
                moved.push(name);
            }
        }
        for (const name of files) {
            fs.renameSync(path.join(next, name), path.join(fimDir, name));
            installed.push(name);
        }
        process.stdout.write(validate(fimDir));
    } catch (error) {
        canClean = false;
        for (const name of installed.reverse())
            fs.renameSync(path.join(fimDir, name), path.join(next, name));
        for (const name of moved.reverse())
            fs.renameSync(path.join(saved, name), path.join(fimDir, name));
        canClean = true;
        throw error;
    } finally {
        if (canClean) fs.rmSync(staging, { recursive: true });
        else console.error('Restore interrupted. Retained previous files in ' + saved);
    }
}

function main() {
    const { source, fimDir, dryRun } = parseArgs();
    console.log(`\n[FIM sync] source: ${source}`);
    console.log(`[FIM sync] target: ${fimDir}${dryRun ? '  (dry-run)' : ''}\n`);

    const release = loadReleaseManifest(source);
    if (release.environments.length !== official.length) fail('Expected the complete approved environment set');
    const seen = new Set();
    const entries = release.environments.map((env) => {
        const id = checkEntry(env, seen);
        const releaseFile = env.releaseFile || (env.files && env.files['factory-with-fs.bin']);
        if (!releaseFile || !env.environment) {
            fail('release manifest entry missing environment/releaseFile');
        }
        const fullPath = path.join(source, releaseFile);
        if (!fs.existsSync(fullPath) || !fs.lstatSync(fullPath).isFile()) {
            fail(`release image missing: ${fullPath}`);
        }
        const size = fs.statSync(fullPath).size;
        const declaredSize = env.sizes && env.sizes[releaseFile];
        if (size !== id.size || declaredSize !== size) {
            fail(`${releaseFile}: size ${size} ≠ release manifest ${declaredSize}`);
        }
        const declaredSha = env.sha256 && env.sha256[releaseFile];
        const actualSha = sha256(fullPath);
        if (declaredSha !== actualSha) {
            fail(`${releaseFile}: sha256 ${actualSha} ≠ release manifest ${declaredSha}`);
        }
        return {
            env: env.environment,
            releaseFile,
            fullPath,
            size,
            chip: id.chip,
            name: id.name,
            imageId: id.imageId,
            psramBus: env.psramBus,
            partitionId: id.partitionId,
            sha256: actualSha,
            flashMB: id.flashMb,
            psramMB: id.psramMb
        };
    });

    if (!fs.existsSync(fimDir)) {
        fail(`fim directory not found: ${fimDir} (clone FastBee-doc or pass --fim-dir=)`);
    }

    const flasherManifest = {
        schemaVersion: 2,
        files: entries.map((entry) => ({
            name: entry.name,
            role: 'merged',
            variant: entry.chip,
            env: entry.env,
            imageId: entry.imageId,
            psramBus: entry.psramBus,
            partitionId: entry.partitionId,
            sizeBytes: entry.size,
            sha256: entry.sha256,
            path: `./fim/${entry.releaseFile}`,
            address: '0x0',
            flashMb: entry.flashMB,
            psramMb: entry.psramMB
        }))
    };
    const manifestJson = `${JSON.stringify(flasherManifest, null, 2)}\n`;

    const keepNames = new Set(entries.map((entry) => entry.releaseFile));
    if (!fs.lstatSync(fimDir).isDirectory() || !path.basename(fimDir) ||
        !path.relative(fs.realpathSync(source), fs.realpathSync(fimDir))) fail('Unsafe sync directory');
    const orphans = fs.readdirSync(fimDir, { recursive: true })
        .filter((name) => /\.bin$/i.test(name) && !keepNames.has(name));
    if (orphans.some(name => path.basename(name) !== name ||
        entries.some(entry => entry.releaseFile.toLowerCase() === name.toLowerCase()))) {
        fail('Unexpected subdirectory or case conflict in the download directory');
    }
    for (const name of [...keepNames, ...orphans, 'manifest.json']) {
        const target = path.join(fimDir, name);
        const stat = fs.lstatSync(target, { throwIfNoEntry: false });
        if (stat && (!stat.isFile() || stat.nlink !== 1)) fail('Unsafe sync destination: ' + name);
    }

    console.log(`[FIM sync] ${entries.length} release image(s), ${orphans.length} orphaned .bin(s) to remove`);
    if (dryRun) {
        entries.forEach((entry) => console.log(`  copy ${entry.releaseFile} (${entry.size} bytes)`));
        orphans.forEach((name) => console.log(`  remove ${name}`));
        console.log('  write manifest.json');
        console.log('\n[FIM sync] dry-run only, no changes made');
        return;
    }

    install(fimDir, entries, orphans, manifestJson);
    console.log(`[FIM sync] copied ${entries.length} image(s), removed ${orphans.length} orphan(s)`);

    console.log('\n[FIM sync] done. Next manual steps in FastBee-doc:');
    console.log('  1. git add docs/device/fim && git commit');
    console.log('  2. pnpm docs:build && deploy');
    console.log('  3. verify https://www.fastbee.cn/doc/esp32-flasher.html loads the new images');
}

try {
    main();
} catch (err) {
    fail(err.message);
}
