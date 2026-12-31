'use strict';

const assert = require('assert');
const fs = require('fs');
const path = require('path');
const { spawnSync } = require('node:child_process');

const { BuildArtifactsValidator, REQUIRED_BUILD_FILES, sha256, parseArguments } = require('./test-build-artifacts');
const temporary = path.resolve(__dirname, '../tmp');
fs.mkdirSync(temporary, {recursive: true});

const ENVIRONMENT = 'esp32c3-F4R0';
const HEAD_SHA = 'a'.repeat(40);
const FLASH_BYTES = 4 * 1024 * 1024;
const BOOTLOADER_OFFSET = 0x2000;
const PARTITIONS_OFFSET = 0x9000;
const APP_OFFSET = 0x18000;
const FS_OFFSET = 0x350000;
const FLASH_SIZE_NIBBLES = { 4: 0x20, 8: 0x30, 16: 0x40 };

function write(filePath, data) {
    fs.mkdirSync(path.dirname(filePath), { recursive: true });
    fs.writeFileSync(filePath, data);
}

function createEspImage(flashMB) {
    return Buffer.from([
        0xe9, 0x03, 0x02, FLASH_SIZE_NIBBLES[flashMB],
        0x00, 0x00, 0x00, 0x00
    ]);
}

function createFixture(options = {}) {
    const environment = options.environment || ENVIRONMENT;
    const flashMB = options.flashMB || 4;
    const bootloaderFlashMB = options.bootloaderFlashMB || flashMB;
    const firmwareFlashMB = options.firmwareFlashMB || flashMB;
    const flashBytes = flashMB * 1024 * 1024;
    const root = fs.mkdtempSync(path.join(temporary, 'fastbee-artifacts-'));
    const buildDir = path.join(root, '.pio', 'build', environment);
    const deployDir = path.join(root, 'dist', 'firmware', environment);
    const firmware = createEspImage(firmwareFlashMB);
    const bootloader = createEspImage(bootloaderFlashMB);
    const partitions = Buffer.from('current partitions');
    const filesystem = Buffer.from('current littlefs payload');
    const factory = Buffer.alloc(flashBytes, 0xff);
    bootloader.copy(factory, BOOTLOADER_OFFSET);
    partitions.copy(factory, PARTITIONS_OFFSET);
    firmware.copy(factory, APP_OFFSET);
    filesystem.copy(factory, FS_OFFSET);

    const files = { 'firmware.bin': firmware, 'bootloader.bin': bootloader, 'partitions.bin': partitions, 'littlefs.bin': filesystem };
    Object.entries(files).forEach(([name, content]) => {
        write(path.join(buildDir, name), content);
        write(path.join(deployDir, name), content);
    });
    const factoryPath = path.join(deployDir, 'factory-with-fs.bin');
    const manifestPath = path.join(deployDir, 'manifest.json');
    write(factoryPath, factory);
    write(manifestPath, `${JSON.stringify({
        environment,
        generatedAt: new Date().toISOString(),
        partitionTable: `partitions/${flashMB}MB.csv`,
        flashImages: [
            { offset: `0x${BOOTLOADER_OFFSET.toString(16)}`, file: 'bootloader.bin' },
            { offset: `0x${PARTITIONS_OFFSET.toString(16)}`, file: 'partitions.bin' },
            { offset: `0x${APP_OFFSET.toString(16)}`, file: 'firmware.bin' },
            { offset: `0x${FS_OFFSET.toString(16)}`, file: 'littlefs.bin' }
        ]
    }, null, 2)}\n`);
    return { root, deployDir, environment, factory, factoryPath, manifestPath };
}

function updateManifest(fixture, mutate) {
    const manifest = JSON.parse(fs.readFileSync(fixture.manifestPath, 'utf8'));
    mutate(manifest);
    write(fixture.manifestPath, `${JSON.stringify(manifest, null, 2)}\n`);
}

