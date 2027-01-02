'use strict';

const assert = require('assert');
const { spawnSync } = require('child_process');
const fs = require('fs');
const path = require('path');

const ROOT = path.resolve(__dirname, '..');
const shell = process.platform === 'win32' ? 'powershell' : 'pwsh';
const script = path.join(ROOT, 'scripts', 'test-all.ps1');

function runGuard(extraArgs) {
    const started = Date.now();
    const result = spawnSync(shell, [
        '-NoProfile',
        '-ExecutionPolicy', 'Bypass',
        '-File', script,
        '-Checks', 'device-smoke',
        ...extraArgs
    ], {
        cwd: ROOT,
        encoding: 'utf8',
        timeout: 10000,
        windowsHide: true
    });
    if (result.error) throw result.error;
    return {
        ...result,
        output: `${result.stdout || ''}\n${result.stderr || ''}`,
        elapsedMs: Date.now() - started
    };
}

const missing = runGuard([]);
assert.notStrictEqual(missing.status, 0, 'device smoke without BaseUrl must fail');
assert.match(missing.output, /requires an explicit STA -BaseUrl/);
assert.ok(missing.elapsedMs < 10000, 'missing URL guard must fail before attempting network access');

const ap = runGuard(['-BaseUrl', 'http://192.168.4.1']);
assert.notStrictEqual(ap.status, 0, 'device AP address must fail');
assert.match(ap.output, /refuses the device AP address 192\.168\.4\.1/);
assert.ok(ap.elapsedMs < 10000, 'AP guard must fail before attempting network access');

const apWithPort = runGuard(['-BaseUrl', 'http://192.168.4.1:80/']);
assert.notStrictEqual(apWithPort.status, 0, 'device AP address with port must fail');
assert.match(apWithPort.output, /refuses the device AP address 192\.168\.4\.1/);

const source = fs.readFileSync(script, 'utf8');
assert.match(source, /\[string\]\$DeviceProfile = "unified"/,
    'the unified firmware profile must be the default');
const expansion = source.indexOf('$Checks = @("doctor", "static", "native", "build"');
const earlyGuard = source.indexOf('$requestedDeviceChecks = @(');
const firstStep = source.indexOf('if ($Checks -contains "doctor")');
assert.ok(expansion >= 0 && earlyGuard > expansion && earlyGuard < firstStep,
    'all-mode device target validation must run before the first expensive test step');

const packageJson = JSON.parse(fs.readFileSync(path.join(ROOT, 'package.json'), 'utf8'));
assert.strictEqual(packageJson.scripts.test, 'npm run test:host',
    'npm test must remain the host regression entry point');
assert.match(packageJson.scripts['test:regression'], /npm run test:host/,
    'test:regression must include host regression');
assert.match(packageJson.scripts['test:regression'], /npm run test:native/,
    'test:regression must include native regression');
assert.match(packageJson.scripts['test:web-assets'],
    /--env=esp32-F4R0 --stage-dir=\.pio\/test-fs-stage-no-psram/,
    'Web asset regression must stage a no-PSRAM factory image');
assert.match(packageJson.scripts['test:web-assets'],
    /test-gzip-www-contract\.js --stage-dir=\.pio\/test-fs-stage-no-psram/,
    'Web asset regression must verify no-PSRAM factory defaults');

const documentedReleaseCommand =
    'powershell -ExecutionPolicy Bypass -Command ".\\scripts\\test-all.ps1 -Checks static,native,build,artifacts"';
for (const relativePath of ['README.md', 'README.en.md', 'test/README.md']) {
    const document = fs.readFileSync(path.join(ROOT, relativePath), 'utf8');
    assert.ok(document.includes(documentedReleaseCommand),
        `${relativePath} must document the verified release regression command`);
}

