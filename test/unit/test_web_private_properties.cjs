'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const crypto = require('node:crypto');
const {parse} = require('acorn');
const {minify_sync} = require('terser');
const {createRequire} = require('node:module');
const {chromium} = require('../browser/node_modules/playwright');
const root = path.resolve(__dirname, '../..');
const helper = require('../../scripts/web-private-properties');
const {shouldIncludeAsset} = require('../../scripts/web-profile');
const m = helper.MAPPING;
const records = helper.readAuditSources(root);
const lazyKeys = {
    'network.js': '_networkConfigSeq',
    'device-config.js': '_deviceConfigLoadSequence',
    'device-ota.js': '_otaReadController', 'device-config-transfer.js': '_normalizeConfigFileName',
    'dashboard-fullscreen.js': '_requestMonitorRefresh', 'ir-remote.js': '_irPanelActive', 'rf-remote.js': '_rfPanelActive'
};

function checkAuditor() {
    // The mapping is a published contract: the pending-report/uart-text
    // cleanup retired _renderPendingReportStatus and _renderUartTextStatus,
    // leaving 288 mappings and shifting execution-family indices after the
    // gaps. The first 288 entries below are pinned so a future extension
    // cannot rename already reviewed members by inserting/reordering.
    // Within those first 288, only _loadPeripheralProviders moved from $pw to $pW.
    assert.equal(m._loadPeripheralProviders, '$pW');
    assert.ok(!Object.values(m).includes('$pw'));
    const first288 = JSON.stringify(Object.entries(m).slice(0, 288));
    assert.equal(crypto.createHash('sha256').update(first288).digest('hex'),
        '359f1e6c89ecbcca5994afa354a7e026179a7f10407882c7bf2e238a991d1f2b');
    const embedded = {file: path.join(root, 'src/core/fixture.h'), text: String.raw`"\x24\x70\x57"`};
    assert.throws(() => helper.auditPrivateRuntimeSources([embedded], root), /Generated private name already exists: \$pW/);
    // Escaped bytes in VoiceSpeechData05/07/09/16 occupy three boot slots.
    // Adjacent names stay fixed and the replacements must still be audited.
    assert.equal(m._moduleCallbacks, '$B1');
    assert.equal(m._moduleLoadQueue, '$B4');
    assert.equal(m._flushBatch, '$Bx');
    for (const [key, retired, replacement] of [
        ['_loadedFiles', '$B2', '$BC'],
        ['_sequenceLoading', '$B3', '$BD'],
        ['_getActivePressureRank', '$Bw', '$BW']
    ]) {
        assert.equal(m[key], replacement);
        assert.ok(!Object.values(m).includes(retired));
        const text = [...replacement].map(c => '\\x' + c.charCodeAt(0).toString(16)).join('');
        assert.throws(() => helper.auditPrivateRuntimeSources([{...embedded, text}], root),
            err => err.message.includes('Generated private name already exists: ' + replacement + ' in '));
    }
    assert.equal(m._restoreRtcBootSeed, '$p38');
    assert.equal(helper.auditPrivateRuntimeSources(records, root).members, Object.keys(m).length);
    assert.equal(new Set(Object.values(m)).size, Object.keys(m).length);
    for (const key of ['_peModalBound', '_peEventsBound', '_peEventCategories', '_peEventCategoriesFetchedAt',
        '_peEventCategoriesPromise', '_renderSdRecorderPanel', '_renderThermostatPanel', '_initIrManagePanel',
        '_initRfManagePanel', '_peLazyLoadToken', '_h1ConfigSession', '_category']) assert.equal(m[key], undefined, key);
    const external = path.join(root, 'web-src/js/new-consumer.js');
    for (const name of ['_moduleLoadingCount', '_flushBatch', '_refreshAdsScanFields', '_masterStatusRequest']) {
        assert.ok(m[name]);
        assert.throws(() => helper.auditPrivateRuntimeSources([{file: external,
            text: 'AppState.' + name}], root), /External private member consumer/);
    }
    const moduleLoader = path.join(root, 'web-src/js/module-loader.js');
    // The computed access is rejected before its literal child is visited.
    assert.throws(() => helper.auditPrivateRuntimeSources([{file: moduleLoader,
        text: 'this["_moduleLoadingCount"]'}], root), /Unreviewed computed AppState access/);
    assert.throws(() => helper.auditPrivateRuntimeSources([{file: moduleLoader,
        text: 'const key = "_moduleLoadingCount"; this[key]'}], root), /Reflected private name/);
    assert.throws(() => helper.auditPrivateRuntimeSources([{file: moduleLoader,
        text: 'ModuleLoader[key]'}], root), /Unreviewed computed/);
    assert.throws(() => helper.auditPrivateRuntimeSources([{file: moduleLoader,
        text: 'AppState._pePer\\u0069pherals'}], root), /External private member consumer/);
    assert.throws(() => helper.auditPrivateRuntimeSources([...records, {file: external,
        text: 'AppState._restoreRtcBootSeed({});'}], root), /External private member consumer/);
    assert.throws(() => helper.auditPrivateRuntimeSources([...records, {file: external,
        text: 'AppState._pePeripherals = [];'}], root), /External private member consumer/);
    assert.throws(() => helper.auditPrivateRuntimeSources([...records, {file: external,
        text: 'AppState._pePer\\u0069pherals = [];'}], root), /External private member consumer/);
    assert.throws(() => helper.auditPrivateRuntimeSources([...records, {file: external,
        text: 'const prefix="_pe"; AppState[prefix+"Peripherals"]=[];'}], root), /External reflected private prefix/);
    for (const text of ['<script>AppState["_pe"+suffix]</script>',
        '<button onclick="AppState[&#95;pe+suffix]()">', '<script>AppState["\\x5fpe"+suffix]</script>'])
        assert.throws(() => helper.auditPrivateRuntimeSources([...records, {
            file: path.join(root, 'web-src/pages/new.html'), text}], root), /External reflected private prefix/);
    assert.throws(() => helper.auditPrivateRuntimeSources([...records, {file: path.join(root, 'include/new-wire.h'),
        text: 'const char* wire="' + m._pePeripherals + '";'}], root), /Generated private name already exists/);
    assert.throws(() => helper.auditPrivateRuntimeSources([...records, {file: path.join(root, 'data/config/new-wire.json'),
        text: '{"\\u0024' + m._pePeripherals.slice(1) + '":0}'}], root), /Generated private name already exists/);
    const altered = records.map(record => record.file.endsWith(path.join('runtime', 'periph-exec.js'))
        ? {...record, text: record.text + '\nAppState[window.unknownKey]();'} : record);
    assert.throws(() => helper.auditPrivateRuntimeSources(altered, root), /Unreviewed computed AppState access/);
    const conditional = records.map(record => record.file.endsWith(path.join('runtime', 'periph-exec-templates.js'))
        ? {...record, text: record.text.replace("actionType === 40 ? '_renderSdRecorderPanel'", 'actionType === 40 ? arbitraryKey')}
        : record);
    assert.throws(() => helper.auditPrivateRuntimeSources(conditional, root), /Unreviewed computed AppState access/);
    const first = helper.createPrivateRuntimeMinifier(root, records), second = helper.createPrivateRuntimeMinifier(root, records);
    const core = path.join(root, 'web-src/modules/runtime/device-control/core.js');
    const source = records.find(item => item.file === core).text;
    for (const key of ['_dcControlRules', '_getProtocolIndexedItem']) {
        assert.ok(m[key]);
        assert.throws(() => helper.auditPrivateRuntimeSources([{file: external,
            text: 'AppState.' + key + '();'}], root), /External private member consumer/);
    }
    assert.throws(() => first.minifyBundle('device-control', [[core, source + ' ']], source),
        /Bundle input changed/);
    assert.throws(() => first.minifyBundle('protocol', [[core, source]], source), /Bundle input changed/);
    assert.throws(() => helper.auditPrivateRuntimeSources([{file: core, text: 'AppState[key]()'}], root),
        /Unreviewed computed AppState/);
    for (const key of ['_executeRule', '_dcBindTrends', '_setProtocolFragmentLoading', '_masterTasks',
        '_modbusDevices', '_dcRefreshCoilStatus', '_dcToggleCoil', '_dcBatchCoil', '_dcStartCoilDelay'])
        assert.equal(m[key], undefined, key);
    const sensor = 'periph-exec-sensor.js';
    const full = fs.readFileSync(path.join(root, 'web-src/modules/runtime', sensor), 'utf8');
    const trimmed = helper.selectMeasurementSource(full, 'engineering-preview', 2, false);
    assert.throws(() => first.minify(sensor, trimmed), /Runtime input changed/);
    assert.throws(() => first.minify(sensor, full.replace('pe-engineering-preview', 'changed-preview')),
        /Runtime input changed/);
    assert.ok(first.minify(sensor, full, {engineeringPreview: true}).includes('pe-engineering-preview'));
    assert.ok(!first.minify(sensor, full, {engineeringPreview: false}).includes('pe-engineering-preview'));
    const names = Object.values(helper.FAMILY_FILES).flat();
    const published = new Map();
    for (const name of names) {
        const source = fs.readFileSync(path.join(root, 'web-src/modules/runtime', name), 'utf8');
        published.set(name, first.minify(name, source));
    }
    for (const name of names.slice().reverse()) {
        const source = fs.readFileSync(path.join(root, 'web-src/modules/runtime', name), 'utf8');
        assert.equal(second.minify(name, source), published.get(name), 'fixed map must be order-independent: ' + name);
    }
    for (const key of ['_hideTimer', '_otaBound', '_otaBusy', '_hideDeviceOta', '_pollDeviceRecovery',
        '_setText', '_configTransferFetch', '_boardMigrationModel', '_configTransferReady', '_sseSource',
        '_rfOnCaptured', '_rfLoadKeys', '_rfLoadStatus', '_networkConfigLoaded']) assert.equal(m[key], undefined, key);
    for (const [name, key] of Object.entries(lazyKeys)) {
        assert.ok(m[key] && published.get(name).includes(m[key]) && !published.get(name).includes(key), key);
        assert.throws(() => helper.auditPrivateRuntimeSources([{file: external, text: 'AppState.' + key}], root),
            /External private member consumer/);
    }
    const transfer = 'device-config-transfer.js';
    const original = fs.readFileSync(path.join(root, 'web-src/modules/runtime', transfer), 'utf8');
    assert.throws(() => first.minify(transfer, helper.selectScreenTouchSource(transfer, original, false)), /Runtime input changed/);
    assert.ok(!published.get(transfer).includes('touchMiso'));
    assert.ok(first.minify(transfer, original, {screenPanel: true}).includes('touchMiso'));
    checkLazyModules(published);
}

