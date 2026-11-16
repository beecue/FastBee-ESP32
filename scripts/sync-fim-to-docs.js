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
 * The script only writes *.bin and manifest.json inside the fim directory;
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

function displayChip(chip) {
    if (chip === 'esp32') return 'ESP32';
    const suffix = chip.replace(/^esp32/, '');
    return suffix ? `ESP32-${suffix.toUpperCase()}` : chip.toUpperCase();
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
    if (!Array.isArray(manifest.environments) || manifest.environments.length === 0) {
        fail('release manifest has no environments array');
    }
    return manifest;
}

function main() {
    const { source, fimDir, dryRun } = parseArgs();
    console.log(`\n[FIM sync] source: ${source}`);
    console.log(`[FIM sync] target: ${fimDir}${dryRun ? '  (dry-run)' : ''}\n`);

    const release = loadReleaseManifest(source);
    const entries = release.environments.map((env) => {
        const releaseFile = env.releaseFile || (env.files && env.files['factory-with-fs.bin']);
        if (!releaseFile || !env.environment) {
            fail('release manifest entry missing environment/releaseFile');
        }
        const fullPath = path.join(source, releaseFile);
        if (!fs.existsSync(fullPath)) {
            fail(`release image missing: ${fullPath}`);
        }
        const size = fs.statSync(fullPath).size;
        const declaredSize = env.sizes && env.sizes[releaseFile];
        if (declaredSize && Number(declaredSize) !== size) {
            fail(`${releaseFile}: size ${size} ≠ release manifest ${declaredSize}`);
        }
        const declaredSha = env.sha256 && env.sha256[releaseFile];
        const actualSha = sha256(fullPath);
        if (declaredSha && declaredSha !== actualSha) {
            fail(`${releaseFile}: sha256 ${actualSha} ≠ release manifest ${declaredSha}`);
        }
        return {
            env: env.environment,
            releaseFile,
            fullPath,
            size,
            chip: env.chip || env.environment.split('-')[0],
            flashMB: Number(env.flashMB ?? env.flashMb),
            psramMB: Number(env.psramMB ?? env.psramMb ?? 0)
        };
    });

    if (!fs.existsSync(fimDir)) {
        fail(`fim directory not found: ${fimDir} (clone FastBee-doc or pass --fim-dir=)`);
    }

    const flasherManifest = {
        files: entries.map((entry) => ({
            name: `FastBee ${displayChip(entry.chip)} F${entry.flashMB}R${entry.psramMB}`,
            role: 'merged',
            variant: entry.chip,
            env: entry.env,
            path: `./fim/${entry.releaseFile}`,
            address: '0x0',
            flashMb: entry.flashMB,
            psramMb: entry.psramMB
        }))
    };
    const manifestJson = `${JSON.stringify(flasherManifest, null, 2)}\n`;

    const keepNames = new Set(entries.map((entry) => entry.releaseFile));
    const orphans = fs.readdirSync(fimDir)
        .filter((name) => name.endsWith('.bin') && !keepNames.has(name));

    console.log(`[FIM sync] ${entries.length} release image(s), ${orphans.length} orphaned .bin(s) to remove`);
    if (dryRun) {
        entries.forEach((entry) => console.log(`  copy ${entry.releaseFile} (${entry.size} bytes)`));
        orphans.forEach((name) => console.log(`  remove ${name}`));
        console.log('  write manifest.json');
        console.log('\n[FIM sync] dry-run only, no changes made');
        return;
    }

    entries.forEach((entry) => {
        fs.copyFileSync(entry.fullPath, path.join(fimDir, entry.releaseFile));
    });
    orphans.forEach((name) => {
        fs.unlinkSync(path.join(fimDir, name));
    });
    fs.writeFileSync(path.join(fimDir, 'manifest.json'), manifestJson, 'utf8');
    console.log(`[FIM sync] copied ${entries.length} image(s), removed ${orphans.length} orphan(s)`);

    const validation = spawnSync(process.execPath, [
        path.join(__dirname, 'validate-fim-manifest.js'),
        `--fim-dir=${fimDir}`,
        '--require'
    ], { cwd: ROOT_DIR, encoding: 'utf8' });
    process.stdout.write(validation.stdout || '');
    process.stderr.write(validation.stderr || '');
    if (validation.status !== 0) {
        fail('post-sync WP-95 validation failed');
    }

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