function createReleaseManifest(fixture, gitSha = HEAD_SHA.slice(0, 12)) {
    const releaseDir = path.join(fixture.root, 'dist', 'firmware', 'all-latest');
    const releaseName = `fastbee-${ENVIRONMENT}.bin`;
    const releasePath = path.join(releaseDir, releaseName);
    write(releasePath, fixture.factory);
    write(path.join(releaseDir, 'manifest.json'), `${JSON.stringify({
        generatedAt: new Date().toISOString(),
        gitSha,
        outputDir: 'dist/firmware/all-latest',
        environments: [{
            environment: ENVIRONMENT,
            chip: 'esp32c3',
            flashMB: 4,
            psramMB: 0,
            partition: 'partitions/4MB.csv',
            otaCapable: false,
            otaSlots: 1,
            signature: { signed: false, algorithm: 'none' },
            releaseFile: releaseName,
            files: { 'factory-with-fs.bin': releaseName },
            sizes: { [releaseName]: FLASH_BYTES },
            sha256: { [releaseName]: sha256(releasePath) }
        }]
    }, null, 2)}\n`);
}

function validator(root, expectedFramework) {
    // Existing fixtures always select their own build tree, including when the
    // surrounding consolidated gate exports a real PlatformIO build cache.
    return new BuildArtifactsValidator({
        rootDir: root, buildDir: path.join(root, '.pio', 'build'),
        headSha: HEAD_SHA, gitDirty: false, quiet: true, expectedFramework
    });
}

function withPlatformioBuildDir(value, check) {
    const previous = process.env.PLATFORMIO_BUILD_DIR;
    if (value === undefined) delete process.env.PLATFORMIO_BUILD_DIR;
    else process.env.PLATFORMIO_BUILD_DIR = value;
    try {
        check();
    } finally {
        if (previous === undefined) delete process.env.PLATFORMIO_BUILD_DIR;
        else process.env.PLATFORMIO_BUILD_DIR = previous;
    }
}

function copyBuildToCache(fixture, cacheRoot) {
    for (const name of REQUIRED_BUILD_FILES) {
        const source = path.join(fixture.root, '.pio', 'build', fixture.environment, name);
        write(path.join(cacheRoot, fixture.environment, name), fs.readFileSync(source));
    }
}

function rejectPioArchive(fixture, error, ini = '') {
    write(path.join(fixture.root, 'platformio.ini'), ini);
    const scripts = path.join(fixture.root, 'scripts');
    fs.mkdirSync(scripts, { recursive: true });
    for (const file of ['build-all-artifacts.ps1', 'test-build-artifacts.js', 'firmware-build-lock.ps1',
        'firmware-build-lock-runner.js', 'with-firmware-build-lock.ps1', 'lib/firmware-identity.js',
        'idf/libraries.json', 'idf/development.json']) {
        write(path.join(scripts, file), fs.readFileSync(path.join(__dirname, file)));
    }
    const previous = path.join(fixture.root, 'dist/firmware/all-latest/manifest.json');
    write(previous, 'preserve');
    const env = Object.fromEntries(Object.entries(process.env)
        .filter(([name]) => !/^(FASTBEE_FIRMWARE_LOCK_|PLATFORMIO_BUILD_DIR$)/i.test(name)));
    const result = spawnSync(process.platform === 'win32' ? 'powershell' : 'pwsh', [
        '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', './scripts/build-all-artifacts.ps1',
        '-Framework', 'pio', '-SkipBuild', '-CleanOutput', '-Environments', ENVIRONMENT
    ], {cwd:fixture.root, env, encoding:'utf8', timeout:30000, windowsHide:true});
    if (result.error) throw result.error;
    assert.notStrictEqual(result.status, 0);
    assert.match(result.stdout + result.stderr, error);
    assert.strictEqual(fs.readFileSync(previous, 'utf8'), 'preserve');
}

