'use strict';

const fs = require('fs');
const { spawnSync } = require('child_process');
const path = require('path');

const { SUPPORTED_ENVIRONMENTS, BuildArtifactsValidator, resolveIdfBuild, sha256 } = require('./test-build-artifacts');
const { runNodeScriptUnderFirmwareLock } = require('./firmware-build-lock-runner');
const developmentTargets = Object.keys(require('./idf/development.json'));

const ROOT = path.resolve(__dirname, '..');

function run(command, args) {
    console.log(`> ${command} ${args.join(' ')}`);
    const result = spawnSync(command, args, {
        cwd: ROOT,
        env: process.env,
        stdio: 'inherit',
        windowsHide: true
    });
    if (result.error) throw new Error(`Unable to start ${command}: ${result.error.message}`);
    if (result.status !== 0) throw new Error(`${command} exited with ${result.status}`);
}

function parseEnvironments(args, all = false) {
    // Explicit targets (including CI matrix jobs) take precedence over defaults.
    const requested = args.length ? args.flatMap(value => value.split(','))
        : all ? SUPPORTED_ENVIRONMENTS : ['esp32-F4R0', 'esp32s3-F16R8'];
    if (!requested.length || requested.some(value => !value)) throw new Error('Missing firmware environment');
    if (args.length && requested.length === 1 && developmentTargets.includes(requested[0])) return requested;
    const invalid = requested.filter((value) => !SUPPORTED_ENVIRONMENTS.includes(value));
    if (invalid.length > 0) throw new Error(`Unknown firmware environment(s): ${invalid.join(', ')}`);
    return [...new Set(requested)];
}

// C8: penv 的 platformio core 必须与 scripts/platformio-core-pin.json 钉版一致，
// 不匹配时在构建前明确报错，而非静默放行后依赖复核偶发失败（D11 证据）。
function assertPioCoreVersion() {
    const pinFile = path.join(__dirname, 'platformio-core-pin.json');
    const pin = JSON.parse(fs.readFileSync(pinFile, 'utf8'));
    const expected = String(pin.platformioCore);
    const result = spawnSync('pio', ['--version'], {
        cwd: ROOT,
        env: process.env,
        encoding: 'utf8',
        windowsHide: true
    });
    const output = `${result.stdout || ''}${result.stderr || ''}`;
    const match = output.match(/(\d+\.\d+\.\d+)/);
    const actual = match ? match[1] : 'unknown';
    if (result.error || result.status !== 0) {
        throw new Error(`Unable to run 'pio --version': ${result.error ? result.error.message : output.trim()}`);
    }
    if (actual !== expected) {
        throw new Error(
            `PlatformIO core 版本与钉版不符：期望 ${expected}（scripts/platformio-core-pin.json），实际 ${actual}。` +
            `请执行：~/.platformio/penv/Scripts/python.exe -m pip install platformio==${expected}`
        );
    }
}

function parseOptions(args) {
    const flags = args.filter(arg => arg.startsWith('--framework='));
    const framework = flags.length ? flags[0].slice('--framework='.length) : 'idf';
    const archiveOnly = args.includes('--archive-only');
    if (flags.length > 1 || !['idf', 'pio'].includes(framework) || (framework === 'pio' && archiveOnly)) {
        throw new Error('Use --framework=idf or --framework=pio. Only IDF supports --archive-only.');
    }
    const targets = args.filter(arg => !flags.includes(arg) && arg !== '--archive-only' && arg !== '--all');
    const environments = parseEnvironments(targets, archiveOnly || args.includes('--all'));
    if (args.includes('--all') && environments.some(env => developmentTargets.includes(env)))
        throw new Error('Build a development environment separately without --all');
    return { framework, archiveOnly, environments };
}

function sameTree(source, target) {
    if (!fs.existsSync(target) || !fs.lstatSync(target).isDirectory()) return false;
    const names = fs.readdirSync(source);
    if (names.length !== fs.readdirSync(target).length) return false;
    return names.every(name => {
        const a = path.join(source, name);
        const b = path.join(target, name);
        return fs.lstatSync(a).isDirectory() ? sameTree(a, b)
            : fs.existsSync(b) && fs.lstatSync(b).isFile() && sha256(a) === sha256(b);
    });
}

function microRosArchivePin(receipt, pioManifest) {
    const pin = receipt.microRosSha256;
    if (pin === undefined && pioManifest.microRosSha256 === undefined) return undefined;
    if (receipt.env !== 'esp32s3-F16R8' || pioManifest.customFeatures !== true ||
        typeof pin !== 'string' || !/^[a-f0-9]{64}$/.test(pin) || pin !== pioManifest.microRosSha256) {
        throw new Error('Invalid or inconsistent micro-ROS archive receipt');
    }
    return pin;
}

