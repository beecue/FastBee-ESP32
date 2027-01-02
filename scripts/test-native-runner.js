'use strict';

const assert = require('assert');
const fs = require('fs');
const path = require('path');
const { isWindowsSuccessExit, nativeInvocation, parseSummary } = require('./run-native-tests');
const { parseEnvironments, parseOptions } = require('./run-firmware-tests');

const passed = '\u001b[32m========== 2265 test cases: 2265 succeeded in 00:04:35.017 ==========\u001b[0m';
const failed = '========== 2265 test cases: 2 failed, 2263 succeeded in 00:04:35.017 ==========';

assert.deepStrictEqual(parseSummary(passed), { total: 2265, passed: 2265, failed: 0 });
assert.strictEqual(parseSummary(failed), null, 'a failed summary must not resemble the all-passed form');
assert.strictEqual(isWindowsSuccessExit(-1, passed, 'win32'), true);
assert.strictEqual(isWindowsSuccessExit(4294967295, passed, 'win32'), true);
assert.strictEqual(isWindowsSuccessExit(1, passed, 'win32'), false);
assert.strictEqual(isWindowsSuccessExit(-1, failed, 'win32'), false);
assert.strictEqual(isWindowsSuccessExit(-1, passed, 'linux'), false);
const windowsInvocation = nativeInvocation('win32');
assert.strictEqual(windowsInvocation.command, 'powershell.exe');
assert.ok(windowsInvocation.args.some((arg) => arg.endsWith(path.join('scripts', 'test-all.ps1'))));
assert.deepStrictEqual(windowsInvocation.args.slice(-2), ['-Checks', 'native']);
assert.deepStrictEqual(nativeInvocation('linux'), { command: 'pio', args: ['test', '-e', 'native'] });

const testAll = fs.readFileSync(path.join(__dirname, 'test-all.ps1'), 'utf8');
assert.ok(testAll.includes('Remove-Item -LiteralPath $stdoutFile, $stderrFile'),
    'native runner must remove stale logs before each run');
assert.ok(testAll.includes('$nativeTestArguments = @("-m", "platformio", "test", "-e", "native")'),
    'Windows native runner must wait on the PlatformIO Python process, not the pio.exe launcher');
assert.ok(testAll.includes('$logContent += Get-Content -Path $stderrFile'),
    'native runner must parse a summary emitted on stderr');
assert.ok(testAll.includes('$nativeExitCode -eq 0 -or') &&
    testAll.includes('$nativeExitCode -eq -1 -or') &&
    testAll.includes('$nativeExitCode -eq 4294967295'),
    'native runner must accept signed and unsigned Windows all-passed exit statuses');

const sample = ['esp32-F4R0', 'esp32s3-F16R8'];
const release = Object.keys(require('./idf/libraries.json')).filter(key => key !== 'common').sort();
assert.strictEqual(release.length, 10);
assert.deepStrictEqual(parseEnvironments([]), sample);
assert.deepStrictEqual(parseOptions([]).environments, sample);
assert.deepStrictEqual(parseOptions(['--framework=pio']).environments, sample);
for (const flags of [['--all'], ['--framework=pio', '--all'], ['--archive-only'], ['--all', '--archive-only']]) {
    assert.deepStrictEqual(parseOptions(flags).environments.sort(), release);
    assert.deepStrictEqual(parseOptions([...flags, 'esp32c6-F8R0']).environments, ['esp32c6-F8R0']);
}
for (const env of release) assert.deepStrictEqual(parseOptions([env]).environments, [env]);
for (const env of ['esp32p4-F16R32', 'esp32p4-F32R32', 'esp32s3-F16R8-osptek4pro',
    'esp32s3-F16R8-screen', 'esp32s3-F16R8-rgb-xip40-v12']) {
    assert.throws(() => parseOptions(['--all', 'esp32-F4R0', env]), /Unknown firmware environment/);
}
assert.throws(() => parseOptions(['--archive-only', '']), /Missing firmware environment/);
assert.throws(() => parseOptions(['esp32-F4R0,']), /Missing firmware environment/);
assert.deepStrictEqual(parseOptions(['esp32-F4R0,esp32c3-F4R0', 'esp32-F4R0']).environments,
    ['esp32-F4R0', 'esp32c3-F4R0']);
assert.strictEqual(parseOptions([]).framework, 'idf');
assert.strictEqual(parseOptions(['--framework=pio']).framework, 'pio');
assert.strictEqual(parseOptions(['--archive-only']).archiveOnly, true);
assert.throws(() => parseOptions(['--framework=pio', '--archive-only']));
assert.throws(() => parseOptions(['--framework=unknown']));
assert.throws(() => parseOptions(['--framework=pio', '--framework=idf']));
assert.deepStrictEqual(parseEnvironments(['esp32c3-F4R0']), ['esp32c3-F4R0']);
assert.deepStrictEqual(parseEnvironments(['esp32-F4R0,esp32c3-F4R0']), ['esp32-F4R0', 'esp32c3-F4R0']);
assert.throws(() => parseEnvironments(['unknown']), /Unknown firmware environment/);

if (process.platform === 'win32') {
    const { spawnSync } = require('child_process');
    const ROOT = path.resolve(__dirname, '..');
    const fixture = path.join(ROOT, 'tmp', `native-toolchain-path-probe-${process.pid}`);
    fs.rmSync(fixture, { recursive: true, force: true });
    fs.mkdirSync(fixture, { recursive: true });
    for (const name of ['gcc.exe', 'g++.exe', 'ld.exe']) fs.writeFileSync(path.join(fixture, name), '');
    const command = `
$names = @('Test-CommandAvailable', 'Get-NativeToolchainBinCandidates', 'Ensure-NativeToolchainPath')
$tokens = $null
$errors = $null
$ast = [System.Management.Automation.Language.Parser]::ParseFile($env:FASTBEE_TEST_ALL_SCRIPT, [ref]$tokens, [ref]$errors)
$definitions = $ast.FindAll({ param($node) $node -is [System.Management.Automation.Language.FunctionDefinitionAst] -and $names -contains $node.Name }, $true)
$IsWin = $true
. ([ScriptBlock]::Create(($definitions | ForEach-Object { $_.Extent.Text }) -join [Environment]::NewLine))
Ensure-NativeToolchainPath
$first = ($env:Path -split [System.IO.Path]::PathSeparator)[0]
if (-not [string]::Equals($first, $env:FASTBEE_EXPECT_TOOLCHAIN_BIN, [System.StringComparison]::OrdinalIgnoreCase)) {
    throw "Native toolchain was not prepended; first PATH entry is $first"
}
`;
    const encoded = Buffer.from(command, 'utf16le').toString('base64');
    const result = spawnSync('powershell.exe', ['-NoProfile', '-ExecutionPolicy', 'Bypass', '-EncodedCommand', encoded], {
        cwd: ROOT,
        encoding: 'utf8',
        env: {
            ...process.env,
            PATH: `${process.env.SystemRoot || 'C:\\Windows'}\\System32\\WindowsPowerShell\\v1.0;${fixture};${process.env.PATH}`,
            FASTBEE_NATIVE_TOOLCHAIN_BIN: '',
            FASTBEE_TEST_ALL_SCRIPT: path.join(ROOT, 'scripts', 'test-all.ps1'),
            FASTBEE_EXPECT_TOOLCHAIN_BIN: fixture
        },
        timeout: 10000
    });
    fs.rmSync(fixture, { recursive: true, force: true });
    assert.strictEqual(result.status, 0, `${result.stdout}\n${result.stderr}`);
}

console.log('FastBee native and firmware runner contracts OK');