const roots = [];
try {
    const development = 'esp32s3-F4R0';
    const local = createFixture({environment: development});
    roots.push(local.root);
    assert.strictEqual(validator(local.root).validateCurrentBuild([development]), false);
    updateManifest(local, item => { item.developmentOnly = true; });
    assert.strictEqual(validator(local.root).validateCurrentBuild([development]), true);
    assert.strictEqual(validator(local.root).validateEnvironment(development, false), false);
    assert.deepStrictEqual(parseArguments(['--current-build', '--env', development]).environments, [development]);
    for (const name of [development + '-ros', 'esp32s3-F4R2-ros']) {
        assert.throws(() => parseArguments(['--current-build', '--env', name]));
    }
    updateManifest(local, item => { item.releaseApproved = true; });
    assert.strictEqual(validator(local.root).validateCurrentBuild([development]), false);
    const complete = createFixture();
    roots.push(complete.root);
    assert.strictEqual(validator(complete.root).validateCurrentBuild([ENVIRONMENT]), true,
        'all four manifest-defined flash segments must pass at non-default offsets');

    const runner = fs.readFileSync(path.join(__dirname, 'run-firmware-tests.js'), 'utf8');
    assert.match(runner, /run\('pio', .*'buildfs'.*\);\s*const validator = new BuildArtifactsValidator\(\{[^}]*expectedFramework: framework/,
        'the PIO runner must bind validation to the requested framework after buildfs');
    const pio = validator(complete.root, 'pio');
    assert.strictEqual(pio.validateCurrentBuild([ENVIRONMENT]), true, 'legacy PIO manifests omit framework');
    rejectPioArchive(complete, /Custom feature selection is active/, '\t-DFASTBEE_CUSTOM_FEATURES=1 ; fastbee-feature-override\n');
    updateManifest(complete, manifest => { manifest.customFeatures = true; });
    assert.strictEqual(pio.validateCurrentBuild([ENVIRONMENT]), true);
    rejectPioArchive(complete, /Rebuild .* with the recommended features/);
    updateManifest(complete, manifest => { delete manifest.customFeatures; });
    for (const [field, value] of [['boardProfile', 'osptek-touch-lcd-4-pro'],
        ['imageId', 'esp32s3-F16R8/osptek4pro'], ['releaseApproved', false]]) {
        updateManifest(complete, manifest => { manifest[field] = value; });
        assert.strictEqual(pio.validateCurrentBuild([ENVIRONMENT]), false);
        assert.ok(pio.errors.some(message => message.includes('board-restricted')));
        updateManifest(complete, manifest => { delete manifest[field]; });
    }
    updateManifest(complete, manifest => { manifest.framework = 'pio'; });
    assert.strictEqual(pio.validateCurrentBuild([ENVIRONMENT]), true);
    updateManifest(complete, manifest => { manifest.framework = 'idf'; });
    assert.strictEqual(pio.validateCurrentBuild([ENVIRONMENT]), false);
    assert.deepStrictEqual(pio.errors, [`[${ENVIRONMENT}] expected pio firmware, found idf`],
        'reject a prior IDF archive before resolving IDF receipts even when every segment matches');
    rejectPioArchive(complete, /expected pio firmware, found idf/);
    assert.strictEqual(parseArguments(['--current-build', '--framework=pio']).expectedFramework, 'pio');
    assert.throws(() => parseArguments(['--framework=pio']));
    assert.throws(() => parseArguments(['--current-build', '--framework=pio', '--framework=idf']));
    for (const framework of [null, '', false, 'other']) {
        updateManifest(complete, manifest => { manifest.framework = framework; });
        assert.strictEqual(pio.validateCurrentBuild([ENVIRONMENT]), false);
    }
    updateManifest(complete, manifest => { delete manifest.framework; });
    for (const key of ['source', 'build']) {
        updateManifest(complete, manifest => { manifest[key] = 'stale'; });
        assert.strictEqual(pio.validateCurrentBuild([ENVIRONMENT]), false);
        updateManifest(complete, manifest => { delete manifest[key]; });
    }

    withPlatformioBuildDir(undefined, () => {
        const defaultValidator = new BuildArtifactsValidator({ rootDir: complete.root, quiet: true });
        assert.strictEqual(defaultValidator.buildDir, path.join(complete.root, '.pio', 'build'));
        assert.strictEqual(defaultValidator.validateCurrentBuild([ENVIRONMENT]), true,
            'without an explicit build selection, the fixture default build must validate');
    });

    const cached = createFixture();
    roots.push(cached.root);
    const cacheRoot = path.join(cached.root, 'registered build cache');
    copyBuildToCache(cached, cacheRoot);
    // A stale default tree must not be substituted for the registered cache.
    write(path.join(cached.root, '.pio', 'build', ENVIRONMENT, 'firmware.bin'), 'stale default firmware');
    for (const buildSelection of [cacheRoot, 'registered build cache']) {
        withPlatformioBuildDir(buildSelection, () => {
            const cacheValidator = new BuildArtifactsValidator({ rootDir: cached.root, quiet: true });
            assert.strictEqual(cacheValidator.buildDir, cacheRoot,
                'absolute and project-relative PlatformIO cache selections must resolve identically');
            assert.strictEqual(cacheValidator.validateCurrentBuild([ENVIRONMENT]), true,
                'matching files in the selected cache must pass even with a stale default tree');
        });
    }

    const validDefault = createFixture();
    roots.push(validDefault.root);
    const missingCache = path.join(validDefault.root, 'missing registered cache');
    withPlatformioBuildDir(missingCache, () => {
        const missingCacheValidator = new BuildArtifactsValidator({ rootDir: validDefault.root, quiet: true });
        assert.strictEqual(missingCacheValidator.validateCurrentBuild([ENVIRONMENT]), false,
            'an explicitly selected missing cache must fail even when the default tree matches');
        assert.ok(missingCacheValidator.errors.some((error) =>
            error.includes('current build directory is missing') &&
            error.includes(path.join(missingCache, ENVIRONMENT))));
        const explicitValidator = validator(validDefault.root);
        assert.strictEqual(explicitValidator.buildDir, path.join(validDefault.root, '.pio', 'build'));
        assert.strictEqual(explicitValidator.validateCurrentBuild([ENVIRONMENT]), true,
            'the pre-existing explicit constructor buildDir override must outrank the environment');
    });

    const mismatchedCache = path.join(validDefault.root, 'mismatched registered cache');
    copyBuildToCache(validDefault, mismatchedCache);
    write(path.join(mismatchedCache, ENVIRONMENT, 'firmware.bin'), 'stale selected firmware');
    withPlatformioBuildDir(mismatchedCache, () => {
        const mismatchValidator = new BuildArtifactsValidator({ rootDir: validDefault.root, quiet: true });
        assert.strictEqual(mismatchValidator.validateCurrentBuild([ENVIRONMENT]), false,
            'selected cache bytes must match deployment bytes; a good default cannot rescue a mismatch');
        assert.ok(mismatchValidator.errors.some((error) =>
            error.includes('firmware.bin differs') && error.includes(mismatchedCache)));
    });

    const incompleteCache = path.join(validDefault.root, 'incomplete registered cache');
    copyBuildToCache(validDefault, incompleteCache);
    fs.rmSync(path.join(incompleteCache, ENVIRONMENT, 'littlefs.bin'));
    withPlatformioBuildDir(incompleteCache, () => {
        const incompleteValidator = new BuildArtifactsValidator({ rootDir: validDefault.root, quiet: true });
        assert.strictEqual(incompleteValidator.validateCurrentBuild([ENVIRONMENT]), false,
            'all four current-build files remain mandatory in the selected cache');
        assert.ok(incompleteValidator.errors.some((error) =>
            error.includes('littlefs.bin') && error.includes(incompleteCache)));
    });

    const corruptedBootloader = createFixture();
    roots.push(corruptedBootloader.root);
    const bootloaderFactory = Buffer.from(corruptedBootloader.factory);
    bootloaderFactory[BOOTLOADER_OFFSET] ^= 0xff;
    write(corruptedBootloader.factoryPath, bootloaderFactory);
    const bootloaderValidator = validator(corruptedBootloader.root);
    assert.strictEqual(bootloaderValidator.validateCurrentBuild([ENVIRONMENT]), false,
        'a corrupted bootloader segment in the merged image must fail');
    assert.ok(bootloaderValidator.errors.some((error) => error.includes('bootloader.bin')));

    const wrongBootloaderHeader = createFixture({
        environment: 'esp32-F8R0',
        flashMB: 8,
        bootloaderFlashMB: 4
    });
    roots.push(wrongBootloaderHeader.root);
    const bootloaderHeaderValidator = validator(wrongBootloaderHeader.root);
    assert.strictEqual(
        bootloaderHeaderValidator.validateCurrentBuild([wrongBootloaderHeader.environment]),
        false,
        'a self-consistent merged image with the wrong bootloader flash-size header must fail'
    );
    assert.ok(bootloaderHeaderValidator.errors.some((error) =>
        error.includes('bootloader.bin flash-size nibble') && error.includes('8MB')));

    const wrongFirmwareHeader = createFixture({
        environment: 'esp32-F8R0',
        flashMB: 8,
        firmwareFlashMB: 4
    });
    roots.push(wrongFirmwareHeader.root);
    const firmwareHeaderValidator = validator(wrongFirmwareHeader.root);
    assert.strictEqual(
        firmwareHeaderValidator.validateCurrentBuild([wrongFirmwareHeader.environment]),
        false,
        'a self-consistent merged image with the wrong OTA firmware flash-size header must fail'
    );
    assert.ok(firmwareHeaderValidator.errors.some((error) =>
        error.includes('firmware.bin flash-size nibble') && error.includes('8MB')));

    const corruptedPartitions = createFixture();
    roots.push(corruptedPartitions.root);
    const partitionsFactory = Buffer.from(corruptedPartitions.factory);
    partitionsFactory[PARTITIONS_OFFSET] ^= 0xff;
    write(corruptedPartitions.factoryPath, partitionsFactory);
    const partitionsValidator = validator(corruptedPartitions.root);
    assert.strictEqual(partitionsValidator.validateCurrentBuild([ENVIRONMENT]), false,
        'a corrupted partition table segment in the merged image must fail');
    assert.ok(partitionsValidator.errors.some((error) => error.includes('partitions.bin')));
    rejectPioArchive(corruptedPartitions, /does not contain partitions\.bin/);

    const missingBootloaderSegment = createFixture();
    roots.push(missingBootloaderSegment.root);
    updateManifest(missingBootloaderSegment, (manifest) => {
        manifest.flashImages = manifest.flashImages.filter((entry) => entry.file !== 'bootloader.bin');
    });
    const missingBootloaderValidator = validator(missingBootloaderSegment.root);
    assert.strictEqual(missingBootloaderValidator.validateCurrentBuild([ENVIRONMENT]), false,
        'a manifest missing the bootloader segment must fail');
    assert.ok(missingBootloaderValidator.errors.some((error) => error.includes('exactly one bootloader.bin')));

    const overlapping = createFixture();
    roots.push(overlapping.root);
    updateManifest(overlapping, (manifest) => {
        manifest.flashImages.find((entry) => entry.file === 'partitions.bin').offset =
            `0x${(BOOTLOADER_OFFSET + 1).toString(16)}`;
    });
    const overlappingValidator = validator(overlapping.root);
    assert.strictEqual(overlappingValidator.validateCurrentBuild([ENVIRONMENT]), false,
        'overlapping flash image segments must fail');
    assert.ok(overlappingValidator.errors.some((error) => error.includes('segments overlap')));

    const missing = createFixture();
    roots.push(missing.root);
    fs.rmSync(path.join(missing.deployDir, 'littlefs.bin'));
    const missingValidator = validator(missing.root);
    assert.strictEqual(missingValidator.validateCurrentBuild([ENVIRONMENT]), false,
        'a missing required artifact must fail');
    assert.ok(missingValidator.errors.some((error) => error.includes('littlefs.bin')));

    const release = createFixture();
    roots.push(release.root);
    createReleaseManifest(release);
    assert.strictEqual(validator(release.root).validateRelease([ENVIRONMENT]), true,
        'a complete release tied to current HEAD must pass');
    updateManifest(release, manifest => { manifest.customFeatures = true; });
    assert.strictEqual(validator(release.root).validateRelease([ENVIRONMENT]), false);
    updateManifest(release, manifest => { delete manifest.customFeatures; });

    createReleaseManifest(release, 'b'.repeat(12));
    const staleValidator = validator(release.root);
    assert.strictEqual(staleValidator.validateRelease([ENVIRONMENT]), false,
        'a stale release gitSha must fail');
    assert.ok(staleValidator.errors.some((error) => error.includes('stale gitSha')));

    const emptyRoot = fs.mkdtempSync(path.join(temporary, 'fastbee-artifacts-empty-'));
    roots.push(emptyRoot);
    assert.strictEqual(validator(emptyRoot).validateCurrentBuild([ENVIRONMENT]), false,
        'missing build and deployment directories must never pass silently');
} finally {
    roots.forEach((root) => {
        assert.strictEqual(path.dirname(fs.realpathSync(root)), fs.realpathSync(temporary));
        fs.rmSync(root, { recursive: true, force: true });
    });
}

console.log('FastBee build artifact validator contract OK');