function checkLazyModules(published) {
    const app = {registerModule(name, methods) { Object.assign(this, methods); }};
    const stopped = [];
    const context = vm.createContext({AppState: app, clearTimeout() {}, clearInterval() {},
        apiPostSilent(url) { stopped.push(url); }});
    for (const name of ['device-ota.js', 'device-config-transfer.js', 'ir-remote.js', 'rf-remote.js'])
        vm.runInContext(published.get(name), context);
    assert.equal(app[m._normalizeConfigFileName]('fastbee-config-device (1).json'), 'device.json');
    let aborted = false;
    app[m._otaReadController] = {abort() { aborted = true; }};
    app._otaBusy = true;
    app._hideDeviceOta();
    assert.ok(aborted && !app._otaBusy);
    assert.equal(typeof app._rfOnCaptured, 'function');
    app[m._irPanelActive] = app[m._rfPanelActive] = true;
    app.teardownIrManage();
    assert.equal(app[m._rfPanelActive], true);
    app.teardownRfManage();
    assert.deepEqual(stopped, ['/api/ir/learn/stop', '/api/rf/learn/stop']);
}

function captureProductionWriters() {
    // Printer options must preserve the exact parsed program after private
    // mapping. Strip source locations and quote spelling only, not AST values.
    const ast = code => JSON.parse(JSON.stringify(parse(code, {ecmaVersion: 'latest'}),
        (key, value) => ['start','end','raw'].includes(key) ? undefined : value));
    const printer = helper.createPrivateRuntimeMinifier(root, records);
    for (const name of ['periph-exec.js','periph-exec-form.js','periph-exec-modbus.js','peripherals.js','peripheral-io.js']) {
        const family = name.startsWith('periph-exec') ? 'execution' : 'peripherals';
        const source = fs.readFileSync(path.join(root, 'web-src/modules/runtime', name), 'utf8');
        const baseline = minify_sync(source, {compress: {passes: 2},
            mangle: {properties: {regex: new RegExp('^(?:' + helper.PRIVATE_NAMES[family].join('|') + ')$'), keep_quoted: true}},
            ...(name === 'periph-exec-modbus.js' ? {keep_fnames: true} : {}),
            nameCache: {props: {props: Object.fromEntries(Object.entries(m).map(([key,value]) => ['$' + key,value]))}}}).code;
        // Match every optional block in the untrimmed source. The robot
        // bindings are derived from the enabled axis drivers.
        const allSections = {camera: true, screenPanel: true, jcDisplayPreview: true, uartFrames: true,
            dcMotor: true, pcnt: true, pidControl: true};
        assert.deepEqual(ast(printer.minify(name, source, allSections)), ast(baseline), 'printer changed parsed behavior: ' + name);
        if (name === 'peripherals.js') {
            assert.match(baseline, /robot-axes/);
            assert.doesNotMatch(printer.minify(name, source, {...allSections, dcMotor: false,
                pcnt: false, pidControl: false}), /robot-axes/);
        }
    }
    const script = path.join(root, 'scripts/build-web-modules.js'), requireFromBuild = createRequire(script);
    const output = new Map(), publishRoot = path.join(root, 'data/www');
    const checkTarget = target => {
        const relative = path.relative(publishRoot, path.resolve(target));
        assert.ok(!relative.startsWith('..') && !path.isAbsolute(relative), 'unexpected writer target');
        return relative.split(path.sep).join('/');
    };
    // Run the real direct-module writer and real bundled-module writer. Only
    // their file sink is intercepted; all source reads, capability resolution,
    // module selection, compiler options and exact output bytes are production.
    // Calling cleanup/other mutations fails instead of touching shared data.
    const captureFs = new Proxy(fs, {get(target, key) {
        if (key === 'writeFileSync') return (file, content) => output.set(checkTarget(file), String(content));
        if (key === 'mkdirSync') return file => {checkTarget(file);};
        if (/^(?:write|append|unlink|rm|rmdir|rename|chmod|chown|truncate|copy|cp|symlink|link|createWriteStream)/.test(String(key)))
            return () => {throw new Error('Unexpected shared mutation: ' + String(key));};
        return target[key];
    }});
    const mod = {exports: {}};
    const wrapped = vm.runInThisContext('(function(require,module,exports,__filename,__dirname){\n' + fs.readFileSync(script, 'utf8') + '\n})', {filename: script});
    const customRequire = name => name === 'fs' ? captureFs : requireFromBuild(name);
    wrapped(customRequire, mod, mod.exports, script, path.dirname(script));
    mod.exports.syncDirectRuntimeModules();
    mod.exports.buildSubdirBundles();
    for (const name of Object.values(helper.FAMILY_FILES).flat()) {
        const code = output.get('js/modules/' + name);
        if (lazyKeys[name] && !shouldIncludeAsset('js/modules/' + name)) {
            assert.equal(code, undefined, 'disabled module was published: ' + name);
            continue;
        }
        assert.ok(code?.length > 0, 'production writer omitted ' + name);
        if (lazyKeys[name]) assert.ok(code.includes(m[lazyKeys[name]]) && !code.includes(lazyKeys[name]), name);
    }
    assert.ok(output.get('js/modules/periph-exec-form.js').includes(m._collectPeriphExecActions));
    assert.ok(output.get('js/modules/periph-exec.js').includes(m._pePeripherals));
    assert.ok(!output.get('js/modules/periph-exec.js').includes('_pePeripherals'));
    // The same property spans the core, the lazy view and the Modbus event bundle.
    for (const name of ['device-control', 'device-control-view', 'device-control-modbus']) {
        const code = output.get('js/modules/' + name + '.js');
        assert.ok(code.includes(m._dcControlRules) && !code.includes('_dcControlRules'), name);
    }
    assert.ok(output.get('js/modules/protocol.js').includes(m._getProtocolIndexedItem));
    assert.ok(output.get('js/modules/protocol.js').includes('_setProtocolFragmentLoading'));
    assert.ok(output.get('js/modules/device-control-modbus.js').includes('_dcRefreshCoilStatus'));
    return output;
}

