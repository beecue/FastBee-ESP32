'use strict';

const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawnSync } = require('child_process');

const root = path.resolve(__dirname, '..');
const candidates = [
    process.env.FASTBEE_PYTHON,
    path.join(os.homedir(), '.platformio', 'penv', 'Scripts', 'python.exe'),
    path.join(os.homedir(), '.platformio', 'penv', 'bin', 'python'),
    'python3',
    'python'
].filter(Boolean);

const python = candidates.find((candidate) => {
    if (path.isAbsolute(candidate)) return fs.existsSync(candidate);
    return true;
});

if (!python) {
    console.error('No Python 3 interpreter found. Set FASTBEE_PYTHON to a Python 3 executable.');
    process.exit(1);
}

// Reject Python 2 or an outdated Python 3 before running the unittest suite, so a
// stale interpreter earlier on PATH fails with a clear message instead of obscure
// syntax/runtime errors deep inside the tests.
const versionCheck = spawnSync(python, ['--version'], { encoding: 'utf8' });
const versionText = `${versionCheck.stdout || ''}${versionCheck.stderr || ''}`.trim();
const versionMatch = versionText.match(/Python\s+(\d+)\.(\d+)(?:\.(\d+))?/);
if (versionCheck.status !== 0 || !versionMatch) {
    console.error(`Unable to determine the Python version of '${python}' (got: ${versionText || 'no output'}). Set FASTBEE_PYTHON to a Python 3 executable.`);
    process.exit(1);
}
const major = Number(versionMatch[1]);
const minor = Number(versionMatch[2]);
if (major !== 3 || minor < 8) {
    console.error(`Python 3.8 or newer is required, but '${python}' reports '${versionText}'. Set FASTBEE_PYTHON to a Python 3 executable.`);
    process.exit(1);
}

// Host C++ harness tests compile with g++ and run the resulting binaries. When an
// older libstdc++/libgcc (e.g. a bundled Git distribution) appears earlier on PATH,
// Windows loads those DLLs and the binaries fail with 0xC0000135/0xC0000139. Pin the
// compiler's own directory first so the matching runtime is always found.
function compilerRuntimeDir() {
    const finder = process.platform === 'win32' ? 'where' : 'which';
    const found = spawnSync(finder, ['g++'], { encoding: 'utf8' });
    if (found.status !== 0) return null;
    const first = (found.stdout || '').split(/\r?\n/).map((line) => line.trim()).find(Boolean);
    return first ? path.dirname(first) : null;
}

const runtimeDir = compilerRuntimeDir();
const env = { ...process.env, PYTHONDONTWRITEBYTECODE: '1' };
if (runtimeDir) {
    // Copying process.env loses Windows' case-insensitive lookup. Reuse the
    // existing key so spawn never receives both Path and PATH.
    const key = process.platform === 'win32'
        ? Object.keys(env).find((name) => name.toUpperCase() === 'PATH') || 'PATH'
        : 'PATH';
    env[key] = runtimeDir + path.delimiter + (env[key] || '');
}

let args = ['-m', 'unittest', 'discover', '-s', 'test/unit', '-p', 'test_*.py', '-v'];
const p4Only = process.argv[2] === '--drivers-p4';
if (process.argv[2] === '--screen-lvgl') {
    const archive = path.resolve(env.FASTBEE_LVGL_ARCHIVE || path.join(root, 'tmp/fastbee-gui/lvgl.zip'));
    if (!fs.existsSync(archive)) {
        console.error('Missing pinned LVGL 9.2.2 archive. Set FASTBEE_LVGL_ARCHIVE or supply tmp/fastbee-gui/lvgl.zip.');
        process.exit(1);
    }
    const { runNodeScriptUnderFirmwareLock } = require('./firmware-build-lock-runner');
    const status = runNodeScriptUnderFirmwareLock({ label: 'screen-lvgl-regression' });
    if (status !== null) process.exit(status);
    env.FASTBEE_LVGL_ARCHIVE = archive;
    args = ['-m', 'unittest', '-v', 'test.unit.test_screen_probe', 'test.unit.test_screen_panel_layout',
        'test.unit.test_screen_resource_snapshot',
        'test.unit.test_screen_renderer_raster.JcScreenLayoutTests.test_v3_four_page_layout',
        'test.unit.test_screen_renderer_raster.JcScreenLayoutTests.test_v3_voice_launcher_with_runtime_disabled',
        'test.unit.test_screen_renderer_raster.ScreenRendererRasterTests',
        'test.unit.test_screen_stripe_cache', 'test.unit.test_touch_screen_interactions'];
} else if (process.argv[2] === '--drivers' || p4Only) {
    const { runNodeScriptUnderFirmwareLock } = require('./firmware-build-lock-runner');
    const status = runNodeScriptUnderFirmwareLock({ label: 'driver-host-regression' });
    if (status !== null) process.exit(status);
    const { drivers } = require('./driver-inventory-catalog');
    const files = new Set(drivers.filter(d=>!p4Only || ['JD9165','GC2145','GT911','ES8311'].includes(d.id))
        .map(driver => driver.test));
    for (const suite of ['camera_bsp','camera_route_matrix','p4_application_probe','p4_arduino_probe',
        'p4_firmware','jc_build','jc_dsi_patch','jc_layout','jc_v3','gt911_ownership']) {
        files.add('test/unit/test_' + suite + '.py');
    }
    if (!p4Only) for (const suite of ['peripheral_resource_planner', 'sensor_group_execution', 'sensor_publication',
        'legacy_sensor_quality', 'sensor_cache_demand', 'thermostat_runtime', 'motor_travel_admission',
        'action21_single_publish', 'modbus_memory_recovery', 'mqtt_report_queue', 'rule_execution_revision']) {
        files.add('test/unit/test_' + suite + '.py');
    }
    if ([...files].some(file => !file || !fs.existsSync(path.join(root, file)))) {
        throw new Error('Every registered driver requires a runnable host suite');
    }
    // Discover each module by its import name, including helper imports from test/unit.
    env.PYTHONPATH = [path.join(root, 'test/unit'), env.PYTHONPATH].filter(Boolean).join(path.delimiter);
    args = ['-m', 'unittest', '-v', ...Array.from(files, file => path.basename(file, '.py'))];
    args.push('test_screen_renderer_raster.JcScreenLayoutTests',
        'test_feature_config_persistence_contract.FeatureConfigPersistenceContractTests.test_effective_registry_board_profiles');
}
const result = spawnSync(python, args, {
    cwd: root,
    env,
    stdio: 'inherit',
    windowsHide: true
});

if (result.error) {
    console.error(`Unable to start Python interpreter '${python}': ${result.error.message}`);
    process.exit(1);
}
if (result.status === 0 && process.argv[2] !== '--screen-lvgl') {
    const jcWeb = spawnSync(process.execPath, ['test/unit/test_camera_jc_web.cjs'], {
        cwd: root, env, stdio: 'inherit', windowsHide: true
    });
    if (jcWeb.error) throw jcWeb.error;
    if (jcWeb.status !== 0) process.exit(jcWeb.status ?? 1);
}
process.exit(result.status === null ? 1 : result.status);
