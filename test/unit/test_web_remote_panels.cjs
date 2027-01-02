'use strict';
// Exercise the real lazy loader and production private-name writer. No network or board.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const {MAPPING, createPrivateRuntimeMinifier, selectRemotePanelSource} = require('../../scripts/web-private-properties');
const {shouldIncludeAsset} = require('../../scripts/web-profile');
const read = rel => fs.readFileSync(path.join(__dirname, '../../web-src', rel), 'utf8');
const source = name => read('modules/runtime/' + name + '.js');
const settle = () => new Promise(resolve => setImmediate(resolve));

async function exercise(printer, irRemote, rfLearn, debug) {
    const capabilities = {irRemote, rfLearn}, env = {compiledCapabilities: capabilities};
    const manager = source('peripherals');
    const compiled = debug ? selectRemotePanelSource('peripherals.js', manager, capabilities) :
        printer.minify('peripherals.js', manager, capabilities);
    assert.equal(compiled.includes('learn-timeout'), irRemote || rfLearn);
    const enabled = [irRemote && 'ir', rfLearn && 'rf'].filter(Boolean);
    const lazy = new Map();
    for (const kind of ['ir', 'rf']) {
        const file = kind + '-remote.js';
        const included = shouldIncludeAsset('js/modules/' + file, env);
        assert.equal(included, enabled.includes(kind));
        if (included) lazy.set(kind + '-remote', debug ? source(kind + '-remote') :
            printer.minify(file, source(kind + '-remote'), capabilities));
    }
    const nodes = {}, requests = [], reads = [], writes = [], stops = [], delays = [];
    const ticks = new Set(), warnings = [], confirmations = [];
    const el = id => nodes[id] ||= {style: {}, value: '', focus() {}, events: {},
        addEventListener(type, cb) {
            assert.equal(this.events[type], undefined, 'duplicate listener ' + id);
            this.events[type] = cb;
        }};
    const ok = data => Promise.resolve({success: true, data});
    let locked = false, delayedStart = false, release;
    const app = {
        registerModule(name, methods) { ctx.ModuleLoader.registerModule(name, methods, this); },
        guardDeveloperModeAction: () => !locked, isDeveloperModeEnabled: () => !locked,
        getDeveloperModeDisabledText: () => 'locked',
        renderEmptyTableRow(row, n, message) { row.columns = n; row.innerHTML = message; }
    };
    const ctx = vm.createContext({AppState: app, console: {warn() {}, error() {}},
        document: {getElementById: el, querySelector() {}, createElement: () => ({dataset: {}, remove() {}}),
            head: {appendChild(script) {
                const name = script.dataset.module;
                requests.push(name);
                assert.equal(script.src, '/js/modules/' + name + '.js');
                if (requests.filter(x => x === name).length === 1) return script.onerror();
                vm.runInContext(lazy.get(name), ctx);
                script.onload();
            }}},
        setTimeout(fn, ms) { delays.push(ms); setImmediate(fn); },
        setInterval(fn, ms) { assert.equal(ms, 700); ticks.add(fn); return fn; },
        clearInterval(fn) { ticks.delete(fn); },
        apiGet(url) { reads.push(url); return ok({initialized: true}); },
        apiGetFresh(url) { reads.push(url); return ok({keys: []}); },
        apiGetSilent(url) { return ok({learnState: 'captured', code: '0xAB', protocol: 'NEC', bits: 28, pulse: 440}); },
        apiPost(url, body) {
            writes.push([url, JSON.parse(JSON.stringify(body))]);
            if (delayedStart && url.endsWith('/learn/start'))
                return new Promise(resolve => { release = () => resolve({success: true}); });
            return ok({});
        },
        apiPostSilent(url) { stops.push(url); },
        Notification: {warning(s) { warnings.push(s); }, success() {}, error(s) { throw Error(s); }},
        escapeHtml: String, FBConfirm: async options => { confirmations.push(options); return true; }});
    ctx.window = ctx;
    vm.runInContext(read('js/module-loader.js'), ctx);
    vm.runInContext(compiled, ctx);
    const active = name => debug ? name : MAPPING[name];
    const suffix = kind => kind === 'ir' ? 'Ir' : 'Rf';
    const click = (kind, id) => el(kind + '-' + id).events.click();
    for (const kind of enabled.slice().reverse()) {
        const show = app['_init' + suffix(kind) + 'ManagePanel'];
        show();
        for (let i = 0; i < 15 && !app[active('_' + kind + 'PanelActive')]; i++) await settle();
        assert.equal(app[active('_' + kind + 'PanelActive')], true);
        assert.deepEqual(requests.filter(n => n.startsWith(kind)), [kind + '-remote', kind + '-remote']);
        assert.equal(el(kind + '-keys-table-body').columns, kind === 'ir' ? 4 : 5);
        assert.equal(el(kind === 'ir' ? 'ir-remote-not-ready' : 'rf-not-ready').style.display, 'none');
        show();
        await settle();
        locked = true;
        const count = writes.length;
        click(kind, 'learn-start-btn');
        assert.equal(writes.length, count);
        locked = false;
        el(kind + '-learn-timeout').value = '101';
        click(kind, 'learn-start-btn');
        await settle();
        assert.deepEqual(writes.at(-1), ['/api/' + kind + '/learn/start', {timeoutMs: 60000}]);
    }
    assert.equal(requests.length, enabled.length * 2);
    assert.equal(delays.filter(n => n === 800).length, enabled.length);
    assert.equal(ticks.size, enabled.length);
    for (const poll of [...ticks]) poll();
    await settle();
    assert.equal(ticks.size, 0);
    for (const kind of enabled) {
        const root = '/api/' + kind;
        assert.ok(reads.includes(root + '/status') && reads.includes(root + '/keys'));
        assert.equal(el(kind + '-key-code-input').value, '0xAB');
        if (kind === 'rf') {
            assert.equal(el('rf-key-bits-input').value, 28);
            assert.equal(el('rf-key-pulse-input').value, '440μs');
            app._rfLoadKeys(); app._rfLoadStatus(); app._rfOnCaptured('0xAB', 28, 440);
        }
        el(kind + '-key-name-input').value = ' key ';
        click(kind, 'key-save-btn');
        await settle();
        assert.deepEqual(writes.at(-1), [root + '/keys', {name: 'key', code: '0xAB',
            ...(kind === 'ir' ? {protocol: 'NEC'} : {bits: 28, pulse: 440})}]);
        el(kind + '-keys-table-body').events.click({target: {closest(selector) {
            assert.equal(selector, '[data-' + kind + '-key-action]');
            return {getAttribute: key => key === 'data-name' ? 'key' : 'delete'};
        }}});
        await settle();
        assert.deepEqual(writes.at(-1), [root + '/keys/delete', {name: 'key'}]);
        assert.equal(confirmations.at(-1).danger, true);
        click(kind, 'keys-clear-btn');
        await settle();
        assert.equal(confirmations.at(-1).requireCheck, true);
        assert.deepEqual(writes.at(-1), [root + '/keys/clear', {}]);
        click(kind, 'learn-start-btn');
        await settle();
    }
    for (const kind of enabled) {
        const stop = app['teardown' + suffix(kind) + 'Manage'];
        stop(); stop();
        assert.equal(ticks.size, enabled.length - stops.length);
    }
    assert.deepEqual(stops, enabled.map(kind => '/api/' + kind + '/learn/stop'));
    assert.equal(warnings.length, 0);
    delayedStart = true;
    for (const kind of enabled) {
        app['_init' + suffix(kind) + 'ManagePanel']();
        click(kind, 'learn-start-btn');
        app['teardown' + suffix(kind) + 'Manage']();
        release();
        await settle();
        assert.equal(ticks.size, 0, 'late learn/start response after teardown');
    }
    for (const kind of ['ir', 'rf']) if (!enabled.includes(kind)) {
        app['_init' + suffix(kind) + 'ManagePanel']();
        await settle();
        assert.ok(!requests.includes(kind + '-remote'));
        assert.equal(app['init' + suffix(kind) + 'Manage'], undefined);
        assert.ok(!reads.some(url => url.startsWith('/api/' + kind + '/')));
    }
}

async function checkRemotePanels() {
    assert.equal(MAPPING._irPanelActive, '$I9');
    assert.equal(MAPPING._rfPanelActive, '$U7');
    const {selectRemotePanelHtml} = require('../../scripts/build-web-modules');
    const dialog = read('pages/peripheral-modals.html');
    for (const irRemote of [true, false]) for (const rfLearn of [true, false]) {
        const html = selectRemotePanelHtml(dialog, {irRemote, rfLearn});
        assert.equal(html.includes('id="ir-manage-section"'), irRemote);
        assert.equal(html.includes('id="rf-manage-section"'), rfLearn);
        assert.ok(html.includes('id="rf-params"') && html.includes('id="peripheral-modal"'));
        if (irRemote && rfLearn) assert.equal(html, dialog);
    }
    const printer = createPrivateRuntimeMinifier();
    for (const debug of [true, false]) for (const ir of [true, false]) for (const rf of [true, false])
        await exercise(printer, ir, rf, debug);
    console.log('Remote panel matrix passed: IR/RF/both/neither, original/production, lazy retry, learn, save and teardown');
}
module.exports = checkRemotePanels;
if (require.main === module) checkRemotePanels().catch(error => { console.error(error); process.exitCode = 1; });
