'use strict';

// Offline counterpart of 07-mqtt.spec.ts (status, refresh and save).
// Pass two generated www roots. Load only their final gzip assets, never web-src.
const fs = require('node:fs');
const path = require('node:path');
const { gunzipSync } = require('node:zlib');
const { createHash } = require('node:crypto');
const assert = require('node:assert/strict');
const { MAPPING } = require('./web-private-properties');
const root = process.env.FASTBEE_DEPENDENCY_ROOT || path.resolve(__dirname, '..');
const { chromium } = require(require.resolve('playwright', { paths: [path.join(root, 'test/browser')] }));

async function scenarios({ locale, mapping, full }) {
    const app = window.AppState;
    const prop = name => name in app ? name : mapping[name] || name;
    const byId = id => document.getElementById('mqtt-' + id);
    const result = byId('test-result'), badge = byId('status-badge'), reason = byId('status-reason');
    const refresh = document.querySelector('#mqtt-form [data-action="refreshMqttStatus"]');
    const state = () => app[prop('_mqttStatus')];
    const get = () => app[prop('_mqttStatusRequest')];
    const calls = [], states = [], outcomes = [], reads = [], saves = [];
    const check = (ok, label) => { if (!ok) throw new Error(locale + ': ' + label); };
    const label = (value, zh, en) => check(locale === 'zh' ? value.includes(zh)
        : en.test(value) && !/[\u3400-\u9fff]/.test(value), 'expected localized ' + zh);
    label(refresh.textContent, '刷新状态', /refresh/i);

    // Advance the real callbacks with deterministic time, including 800 ms and 3 s races.
    let now = 100000, id = 0;
    const timers = new Map();
    Date.now = () => now;
    const schedule = (fn, ms, repeat) => {
        timers.set(++id, { fn, at: now + ms, repeat });
        return id;
    };
    window.setTimeout = (fn, ms) => schedule(fn, ms, 0);
    window.setInterval = (fn, ms) => schedule(fn, ms, ms);
    window.clearTimeout = window.clearInterval = key => timers.delete(key);
    const advance = ms => {
        const end = now + ms;
        let running, count = 0;
        while (true) {
            const next = [...timers].sort((a, b) => a[1].at - b[1].at)[0];
            if (!next || next[1].at > end) break;
            check(++count < 30, 'unbounded timers');
            const [key, timer] = next;
            now = timer.at;
            if (timer.repeat) timer.at += timer.repeat;
            else timers.delete(key);
            running = timer.fn();
        }
        now = end;
        return running;
    };
    window.apiGetPressureAwareInterval = (name, ms) => {
        check(name === 'mqttDeferred' && ms === 2000, 'pressure interval');
        return 4700;
    };
    window.apiGetSilent = url => {
        check(url === '/api/mqtt/status', 'unexpected GET');
        calls.push('GET ' + url);
        return new Promise((resolve, reject) => reads.push({ resolve, reject }));
    };
    window.apiPostSilent = async (url, data) => {
        check(url === '/api/mqtt/reconnect' && !Object.keys(data).length, 'unexpected write');
        calls.push('POST ' + url);
        return { success: true, data: { lifecyclePending: true, reconnecting: false } };
    };
    window.apiPost = async (url, data, ms) => {
        check(url === '/api/protocol/mqtt/config' && ms === 30000, 'unexpected save');
        check(data.mqtt_server === 'broker.invalid' && data.mqtt_enabled === 'false', 'form payload');
        check(!data.mqtt_password && !data.mqtt_username && !data.mqtt_authCode && !data.mqtt_mqttSecret, 'non-empty auth');
        // Keep credentials and unrestricted payloads out of reports.
        saves.push([Object.keys(data).sort(), data.mqtt_enabled, data.mqtt_scheme, data.mqtt_port,
            data.mqtt_autoReconnect, data.mqtt_publishTopics, data.mqtt_subscribeTopics]);
        calls.push('POST ' + url);
        return { success: true, data: {} };
    };
    const base = { enabled: true, initialized: true, connected: false, autoReconnect: true,
        networkConnected: true, lastErrorCode: 0, lastErrorClass: 'none', reconnectCount: 0 };
    const stop = () => {
        app[prop('_stopMqttStatusPolling')]();
        check(!timers.size && !get(), 'pending work after stop');
    };
    const poll = () => app[prop('_scheduleMqttDeferredStatusPoll')](0, null, result);
    const stale = () => {
        badge.textContent = '已连接';
        badge.className = 'mqtt-status-badge mqtt-status-online';
        result.textContent = 'Test connection succeeded!';
        reason.textContent = 'stale';
    };
    const finish = async (data, done = get()) => {
        check(!!done && reads.length === 1, 'expected one in-flight read');
        const read = reads.shift();
        if (data instanceof Error || data.status) read.reject(data);
        else read.resolve({ success: true, data });
        await done;
    };
    const record = (name, expected, final = true) => {
        const s = state();
        check(s && Object.entries(expected).every(([k, v]) => s[k] === v), name + ' state');
        check(!!s.online === badge.classList.contains('mqtt-status-online'), name + ' badge');
        states.push([name, calls.length, s.errorCode, s.protection, ...['unknown', 'denied', 'blocked',
            'restoring', 'testOnly', 'cancelled', 'online', 'tested'].filter(k => s[k])]);
        if (final) outcomes.push({ name, badge: badge.textContent, message: result.textContent });
    };

    const connected = { ...base, connected: true, testConnected: true };
    const unsafe = [
        ['disabled', { ...connected, disabledByMemory: true, lifecycleBusy: true }, { protection: -13 }],
        ['stopped', { ...connected, stoppedByMemory: true, lifecycleBusy: true }, { protection: -14 }],
        ['missing', { connected: true }, { unknown: true }],
        ['unavailable', { ...connected, stateAvailable: false }, { unknown: true }],
        ['switching', { ...connected, lifecycleBusy: true }, { unknown: true }],
        ['stopping', { ...connected, reconnectStopPending: true }, { unknown: true }],
        ['probe', { ...connected, connectionTestOnly: true }, { testOnly: true }],
        ['restoring', { ...connected, testRestorePending: true }, { restoring: true }],
        ['blocked', { ...connected, testRestoreBlocked: true }, { blocked: true }],
        ['cancelled', { ...connected, reconnectCancellationRequested: true }, { cancelled: true }],
        ['401', { status: 401, _handled: true }, { unknown: true, denied: true }],
        ['503', { status: 503, _handled: true }, { unknown: true, denied: false }],
        ['truncated', new SyntaxError('partial body'), { unknown: true }]
    ];
    byId('enabled').checked = true;
    for (const [name, input, expected] of unsafe) {
        const start = calls.length;
        app.refreshMqttStatus();
        check(refresh.disabled && !state(), name + ' pending');
        stale();
        await finish(input);
        record(name, expected);
        check(!state().tested && !state().online && !refresh.disabled, name + ' unsafe success');
        check(start + 1 === calls.length, name + ' unexpected request');
        if (name === '401') label(result.textContent, '登录已过期', /session expired/i);
        if (name === '503') label(result.textContent, '服务暂时不可用', /temporarily unavailable/i);
        stop();
    }
    // Same response fields when offline must not trigger an implicit write either.
    for (const [name, data, expected] of unsafe.slice(0, 10)) {
        const start = calls.length;
        app.refreshMqttStatus();
        await finish({ ...data, connected: false, testConnected: false });
        record('offline-' + name, expected);
        check(start + 1 === calls.length, name + ' unexpected reconnect');
        stop();
    }

    // One eligible transition, then a regular interval. It must not repost.
    const first = calls.length;
    app.refreshMqttStatus();
    await finish(base);
    advance(1500);
    await finish(base);
    record('reconnect', { online: false });
    check(calls.length === first + 3 && calls[first + 1] === 'POST /api/mqtt/reconnect', 'reconnect count');
    stop();
    byId('enabled').checked = false;
    app.refreshMqttStatus();
    await finish({ ...base, lastErrorCode: -999, statusReason: 'DIAG_RAW_42' });
    record('diagnostic', { errorCode: -999 });
    check(reason.textContent === 'DIAG_RAW_42', 'raw diagnostic');
    stop();

    if (full) {
        byId('broker').value = 'broker.invalid';
        for (const delay of [799, 801, 3100]) {
            const start = calls.length;
            check(await app.saveProtocolConfig('mqtt-form'), 'save');
            check(!state() && calls.length === start + 1, 'save is not connectivity');
            advance(2000);
            const pending = result.textContent;
            check(get() && !state(), 'post-save status');
            advance(delay);
            check(result.textContent === pending && !state(), 'premature feedback');
            const disabled = delay === 799;
            await finish({ ...connected, disabledByMemory: disabled, stoppedByMemory: !disabled });
            const protectedMessage = result.textContent;
            if (disabled) label(protectedMessage, '重新启用', /enable MQTT again/i);
            else label(protectedMessage, '自动重连', /reconnect/i);
            advance(4000);
            check(protectedMessage === result.textContent && calls.length === start + 2, 'stale timeout');
            record('saved-' + delay, { protection: disabled ? -13 : -14 });
            stop();
        }
    }

    // The former test button remains absent. Observe the existing deferred status hook only.
    const tick = () => {
        check(timers.size === 1, 'single timer');
        advance(4699);
        check(!get(), 'premature poll');
        const done = advance(1);
        check(!timers.size && get() && app[prop('_loadMqttStatus')]() === get(), 'shared read');
        return done;
    };
    for (const name of ['test', 'business', 'timeout']) {
        const start = calls.length;
        poll();
        for (let i = 1; i <= 15; i++) {
            const done = tick();
            stale();
            check(reads.length === 1, 'duplicate read');
            const data = i < 6 ? unsafe[[11, 12, 3, 6, 7][i - 1]][1]
                : { ...base, connected: i === 15 && name === 'business', testConnected: i === 15 && name === 'test' };
            await finish(data, done);
            record(name + '-' + i, i === 15 ? { online: name === 'business', tested: name === 'test' } : {}, i === 15);
            check(!!app[prop('_mqttTest')] === (i < 15), 'poll limit');
        }
        if (name === 'test') label(result.textContent, '测试连接成功', /test connection succeeded/i);
        if (name === 'business') label(result.textContent, '业务已连接', /broker connected/i);
        if (name === 'timeout') label(result.textContent, '异步连接超时', /connection timed out/i);
        check(!timers.size && calls.length === start + 15, 'last round');
        stop();
    }

    for (const mode of ['superseded', 'leave', 'queued-leave']) {
        poll();
        const old = tick();
        let current;
        if (mode !== 'leave') {
            poll();
            current = tick();
        }
        if (mode !== 'superseded') stop();
        const before = [result.textContent, badge.textContent, calls.length, state()];
        await finish({ ...base, testConnected: true }, old);
        check(before[0] === result.textContent && before[1] === badge.textContent &&
            before[3] === state(), 'late response');
        if (mode === 'superseded') {
            await finish({ ...connected, testRestoreBlocked: true }, current);
            record(mode, { blocked: true, tested: false, online: false });
        } else {
            await current;
            check(calls.length === before[2], 'late read after leaving');
        }
        advance(90000);
        check(!timers.size && !reads.length, 'work after completion');
        stop();
    }
    check(calls.filter(c => c.startsWith('POST')).length === (full ? 4 : 1), 'total writes');
    return { trace: { states, calls, saves }, outcomes };
}