async function checkCameraSlot(browser, output) {
    const printer = helper.createPrivateRuntimeMinifier(root, records);
    const modules = ['peripherals.js', 'peripheral-save.js'].map(name => {
        const source = fs.readFileSync(path.join(root, 'web-src/modules/runtime', name), 'utf8');
        const trimmed = output.get('js/modules/' + name);
        assert.ok(!trimmed.includes('slotId') && !trimmed.includes('摄像头插槽'));
        const code = printer.minify(name, source, {camera:true});
        assert.ok(code.includes('slotId'));
        return code;
    });
    for (const width of [390, 1440]) {
        const page = await browser.newPage({viewport:{width, height:844}});
        await page.setContent(fs.readFileSync(path.join(root, 'web-src/pages/peripheral-modals.html'), 'utf8'));
        await page.evaluate(() => {
            window.AppState = {registerModule(name, methods) {Object.assign(this, methods);}};
            window.fetch = () => {throw new Error('No network access');};
        });
        for (const content of modules) await page.addScriptTag({content});
        const result = await page.evaluate(async map => {
            const a = AppState, key = name => map[name] || name;
            const get = id => document.getElementById('peripheral-' + id);
            const slotId = 'test-board/front';
            const descriptor = {value:39, displayName:'摄像头', implemented:true, configurable:true,
                slotId, fixedPins:[3, 4], featureActive:false};
            a[key('_periphTypeCatalog')] = [descriptor];
            a[key('_periphFormSession')] = {};
            a.currentPage = 'peripheral';
            a.guardDeveloperModeAction = () => true;
            a.clearInlineError = () => {};
            let message = '';
            a.showInlineError = (el, error) => {message = error;};
            const requests = [];
            a[key('_runPeripheralPreflight')] = async data => {requests.push(data);return false;};
            const select = get('type-input');
            select.add(new Option('摄像头', '39'));
            select.value = '39';
            get('name-input').value = '入口';
            get('id-input').value = 'cam1';
            const pins = get('pins-input');
            pins.value = '12,13';
            a[key('_updatePeripheralPinRoleHint')](39);
            const wiring = [pins.disabled, pins.required, pins.placeholder, get('pin-role-hint').textContent];
            await a.savePeripheralConfig();
            get('original-id').value = 'cam1';
            a[key('_periphFormConfig')] = {params:{slotId:'other/front'}};
            await a.savePeripheralConfig();
            return {requests, wiring, message};
        }, m);
        assert.equal(result.requests.length, 1);
        assert.equal(result.requests[0].slotId, 'test-board/front');
        assert.equal(result.requests[0].pins, '');
        assert.deepEqual(result.wiring.slice(0, 3), [true, false, 'test-board/front']);
        assert.match(result.wiring[3], /固定 GPIO 3、4/);
        assert.match(result.message, /插槽不可用或已变更/);
        await page.close();
    }
}

