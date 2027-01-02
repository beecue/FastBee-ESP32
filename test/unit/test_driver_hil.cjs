const { test } = require('node:test');
const assert = require('node:assert/strict');
const { diagnose } = require('../../scripts/driver-hil');
const plan = { mode: 'B', authorized: true, operation: 'identity', ip: '192.168.20.6',
    fromMs: Date.now()-60000, untilMs: Date.now()+60000,
    mac: '02:11:22:33:44:55', chip: 'ESP32-S3' };
const info = { device: { chipModel: plan.chip, freeHeap: 50000, firmwareVersion: '1.0.0' },
    uptime: { ms: 61000 }, network: { connected: true,
    ipAddress: plan.ip, macAddress: plan.mac, ssid: 'omit-me' } };
for (const change of [{ authorized: false }, { authorized: 'true' }, { mode: 'C' }, { mode: 'D' },
    { mode: 'E' }, { operation: 'restart' }, { path: '/api/config' }, { ip: '127.0.0.1' }, { mac: '' },
    { fromMs: undefined }, { untilMs: 1 }, { fromMs: plan.untilMs + 1 }, {untilMs:'forever'},
    { firmwareVersion:'bad version' }]) {
    test('deny before I/O ' + JSON.stringify(change), async () => {
        let calls = 0;
        await assert.rejects(diagnose({ ...plan, ...change }, () => calls++), /AUTHORIZATION|SCOPE|TARGET/);
        assert.equal(calls, 0);
    });
}
test('one read and sanitized report', async () => {
    let calls = 0;
    const result = await diagnose(plan, (url, options) => {
        calls++;
        assert.equal(url, 'http://192.168.20.6/api/system/info');
        assert.equal(options.method, 'GET');
        assert.equal(options.redirect, 'error');
        return Response.json({ success: true, data: info });
    });
    assert.equal(calls, 1);
    assert.equal(result.identity, 'PASS');
    assert.equal(result.physical, 'NOT_RUN');
    assert.doesNotMatch(JSON.stringify(result), /omit-me|192\.168|02:11/);
});
for (const change of [{ chip: 'ESP32' }, { mac: '02:11:22:33:44:56' }, { ip: '192.168.20.7' }]) {
    test('reject mismatch ' + Object.keys(change), async () => {
        await assert.rejects(diagnose({ ...plan, ...change }, () => Response.json({ success: true, data: info })), /MISMATCH/);
    });
}
test('status requires explicit success and real measurements', async () => {
    for (const success of [undefined, false, 0, 'false']) {
        await assert.rejects(diagnose(plan, () => Response.json({ success, data: info })), /MISMATCH/);
    }
    await assert.rejects(diagnose(plan, () => Response.json({ success: true, data: { ...info, uptime: {} } })), /INVALID_STATUS/);
});
test('bounded read and incomplete body', async () => {
    await assert.rejects(diagnose(plan, () => new Response('x'.repeat(65537))), /BODY_LIMIT/);
    await assert.rejects(diagnose(plan, () => new Response('{')), /INVALID_JSON/);
    await assert.rejects(diagnose(plan, () => new Response('', { status: 403 })), /HTTP_FAILED/);
});
test('complete identity body and expected firmware must agree', async () => {
    const good = JSON.stringify({success:true,data:info});
    const expected = {...plan,firmwareVersion:info.device.firmwareVersion};
    assert.equal((await diagnose(expected,()=>new Response(good))).identity,'PASS');
    await assert.rejects(diagnose({...expected,firmwareVersion:'2.0'},()=>new Response(good)),/VERSION_MISMATCH/);
    await assert.rejects(diagnose(plan,()=>new Response(good,
        {headers:{'Content-Length':String(good.length+1)}})),/INCOMPLETE_BODY/);
    await assert.rejects(diagnose(plan,()=>new Response('{"success":false,'+good.slice(1))),/DUPLICATE/);
    await assert.rejects(diagnose(plan,()=>new Response(Uint8Array.of(255))),/INVALID_JSON/);
    const moved = new Response(good);
    Object.defineProperty(moved,'redirected',{value:true});
    await assert.rejects(diagnose(plan,()=>moved),/HTTP_FAILED/);
});
test('timeout cancels read', async () => {
    await assert.rejects(diagnose(plan, (_, { signal }) =>
        require('node:timers/promises').setTimeout(1000, null, { signal }), 10), { name: 'AbortError' });
});
test('a response arriving after authorization expires cannot prove identity', async t => {
    const clock = t.mock.method(Date,'now',()=>plan.fromMs+1);
    await assert.rejects(diagnose(plan,()=>{
        clock.mock.mockImplementation(()=>plan.untilMs);
        return Response.json({success:true,data:info});
    }),/AUTHORIZATION_WINDOW/);
});
