'use strict';

const assert = require('assert');
const path = require('path');
const { spawnSync } = require('child_process');
const {
    scanCredentialDocument,
    validateForbiddenTracked
} = require('./validate-project-hygiene');

const ROOT = path.resolve(__dirname, '..');

const options = { factoryAPPassword: 'admin123' };
const cleanIssues = [];
scanCredentialDocument('docs/clean-bundle.json', {
    type: 'fastbee-config-bundle',
    files: [
        {
            name: 'network.json',
            content: JSON.stringify({
                staSSID: '',
                staPassword: '',
                apPassword: 'admin123',
                networks: []
            })
        },
        {
            name: 'protocol.json',
            content: JSON.stringify({
                mqtt: { enabled: false, clientId: '', username: '', password: '', mqttSecret: '', authCode: '' }
            })
        },
        {
            name: 'device.json',
            content: JSON.stringify({ deviceId: '', productNumber: 0, userId: '' })
        }
    ]
}, cleanIssues, options);
scanCredentialDocument('data/config/users.json', {
    users: [{ username: 'admin', passwordHash: 'factory-default-hash', salt: 'factory-default-salt' }]
}, cleanIssues, options);
assert.deepStrictEqual(cleanIssues, [], 'sanitized public configuration and factory defaults must pass');

const secretValues = [
    'lab-private-ssid',
    'lab-private-password',
    'custom-ap-password',
    'mqtt-client-identity',
    'mqtt-private-user',
    'mqtt-private-password',
    'live-device-id',
    'live-user-id',
    'nested-mqtt-secret',
    'non-factory-hash'
];
const issues = [];
scanCredentialDocument('docs/bad/network.json', {
    staSSID: secretValues[0],
    staPassword: secretValues[1],
    apPassword: secretValues[2],
    networks: [{ ssid: 'backup-private-ssid', password: 'backup-private-password' }]
}, issues, options);
scanCredentialDocument('docs/bad/protocol.json', {
    mqtt: {
        clientId: secretValues[3],
        username: secretValues[4],
        password: secretValues[5]
    }
}, issues, options);
scanCredentialDocument('docs/bad/device.json', {
    deviceId: secretValues[6],
    productNumber: 1835,
    userId: secretValues[7]
}, issues, options);
scanCredentialDocument('docs/bad/bundle.json', {
    type: 'fastbee-config-bundle',
    files: [{
        name: 'protocol.json',
        content: JSON.stringify({ mqtt: { mqttSecret: secretValues[8] } })
    }]
}, issues, options);
scanCredentialDocument('docs/bad/users.json', {
    users: [{ passwordHash: secretValues[9], salt: 'non-factory-salt' }]
}, issues, options);

assert(issues.some((issue) => issue.includes("'staSSID'")), 'STA identity must be rejected');
assert(issues.some((issue) => issue.includes("'staPassword'")), 'STA password must be rejected');
assert(issues.some((issue) => issue.includes("'apPassword'")), 'custom AP password must be rejected');
assert(issues.some((issue) => issue.includes("'clientId'")), 'MQTT client identity must be rejected');
assert(issues.some((issue) => issue.includes("'deviceId'")), 'device identity must be rejected');
assert(issues.some((issue) => issue.includes('bundle.json::protocol.json')), 'bundle content must be scanned');
assert(issues.some((issue) => issue.includes("'passwordHash'")), 'non-factory authentication hashes must be rejected');
secretValues.forEach((secret) => {
    assert(!issues.some((issue) => issue.includes(secret)), 'credential values must never appear in diagnostics');
});

const gatewayIssues = [];
validateForbiddenTracked(['tools/jc-gb28181/gateway.py', 'tools/jc-gb28181/endpoint.cpp'], gatewayIssues);
assert.deepStrictEqual(gatewayIssues, []);
for (const file of ['tools/other/gateway.py', 'tools/jc-gb28181/build/gateway.py',
    'tools/jc-gb28181/config.json', 'tools/jc-gb28181/test_platform.class', 'tools/jc-gb28181/capture.mp4']) {
    const blocked = [];
    validateForbiddenTracked([file], blocked);
    assert.strictEqual(blocked.length, 1, file);
}

const privatePathIssues = [];
validateForbiddenTracked([
    '.device-config-backups/latest/example/network.json',
    'docs/.device-config-backups/example/network.json'
], privatePathIssues);
assert(privatePathIssues.some((issue) => issue.startsWith('.device-config-backups/')),
    'repository-root device configuration backups must never be tracked');
assert(privatePathIssues.some((issue) => issue.startsWith('docs/.device-config-backups/')),
    'legacy docs device configuration backups must never be tracked');

function assertIgnored(relativePath, expected) {
    const result = spawnSync('git', ['check-ignore', '--no-index', '-q', '--', relativePath],
        { cwd: ROOT, encoding: 'utf8', windowsHide: true });
    assert.ifError(result.error);
    assert.strictEqual(result.status, expected ? 0 : 1,
        relativePath + (expected ? ' must be ignored' : ' must remain trackable') + ': ' + result.stderr);
}

[
    '.device-config-backups/latest/example/network.json', 'docs/.device-config-backups/example.json',
    '.env', '.env.local', 'test/browser/.env.production', 'tmp/test-results/example.json',
    'data/www/index.html.gz', 'data/www/assets/other.png', 'data/www/assets/js/main.js.gz'
].forEach((file) => assertIgnored(file, true));

[
    'data/www/assets/logo.png', 'data/www/assets/favicon.ico', 'web-src/index.html',
    '.env.example', '.env.sample', 'test/browser/.env.template'
].forEach((file) => assertIgnored(file, false));

console.log('FastBee public configuration credential gate contract OK');