async function checkJcDisplay(browser) {
    const printer = helper.createPrivateRuntimeMinifier(root, records);
    const compiled = {screenPanel: true, jcDisplayPreview: true};
    const modules = ['peripherals.js', 'peripheral-save.js'].map(name => {
        const source = fs.readFileSync(path.join(root, 'web-src/modules/runtime', name), 'utf8');
        for (const flags of [{screenPanel: true}, {jcDisplayPreview: true}]) {
            assert.doesNotMatch(printer.minify(name, source, flags), /jcDisplayCandidate|jc1060p470c|jd9165/i);
        }
        const minified = printer.minify(name, source, compiled);
        assert.match(minified, /jcDisplayCandidate/);
        return {source, minified};
    });
    for (const mode of ['source', 'minified']) {
        const page = await browser.newPage({viewport: {width: mode === 'source' ? 390 : 1440, height: 844}});
        await page.setContent(fs.readFileSync(path.join(root, 'web-src/pages/peripheral-modals.html'), 'utf8'));
        await page.evaluate(() => {
            window.AppState = {registerModule(_, methods) { Object.assign(this, methods); }};
            window.escapeHtml = String;
            window.t = (_, fallback) => fallback;
            window.fetch = () => { throw Error('No network access'); };
        });
        for (const module of modules) await page.addScriptTag({content: module[mode]});
        const result = await page.evaluate(async map => {
            const a = AppState, key = name => map[name] || name, el = id => document.getElementById(id);
            const jc = {backend: 'dsi', driver: 'jd9165', minWidth: 1024, maxWidth: 1024,
                minHeight: 600, maxHeight: 600, requiresPsram: true, verificationStatus: 'UNVERIFIED'};
            const descriptor = {value: 56, driverOptions: [jc]};
            const errors = [], preflight = [], writes = [];
            const group = el('display-params'), save = el('save-peripheral-btn'), original = el('display-driver');
            a[key('_periphTypeCatalog')] = [descriptor, {value: 1}];
            a[key('_periphFormSession')] = {};
            a.currentPage = 'peripheral';
            a.guardDeveloperModeAction = () => true;
            a.clearInlineError = () => {};
            a.showInlineError = (_, text) => errors.push(text);
            a[key('_runPeripheralPreflight')] = async data => { preflight.push(data.displayDriver); return false; };
            window.apiPost = async url => { writes.push(url); return {success: false}; };
            el('peripheral-type-input').value = '56';
            el('peripheral-name-input').value = '屏幕';
            const refresh = () => a[key('_updateDisplayFields')]();
            const available = type => a[key('_updatePeripheralTypeAvailability')](type);
            refresh();
            refresh();
            available(56);
            const text = group.textContent, locked = save.disabled, inputs = group.querySelectorAll('input, select').length;
            save.disabled = false;
            await a.savePeripheralConfig();
            el('peripheral-original-id').value = 'test-display';
            descriptor.driverOptions = [{...jc, minHeight: 480}];
            refresh();
            const invalid = group.textContent;
            await a.savePeripheralConfig();
            available(1);
            const otherEnabled = !save.disabled;
            descriptor.driverOptions = [{backend: 'spi_tft', driver: 'st7789'}];
            // The restored SPI panel must advertise an allowed touch mode to reach preflight.
            descriptor.touchOptions = [{backend: 'none', displayBackend: 'spi_tft'}];
            await a.savePeripheralConfig(); // The previous read-only panel is still on screen.
            refresh();
            const restored = original === el('display-driver') && !save.disabled;
            await a.savePeripheralConfig();
            a[key('_runPeripheralPreflight')] = async () => { descriptor.driverOptions = [jc]; return true; };
            await a.savePeripheralConfig();
            return {text, locked, inputs, errors, preflight, writes, invalid, otherEnabled, restored};
        }, mode === 'source' ? {} : m);
        assert.match(result.text, /UNVERIFIED.*面板修订和复位脚待核验/);
        assert.match(result.text, /JD9165.*1024 × 600.*GPIO5.*GPIO23.*SPI.*-1.*GT911.*GPIO7.*GPIO8.*100 kHz.*INT、RST 均为 -1/);
        assert.doesNotMatch(result.invalid, /GPIO5/);
        assert.deepEqual([result.locked, result.inputs, result.otherEnabled, result.restored], [true, 0, true, true]);
        assert.equal(result.errors.length, 4);
        assert.ok(result.errors.every(message => message.includes('UNVERIFIED')));
        assert.deepEqual(result.preflight, ['st7789']);
        assert.deepEqual(result.writes, []);
        await page.close();
    }
}