async function run(browser, dir, locale) {
    const hashes = {};
    const asset = file => {
        const bytes = fs.readFileSync(path.join(dir, file));
        hashes[file] = createHash('sha256').update(bytes).digest('hex');
        return gunzipSync(bytes, { maxOutputLength: 4 * 1024 * 1024 }).toString('utf8');
    };
    const fullFile = 'js/modules/protocol-full-config.js.gz';
    const full = fs.existsSync(path.join(dir, fullFile));
    const context = await browser.newContext({ offline: true, serviceWorkers: 'block' });
    try {
        let external = 0, errors = 0;
        await context.route('**/*', route => { external++; return route.abort(); });
        const page = await context.newPage();
        page.on('pageerror', () => errors++);
        page.on('websocket', () => external++);
        await page.setContent('<div id="mqtt-tab" class="active">' +
            asset('pages/fragments/protocol-mqtt.html.gz') + '</div>');
        await page.evaluate(() => {
            window.AppState = { currentPage: 'protocol', applyDeveloperModeState() {},
                showElement(el) { el.hidden = false; }, hideElement(el) { el.hidden = true; } };
            window.Notification = { success() {}, warning() {}, error() { throw new Error('MQTT save error'); } };
        });
        await page.addScriptTag({ content: asset('js/modules/protocol.js.gz') });
        if (full) await page.addScriptTag({ content: asset(fullFile) });
        const mapping = Object.fromEntries(Object.entries(MAPPING).filter(([name]) => /mqtt/i.test(name)));
        let timeout;
        const { trace, outcomes } = await Promise.race([
            page.evaluate(scenarios, { locale, mapping, full }),
            new Promise((_, reject) => {
                timeout = setTimeout(() => reject(new Error(locale + ' MQTT probe timeout')), 15000);
            })
        ]).finally(() => clearTimeout(timeout));
        assert.equal(external, 0, 'unexpected network request');
        assert.equal(errors, 0, 'browser error');
        return { hashes, trace, outcomes, save: full ? 'PASS' : 'NOT_RUN (no full config module)' };
    } finally {
        await context.close();
    }
}

(async () => {
    assert.equal(process.argv.length, 4, 'node scripts/test-web-locale-mqtt.cjs <zh-www> <en-www>');
    const browser = await chromium.launch({ headless: true });
    try {
        const zh = await run(browser, process.argv[2], 'zh');
        const en = await run(browser, process.argv[3], 'en');
        assert.deepEqual(en.trace, zh.trace, 'MQTT traces and form fields must match across locales');
        console.log(JSON.stringify({ mqttLocale: 'PASS', mode: 'offline-mock', device: 'NOT_RUN',
            broker: 'NOT_RUN', save: zh.save, trace: zh.trace,
            zh: { hashes: zh.hashes, outcomes: zh.outcomes }, en: { hashes: en.hashes, outcomes: en.outcomes } }));
    } finally {
        await browser.close();
    }
})().catch(error => {
    console.error(error.message);
    process.exitCode = 1;
});
