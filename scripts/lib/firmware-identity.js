'use strict';

// Capacity alone never authorizes release. Board builds keep separate image keys.
const official = Object.freeze(Object.keys(require('../idf/libraries.json')).filter(key => key !== 'common'));
const targets = Object.freeze([...official, 'esp32p4-F16R32', 'esp32p4-F32R32']);
// Explicit local builds only. Never admit these via automatic FIM matching.
const development = Object.freeze(['esp32s3-F4R0']);
// Environment names encode capacity. A hardware profile further restricts
// compatibility, including when parsing pre-migration image names.
const profiles = new Map([
    ['screen', 'esp32s3-F16R8'],
    ['rgb-xip40-v12', 'esp32s3-F16R8'],
    ['osptek-touch-lcd-4-pro', 'esp32s3-F16R8'],
    ['hiwonder-p4c5-cam', 'esp32p4-F16R32'],
    ['waveshare-p4-touch-7b', 'esp32p4-F32R32'],
    ['waveshare-p4-touch-7b-c', 'esp32p4-F32R32']
]);
const aliases = new Map([
    ['esp32s3-F16R8-screen', 'screen'],
    ['esp32s3-F16R8-rgb-xip40-v12', 'rgb-xip40-v12'],
    ['esp32s3-F16R8-osptek4pro', 'osptek-touch-lcd-4-pro']
]);

function environmentFor(chip, flashMb, psramMb) {
    if (typeof chip !== 'string' || !Number.isSafeInteger(flashMb) || !Number.isSafeInteger(psramMb))
        throw new Error('Expected a chip and measured integer capacities');
    const env = chip + '-F' + flashMb + 'R' + psramMb;
    if (!targets.includes(env)) throw new Error('Unsupported capacity: ' + env);
    return env;
}

function identity(input, profile = undefined) {
    const alias = aliases.get(input);
    const env = alias ? profiles.get(alias) : input;
    if (alias && profile !== undefined && profile !== alias) throw new Error('Conflicting board profile');
    const boardProfile = profile === undefined ? alias : profile;
    if (boardProfile !== undefined && (!profiles.has(boardProfile) || profiles.get(boardProfile) !== env))
        throw new Error('Incompatible board profile');
    const variant = boardProfile === 'osptek-touch-lcd-4-pro' ? 'osptek4pro' : boardProfile;
    const parts = /^(esp32(?:c3|c6|s3|p4)?)-F(4|8|16|32)R(0|2|4|8|16|32)$/.exec(env);
    if (!parts || parts[0] !== env) throw new Error('Invalid build environment: ' + input);
    const [, chip, flash, ram] = parts;
    return { env, chip, flashMb: Number(flash), psramMb: Number(ram), partitionId: flash + 'MB',
        boardProfile, known: targets.includes(env) || development.includes(env),
        imageId: variant ? env + '/' + variant : env, approved: !variant && official.includes(env) };
}

function checkRelease(manifest) {
    const keys = ['schemaVersion', 'framework', 'generatedAt', 'gitSha', 'outputDir', 'environments'];
    if (Object.keys(manifest).some(key => !keys.includes(key)) ||
        (Object.hasOwn(manifest, 'schemaVersion') && manifest.schemaVersion !== 1) ||
        ![undefined, 'pio', 'idf'].includes(manifest.framework) || !Array.isArray(manifest.environments))
        throw new Error('Unknown or ambiguous release manifest schema');
    for (const entry of manifest.environments) {
        if (entry.framework !== manifest.framework) throw new Error('Mixed framework release');
        if (entry.framework === 'idf') {
            if (typeof entry.source !== 'string' || !/^[a-f0-9]{64}$/.test(entry.source) ||
                entry.source !== manifest.environments[0].source || typeof entry.build !== 'string' ||
                !/^\d{8}T\d{12}Z$/.test(entry.build)) throw new Error('Invalid or mixed IDF inputs');
        } else if (Object.hasOwn(entry, 'source') || Object.hasOwn(entry, 'build')) {
            throw new Error('Unexpected IDF receipt');
        }
    }
}

function checkEntry(entry, seen, version = 1) {
    const id = identity(entry.environment ?? entry.env);
    const { env, chip, flashMb, psramMb, partitionId, imageId } = id;
    const file = 'fastbee-' + env + '.bin';
    if (!id.approved || seen.has(env)) throw new Error('Unapproved or duplicate environment: ' + env);
    // The approved set contains generic images only. Never strip compatibility
    // constraints from a board-specific release during conversion.
    const fields = ['name', 'role', 'variant', 'env', 'imageId', 'partitionId', 'sizeBytes',
        'sha256', 'path', 'address', 'flashMb', 'psramMb', 'psramBus'];
    const bus = { 'esp32s3-F8R8': 'qspi', 'esp32s3-F16R8': 'opi' }[env];
    if (Object.hasOwn(entry, 'psramBus') && entry.psramBus !== bus)
        throw new Error(env + ': incompatible psramBus');
    if (version === 1) fields.push('environment', 'chip', 'framework', 'source', 'build',
        'flashMB', 'psramMB', 'filesystemProfile',
        'hardware', 'partition', 'otaCapable', 'otaSlots', 'signature', 'releaseFile', 'deployCommand',
        'sourceDir', 'webAssets', 'smokeTest', 'files', 'sizes');
    if (Object.keys(entry).some(key => !fields.includes(key)))
        throw new Error(env + ': unreviewed firmware metadata');
    // The release builder emits a single generic hardware label per environment.
    // Never discard a different label or structured board constraints on export.
    const family = chip === 'esp32' ? 'ESP32' : 'ESP32-' + chip.slice(5).toUpperCase();
    const name = `FastBee ${family} F${flashMb}R${psramMb}`;
    if (entry.name !== name && (version === 2 || (Object.hasOwn(entry, 'name') && entry.name !== env)))
        throw new Error(env + ': incompatible name');
    seen.add(env);
    const expected = { chip, variant: chip, env, imageId, flashMB: flashMb, flashMb,
        hardware: family + ' ' + flashMb + 'MB Flash' + (psramMb ? ' + ' + psramMb + 'MB PSRAM' : ''),
        psramMB: psramMb, psramMb, partitionId, partition: 'partitions/' + partitionId + '.csv',
        role: 'merged', address: '0x0', sizeBytes: flashMb * 1048576,
        otaCapable: flashMb !== 4, otaSlots: flashMb === 4 ? 1 : 2, filesystemProfile: 'unified' };
    for (const key of Object.keys(expected)) {
        if (Object.hasOwn(entry, key) && entry[key] !== expected[key])
            throw new Error(env + ': incompatible ' + key);
    }
    if (version === 2) {
        for (const key of ['variant', 'env', 'imageId', 'flashMb', 'psramMb', 'partitionId',
            'role', 'address', 'sizeBytes']) {
            if (entry[key] !== expected[key]) throw new Error(env + ': missing ' + key);
        }
        if (entry.path !== './fim/' + file || typeof entry.sha256 !== 'string' ||
            !/^[a-f0-9]{64}$/.test(entry.sha256)) throw new Error(env + ': invalid path or sha256');
    }
    for (const value of [entry.releaseFile, entry.files?.['factory-with-fs.bin']]) {
        if (value !== undefined && value !== file) throw new Error(env + ': conflicting release file');
    }
    if (entry.path !== undefined && ![file, './fim/' + file, 'fim/' + file].includes(entry.path))
        throw new Error(env + ': invalid image path');
    return { ...id, file, name, size: expected.sizeBytes };
}

module.exports = { identity, environmentFor, targets, official, development, checkRelease, checkEntry };
