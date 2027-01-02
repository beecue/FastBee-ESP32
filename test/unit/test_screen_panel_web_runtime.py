"""Exercise the real lazy loader and screen-panel config wire conversion."""

import json
from pathlib import Path
import subprocess
import unittest


ROOT = Path(__file__).resolve().parents[2]
NODE_PROBE = r"""
const fs = require('fs');
const path = require('path');
const vm = require('vm');
const { minifyJS } = require('./scripts/minify-js');
const { minify_sync } = require('terser');

async function probe(minified) {
  const requests = [];
  let context;
  const sandbox = { console, setTimeout, clearTimeout, AppState: {},
    document: {
      querySelector() { return null; },
      createElement() { return { dataset: {}, remove() {} }; },
      head: { appendChild(script) {
        requests.push(script.dataset.module);
        queueMicrotask(() => {
          try {
            const file = path.join('web-src/modules/runtime', script.dataset.module + '.js');
            const source = fs.readFileSync(file, 'utf8');
            const code = minified === 'terser' ? minify_sync(source, {
              compress: { passes: 3 }, mangle: true,
              format: script.dataset.module === 'screen-panel-model' ? { quote_style: 1 } : {}
            }).code : minified ? minifyJS(source) : source;
            vm.runInContext(code, context, { filename: file });
            script.onload();
          } catch (error) { throw error; }
        });
      } }
    }
  };
  sandbox.window = sandbox;
  context = vm.createContext(sandbox);
  vm.runInContext(fs.readFileSync('web-src/js/utils.js', 'utf8'), context);
  vm.runInContext(fs.readFileSync('web-src/js/module-loader.js', 'utf8'), context);
  // B4 起编辑器确认/输入走异步 FBConfirm；沙箱无 AppState.showModal，真实实现会
  // 一律按取消处理。桩为"确认并采用默认输入值"（Promise<boolean|string|null>）。
  sandbox.FBConfirm = async (opts) => (opts && opts.input ? (opts.input.value ?? '') : true);
  sandbox.AppState.registerModule = (name, methods) => sandbox.ModuleLoader.registerModule(name, methods);
  // Stall the optional script in a separate loader. Its timeout must release
  // the only transfer slot, ignore a late completion, and allow one retry.
  const assertLoader = require('node:assert/strict');
  const timers = new Map(), scripts = [];
  const stalled = {
    setTimeout(fn, ms) { timers.set(fn, ms); return fn; },
    clearTimeout(fn) { timers.delete(fn); },
    document: { querySelector() { return null; },
      createElement() { return {dataset: {}, remove() { this.removed = true; }}; },
      head: {appendChild(el) { scripts.push(el); }} }
  };
  vm.runInNewContext(fs.readFileSync('web-src/js/module-loader.js', 'utf8'), stalled);
  const loader = stalled.ModuleLoader, name = 'screen-panel-style';
  let completed = 0;
  const request = () => loader.loadOptional(name, () => completed++);
  request();
  assertLoader.equal(timers.get(scripts[0].onerror), 15000);
  scripts[0].onerror();
  await Promise.resolve();
  assertLoader.ok(scripts[0].removed);
  assertLoader.equal(loader._moduleLoadingCount, 0);
  request();
  scripts[0].onload();
  loader.registerModule(name, {}, {});
  scripts[1].onload();
  await Promise.resolve();
  assertLoader.equal(completed, 2);
  assertLoader.equal(loader._moduleLoadingCount, 0);
  assertLoader.ok(![...timers.values()].includes(15000));

  const beforeNavigation = [...requests];
  const load = () => new Promise(resolve => sandbox.ModuleLoader.loadModule('screen-panel', resolve));
  await Promise.all([load(), load()]);
  await load();
  const app = sandbox.AppState;
  const helpers = app._screenPanelModelHelpers;
  const input = {
    schemaVersion: 1, displayRef: 'lcd', token: 'do-not-save',
    settings: { homePageId: 'home', background: { presetId: 'soft-gradient' }, password: 'secret' },
    pages: [{ id: 'home', title: 'Home', layoutId: 'detail', logicalWidth: 320, logicalHeight: 240,
      runtime: { value: 99 }, cards: [
        { id: 'trend', kind: 'chart', visualType: 'line', sourceRef: 'sensor:temp', cachedValue: 18 },
        { id: 'link', kind: 'page-link', pageId: 'home' },
        { id: 'restart', kind: 'system', requireConfirmation: true },
        { id: 'switch', kind: 'control', visualType: 'switch', controlRef: 'relay:1' }
      ] }]
  };
  const original = JSON.stringify(input);
  const normalized = helpers.normalizeConfig(input);
  const wire = helpers.sanitizeConfig(normalized, [{ ref: 'relay:1', type: 'switch' }]);
  const template = helpers.normalizeConfig({ pages: [{ id: 'home', layoutId: 'detail',
    logicalWidth: 320, logicalHeight: 240, cards: [{ id: 'clock', kind: 'clock' }] }] });
  const validLayout = app._spValidateConfig(template);
  const invalid = helpers.normalizeConfig({ pages: [{ id: 'home', layoutMode: 'canvas',
    logicalWidth: 320, logicalHeight: 240, cards: [
      { id: 'relay', kind: 'control', controlRef: 'missing', rect: { x: 0, y: 0, w: 32, h: 32 } },
      { id: 'restart', kind: 'system', confirm: false, rect: { x: 20, y: 20, w: 60, h: 60 } }
    ] }] });
  const invalidLayout = app._spValidateConfig(invalid);
  const templateChoices = [
    { ref: 'weather:city', kind: 'weather', available: true },
    { ref: 'switch:lamp', kind: 'control', type: 'switch', available: true },
    { ref: 'exec:scene', kind: 'control', type: 'action', available: true, requiresConfirmation: true },
    { ref: 'exec:hidden', kind: 'control', type: 'action', available: false },
    { ref: 'exec:denied', kind: 'control', type: 'action', available: true, allowPanelControl: false }
  ];
  const draft = helpers.defaultConfig();
  const originalDraft = JSON.stringify(draft);
  const executePage = helpers.buildPageTemplate('execute', draft, templateChoices, { width: 480, height: 480 }, 0, 'quick');
  const weatherPage = helpers.buildPageTemplate('weather', draft, [], { width: 480, height: 480 }, 0, 'weather');
  const controlPage = helpers.buildPageTemplate('control', draft, [], { width: 480, height: 480 }, 0, 'control');
  const pendingLayout = app._spValidateConfig(helpers.normalizeConfig({ pages: [weatherPage, controlPage] }));
  const originalModelPage = app._spCurrentPage().id;
  // Exercise the lazy modules together before replacing the editor's message hook.
  const assert = require('assert/strict');
  // Single-page controls default to confirmation. The starter uses the
  // choices' policy instead. Neither route may add hidden or denied controls.
  const screenSize = { width: 480, height: 480 };
  const single = helpers.buildPageTemplate('control', draft, templateChoices, screenSize, 0, 'manual');
  const generated = helpers.buildThreeScreenTemplate(draft, templateChoices, screenSize, 0);
  const group = generated.pages.find(p => p.id === 'controls');
  for (const page of [single, group]) {
    assert.equal(page.cards.map(c => c.controlRef).join(','), 'switch:lamp,exec:scene');
    assert.equal(page.cards[1].confirm, true);
  }
  assert.equal(single.cards[0].confirm, true);
  assert.equal(group.cards[0].confirm, false);
  group.canvas.width = 320;
  assert.equal(generated.pages[0].canvas.width, 480);
  assert.equal(screenSize.width, 480);
  // A tall series and a number control share the remaining rows. Keep
  // the exact legacy offsets, including the spare pixel on the first row.
  const mixedPage = { layoutId: 'mixed-grid', cards: [
    { kind: 'data' }, { kind: 'data' }, { kind: 'bar', sourceRefs: ['a', 'b', 'c', 'd'] },
    { kind: 'control', display: 'number' }
  ] };
  helpers.layoutTemplatePage(mixedPage, draft, { _spReferenceSize: () => screenSize });
  assert.deepEqual(mixedPage.cards.map(({ rect: r }) => [r.x, r.y, r.w, r.h]), [
    [8, 8, 227, 58], [245, 8, 227, 58], [8, 76, 464, 200], [8, 286, 464, 114]
  ]);
  // Revalidate an imported binding even when the template picker omits it.
  const policy = helpers.defaultConfig();
  const action = { ...single.cards[1], rect: { x: 10, y: 10, w: 220, h: 80 } };
  policy.pages[0].cards = [action];
  const bindingErrors = () => helpers.validateConfig(policy, {
    _spLimits: () => ({ maxPages: 8, maxCardsPerPage: 12, maxCards: 24 }),
    _spEnsureModel: () => ({ choices: templateChoices, displays: [] }),
    _spReferenceSize: () => screenSize, _spEnsurePageRects() {}
  }).errors;
  assert.equal(bindingErrors().length, 0);
  for (const ref of ['exec:denied', 'exec:hidden', 'exec:missing']) {
    action.controlRef = ref;
    assert.ok(bindingErrors().some(error => error.includes('控制项已不可用')));
  }
  const requestedPages = [];
  const choices = await app._spLoadAllChoices(async (url, { page }) => {
    assert.equal(url, '/api/screen-panel/choices');
    requestedPages.push(page);
    return { success: true, data: { hasMore: true, capabilities: { page },
      items: [{ ref: 'repeated', page }, { ref: 'item-' + page }] } };
  });
  assert.equal(requestedPages.join(','), '1,2,3,4,5,6,7,8');
  assert.equal(choices.capabilities.page, 1);
  assert.equal(choices.items.length, 9);
  assert.equal(choices.items[0].page, 1);
  assert.equal(choices.items[8].ref, 'item-8');
  const notices = {};
  sandbox.document.getElementById = id => notices[id] || null;
  app._spSetMessage('before mount', 'error');
  app._spSetLayoutError('before mount');
  for (const id of ['sp-page-message', 'sp-layout-error']) {
    const flags = new Set();
    notices[id] = { flags, classList: { toggle(key, on) { on ? flags.add(key) : flags.delete(key); } } };
  }
  app._spSetMessage('failed', 'error');
  app._spSetLayoutError('invalid');
  assert(notices['sp-page-message'].flags.has('is-error'));
  assert.equal(notices['sp-layout-error'].textContent, 'invalid');
  app._spSetMessage('saved', 'success');
  app._spSetLayoutError('');
  assert(!notices['sp-page-message'].flags.has('is-error'));
  assert(notices['sp-page-message'].flags.has('is-success'));
  assert(notices['sp-layout-error'].flags.has('fb-hidden'));
  const editor = app;
  editor._spModel = null;
  const editorModel = editor._spEnsureModel();
  editorModel.capabilities = { limits: { maxPages: 8, maxCards: 24, maxCardsPerPage: 12 } };
  editorModel.choices = templateChoices;
  editor._spMutate = fn => fn(editorModel.config);
  const messages = [];
  editor._spSetMessage = (message, tone) => messages.push({ message, tone });
  sandbox.prompt = (message, suggested) => suggested;
  let pagePreset = 'blank';
  sandbox.document.getElementById = id => id === 'sp-page-preset' ? { value: pagePreset } : null;
  const preservedHome = JSON.stringify(editorModel.config.pages[0]);
  for (const preset of ['weather', 'control', 'execute', 'blank', 'blank', 'blank', 'blank']) {
    pagePreset = preset;
    await editor._spAddPage();
  }
  const eightPages = JSON.stringify(editorModel.config.pages);
  await editor._spAddPage();
  const pageLimitPreserved = JSON.stringify(editorModel.config.pages) === eightPages;
  editorModel.config.pages.pop();
  editorModel.capabilities.limits.maxCards = 1;
  pagePreset = 'weather';
  const beforeCardLimit = JSON.stringify(editorModel.config);
  await editor._spAddPage();
  const cardLimitPreserved = beforeCardLimit === JSON.stringify(editorModel.config);
  editorModel.capabilities.limits.maxCards = 24;
  editorModel.selectedPageId = editorModel.config.pages[editorModel.config.pages.length - 1].id;
  editor._spAddCard('execute');
  const executeCard = editor._spCurrentCard();
  // Adding a voice card must preserve both existing geometry and the physical-only wire action.
  // ModuleLoader binds methods to AppState. A prototype clone still mutates
  // AppState, so swap the fixture on the actual receiver, then restore it.
  const voiceEditor = editor;
  const priorEditor = {
    _spModel: editor._spModel, _spSetMessage: editor._spSetMessage,
    _spSetLayoutError: editor._spSetLayoutError, _spMutate: editor._spMutate
  };
  voiceEditor._spModel = null;
  const voiceModel = voiceEditor._spEnsureModel();
  const voiceMessages = [], voiceErrors = [];
  voiceEditor._spSetMessage = (message, tone) => voiceMessages.push({ message, tone });
  voiceEditor._spSetLayoutError = message => voiceErrors.push(message);
  voiceEditor._spMutate = fn => fn(voiceModel.config);
  voiceModel.capabilities.systemActions = ['voice-chat'];
  voiceModel.config = helpers.normalizeConfig({ pages:[{ id:'voice', layoutMode:'template',
    logicalWidth:480, logicalHeight:480, cards:[] }] });
  voiceModel.selectedPageId = 'voice';
  const voicePage = voiceEditor._spCurrentPage();
  voiceEditor._spAddCard('voice-chat');
  assert.equal(voicePage.layoutMode, 'canvas');
  assert.equal(voicePage.cards.length, 1);
  const voiceWire = helpers.sanitizeConfig(voiceModel.config, []).pages[0].cards[0];
  assert.equal(helpers.normalizeConfig({pages:[{cards:[{...voiceWire, editorLocked:true}]}]}).pages[0].cards[0].editorLocked, undefined);
  assert.equal(voiceWire.systemActionId, 'voice-chat');
  assert.equal(voiceWire.visualType, 'action');
  assert.equal(voiceWire.requireConfirmation, false);
  assert.equal(voiceWire.rect.w, 464);
  assert.equal(voiceWire.rect.h, 464);
  const untouched = JSON.stringify(voicePage);
  voiceEditor._spAddCard('voice-chat');
  assert.equal(JSON.stringify(voicePage), untouched);
  assert.match(voiceErrors.at(-1), /空间不足/);
  voicePage.cards[0] = { id:'clock', kind:'clock', rect:{x:8,y:8,w:464,h:320} };
  const clock = JSON.stringify(voicePage.cards[0]);
  voiceEditor._spAddCard('voice-chat');
  assert.equal(JSON.stringify(voicePage.cards[0]), clock);
  assert.equal(voicePage.cards[1].size, 'small');
  assert.ok(voicePage.cards[1].rect.y >= 328);
  assert.deepEqual(voiceMessages.map(item => item.tone), ['success', 'success']);
  // An unconfigured panel must still be editable without importing the reference board's binding.
  editor._spModel = null;
  const motorModel = editor._spEnsureModel();
  editor._spMutate = fn => fn(motorModel.config);
  pagePreset = 'motor';
  const initialHome = JSON.stringify(motorModel.config.pages[0]);
  motorModel.capabilities.motorControls = false;
  await editor._spAddPage();
  editor._spAddCard('motor', true);
  assert.equal(motorModel.config.pages.length, 1);
  assert.equal(JSON.stringify(motorModel.config.pages[0]), initialHome);
  motorModel.capabilities.motorControls = true;
  pagePreset = 'blank';
  await editor._spAddPage('motor');
  assert.equal(motorModel.config.settings.homePageId, 'home');
  assert.equal(JSON.stringify(motorModel.config.pages[0]), initialHome);
  assert.equal(editor._spCurrentPage().layoutMode, 'canvas');
  const stepper = editor._spCurrentCard();
  assert.equal(stepper.kind, 'motor');
  assert.equal(stepper.controlRef, '');
  assert.equal(stepper.confirm, true);
  assert.ok(stepper.rect.w >= 280 && stepper.rect.h >= 320);
  const errors = () => editor._spValidateConfig(motorModel.config).errors;
  assert.equal(errors().length, 0);
  const unbound = helpers.sanitizeConfig(motorModel.config, []);
  assert.equal(unbound.pages[1].cards[0].visualType, 'motor');
  assert.ok(!Object.hasOwn(unbound.pages[1].cards[0], 'controlRef'));
  assert.equal(helpers.normalizeConfig(unbound).pages[1].cards[0].controlRef, '');
  assert.match(app._spMotorPreview(stepper, {}, 0), /未绑定.*Modbus/);
  const candidate = { type:'motor', kind:'control', available:true, controlRef:'motor.local' };
  const denied = { ...candidate, controlRef:'denied', allowPanelControl:false };
  const missing = { ...candidate, controlRef:'missing', available:false };
  motorModel.choices = [denied, missing, candidate, {...candidate, controlRef:'another'}];
  const starter = helpers.buildThreeScreenTemplate(draft, [candidate], {width:480,height:480}, 0);
  assert.equal(starter.pages.find(p => p.id === 'motor').cards[0].controlRef, '');
  assert.equal(errors().length, 0);
  pagePreset = 'motor';
  await editor._spAddPage();
  assert.equal(editor._spCurrentCard().controlRef, '');
  motorModel.config.pages.pop();
  for (const ref of ['denied', 'missing', 'old-board']) {
    stepper.controlRef = ref;
    assert.ok(errors().some(message => message.includes('Modbus')));
  }
  stepper.controlRef = candidate.controlRef;
  assert.equal(errors().length, 0);
  const stepperWire = helpers.sanitizeConfig(motorModel.config, motorModel.choices).pages[1].cards[0];
  assert.equal(stepperWire.kind, 'control');
  assert.equal(stepperWire.visualType, 'motor');
  assert.equal(stepperWire.requireConfirmation, true);
  assert.equal(stepperWire.controlRef, candidate.controlRef);
  const legacy = { ...stepperWire };
  delete legacy.requireConfirmation;
  assert.equal(helpers.normalizeConfig({pages:[{cards:[legacy]}]}).pages[0].cards[0].confirm, false);
  assert.deepEqual([stepperWire.motorSpeed, stepperWire.motorPulse, stepperWire.motorSpeedStep, stepperWire.motorPulseStep],
    [10,100,1,100]);
  assert.match(app._spMotorPreview(stepper, {motorSoftLimitEnabled:true,motorReferenceKnown:false}, 0), /参考位置未确认/);
  assert.match(app._spMotorPreview(stepper, {motorReadError:'timeout',motorCommandSuccess:true}, 0), /读取失败/);
  Object.assign(editor, priorEditor);
  const interactionConfig = helpers.normalizeConfig({ settings: { brightnessPercent: 0, touchBeepEnabled: false, controlConfirmIdleSeconds: 15 } });
  const systemPage = helpers.buildPageTemplate('system', interactionConfig, [], { width: 480, height: 480 }, 0, 'system');
  interactionConfig.pages = [systemPage]; interactionConfig.settings.homePageId = 'system'; interactionConfig.settings.bottomNavPageIds = ['system'];
  const systemWire = helpers.sanitizeConfig(interactionConfig, []);
  const systemValidation = editor._spValidateConfig(interactionConfig);
  const intervalErrors = [0,14,601,30.5,15,600].map(seconds => {
    const test = helpers.normalizeConfig(interactionConfig); test.settings.controlConfirmIdleSeconds = seconds;
    return editor._spValidateConfig(test).errors;
  });
  const motorConfirmation = helpers.sanitizeConfig({ pages: [{ id: 'motor', cards: [{ id:'m', kind:'control', visualType:'motor', requireConfirmation:false }] }] }).pages[0].cards[0].requireConfirmation;
  const motorCard = {motorSpeed: 500, motorPulse: 1600};
  const motorPreviews = {
    stopped: app._spMotorPreview(motorCard, {value:'stop', motorCommandKnown:true, motorCommandSuccess:true, motorKnown:false}, 1),
    failed: app._spMotorPreview(motorCard, {value:'reverse', motorCommandKnown:true, motorCommandSuccess:false, error:'Command result unconfirmed', motorKnown:true, motorSpeed:250, motorPulse:800, motorSoftLimitEnabled:true}, 1),
    zeroPulse: app._spMotorPreview(motorCard, {motorKnown:true, motorSpeed:250, motorPulse:0}, 1)
  };
  return { requests, beforeNavigation, inputUnchanged: JSON.stringify(input) === original,
    motorPreviews,
    interaction: { defaults: helpers.defaultConfig().settings, systemWire, systemValidation, intervalErrors, motorConfirmation },
    templates: { executePage, weatherPage, controlPage, pendingLayout,
      inputUnchanged: JSON.stringify(draft) === originalDraft,
      addedPages: JSON.parse(eightPages), pageLimitPreserved,
      existingPagePreserved: preservedHome === JSON.stringify(editorModel.config.pages[0]),
      cardLimitPreserved, executeCard, messages },
    normalized, wire, modelPage: originalModelPage,
    validLayout, templateRect: template.pages[0].cards[0].rect, invalidLayout,
    helpersRegistered: sandbox.ModuleLoader.isLoaded('screen-panel-model'),
    editorRegistered: sandbox.ModuleLoader.isLoaded('screen-panel') };
}
(async () => {
  process.stdout.write(JSON.stringify({ source: await probe(false), minified: await probe(true), terser: await probe('terser') }));
})().catch(error => { console.error(error); process.exit(1); });
"""


