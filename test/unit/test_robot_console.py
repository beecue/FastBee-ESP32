"""Exercise the real trimmed console module in an isolated host context."""

import os
from pathlib import Path
import subprocess
import unittest


ROOT = Path(os.environ.get("FASTBEE_TEST_ROOT", Path(__file__).resolve().parents[2]))

HARNESS = r"""
const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');
const {selectSource} = require('./scripts/optional-device-features');
const script = fs.readFileSync('web-src/modules/runtime/robot.js', 'utf8');
const setup = fs.readFileSync('web-src/modules/runtime/robot-axes.js', 'utf8');
const html = fs.readFileSync('web-src/pages/robot-console.html', 'utf8');
const flush = () => new Promise(resolve => setImmediate(resolve));

function trimmed(chassis, microRos) {
    const caps = {robotConsole: true, chassis, microRos, dcMotor: chassis};
    const code = selectSource(script, caps);
    const config = selectSource(setup, caps);
    const page = selectSource(html, caps);
    const ids = Array.from(page.matchAll(/ id="([^"]+)"/g), m => m[1]);
    assert.equal(new Set(ids).size, ids.length);
    for (const [, key] of (code + config).matchAll(/\bel\('([a-zA-Z]+)'\)/g))
        assert.ok(ids.includes('rb-' + key), 'missing #' + key);
    assert.equal(ids.includes('robot-page'), true);
    assert.equal(ids.includes('rb-pad'), chassis);
    for (const key of ['jog', 'gimbal', 'beep', 'watch', 'preview'])
        assert.equal(ids.includes('rb-' + key), chassis);
    for (const entry of ["'jogAcquire'", "'jogStop'", "'gimbal'", "'beep'", 'createImageBitmap',
        "_loadModule('robot-video'", 'readRobotMultipart', "'mjpeg'", "'/stream'"])
        assert.equal(code.includes(entry), chassis);
    assert.equal(ids.includes('rb-agent'), microRos);
    assert.equal(code.includes("'acquire'"), chassis);
    assert.equal(config.includes("'connect'"), microRos);
    assert.equal(config.includes('/api/robot/axes'), chassis);
    assert.equal(config.includes('robotBoard'), chassis);
    assert.doesNotMatch(config, /mapping-budget|choices\.cmd_vel|servo_s1 =|cache\\\.|dataset\.batch/);
    assert.doesNotMatch(code + config + page, /(?:localStorage|sessionStorage|WebSocket|sendBeacon|innerHTML|eval\()/);
    if (!microRos) assert.doesNotMatch(code + page, /microRos|Agent|rosEnabled|\/cmd_vel|Float32/);
    if (!microRos) assert.doesNotMatch(config, /microRos|rosEnabled|\/cmd_vel|Float32|robotProtocol/);
    if (!chassis) assert.doesNotMatch(code + page, /ArrowUp|pointerdown|maxSpeedMps|rb-acquire/);
    new vm.Script(config, {filename: 'robot-axes.js'});
    return new vm.Script(code, {filename: 'robot.js'});
}

// Only the common, sensor-only view needs a DOM double here. Browser tests cover
// pointer capture, real controls and layouts. No network or filesystem writes.
function start(reply) {
    const nodes = new Map(), timers = new Map(), requests = [], world = new EventTarget();
    class Node extends EventTarget {
        constructor() { super(); this.parentElement = {}; this.isConnected = true; }
        querySelector(selector) {
            if (!nodes.has(selector)) nodes.set(selector, new Node());
            return nodes.get(selector);
        }
        querySelectorAll() { return []; }
        append() {}
        replaceChildren() {}
    }
    const page = new Node(), doc = new EventTarget();
    doc.getElementById = id => id === 'robot-page' ? page : null;
    doc.createElement = doc.createDocumentFragment = () => new Node();
    let key = 0, time = 0, hide;
    const app = {
        currentPage: 'robot',
        onPageHide(name, fn) { assert.equal(name, 'robot'); hide = fn; },
        registerModule(name, api) { assert.equal(name, 'robot'); Object.assign(this, api); }
    };
    trimmed(false, false).runInNewContext({
        AppState: app, window: world, document: doc, navigator: {onLine: true},
        location: {host: 'local.invalid'}, performance: {now: () => time}, AbortController,
        setTimeout(fn, ms) { timers.set(++key, {fn, ms}); return key; },
        clearTimeout(id) { timers.delete(id); },
        async fetch(url, options) {
            requests.push({url, options});
            const data = await reply(url);
            return {ok: true, status: 200, json: async () => data};
        }
    });
    assert.equal(requests.length, 0);
    app.loadRobotPage();
    app.loadRobotPage();
    return {
        requests, timers, hide, world, doc, node: key => page.querySelector('#rb-' + key),
        async advance(ms) {
            const next = [...timers].find(([, timer]) => timer.ms === ms);
            assert.ok(next, 'missing timer ' + ms);
            timers.delete(next[0]);
            time += ms;
            next[1].fn();
            await flush();
        }
    };
}
const status = {capabilities: {battery: true}, revision: 2, owner: 'none',
    available: true, enabled: true, feedbackValid: true, ageMs: 20, batteryV: 7.8};
const ok = data => ({success: true, data});

const tests = {
    mapping_policy() {
        const caps = {microRos: true, microRosMotion: true, imu: true, chassis: true, battery: true,
            odometry: true, lidar: true, fullScan: true, udp: true};
        let module;
        new vm.Script(selectSource(setup, caps)).runInNewContext({AppState: {
            registerModule(name, methods) { assert.equal(name, 'robot-axes'); module = methods; }
        }});
        const agent = {controlSubscriber: true, scalarPublisher: true, batteryPublisher: true,
            imuPublisher: true, odometryPublisher: true, scanPublisher: true};
        const {error} = module.robotTopicPlan(agent, caps);
        const map = (source, type, hz = 1, direction = 'pub', topic = '/car/' + source) =>
            ({source, type, hz, direction, topic});
        const cmd = map('cmd_vel', 'Twist', 20, 'sub');
        const full = [map('imu', 'Imu', 20), map('base', 'Odometry', 20, 'pub', '/car/odom_raw'),
            map('scan', 'LaserScan', 10), map('battery', 'Float32', 10), cmd, map('beep', 'UInt16', 1, 'sub'),
            map('servo_s1', 'Int32', 10, 'sub'), map('servo_s2', 'Int32', 10, 'sub')];
        assert.equal(error(full), '');
        for (const changes of [{topic: '/cmd_vel'}, {topic: '/imu'}, {topic: '/car/tf'}, {topic: 'x'},
            {topic: '/a//b'}, {topic: '/' + 'a'.repeat(63)}, {source: 'cache.'}, {source: 'cache..'},
            {source: 'cache...'}, {source: 'cache.' + 'x'.repeat(32)}, {source: 'cache.bad-id!'},
            {source: 'constructor'}, {source: 'unknown'}, {hz: 11}, {hz: 1.1}, {hz: 0}, {direction: 'sub'}])
            assert.ok(error([{...map('uptimeSeconds', 'Float32'), ...changes}]), JSON.stringify(changes));
        for (const type of ['Float32', 'Bool', 'Int32', 'UInt16']) {
            const cached = map('cache.' + '_'.repeat(31), type, 10, 'pub', '/aux');
            assert.equal(error([cached]), '');
            assert.ok(error([cached, map('battery', 'Float32')]));
            assert.ok(error([{...cached, hz: 1}, {...cached, topic: '/other', hz: 1}]));
            assert.ok(error([cached, {...cmd, topic: '/aux'}]));
        }
        assert.ok(error([{...cmd, topic: '/car/servo_s1'}]));
        assert.ok(error([{...cmd, type: 'Int32'}]));
        assert.ok(error(full.slice(5)));
        assert.ok(error(full.concat(map('uptimeSeconds', 'Float32'))));
        assert.ok(module.robotTopicPlan({...agent, scalarPublisher: false}, caps).error(full.slice(4)));
        assert.equal(module.robotTopicPlan({...agent, scalarPublisher: false}, caps).error([cmd]), '');
        for (const key of ['udp', 'imu', 'fullScan', 'odometry', 'battery', 'chassis'])
            assert.ok(module.robotTopicPlan(agent, {...caps, [key]: false}).error(full), key);
    },
    capabilities() {
        for (const chassis of [false, true]) for (const ros of [false, true]) trimmed(chassis, ros);
        const preview = fs.readFileSync('web-src/pages/robot.html', 'utf8');
        assert.match(preview, /只读预览/);
        assert.doesNotMatch(preview, /<button|<input|<script/);
    },
    async stale_feedback() {
        let sample = status;
        const t = start(url => ok(url.endsWith('/status') ? sample : {revision: 2}));
        await flush();
        assert.deepEqual(t.requests.map(e => e.url), ['/api/robot/status', '/api/robot/config']);
        assert.equal(t.node('battery').textContent, '7.8 V');
        for (const patch of [{feedbackValid: false}, {ageMs: 3000}, {batteryV: null}, {batteryV: NaN},
            {sensors: {battery: {valid: false, ageMs: 0}}}]) {
            sample = {...status, ...patch};
            await t.advance(1000);
            assert.doesNotMatch(t.node('battery').textContent, /\d/);
        }
        assert.ok(t.requests.every(({options: o}) => o.method === 'GET' && o.cache === 'no-store' &&
            o.credentials === 'same-origin' && o.redirect === 'error'));
        t.hide();
        assert.equal(t.timers.size, 0);
    },
    async cancellation() {
        let complete;
        const t = start(() => new Promise(resolve => { complete = resolve; }));
        await flush();
        assert.equal(t.requests.length, 1);
        t.hide();
        assert.ok(t.requests[0].options.signal.aborted);
        complete(ok(status));
        await flush();
        assert.equal(t.requests.length, 1);
        assert.equal(t.timers.size, 0);
        t.world.dispatchEvent(new Event('online'));
        assert.equal(t.requests.length, 1);
    },
    async hidden_and_degraded() {
        const t = start(url => ok(url.endsWith('/status') ? status : {revision: 2}));
        await flush();
        t.doc.hidden = true;
        t.doc.dispatchEvent(new Event('visibilitychange'));
        await flush();
        assert.equal(t.timers.size, 0);
        assert.equal(t.node('battery').textContent, '电池未知');
        assert.equal(t.node('retry').hidden, true);
        await t.node('retry').onclick();
        assert.equal(t.requests.length, 2);
        t.doc.hidden = false;
        t.doc.dispatchEvent(new Event('visibilitychange'));
        await flush();
        assert.equal(t.requests.length, 3);
        assert.equal(t.requests[2].url, '/api/robot/status');
        assert.equal(t.requests[2].options.method, 'GET');
        assert.equal(t.node('retry').hidden, true);
        t.hide();
        let degraded = true;
        const bad = start(url => url.endsWith('/status') ? {...ok(status), degraded} : ok({revision: 2}));
        await flush();
        assert.equal(bad.requests.length, 1);
        assert.equal(bad.node('retry').hidden, false);
        assert.equal(bad.node('retry').disabled, false);
        assert.equal(bad.node('form').disabled, true);
        assert.equal(bad.node('battery').textContent, '电池未知');
        degraded = false;
        await bad.node('retry').onclick();
        await flush();
        assert.deepEqual(bad.requests.map(e => e.url), [
            '/api/robot/status', '/api/robot/status', '/api/robot/config'
        ]);
        assert.ok(bad.requests.every(e => e.options.method === 'GET'));
        assert.equal(bad.node('retry').hidden, true);
        assert.equal(bad.node('battery').textContent, '7.8 V');
        bad.hide();
        assert.equal(bad.timers.size, 0);
    }
};
Promise.resolve().then(tests[process.argv[1]]).catch(err => {console.error(err); process.exitCode = 1;});
"""


class RobotConsoleTest(unittest.TestCase):
    def run_case(self, name):
        result = subprocess.run(
            ["node", "-e", HARNESS, name], cwd=ROOT, capture_output=True,
            encoding="utf-8", errors="replace", timeout=30, check=False,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_build_time_variants(self):
        self.run_case("capabilities")

    def test_multi_topic_policy_and_capability_limits(self):
        self.run_case("mapping_policy")

    def test_invalid_and_stale_data_are_not_zero(self):
        self.run_case("stale_feedback")

    def test_late_response_cannot_revive_a_closed_page(self):
        self.run_case("cancellation")

    def test_background_and_incomplete_status(self):
        self.run_case("hidden_and_degraded")


if __name__ == "__main__":
    unittest.main()