function archiveIdf(environment) {
    const checked = resolveIdfBuild(environment);
    const { receipt, files, flashImages } = checked;
    const pioManifest = JSON.parse(fs.readFileSync(receipt.manifest, 'utf8'));
    const development = developmentTargets.includes(environment);
    if (development && (receipt.developmentOnly !== true || pioManifest.developmentOnly !== true))
        throw new Error('Missing development-only receipt for ' + environment);
    const pin = microRosArchivePin(receipt, pioManifest);
    const dist = path.join(ROOT, 'dist', 'firmware');
    const destination = path.join(dist, environment);
    const existing = path.join(destination, 'manifest.json');
    if (fs.existsSync(existing) && !fs.lstatSync(destination).isSymbolicLink() &&
        sameTree(receipt.www, path.join(destination, 'www')) &&
        new BuildArtifactsValidator({ quiet: true }).validateEnvironment(environment, true, checked) &&
        JSON.parse(fs.readFileSync(existing, 'utf8')).microRosSha256 === pin) {
        return;
    }
    const tmp = path.join(ROOT, 'tmp');
    fs.mkdirSync(tmp, { recursive: true });
    fs.mkdirSync(dist, { recursive: true });
    const stage = fs.mkdtempSync(path.join(tmp, 'fastbee-idf-dist-'));
    const target = path.join(stage, environment);
    fs.mkdirSync(target);
    for (const [name, source] of Object.entries(files)) fs.copyFileSync(source, path.join(target, name));
    fs.cpSync(receipt.www, path.join(target, 'www'), { recursive: true });
    const manifest = {
        environment, framework: 'idf', generatedAt: new Date().toISOString(),
        developmentOnly: development || undefined,
        source: receipt.source, build: receipt.build,
        // The verified comparison checks both SDK configurations against the same bus.
        psramBus: pioManifest.psramBus,
        customFeatures: pioManifest.customFeatures,
        microRosSha256: pin,
        partitionTable: 'partitions/' + environment.split('-F')[1].split('R')[0] + 'MB.csv',
        appOffset: flashImages.find(image => image.file === 'firmware.bin').offset,
        filesystemOffset: flashImages.find(image => image.file === 'littlefs.bin').offset,
        flashImages
    };
    fs.writeFileSync(path.join(target, 'manifest.json'), JSON.stringify(manifest, null, 2) + '\n');
    const validator = new BuildArtifactsValidator({ deployDir: stage });
    if (!validator.validateEnvironment(environment, true, checked) || !sameTree(receipt.www, path.join(target, 'www'))) {
        validator.printReport();
        throw new Error('IDF deployment archive validation failed for ' + environment);
    }
    const previous = path.join(stage, 'previous');
    if (fs.existsSync(destination)) fs.renameSync(destination, previous);
    try {
        fs.renameSync(target, destination);
    } catch (error) {
        if (fs.existsSync(previous)) fs.renameSync(previous, destination);
        throw error;
    }
    if (fs.existsSync(previous)) console.log('Previous deployment archive retained at ' + previous);
    else fs.rmdirSync(stage);
}

function main({ framework, archiveOnly, environments }) {
    if (!archiveOnly) assertPioCoreVersion();
    for (const environment of environments) {
        if (framework === 'idf') {
            if (!archiveOnly) {
                for (const action of ['build', 'compare']) {
                    run(process.execPath, [path.join(__dirname, 'optional-idf.js'), action, environment]);
                }
            }
            archiveIdf(environment);
            continue;
        }
        run('pio', ['run', '-e', environment]);
        run('pio', ['run', '-e', environment, '--target', 'buildfs']);
        const validator = new BuildArtifactsValidator({ quiet: false, expectedFramework: framework });
        if (!validator.validateCurrentBuild([environment])) {
            validator.printReport();
            throw new Error(`Artifact validation failed for ${environment}`);
        }
    }
    console.log(`Firmware ${archiveOnly ? 'archive' : 'build'} and filesystem validation passed for ${environments.length} environment(s): ${environments.join(', ')}.`);
}

if (require.main === module) {
    try {
        const options = parseOptions(process.argv.slice(2));
        const lockExitCode = runNodeScriptUnderFirmwareLock({
            label: 'run-firmware-tests',
            environment: options.environments.join(',')
        });
        if (lockExitCode === null) main(options);
        else process.exitCode = lockExitCode;
    } catch (error) {
        console.error(error.message);
        process.exit(1);
    }
}

module.exports = { parseEnvironments, parseOptions, assertPioCoreVersion, microRosArchivePin };