class ScreenPanelCacheTests(unittest.TestCase):
    def test_service_worker_never_serves_old_config_or_state(self):
        probe = r"""
const fs = require('fs'), vm = require('vm'), assert = require('assert/strict');
const source = fs.readFileSync('web-src/sw.js.template', 'utf8')
    .replace('/*CACHE_VERSION*/', 'fixture').replace('/*PRECACHE_URLS*/', '["/"]');
const origin = 'https://device.invalid', handlers = {}, deleted = [], entries = new Map();
let reads = 0, claimed = false;
const cache = {
    match: async key => entries.get(key.url || key),
    put: async (req, res) => entries.set(req.url, res)
};
vm.runInNewContext(source, {
    URL, Headers, Response,
    self: {location: {origin}, addEventListener(type, fn) {handlers[type] = fn;},
           clients: {claim() {claimed = true;}}},
    caches: {keys: async () => ['fastbee-v1','fastbee-static-fixture','another-app'],
        delete: async name => deleted.push(name),
        open: async name => {assert.equal(name, 'fastbee-static-fixture'); return cache;}},
    fetch: async request => {
        reads++;
        return new Response('fresh', {headers: {'cache-control': request.url.endsWith('private.js') ? 'private' : 'public'}});
    }
});
function dispatch(path, options) {
    let answer;
    const request = new Request(new URL(path, origin), options);
    handlers.fetch({request, respondWith(p) {answer = p;}});
    return answer;
}
(async () => {
    let ready;
    handlers.activate({waitUntil(p) {ready = p;}});
    await ready;
    assert.deepEqual(deleted, ['fastbee-v1']);
    assert(claimed);
    for (const path of ['/api/screen-panel/config','/api/screen-panel/state','/api/auth/session',
        '/api/other.js','/api/screen-panel/choices?v=1','/js/app.js?q=1','https://other.invalid/js/app.js'])
        assert.equal(dispatch(path), undefined);
    assert.equal(dispatch('/js/app.js', {method:'POST'}), undefined);
    assert.equal(dispatch('/js/app.js', {headers:{authorization:'fixture'}}), undefined);
    assert.equal(reads, 0);
    const script = '/js/modules/screen-panel.js?v=1';
    await dispatch(script); await dispatch(script);
    assert.equal(reads, 1);
    await dispatch('/js/private.js'); await dispatch('/js/private.js');
    assert.equal(reads, 3);
    await dispatch('/'); await dispatch('/');
    assert.equal(reads, 5);
})().catch(e => {console.error(e); process.exitCode = 1;});
"""
        subprocess.run(["node", "-e", probe], cwd=ROOT, check=True, timeout=20)


class ScreenPanelWebRuntimeTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        result = subprocess.run(
            ["node", "-e", NODE_PROBE], cwd=ROOT, check=False,
            capture_output=True, text=True, encoding="utf-8", timeout=60,
        )
        if result.returncode:
            raise AssertionError(result.stdout + result.stderr)
        cls.results = json.loads(result.stdout)

    def test_touch_settings_and_system_templates_roundtrip_without_enabling_restart(self):
        for build, result in self.results.items():
            with self.subTest(build=build):
                interaction = result['interaction']
                self.assertTrue(interaction['defaults']['touchBeepEnabled'])
                self.assertEqual(60, interaction['defaults']['controlConfirmIdleSeconds'])
                self.assertFalse(interaction['defaults']['allowSystemRestart'])
                settings = interaction['systemWire']['settings']
                self.assertEqual(0, settings['brightnessPercent'])
                self.assertFalse(settings['touchBeepEnabled'])
                self.assertEqual(15, settings['controlConfirmIdleSeconds'])
                cards = interaction['systemWire']['pages'][0]['cards']
                self.assertEqual(['brightness','sleep-time','touch-beep','confirm-idle','sleep'], [card['systemActionId'] for card in cards])
                self.assertEqual(['slider','select','switch','select','action'], [card['visualType'] for card in cards])
                self.assertEqual([], interaction['systemValidation']['errors'])
                self.assertEqual([['确认间隔限 15–600 秒']] * 4 + [[], []], interaction['intervalErrors'])
                self.assertFalse(interaction['motorConfirmation'])

    def test_navigation_loads_model_before_editor_once_for_concurrent_callers(self):
        for build, result in self.results.items():
            with self.subTest(build=build):
                self.assertEqual([], result["beforeNavigation"])
                self.assertEqual(["screen-panel-model", "screen-panel-geometry", "screen-panel"], result["requests"])
                self.assertTrue(result["helpersRegistered"])
                self.assertTrue(result["editorRegistered"])
                self.assertEqual("home", result["modelPage"])

    def test_wire_aliases_round_trip_through_the_extracted_helpers(self):
        for build, result in self.results.items():
            with self.subTest(build=build):
                self.assertTrue(result["inputUnchanged"])
                page = result["normalized"]["pages"][0]
                self.assertEqual("data-detail", page["layoutId"])
                self.assertEqual({"width": 320, "height": 240}, page["canvas"])
                self.assertEqual("gradient", result["normalized"]["settings"]["background"]["presetId"])
                wire_page = result["wire"]["pages"][0]
                self.assertEqual("detail", wire_page["layoutId"])
                self.assertEqual(320, wire_page["logicalWidth"])
                self.assertEqual("recent10", wire_page["cards"][0]["historyMode"])
                self.assertEqual("home", wire_page["cards"][1]["pageId"])
                self.assertEqual("restart", wire_page["cards"][2]["systemActionId"])
                self.assertTrue(wire_page["cards"][2]["requireConfirmation"])
                self.assertEqual("switch", wire_page["cards"][3]["visualType"])

    def test_persisted_config_excludes_credentials_and_runtime_values(self):
        for build, result in self.results.items():
            with self.subTest(build=build):
                wire = result["wire"]
                self.assertEqual({"schemaVersion", "displayRef", "settings", "pages"}, set(wire))
                self.assertNotIn("password", wire["settings"])
                self.assertNotIn("runtime", wire["pages"][0])
                self.assertNotIn("cachedValue", wire["pages"][0]["cards"][0])

    def test_layout_validation_preserves_geometry_references_and_restart_guards(self):
        for build, result in self.results.items():
            with self.subTest(build=build):
                self.assertEqual({"errors": [], "cardCount": 1}, result["validLayout"])
                rect = result["templateRect"]
                self.assertGreater(rect["w"], 0)
                self.assertGreater(rect["h"], 0)
                self.assertLessEqual(rect["x"] + rect["w"], 320)
                self.assertLessEqual(rect["y"] + rect["h"], 240)
                self.assertEqual(2, result["invalidLayout"]["cardCount"])
                errors = "\n".join(result["invalidLayout"]["errors"])
                for reason in ("超出画布或尺寸过小", "控制项已不可用", "重叠", "重启许可", "二次确认"):
                    self.assertIn(reason, errors)

    def test_page_templates_bind_only_available_authorized_actions_and_allow_pending_cards(self):
        for build, result in self.results.items():
            with self.subTest(build=build):
                templates = result["templates"]
                self.assertTrue(templates["inputUnchanged"])
                cards = templates["executePage"]["cards"]
                self.assertEqual(["exec:scene"], [card["controlRef"] for card in cards])
                self.assertEqual("action", cards[0]["display"])
                self.assertTrue(cards[0]["confirm"])
                self.assertEqual("control", templates["executeCard"]["kind"])
                self.assertEqual("action", templates["executeCard"]["display"])
                self.assertEqual("", templates["executeCard"]["controlRef"])
                self.assertTrue(templates["executeCard"]["confirm"])
                self.assertEqual([("天气", "")], [(card["title"], card["sourceRef"])
                                                 for card in templates["weatherPage"]["cards"] if card["kind"] == "weather"])
                self.assertTrue(all(card["controlRef"] == "" for card in templates["controlPage"]["cards"]))
                self.assertEqual([], templates["pendingLayout"]["errors"])

    def test_motor_preview_separates_acknowledgement_from_motion_and_draft_from_readback(self):
        for build, result in self.results.items():
            with self.subTest(build=build):
                previews = result['motorPreviews']
                self.assertIn('指令已应答', previews['stopped'])
                self.assertIn('读回 --', previews['stopped'])
                self.assertNotIn('已停止', previews['stopped'])
                self.assertIn('指令失败', previews['failed'])
                self.assertIn('读回 25.0', previews['failed'])
                self.assertIn('读回 800', previews['failed'])
                self.assertIn('50.0', previews['failed'])
                self.assertIn('1600', previews['failed'])
                self.assertIn('读回 0', previews['zeroPulse'])

    def test_add_page_preserves_existing_pages_and_uses_device_limits_not_three_pages(self):
        for build, result in self.results.items():
            with self.subTest(build=build):
                templates = result["templates"]
                self.assertEqual(8, len(templates["addedPages"]))
                self.assertTrue(templates["existingPagePreserved"])
                self.assertTrue(templates["pageLimitPreserved"])
                self.assertTrue(templates["cardLimitPreserved"])
                pages = templates["addedPages"]
                ids = [card["id"] for page in pages for card in page["cards"]]
                self.assertEqual(len(ids), len(set(ids)))
                self.assertEqual("error", templates["messages"][-2]["tone"])


if __name__ == "__main__":
    unittest.main()
