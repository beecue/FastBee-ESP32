'use strict';

/**
 * WP-95: Validate that online flasher firmware manifest aligns with actual builds.
 * 
 * Checks:
 * 1. Each manifest path file exists
 * 2. File size matches declared Flash capacity (4MB=4194304, 8MB=8388608, etc.)
 * 3. Manifest env set equals build-all-artifacts.ps1 env list
 * 4. No orphaned .bin files not referenced by manifest
 * 
 * The docs path can be supplied through FASTBEE_FIM_DIR or --fim-dir.
 */

const fs = require('fs');
const path = require('path');

const ROOT_DIR = path.resolve(__dirname, '..');

const FIM_DEFAULT_DIR = process.env.FASTBEE_FIM_DIR ||
    path.resolve(ROOT_DIR, '..', 'FastBee-doc', 'docs', 'device', 'fim');
let FIM_DIR = process.argv.find(arg => arg.startsWith('--fim-dir='))?.split('=')[1] || FIM_DEFAULT_DIR;
const REQUIRE_INPUT = process.argv.includes('--require');

if (!fs.existsSync(FIM_DIR)) {
    const message = `FIM directory not found at ${FIM_DIR}`;
    if (REQUIRE_INPUT) {
        console.error(`✗ ${message}`);
        process.exit(1);
    }
    console.log(`⚠ ${message}. Skipping validation.`);
    console.log('Note: pass --require when a missing input must fail validation.');
    process.exit(0);
}

const MANIFEST_PATH = path.join(FIM_DIR, 'manifest.json');
const BUILD_ALL_SCRIPT = path.join(ROOT_DIR, 'scripts', 'build-all-artifacts.ps1');

const ISSUES = [];
const { createHash } = require('crypto');
const { official, checkRelease, checkEntry } = require('./lib/firmware-identity');

function readText(filePath) {
    return fs.readFileSync(filePath, 'utf8');
}

function extractBuildEnvs(psScriptText) {
    // Extract Environments array from build-all-artifacts.ps1
    // PowerShell accepts both @(...) and @[...]-style generated fixtures;
    // the repository script uses the normal @(...), so support both forms.
    const match = psScriptText.match(/Environments\s*=\s*\@\s*[\(\[]\s*([\s\S]*?)\s*[\)\]]/);
    if (!match) return [];
    
    const envs = [];
    const lines = match[1].split('\n');
    lines.forEach(line => {
        const envMatch = line.match(/"([^"]+)"/);
        if (envMatch) envs.push(envMatch[1]);
    });
    
    return envs;
}

function validateManifest() {
    try {
        const manifestJson = JSON.parse(readText(MANIFEST_PATH));
        
        console.log('\n[1] Parsing manifest.json...\n');
        
        const version = Object.hasOwn(manifestJson, 'schemaVersion') ? manifestJson.schemaVersion : 1;
        if (!manifestJson.files) checkRelease(manifestJson);
        if ((manifestJson.files && Object.keys(manifestJson).some(key => !['schemaVersion', 'files'].includes(key))) ||
            ![1, 2].includes(version) ||
            (version === 2 && !Array.isArray(manifestJson.files))) {
            throw new Error('Unsupported or ambiguous manifest schema');
        }
        const manifestEntries = manifestJson.files ?? manifestJson.environments;
        if (!Array.isArray(manifestEntries) || !manifestEntries.length)
            throw new Error('Missing manifest entries');
        const manifestEnvs = new Set();
        const declaredFiles = new Set();
        for (const entry of manifestEntries) {
            const { file, size } = checkEntry(entry, manifestEnvs, version);
            const declared = entry.path ?? entry.releaseFile ?? entry.files?.['factory-with-fs.bin'];
            if (!declared || (manifestJson.files && (!entry.path || entry.role !== 'merged' ||
                !entry.variant || !entry.env || entry.flashMb == null || entry.psramMb == null ||
                entry.address !== '0x0'))) {
                throw new Error(file + ': missing firmware metadata');
            }
            const fullPath = path.join(FIM_DIR, file);
            const stat = fs.lstatSync(fullPath);
            if (!stat.isFile() || stat.size !== size ||
                (entry.sizes && entry.sizes[file] !== size)) throw new Error(file + ': invalid size or file');
            declaredFiles.add(file);
            const digest = typeof entry.sha256 === 'string' ? entry.sha256 : entry.sha256?.[file];
            if (Object.hasOwn(entry, 'sha256') &&
                digest !== createHash('sha256').update(fs.readFileSync(fullPath)).digest('hex'))
                throw new Error(file + ': sha256 mismatch');
        }

        // Check for orphaned files
        console.log('[2] Checking for orphaned .bin files...\n');
        const allBinFiles = fs.readdirSync(FIM_DIR, { recursive: true })
            .filter(f => /\.bin$/i.test(f));
        const orphaned = allBinFiles.filter(f => !declaredFiles.has(f));

        if (orphaned.length > 0) {
            ISSUES.push(`Orphaned .bin files (not in manifest): ${orphaned.join(', ')}`);
        }
        
        // Compare env sets
        console.log('[3] Comparing environment sets...\n');
        const buildEnvs = extractBuildEnvs(readText(BUILD_ALL_SCRIPT));
        const buildEnvSet = new Set(buildEnvs);
        
        if (buildEnvSet.size !== official.length || buildEnvs.length !== official.length ||
            !official.every(env => buildEnvSet.has(env))) ISSUES.push('IDF and release environments differ');
        const missingInManifest = Array.from(buildEnvSet).filter(e => !manifestEnvs.has(e));
        const missingInBuild = Array.from(manifestEnvs).filter(e => !buildEnvSet.has(e));
        
        if (missingInManifest.length > 0) {
            ISSUES.push(`Environments in build-all-artifacts but missing in manifest: ${missingInManifest.join(', ')}`);
        }
        
        if (missingInBuild.length > 0) {
            ISSUES.push(`Environments in manifest but not in build-all-artifacts: ${missingInBuild.join(', ')}`);
        }
        
        console.log(`✓ Build environments: ${buildEnvs.length}`);
        console.log(`✓ Manifest environments: ${manifestEnvs.size}`);
        
    } catch (err) {
        ISSUES.push(`Error reading manifest: ${err.message}`);
    }
}

function main() {
    console.log(`\n[WP-95] Validating FIM manifest vs actual builds\n`);
    console.log(`FIM Directory: ${FIM_DIR}\n`);
    
    if (!fs.existsSync(MANIFEST_PATH)) {
        const message = `manifest.json not found at ${MANIFEST_PATH}`;
        if (REQUIRE_INPUT) {
            console.error(`✗ ${message}`);
            process.exit(1);
        }
        console.log(`⚠ ${message}`);
        console.log('Skipping WP-95 validation. Pass --require to make this fatal.\n');
        process.exit(0);
    }
    
    validateManifest();
    
    console.log('\n' + '='.repeat(50));
    if (ISSUES.length > 0) {
        console.error(`WP-95 validation FAILED: ${ISSUES.length} issue(s)\n`);
        ISSUES.forEach(issue => console.error(`- ${issue}`));
        process.exit(1);
    } else {
        console.log('WP-95 PASSED: FIM manifest aligned with actual builds');
        process.exit(0);
    }
}

main();