// Only the real parameter declarations are needed. Both scripts run as offline
// stubs inside the fixture, with no device, account or network access.
function checkDeviceChecks(project, scripts, env) {
    for (const kind of ['smoke', 'soak']) {
        const name = kind + '-test-device.ps1';
        const child = fs.readFileSync(path.join(ROOT, 'scripts', name), 'utf8');
        const start = child.indexOf('[CmdletBinding()]');
        const end = child.indexOf('$ErrorActionPreference = "Stop"');
        assert.ok(start >= 0 && end > start, 'Device check parameter block missing');
        const stub = child.slice(start, end) + `
            if ($PID -ne $global:FixturePid -or $Password -cne $global:FixtureMarker -or
                [Environment]::CommandLine.Contains($Password)) { throw 'Credential propagation changed' }
            if ($BaseUrl -ne 'http://192.0.2.1' -or $Username -ne 'fixture' -or $Profile -ne 'unified' -or
                $TimeoutSec -ne 7 -or $RetryCount -ne 0 -or $DelayMs -ne 11 -or
                !$RequireNetworkConnected -or !$RequireMqttConnected) { throw 'Common arguments changed' }
            if ('${kind}' -eq 'soak' -and (
                $Rounds -ne 3 -or $StabilityPreset -ne 'release' -or
                $ReportPath -notlike '*soak-unified-*.csv' -or
                !$PSBoundParameters.ContainsKey('MaxUptimeResetCount') -or $MaxUptimeResetCount -ne 0 -or
                $MaxFailureRatePercent -ne 0.5 -or $MinHeapFreeBytes -ne 18000 -or
                $PSBoundParameters.ContainsKey('MaxP95LatencyMs') -or
                $PSBoundParameters.ContainsKey('MaxPsramFreeDropBytes')
            )) { throw 'Soak overrides changed' }
            Write-Host "fixture-${kind} received $Password"
            if ($global:FixtureMode -eq 'throw') { throw "fixture-${kind} failed $Password" }
            if ($global:FixtureMode -eq 'exit') { exit 9 }
        `;
        fs.writeFileSync(path.join(scripts, name), stub);
    }
    for (const mode of ['pass', 'throw', 'exit']) {
        const marker = require('crypto').randomUUID() + ' & $()';
        const result = spawnSync(shell, ['-NoProfile', '-ExecutionPolicy', 'Bypass', '-Command', `
            $global:FixturePid = $PID
            $global:FixtureMode = '${mode}'
            $global:FixtureMarker = $env:FASTBEE_TEST_DEVICE_CANARY
            Remove-Item Env:FASTBEE_TEST_DEVICE_CANARY
            $global:LASTEXITCODE = 23
            $options = @{
                Checks = @('device-smoke', 'device-soak')
                BaseUrl = 'http://192.0.2.1'
                Username = 'fixture'
                Password = $global:FixtureMarker
                TimeoutSec = 7
                RetryCount = 0
                DelayMs = 11
                RequireNetworkConnected = $true
                RequireMqttConnected = $true
                SoakRounds = 3
                StabilityPreset = 'release'
                MaxUptimeResetCount = 0
                MaxFailureRatePercent = 0.5
                MinHeapFreeBytes = 18000
                ContinueOnError = $true
            }
            & ./scripts/test-all.ps1 @options
        `], {cwd:project, env:{...env, FASTBEE_TEST_DEVICE_CANARY:marker}, encoding:'utf8',
            timeout:15000, windowsHide:true});
        if (result.error) throw result.error;
        const output = result.stdout + result.stderr;
        // Do not include captured output in failed assertions, even for the fake value.
        assert.ok(!output.includes(marker.split(' ')[0]), 'Device test printed the credential marker');
        assert.strictEqual(result.status === 0, mode === 'pass', 'Unexpected device matrix outcome: ' + mode);
        for (const kind of ['smoke', 'soak']) {
            assert.ok(output.includes('fixture-' + kind + ' received [redacted]'), kind + ' stub did not run safely');
            assert.ok(output.includes((mode === 'pass' ? 'PASS' : 'FAIL') + ' device-' + kind),
                kind + ' status mismatch: ' + mode);
            if (mode === 'throw') assert.ok(output.includes('fixture-' + kind + ' failed [redacted]'));
            if (mode === 'exit') assert.ok(output.includes('Device ' + kind + ' check exited with code 9'));
        }
    }
}

