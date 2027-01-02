'use strict';

const path = require('node:path');
const { spawnSync } = require('node:child_process');
const { runNodeScriptUnderFirmwareLock } = require('./firmware-build-lock-runner');

const root = path.resolve(__dirname, '..');
const targets = Object.keys(require('./idf/libraries.json')).filter(name => name !== 'common');
const developmentTargets = Object.keys(require('./idf/development.json'));
const buildTargets = [...targets, ...developmentTargets];

function main(args) {
    const [mode, env] = args;
    if (mode === 'prepare' ? args.length !== 1 :
        !['build', 'compare'].includes(mode) || args.length !== 2 || !buildTargets.includes(env)) {
        throw new Error('Unsupported IDF target. Choose one of ' + buildTargets.join(', '));
    }
    const rc = runNodeScriptUnderFirmwareLock({
        label: 'optional-idf-' + mode, environment: env || '', scriptArguments: args
    });
    if (rc !== null) return rc;

    const python = process.env.FASTBEE_IDF_PYTHON || path.join(root, '.pio', 'idf-venv',
        process.platform === 'win32' ? 'Scripts/python.exe' : 'bin/python');
    const entry = path.join(__dirname, 'idf', 'entry.py');
    const result = spawnSync(python, ['-B', '-u', entry, ...args], {
        cwd: root, stdio: 'inherit', windowsHide: true,
        env: { ...process.env, PYTHONUTF8: '1', PYTHONNOUSERSITE: '1', PYTHONPATH: '', PYTHONHOME: '' }
    });
    if (result.error) throw new Error('IDF Python unavailable. See scripts/README.md. ' + result.error.message);
    return Number.isInteger(result.status) ? result.status : 1;
}

if (require.main === module) {
    try {
        process.exitCode = main(process.argv.slice(2));
    } catch (error) {
        console.error(error.message);
        process.exitCode = 1;
    }
}
module.exports = { main };
