'use strict';

/**
 * Keep the Waveshare Touch LCD4 RGB build contract explicit.
 *
 * The display JSON is a run-time configuration while the bounce-buffer size
 * is a compile-time choice.  A build can therefore appear to request 16
 * lines in Web/configuration and still ship a different (or direct-EDMA)
 * backend unless the two artefacts are checked together.
 */

const assert = require('assert');
const fs = require('fs');
const path = require('path');
const { identity } = require('./lib/firmware-identity');
const { parseIni, resolveBuildFlagsFromIni } = require('./web-profile');

const ROOT = path.resolve(__dirname, '..');
const TOUCH_BUNDLE = path.join(ROOT, 'docs', 'examples', 'pending', 'waveshare-s3-touch', 'config');
const CONTRACT_FILE = path.join(TOUCH_BUNDLE, '..', 'rgb-build-contract.json');
const RGB_BACKEND_SOURCE = path.join(ROOT, 'src', 'screen', 'RgbDisplayBackend.cpp');
const PLATFORMIO_INI = path.join(ROOT, 'platformio.ini');

const EXPECTED = Object.freeze({
    backend: 'rgb',
    width: 480,
    height: 480,
    bufferLines: 16,
    rgbFrequency: 12000000,
    environment: 'esp32s3-F16R8',
    boardProfile: 'screen'
});

function readJson(filePath) {
    return JSON.parse(fs.readFileSync(filePath, 'utf8'));
}

function readText(filePath) {
    return fs.readFileSync(filePath, 'utf8');
}

function findTouchDisplay(bundle) {
    const items = Array.isArray(bundle.peripherals) ? bundle.peripherals : [];
    const display = items.find((item) => item && item.type === 56);
    if (!display) throw new Error('Touch LCD4 bundle has no type-56 display');
    return display;
}

function parseCandidateIni(text) {
    const sections = parseIni(text);
    const environments = [...sections.keys()].filter((name) => name.startsWith('env:'));
    if (environments.length !== 1) throw new Error('Expected one RGB candidate environment');
    const section = sections.get(environments[0]);
    // Only the candidate's own build_flags can attest its explicit policy.
    // In particular, build_unflags and a later revision of the base cannot.
    const flags = (section.get('build_flags') || []).flatMap((line) => line.split(/[\s,]+/));
    const sdkLines = text.split(/\r?\n/)
        .map((line) => line.trim())
        .filter((line) => line && !line.startsWith(';'));
    return {
        environment: environments[0].slice(4),
        flags,
        sdkLines,
        text
    };
}

function requireMcpOnly(flags) {
    for (const [macro, value] of [['FASTBEE_ENABLE_AI', 0], ['FASTBEE_ENABLE_MCP_CONFIG', 1]]) {
        const expected = `-D${macro}=${value}`;
        const override = new RegExp(`(?:^|-[DU]\\s*)${macro}\\b`);
        if (!flags.includes(expected) || flags.some((flag) => flag !== expected && override.test(flag))) {
            throw new Error(`RGB touch requires ${expected} without conflicting overrides`);
        }
    }
}

function candidateFromContract(contract) {
    return {
        environment: contract.environment,
        boardProfile: contract.boardProfile,
        flags: [...contract.buildFlags],
        sdkLines: [
            ...contract.sdkConfig,
            ...contract.disabledSdkConfig.map((name) => `# ${name} is not set`)
        ],
        text: JSON.stringify(contract)
    };
}

