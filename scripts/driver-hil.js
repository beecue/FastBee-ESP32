'use strict';

const net = require('node:net');
const { runNodeScriptUnderFirmwareLock } = require('./firmware-build-lock-runner');
const { readPacket, parsePacket } = require('./driver-hil-evidence');

function requireSafe(condition, code) {
    if (!condition) throw new Error(code);
}

// One fixed read. No discovery, credentials, redirects, retries or control paths.
async function diagnose(plan, transport = fetch, timeout = 5000) {
    requireSafe(plan?.mode === 'B' && plan.authorized === true, 'AUTHORIZATION_REQUIRED');
    requireSafe(plan.operation === 'identity' && Object.keys(plan).every(key =>
        ['mode', 'authorized', 'operation', 'ip', 'mac', 'chip', 'fromMs', 'untilMs', 'firmwareVersion'].includes(key)), 'OUT_OF_SCOPE');
    const { ip, mac, chip, fromMs, untilMs } = plan;
    const now = Date.now();
    requireSafe(Number.isSafeInteger(fromMs) && Number.isSafeInteger(untilMs) &&
        fromMs>0 && fromMs<=now && now<untilMs, 'AUTHORIZATION_WINDOW');
    const version = /^[\w.+-]{1,48}$/;
    requireSafe(!Object.hasOwn(plan,'firmwareVersion') ||
        (typeof plan.firmwareVersion==='string' && version.test(plan.firmwareVersion)), 'INVALID_TARGET');
    requireSafe(net.isIPv4(ip) && /^(10\.|192\.168\.|172\.(1[6-9]|2\d|3[01])\.)/.test(ip)
        && !/\.(0|255)$/.test(ip) && typeof mac === 'string'
        && /^[\da-f][02468ace](:[\da-f]{2}){5}$/i.test(mac) && mac !== '00:00:00:00:00:00'
        && typeof chip === 'string' && /^ESP32[\w-]{0,24}$/.test(chip), 'INVALID_TARGET');
    requireSafe(Number.isSafeInteger(timeout) && timeout>0 && timeout<=5000, 'OUT_OF_SCOPE');
    const signal = AbortSignal.timeout(Math.min(timeout,untilMs-now));
    const url = 'http://' + ip + '/api/system/info';
    const response = await transport(url,
        { method: 'GET', redirect: 'error', signal, credentials: 'omit' });
    requireSafe(response.status === 200 && response.body && !response.redirected &&
        (!response.url || response.url===url), 'HTTP_FAILED');
    const length = response.headers.get('content-length');
    const encoded = response.headers.get('content-encoding');
    if (length!==null) requireSafe(/^\d+$/.test(length) && Number(length)<=65536, 'BODY_LIMIT');
    let size = 0;
    const chunks = [];
    for await (const chunk of response.body) {
        size += chunk.length;
        requireSafe(size <= 65536, 'BODY_LIMIT');
        chunks.push(chunk);
    }
    signal.throwIfAborted();
    requireSafe(Date.now()>=fromMs && Date.now()<untilMs,'AUTHORIZATION_WINDOW');
    if (length!==null && (!encoded || encoded==='identity'))
        requireSafe(Number(length)===size,'INCOMPLETE_BODY');
    const { data, success } = parsePacket(Buffer.concat(chunks));
    requireSafe(success === true && data?.network?.connected === true && data.network.ipAddress === ip
        && typeof data.network.macAddress==='string' && data.network.macAddress.toUpperCase() === mac.toUpperCase()
        && data.device?.chipModel === chip, 'IDENTITY_MISMATCH');
    const { freeHeap, firmwareVersion } = data.device;
    const uptimeMs = data.uptime?.ms;
    requireSafe(Number.isSafeInteger(freeHeap) && freeHeap >= 0 && Number.isSafeInteger(uptimeMs) && uptimeMs >= 0
        && typeof firmwareVersion === 'string' && version.test(firmwareVersion), 'INVALID_STATUS');
    requireSafe(!plan.firmwareVersion || firmwareVersion===plan.firmwareVersion,'VERSION_MISMATCH');
    return { mode: 'B', identity: 'PASS', chip, firmwareVersion, freeHeap, uptimeMs,
        physical: 'NOT_RUN', at: new Date().toISOString() };
}

async function main() {
    const args = process.argv.slice(2);
    if (!args.length) return console.log('A offline: npm run test:drivers  |  B --readonly plan.json  |  C/D/E BLOCKED');
    requireSafe(args.length === 2 && args[0] === '--readonly', 'OUT_OF_SCOPE');
    const status = runNodeScriptUnderFirmwareLock({ label: 'driver-hil-readonly' });
    if (status !== null) return void (process.exitCode = status);
    const plan = readPacket(args[1]);
    console.log(JSON.stringify(await diagnose(plan)));
}

if (require.main === module) main().catch(error => {
    const reason = /^(AUTHORIZATION_REQUIRED|AUTHORIZATION_WINDOW|OUT_OF_SCOPE|INVALID_TARGET|HTTP_FAILED|BODY_LIMIT|INCOMPLETE_BODY|INVALID_STATUS|IDENTITY_MISMATCH|VERSION_MISMATCH)$/.test(error.message)
        ? error.message : ['TimeoutError', 'AbortError'].includes(error.name) ? 'TIMEOUT' : 'READ_FAILED';
    console.error(JSON.stringify({ status: 'BLOCKED', reason, at: new Date().toISOString() }));
    process.exitCode = 1;
});
module.exports = { diagnose };