function checkArtifactGate() {
    const temporary = path.join(ROOT, 'tmp');
    fs.mkdirSync(temporary, { recursive: true });
    const project = fs.mkdtempSync(path.join(temporary, 'fastbee-artifact-gate-'));
    try {
        const scripts = path.join(project, 'scripts');
        fs.mkdirSync(path.join(scripts, 'lib'), { recursive: true });
        for (const file of ['test-all.ps1', 'firmware-build-lock.ps1', 'lib/pio-runner.ps1']) {
            fs.copyFileSync(path.join(ROOT, 'scripts', file), path.join(scripts, file));
        }
        // Leave both real entry points, lock, gate and exit handling intact.
        // Substitute sparse test inputs for the entire build/archive phase.
        const build = fs.readFileSync(path.join(ROOT, 'scripts/build-all-artifacts.ps1'), 'utf8');
        const start = build.indexOf('$OutputPath = Resolve-ProjectPath $OutputDir');
        const end = build.indexOf('$ReportPath = Join-Path $ProjectDir "artifacts\\build-size-report.json"');
        assert.ok(start > 0 && end > start);
        fs.writeFileSync(path.join(scripts, 'build-all-artifacts.ps1'), build.slice(0, start) +
            'function node { throw "Unexpected build or sync" }\n' + build.slice(end));
        // The fixture has its own repository lock. Never borrow a different root's lock.
        const env = Object.fromEntries(Object.entries(process.env)
            .filter(([name]) => !/^FASTBEE_FIRMWARE_LOCK_/i.test(name)));
        checkDeviceChecks(project, scripts, env);
        // Exercise the actual build branch with local command stubs. Firmware-only
        // PIO must never inspect an old deploy tree or build a filesystem.
        const pinned = require('./platformio-core-pin.json').platformioCore;
        fs.copyFileSync(path.join(ROOT, 'scripts/platformio-core-pin.json'), path.join(scripts, 'platformio-core-pin.json'));
        function buildCommands(flags, checks = 'build') {
            const result = spawnSync(shell, ['-NoProfile', '-ExecutionPolicy', 'Bypass', '-Command', `
                function pio {
                    $global:LASTEXITCODE = 0
                    if ($args[0] -eq '--version') { return 'PlatformIO ${pinned}' }
                    Write-Host "mock-pio $args"
                }
                function node { $global:LASTEXITCODE = 0; Write-Host "mock-node $args" }
                & ./scripts/test-all.ps1 -Checks ${checks} ${flags}
            `], {cwd:project, env, encoding:'utf8', timeout:15000, windowsHide:true});
            if (result.error) throw result.error;
            return {status:result.status, output:result.stdout + result.stderr};
        }
        const sample = ['esp32-F4R0', 'esp32s3-F16R8'];
        const release = require('./test-build-artifacts').SUPPORTED_ENVIRONMENTS;
        function checkTargets(flags, expected, checks = 'build') {
            const {status, output} = buildCommands(flags, checks);
            assert.strictEqual(status, 0, output);
            if (checks.includes('build')) {
                const invocation = output.match(/^mock-node .*run-firmware-tests\.js --framework=idf (.+)$/m);
                assert.ok(invocation, output);
                assert.deepStrictEqual(invocation[1].trim().split(/\s+/), expected);
            }
            if (checks.includes('artifacts')) {
                const archived = output.match(/^mock-archive (.+)$/m);
                assert.ok(archived, output);
                assert.deepStrictEqual(archived[1].trim().split(/\s+/), expected);
            }
        }
        checkTargets('', sample);
        checkTargets('-AllEnvironments', release);
        checkTargets("-Environments 'esp32c6-F8R0,esp32c3-F4R0'", ['esp32c6-F8R0', 'esp32c3-F4R0']);
        for (const target of ['esp32p4-F16R32', 'esp32p4-F32R32', 'esp32s3-F16R8-osptek4pro']) {
            const rejected = buildCommands('-Framework pio -Environments esp32-F4R0,' + target);
            assert.notStrictEqual(rejected.status, 0);
            assert.match(rejected.output, /unapproved firmware environment/);
            assert.doesNotMatch(rejected.output, /mock-node|mock-pio/);
        }
        const fast = buildCommands('-Framework pio -SkipFs');
        assert.strictEqual(fast.status, 0, fast.output);
        assert.deepStrictEqual(Array.from(fast.output.matchAll(/mock-pio run -e (\S+) --silent/g), m => m[1]), sample);
        assert.doesNotMatch(fast.output, /mock-node|buildfs/);
        const full = buildCommands('-Framework pio -Environments esp32-F4R0');
        assert.strictEqual(full.status, 0, full.output);
        assert.match(full.output, /mock-pio .*buildfs[\s\S]*mock-node .*test-build-artifacts\.js .*--current-build --framework=pio/);
        const idf = buildCommands('-SkipFs');
        assert.notStrictEqual(idf.status, 0);
        assert.match(idf.output, /-SkipFs requires -Framework pio/);
        assert.doesNotMatch(idf.output, /mock-node|mock-pio/);
        const baseline = path.join(scripts, '.pio/build-baseline-idf.json');
        const readBaseline = () => fs.existsSync(baseline) ? fs.readFileSync(baseline, 'utf8') : null;
        function check(sizes, expected, extra = '') {
            const previous = readBaseline();
            for (const [name, bytes] of Object.entries(sizes)) {
                const file = path.join(project, 'dist/firmware', name, 'firmware.bin');
                fs.mkdirSync(path.dirname(file), { recursive: true });
                fs.writeFileSync(file, '');
                fs.truncateSync(file, bytes);
            }
            const result = spawnSync(shell, ['-NoProfile', '-ExecutionPolicy', 'Bypass', '-Command',
                '& ./scripts/test-all.ps1 -Checks artifacts -Framework idf -SkipBuildForArtifacts ' +
                '-Environments ' + Object.keys(sizes).join(',') + ' ' + extra
            ], { cwd: project, env, encoding: 'utf8', timeout: 30000, windowsHide: true });
            if (result.error) throw result.error;
            const output = result.stdout + result.stderr;
            const report = JSON.parse(fs.readFileSync(path.join(project, 'artifacts/build-size-report.json'), 'utf8'));
            const blocked = expected === 'BLOCKED';
            assert.strictEqual(report.gateSummary, expected, output);
            assert.deepStrictEqual({
                failed: result.status !== 0, stepFailed: output.includes('FAIL artifacts'),
                passed: output.includes('Test matrix passed'), baselineChanged: readBaseline() !== previous
            }, { failed: blocked, stepFailed: blocked, passed: !blocked, baselineChanged: !blocked }, output);
            return report;
        }
        const a = 'esp32c3-F4R0', b = 'esp32c6-F4R0', unit = 1024 * 1024;
        const first = check({ [a]: Math.ceil(0x340000 * 0.9803) }, 'BLOCKED');
        assert.strictEqual(first[a].gate, 'block');
        check({ [a]: unit / 2, [b]: unit / 2 }, 'PASSED');
        // One byte beyond the combined limit must survive report rounding.
        const combined = { [a]: 1.5 * unit, [b]: 1.5 * unit + 1 };
        check(combined, 'BLOCKED', '-ContinueOnError');
        check(combined, 'BLOCKED');
        // Another target shrinking must not cancel a per-image block.
        check({ [a]: 2.5 * unit + 1, [b]: unit / 4 }, 'BLOCKED');
        check({ [a]: unit + 1 }, 'WARNING');
        assert.strictEqual(JSON.parse(readBaseline())[b].total, unit / 2);

        // Capture the archive handoff separately from the size gate. A combined
        // build must reuse its receipts for exactly the targets just selected.
        fs.writeFileSync(path.join(scripts, 'build-all-artifacts.ps1'), `
            param([string[]]$Environments, [string]$Framework, [switch]$SkipBuild)
            if ($Framework -ne 'idf' -or !$SkipBuild) { throw 'Expected IDF receipt reuse' }
            Write-Host "mock-archive $Environments"
            $global:LASTEXITCODE = 0
        `);
        checkTargets('', release, 'build,artifacts');
        checkTargets('-SkipBuildForArtifacts', release, 'artifacts');
        checkTargets('-AllEnvironments -Environments esp32c6-F8R0', ['esp32c6-F8R0'], 'build,artifacts');
    } finally {
        assert.strictEqual(path.dirname(fs.realpathSync(project)), fs.realpathSync(temporary));
        fs.rmSync(project, { recursive: true, force: true });
    }
}

checkArtifactGate();
console.log('FastBee test entry contract OK: commands aligned, STA required, AP refused, artifact gate enforced');