function validateTouchBuildContract({ bundle, candidateIni, build }) {
    const display = findTouchDisplay(bundle);
    const params = display.params || {};
    const errors = [];
    const fail = (message) => errors.push(message);

    if (params.backend !== EXPECTED.backend) fail(`display backend must be ${EXPECTED.backend}`);
    if (params.width !== EXPECTED.width || params.height !== EXPECTED.height) {
        fail(`display geometry must be ${EXPECTED.width}x${EXPECTED.height}`);
    }
    if (params.bufferLines !== EXPECTED.bufferLines) {
        fail(`display bufferLines must be ${EXPECTED.bufferLines}`);
    }
    if (params.rgbFrequency !== EXPECTED.rgbFrequency) {
        fail(`display rgbFrequency must be ${EXPECTED.rgbFrequency}`);
    }

    const linesFlags = candidateIni.flags.filter((flag) => flag.startsWith('-DFASTBEE_RGB_BOUNCE_LINES='));
    const requireFlags = candidateIni.flags.filter((flag) => flag.startsWith('-DFASTBEE_RGB_REQUIRE_BOUNCE='));
    const expected = identity(EXPECTED.environment, EXPECTED.boardProfile);
    if (identity(candidateIni.environment, candidateIni.boardProfile).imageId !== expected.imageId) {
        fail('candidate environment or RGB profile mismatch');
    }
    if (linesFlags.length !== 1 || linesFlags[0] !== `-DFASTBEE_RGB_BOUNCE_LINES=${EXPECTED.bufferLines}`) {
        fail('candidate ini must set exactly one 16-line FASTBEE_RGB_BOUNCE_LINES macro');
    }
    if (requireFlags.length !== 1 || requireFlags[0] !== '-DFASTBEE_RGB_REQUIRE_BOUNCE=1') {
        fail('candidate ini must require the RGB bounce buffer');
    }
    requireMcpOnly(candidateIni.flags);
    for (const required of [
        'CONFIG_SPIRAM_XIP_FROM_PSRAM=y',
        'CONFIG_SPIRAM_FETCH_INSTRUCTIONS=y',
        'CONFIG_SPIRAM_RODATA=y',
        'CONFIG_LCD_RGB_ISR_IRAM_SAFE=y',
        'CONFIG_ESP32S3_DATA_CACHE_LINE_64B=y'
    ]) {
        if (!candidateIni.sdkLines.includes(required)) fail(`candidate ini is missing ${required}`);
    }
    if (candidateIni.sdkLines.some((line) => line === 'CONFIG_LCD_RGB_RESTART_IN_VSYNC=y')) {
        fail('candidate ini must keep CONFIG_LCD_RGB_RESTART_IN_VSYNC disabled');
    }

    // The backend allocates two 16-bit bounce rows per line: width * lines * 2
    // bytes * two buffers.  Keep the expression visible so a changed geometry
    // cannot silently retain the old 30,720-byte contract.
    const expectedBounceBytes = EXPECTED.width * EXPECTED.bufferLines * 2 * 2;
    if (identity(build.environment, build.boardProfile).imageId !== expected.imageId)
        fail('build report environment or board profile does not match candidate ini');
    if (build.exitCode !== 0) fail('build report must have exitCode=0');
    if (build.sourceStable !== true) fail('build report must prove sourceStable=true');
    if (build.sdkRecompiled !== false) fail('build report must prove sdkRecompiled=false');
    if (build.requestedBounceLines !== EXPECTED.bufferLines) fail('build report requestedBounceLines must be 16');
    if (build.requestedBounceBytes !== expectedBounceBytes) fail('build report requestedBounceBytes must be 30720');
    if (build.bounceRequired !== true) fail('build report must prove bounceRequired=true');
    if (build.lcdRgbRestartInVsync !== false) fail('build report must prove RGB restart-in-vsync is disabled');

    if (errors.length) throw new Error(errors.join('; '));
    return { display, expectedBounceBytes };
}

function clone(value) {
    return JSON.parse(JSON.stringify(value));
}

function validateGenericDefaults(source) {
    assert.match(source, /#ifndef FASTBEE_RGB_BOUNCE_LINES\s+#define FASTBEE_RGB_BOUNCE_LINES 4\b/s,
        'generic RGB backend default must remain four lines');
    assert.match(source, /#ifndef FASTBEE_RGB_REQUIRE_BOUNCE\s+#define FASTBEE_RGB_REQUIRE_BOUNCE 0\b/s,
        'generic RGB backend must keep direct fallback as its default');
}

function expectRejected(label, mutate, fixtures) {
    const broken = {
        bundle: clone(fixtures.bundle),
        candidateIni: clone(fixtures.candidateIni),
        build: clone(fixtures.build)
    };
    mutate(broken);
    assert.throws(
        () => validateTouchBuildContract(broken),
        /./,
        `${label} must be rejected by the touch RGB contract`
    );
}

// Ordinary host checks have no selected build. Never mix a historical r7
// overlay with an r1 report just because both exist in the ignored cache.
function selectedCandidate(args) {
    const options = args.filter((arg) => arg !== '--require-build-report');
    // Preserve the original report selection for the standalone strict flag.
    if (!options.length) return args.length ? 'screen-r1' : null;
    const selection = options[0].match(/^--candidate=(screen-r[0-9]+)$/);
    if (options.length !== 1 || !selection) throw new Error('Expected one --candidate=screen-r<N>');
    return selection[1];
}