async function browserCheck(output) {
    const browser = await chromium.launch({headless: true});
    try {
        await checkCameraSlot(browser, output);
        await checkJcDisplay(browser);
        const page = await browser.newPage();
        await page.setContent('<div id="periph-exec-actions"></div><div id="periph-exec-triggers"></div>' +
            '<input id="periph-exec-original-id" value="record"><input id="periph-exec-name" value="SD">' +
            ['enabled','report','record-history','panel-control'].map(id => '<input type="checkbox" id="periph-exec-' + id + '">').join('') +
            '<div id="periph-exec-error"></div><details id="pe-template-wizard"></details>');
        await page.locator('body').evaluate(body => body.insertAdjacentHTML('beforeend',
            '<input type="checkbox" id="ds1302-boot-seed"><input id="ds1302-utc-offset">'));
        await page.evaluate(mapping => {
            window.mapping = mapping;
            window.escapeHtml = value => String(value ?? '').replace(/[&<>"']/g,
                c => ({'&':'&amp;', '<':'&lt;', '>':'&gt;', '"':'&quot;', "'":'&#39;'}[c]));
            window.t = (_, fallback) => fallback;
            window.AppState = {registerModule(name, members) {ModuleLoader.registerModule(name, members, this);}};
            window.Notification = {error(message) {throw new Error(message);}};
            window.fetch = () => {throw new Error('No network/device operation allowed');};
        }, m);
        await page.addScriptTag({content: fs.readFileSync(path.join(root, 'web-src/js/module-loader.js'), 'utf8')});
        await page.addScriptTag({content: fs.readFileSync(path.join(root, 'web-src/js/state-ui.js'), 'utf8')});
        await page.evaluate(() => {
            window.callbacks = [];
            ModuleLoader.loadModule = (name, callback) => callbacks.push({name, callback});
            AppState.guardDeveloperModeAction = () => true;
        });
        for (const name of ['peripherals.js','peripheral-io.js','peripheral-save.js','periph-exec.js','periph-exec-modbus.js','periph-exec-form.js','periph-exec-templates.js'])
            await page.addScriptTag({content: output.get('js/modules/' + name)});
        const restoredRtc = await page.evaluate(() => {
            const results = [];
            for (const params of [{bootSeed:true,utcOffsetMinutes:480}, {},
                {bootSeed:'true',utcOffsetMinutes:'480'}, {bootSeed:1,utcOffsetMinutes:841},
                {bootSeed:true,utcOffsetMinutes:-840}, {bootSeed:false,utcOffsetMinutes:0}]) {
                AppState[mapping._restoreRtcBootSeed](params);
                results.push({seed:document.getElementById('ds1302-boot-seed').checked,
                    offset:document.getElementById('ds1302-utc-offset').value});
            }
            return {results, originalAbsent:typeof AppState._restoreRtcBootSeed === 'undefined'};
        });
        assert.deepEqual(restoredRtc.results, [{seed:true,offset:'480'}, {seed:false,offset:''},
            {seed:false,offset:''}, {seed:false,offset:''}, {seed:true,offset:'-840'}, {seed:false,offset:'0'}]);
        assert.equal(restoredRtc.originalAbsent, true);
        await page.evaluate(schema => {
            const a = AppState, m = mapping;
            a[m._peEditorDataReady] = true;
            a[m._peTypeCatalog] = [{value: 37, sdRecorderConfig: schema}];
            a[m._pePeripherals] = [{id: 'sd', type: 37, enabled: true}, {id: 'room', type: 38, enabled: true}];
            a[m._peSensorSources] = [{id: 'room_temperature', periphId: 'room', field: 'temperature', label: 'Room'}];
            a[m._periphIoId] = 'independent-peripheral-session';
            window.savedConfig = {sourceRef: 'room_temperature'};
            for (const field of schema.numbers) savedConfig[field.key] = field.defaultValue;
            a[m._createPeriphExecActionElement]({actionType: 40, targetPeriphId: 'sd', actionValue: JSON.stringify(savedConfig)}, 0);
        }, JSON.parse(process.env.FASTBEE_TEST_SD_RECORDER_SCHEMA));
        const pending = await page.evaluate(() => {
            const a = AppState, m = mapping, action = a[m._collectPeriphExecActions]()[0];
            a.savePeriphExecRule();
            const result = {action, error: document.getElementById('periph-exec-error').textContent,
                other: a[m._periphIoId], callbackNames: callbacks.map(item => item.name)};
            window.detached = document.querySelector('#periph-exec-actions .periph-exec-config-item');
            a[m._rebuildActionBlocksForTriggerChange](); callbacks[0].callback();
            result.rebuilt = a[m._collectPeriphExecActions]()[0];
            result.detachedEmpty = !detached.querySelector('.pe-sd-record-sourceRef');
            return result;
        });
        assert.equal(pending.action.actionType, 40); assert.match(pending.error, /加载/);
        assert.deepEqual(pending.callbackNames, ['periph-exec-sensor']);
        assert.equal(pending.other, 'independent-peripheral-session'); assert.equal(pending.detachedEmpty, true);
        assert.equal(pending.rebuilt.actionValue, pending.action.actionValue);
        await page.evaluate(() => callbacks[1].callback());
        assert.match(await page.locator('.pe-action-lazy-host').textContent(), /加载失败/);
        await page.evaluate(() => AppState[mapping._rebuildActionBlocksForTriggerChange]());
        await page.addScriptTag({content: output.get('js/modules/periph-exec-sensor.js')});
        const ready = await page.evaluate(() => {
            callbacks[2].callback();
            document.querySelector('.pe-sd-record-sampleSec').value = '90';
            const select = document.querySelector('.pe-action-type');
            select.value = '38'; AppState.onPeriphExecActionTypeChangeInBlock('38', 0);
            const status = AppState[mapping._collectPeriphExecActions]()[0];
            select.value = '40'; AppState.onPeriphExecActionTypeChangeInBlock('40', 0);
            document.querySelector('.pe-sd-record-setup').click();
            return {action: AppState[mapping._collectPeriphExecActions]()[0], status,
                triggers: AppState[mapping._collectPeriphExecTriggers](),
                rendererPublic: typeof AppState._renderSdRecorderPanel};
        });
        assert.equal(ready.rendererPublic, 'function'); assert.equal(ready.status.actionType, 38); assert.equal(ready.status.actionValue, '');
        assert.equal(JSON.parse(ready.action.actionValue).sampleSec, 90); assert.equal(ready.action.targetPeriphId, 'sd');
        assert.equal(ready.triggers[0].intervalSec, 1); assert.equal(ready.action.useReceivedValue, false);
        const cache = await page.evaluate(async () => {
            let reads = 0;
            window.apiGet = async () => {reads++; return {success: true, data: ['category-a']};};
            const a = AppState, m = mapping;
            const first = await a[m._getPeriphExecEventCategories](false);
            const second = await a[m._getPeriphExecEventCategories](false);
            const before = {first, second, reads, catalog: a._peEventCategories,
                timestamp: a._peEventCategoriesFetchedAt, pending: a._peEventCategoriesPromise};
            a[m._clearPeriphExecEventCatalogCache]();
            before.cleared = a._peEventCategories === null && a._peEventCategoriesFetchedAt === 0 && a._peEventCategoriesPromise === null;
            return before;
        });
        assert.deepEqual(cache.first, ['category-a']); assert.deepEqual(cache.second, cache.first);
        assert.equal(cache.reads, 1); assert.ok(cache.timestamp > 0); assert.equal(cache.pending, null); assert.equal(cache.cleared, true);
    } finally {await browser.close();}
}

(async () => {
    checkAuditor();
    const output = captureProductionWriters();
    await browserCheck(output);
    console.log('Actual direct/bundled writer bytecode: fixed map, collision/reflection guards, order independence, module registration, SD lazy/editor preservation, action38, event-cache strings and cross-family state passed');
})().catch(error => {console.error(error); process.exitCode = 1;});