function main() {
    const selected = selectedCandidate(process.argv.slice(2));
    const contract = readJson(CONTRACT_FILE);
    const baseIni = readText(PLATFORMIO_INI);
    requireMcpOnly(resolveBuildFlagsFromIni(baseIni, EXPECTED.environment).buildFlags);
    validateGenericDefaults(readText(RGB_BACKEND_SOURCE));
    const fixtures = {
        bundle: readJson(path.join(TOUCH_BUNDLE, 'peripherals.json')),
        candidateIni: candidateFromContract(contract),
        build: {
            environment: contract.environment,
            boardProfile: contract.boardProfile,
            exitCode: 0,
            sourceStable: contract.sourceStable,
            sdkRecompiled: contract.sdkRecompiled,
            requestedBounceLines: contract.requestedBounceLines,
            requestedBounceBytes: contract.requestedBounceBytes,
            bounceRequired: contract.bounceRequired,
            lcdRgbRestartInVsync: contract.lcdRgbRestartInVsync
        }
    };
    const result = validateTouchBuildContract(fixtures);
    if (selected) {
        const text = readText(path.join(ROOT, 'artifacts', `platformio-${selected}.ini`));
        const candidateIni = parseCandidateIni(text);
        const build = readJson(path.join(ROOT, 'artifacts', `${selected}-build.json`));
        assert.strictEqual(build.candidateId, selected, 'RGB report must match the selected candidate');
        validateTouchBuildContract({ bundle: fixtures.bundle, candidateIni, build });
        requireMcpOnly(resolveBuildFlagsFromIni(baseIni + '\n' + text, candidateIni.environment).buildFlags);
    }

    // Reproduce the old overlay without reading historical artifacts on CI.
    const overlay = `[env:${contract.legacyEnvironment}]
build_flags =
    -DFASTBEE_ENABLE_AI=0 -DFASTBEE_ENABLE_MCP_CONFIG=1`;
    requireMcpOnly(parseCandidateIni(overlay).flags);
    assert.throws(() => requireMcpOnly(parseCandidateIni(overlay.replace('AI=0', 'AI=1')).flags),
        /FASTBEE_ENABLE_AI=0/);
    assert.throws(() => requireMcpOnly(parseCandidateIni(overlay.replace('build_flags', 'build_unflags')).flags),
        /FASTBEE_ENABLE_AI=0/);
    assert.strictEqual(selectedCandidate([]), null);
    assert.strictEqual(selectedCandidate(['--require-build-report']), 'screen-r1');
    assert.strictEqual(selectedCandidate(['--candidate=screen-r7']), 'screen-r7');
    assert.throws(() => selectedCandidate(['--candidate=screen-r1', '--candidate=screen-r7']));
    expectRejected('local model enabled alongside the disabled flag', (broken) => {
        broken.candidateIni.flags.push('-DFASTBEE_ENABLE_AI=1');
    }, fixtures);
    expectRejected('MCP bridge removed', (broken) => {
        broken.candidateIni.flags = broken.candidateIni.flags.filter((flag) => flag !== '-DFASTBEE_ENABLE_MCP_CONFIG=1');
    }, fixtures);
    expectRejected('MCP bridge disabled after enable', (broken) => {
        broken.candidateIni.flags.push('-DFASTBEE_ENABLE_MCP_CONFIG=0');
    }, fixtures);
    expectRejected('generic S3 image with no RGB profile', (broken) => {
        broken.build.environment = EXPECTED.environment;
        delete broken.build.boardProfile;
    }, fixtures);
    expectRejected('different RGB profile', (broken) => {
        broken.candidateIni.boardProfile = 'osptek-touch-lcd-4-pro';
    }, fixtures);
    expectRejected('32-line candidate', (broken) => {
        broken.candidateIni.flags = broken.candidateIni.flags.map((flag) =>
            flag.startsWith('-DFASTBEE_RGB_BOUNCE_LINES=') ? '-DFASTBEE_RGB_BOUNCE_LINES=32' : flag);
        broken.build.requestedBounceLines = 32;
        broken.build.requestedBounceBytes = 61440;
    }, fixtures);
    expectRejected('40-line candidate', (broken) => {
        broken.candidateIni.flags = broken.candidateIni.flags.map((flag) =>
            flag.startsWith('-DFASTBEE_RGB_BOUNCE_LINES=') ? '-DFASTBEE_RGB_BOUNCE_LINES=40' : flag);
        broken.build.requestedBounceLines = 40;
        broken.build.requestedBounceBytes = 76800;
    }, fixtures);
    expectRejected('direct-EDMA candidate', (broken) => {
        broken.candidateIni.flags = broken.candidateIni.flags.map((flag) =>
            flag.startsWith('-DFASTBEE_RGB_REQUIRE_BOUNCE=') ? '-DFASTBEE_RGB_REQUIRE_BOUNCE=0' : flag);
        broken.build.bounceRequired = false;
    }, fixtures);
    expectRejected('inconsistent byte count', (broken) => {
        broken.build.requestedBounceBytes = 30720 - 1;
    }, fixtures);
    expectRejected('runtime 32-line display setting', (broken) => {
        broken.bundle.peripherals.find((item) => item.type === 56).params.bufferLines = 32;
    }, fixtures);

    const checked = selected ? `tracked contract + ${selected} ini and report`
        : 'tracked contract + base flags, no generated build verified';
    console.log(`RGB touch build contract OK (${checked}): ${EXPECTED.width}x${EXPECTED.height}, ${EXPECTED.bufferLines} lines, ${result.expectedBounceBytes} bytes`);
}

if (require.main === module) main();

module.exports = {
    EXPECTED,
    parseCandidateIni,
    validateTouchBuildContract
};
