"""Run the production feature page in Node without network or shared assets."""
from pathlib import Path
import shutil
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[2]

SCRIPT = r'''
const assert = require('assert');
const fs = require('fs');
const vm = require('vm');
const elements = {
  'ram-free8': {}, 'ram-largest8': {}, 'ram-active': {},
  'features-save-btn': {}, 'features-list': { innerHTML: '' }
};
let moduleApi;
let response;
let hide;
const escapeHtml = value => String(value).replace(/[&<>"']/g, c =>
  ({'&':'&amp;', '<':'&lt;', '>':'&gt;', '"':'&quot;', "'":'&#39;'}[c]));
const context = {
  AppState: { onPageHide(_, cb) { hide = cb; }, registerModule(name, api) {
    assert.equal(name, 'feature-config'); moduleApi = api;
  } },
  escapeHtml, window: {},
  document: { getElementById: id => elements[id] || null },
  apiGet(url) { assert.equal(url, '/api/features/status'); return Promise.resolve(response); }
};
vm.runInNewContext(fs.readFileSync(process.argv[1], 'utf8'), context);
const base = {key:'sample', name:'Sample', group:'system', compiled:true,
  userEnabled:true, active:true, budgetPassed:true, admissionState:'admitted',
  activeMeaning:'admission_only', instanceState:'unobserved', ramB:1024, flashKB:2};
function row(change = {}, children = []) {
  const f = {...base, ...change};
  moduleApi._featureState = [f, ...children];
  return moduleApi.buildFeatureRow(f);
}
const cases = {
  layers() {
    const current = {instanceScope:'service_lifecycle', instanceObserved:true, instanceState:'running'};
    const restricted = row({...current, userEnabled:false, active:false, requiresRestart:true, bootEnabled:true});
    assert(restricted.includes('服务运行中') && restricted.includes('重启后停用'));
    assert(!restricted.includes('已释放'));
    assert(!row({...current, instanceObserved:false}).includes('服务运行中'));
    assert(!row({...current, instanceScope:'transport_allocation'}).includes('服务运行中'));
    assert(!row({...current, initializedInstances:1}).includes('服务运行中'));
    assert(row({...current,instanceState:'cleanup_pending'}).includes('等待清理'));
    assert(!row({requiresRestart:true,bootEnabled:undefined}).includes('重启后启用'));
    const locked = row({locked:true});
    assert(locked.includes('已编译 · 已锁定') && !locked.includes('未编译'));
    const omitted = row({...current, compiled:false, userEnabled:true, lockReason:'分区不支持'});
    assert(omitted.includes('未编译入固件') && omitted.includes('分区不支持'));
    assert(omitted.includes('disabled') && !omitted.includes('服务运行中'));
    assert(!omitted.includes('>2KB<') && !omitted.includes('>1.0KB<'));
    const disabled = {...base,key:'off',name:'Off',compiled:false};
    const rows = [{...base,requiresRestart:true,bootEnabled:false},disabled];
    moduleApi._featureState = rows;
    const filter = elements['features-filter'] = {value:'compiled'};
    assert(!moduleApi.renderGroupTables(rows).includes('>Off<'));
    filter.value = 'excluded';
    assert(!moduleApi.renderGroupTables(rows).includes('>Sample<'));
    filter.value = 'restart';
    assert(moduleApi.renderGroupTables(rows).includes('>Sample<'));
    rows[0].bootEnabled = true;
    rows[0].savedUserEnabled = true;
    rows[0].userEnabled = false;
    assert.equal(moduleApi.renderGroupTables(rows), '');
    moduleApi.updateRamMonitor({activeRamB:-1,free8KB:-2,largest8KB:-1});
    for (const id of ['ram-free8', 'ram-largest8', 'ram-active'])
      assert.equal(elements[id].textContent, '--');
  },
  async save_without_restart() {
    const calls = [];
    const warnings = [], successes = [];
    let finish;
    context.AppState.guardDeveloperModeAction = () => true;
    context.AppState.isDeveloperModeEnabled = () => true;
    context.AppState.getDeveloperModeDisabledText = () => '';
    context.document.querySelectorAll = () => [];
    context.Notification = {warning:s => warnings.push(s),success:s => successes.push(s),error:s => warnings.push(s)};
    for (const id of ['features-config-btn','features-save-btn'])
      elements[id] = {classList:{toggle(){}}, removeAttribute(){}};
    const ui = moduleApi;
    ui.renderFeatureList = () => {};
    const original = [{...base}, {...base,key:'untouched'}, {...base,key:'notCompiled',compiled:false}];
    const reset = async () => {
      context.apiGetFresh = async () => ({success:true,data:{features:original.map(f=>({...f}))}});
      await ui.loadFeatureStatus();
      await ui.onFeatureToggle('sample',false);
      assert(ui._featureDirty);
    };
    context.apiPostJson = async (path,body) => {
      calls.push(path);
      assert.equal(path,'/api/features/config');
      assert.deepEqual(Object.keys(body.features),['sample']);
      assert.equal(body.features.sample.enabled,false);
      return {success:true,data:{requiresRestart:false}};
    };
    await reset();
    context.apiGetFresh = async (path, params) => {
      calls.push(path);
      assert(params.readback);
      return {success:true,data:{features:[{...base,userEnabled:false,active:false}]}};
    };
    let menu;
    context.AppState.applyFeatureMenuVisibility = response => { menu = response; };
    await ui.applyFeatureConfig(false);
    assert.deepEqual(calls,['/api/features/config','/api/features/status']);
    assert.equal(menu.data.features[0].userEnabled, false);
    assert.equal(ui._featureDirty,false);
    assert.equal(ui.findFeature('sample').savedUserEnabled,false);
    assert.equal(successes.length,1);
    await reset();
    await ui.applyFeatureConfig(false);
    assert(warnings.at(-1).includes('不一致'));
    assert(ui.findFeature('sample').userEnabled);
    await reset();
    context.apiGetFresh = async () => { throw Error('offline'); };
    await ui.applyFeatureConfig(false);
    assert(elements['features-list'].innerHTML.includes('回读失败'));
    assert(elements['features-config-btn'].disabled);
    await reset();
    context.apiGetFresh = () => new Promise(resolve=>{finish=resolve;});
    const old = ui.applyFeatureConfig(false);
    await new Promise(resolve=>setImmediate(resolve));
    hide();
    finish({success:true,data:{features:[{...base,userEnabled:false}]}});
    await old;
    assert.equal(successes.length,1);
    assert.equal(warnings.length,1);
  },
  async published_audio() {
    const profile = require('./scripts/web-profile');
    const source = fs.readFileSync(process.argv[1], 'utf8');
    const page = fs.readFileSync('web-src/pages/features.html','utf8');
    const resolve = profile.resolveWebBuildContext;
    const {selectSource} = require('./scripts/optional-device-features');
    const media = [
      '-DFASTBEE_CUSTOM_FEATURES=1','-DFASTBEE_EXT_PROFILE=3','-DFASTBEE_USE_PSRAM=1',
      ...['WEB_SERVER','WEB_API','WEB_STATIC','AUTH','SESSION','SCREEN_PANEL','SCREEN_UI']
        .map(key => '-DFASTBEE_ENABLE_' + key + '=1')
    ];
    const wav = ['-DFASTBEE_ENABLE_SD_AUDIO=1','-DFASTBEE_SD_I2S_BCLK=14',
      '-DFASTBEE_SD_I2S_WS=15','-DFASTBEE_SD_I2S_DOUT=16'];
    assert.throws(() => resolve({environment:'esp32s3-F16R8',
      buildFlags:[...media,...wav,'-DFASTBEE_ENABLE_AUDIO=1']}), /独立通用板/);
    for (const [enabled,sdAudio,background] of [[false,false,false],[true,false,false],
        [false,true,false],[false,false,true],[false,true,true]]) {
      const contextForBoard = resolve({environment:'esp32s3-F16R8',buildFlags:[
        ...(sdAudio || background ? media : []),
        ...(sdAudio ? wav : []),
        ...(background ? ['-DFASTBEE_ENABLE_SD_BACKGROUND=1'] : []),
        '-DFASTBEE_BOARD_OSPTEK_4PRO=' + Number(enabled),
        '-DFASTBEE_ENABLE_AUDIO=' + Number(enabled),
        '-DFASTBEE_ENABLE_VOICE_CHAT=' + Number(enabled)
      ]});
      profile.resolveWebBuildContext = () => contextForBoard;
      delete require.cache[require.resolve('./scripts/build-web-modules')];
      const build = require('./scripts/build-web-modules');
      // Mirror readUtf8 before page and module transforms in build-web-modules.
      const caps = contextForBoard.compiledCapabilities;
      const select = raw => selectSource(raw.replace(/^\uFEFF/, ''), caps);
      const html = build.transformStaticAssetContent('pages/features.html',select(page));
      const js = build.selectFeatureAudioSource(select(source),caps.audio);
      assert.equal(html.includes('id="feature-audio"'), enabled);
      assert.equal(html.includes('id="feature-sd-play"'), sdAudio);
      assert.equal(js.includes('sdCommand'), sdAudio);
      assert.equal(js.includes('sdPlaybackActive'), sdAudio);
      assert.equal(js.includes('sdBackgroundText'), background);
      assert.equal(js.includes('audioCommand'), enabled);
      assert.equal(js.includes('audioPanel'), enabled);
      assert.equal(js.includes('提示音等待播放'), enabled);
      assert.throws(()=>build.selectFeatureAudioSource(select(source).replace('feature-audio:start','missing'),enabled));
      assert.throws(()=>select(source.replace('ext:sdAudio:start','missing')));
      assert(html.includes('features-config-btn') && js.includes('/api/features/config'));
      const min = require('terser').minify_sync(js,{compress:{passes:2},mangle:true}).code;
      for (const code of [js,min]) {
        assert.equal(code.includes('/api/features/audio'), enabled || sdAudio);
        vm.runInNewContext(code,context);
        const ui = moduleApi;
        ui.renderFeatureList = () => {};
        response = {success:true,data:{features:[{...base}]}};
        await ui.loadFeatureStatus();
        assert(ui.findFeature('sample').compiled);
        await ui.onFeatureToggle('sample',false);
        assert(ui.buildFeatureRow(ui.findFeature('sample')).includes('待保存 · 停用'));
      }
    }
  },
  admission() {
    assert(row().includes('已准入'));
    assert(!row().includes('实例状态未确认'));
    assert(!row().includes('运行中'));
    assert(row({onDemand:true}).includes('已准入 · 按需使用'));
    assert(row({userEnabled:false, active:false}).includes('用户未启用'));
    assert(!row({userEnabled:false, active:false}).includes('已停用'));
    assert(row({active:false, admissionState:undefined}).includes('启用状态待确认'));
    for (const active of [undefined,null,1,'true']) {
      const html = row({active});
      assert(html.includes('启用状态待确认') && !html.includes('已准入 ·'));
    }
    for (const invalid of [undefined,null,-1,NaN,Infinity,'<img>']) {
      const html = row({flashKB:invalid, ramB:invalid});
      assert(html.includes('data-feature-resource="flash">--</td>'));
      assert(html.includes('data-feature-resource="ram">--</td>'));
    }
    assert.equal((row({flashKB:0,ramB:0}).match(/>0KB<\/td>/g)||[]).length, 2);
  },
  reasons() {
    const labels = {waiting_for_network:'等待网络就绪', dependency_blocked:'依赖功能受限',
      dependency_missing:'依赖功能缺失', dependency_cycle:'依赖关系异常',
      budget_denied:'内存预算不足', runtime_disabled:'运行受限',
      restart_required:'重启后启用', user_disabled:'未获准启用'};
    for (const [admissionState, label] of Object.entries(labels))
      assert(row({active:false, admissionState}).includes(label), admissionState);
    assert(!row({active:false, admissionState:'constructor'}).includes('function Object'));
  },
  preview() {
    elements['features-filter'] = {value:'limited'};
    assert.equal(moduleApi.renderGroupTables([{...base, savedUserEnabled:false, active:false}]), '');
    assert(moduleApi.renderGroupTables([{...base, savedUserEnabled:true, active:false}]).includes('Sample'));
    delete elements['features-filter'];
    assert(row({userEnabled:true, savedUserEnabled:false, active:false}).includes('待保存 · 启用'));
    assert(row({userEnabled:false, savedUserEnabled:true}).includes('待保存 · 停用'));
    assert(row({userEnabled:true, savedUserEnabled:true, requiresRestart:true, bootEnabled:false}).includes('重启后启用'));
    assert(row({userEnabled:false, savedUserEnabled:false, requiresRestart:true, bootEnabled:true}).includes('重启后停用'));
  },
  child() {
    const child = {key:'child', name:null, dependsOn:'sample', compiled:true, userEnabled:true,
      active:false, runtimeDisabled:true, runtimeDisableReason:'child limited'};
    assert(row({}, [child]).includes('附属能力受限'));
    assert(row({}, [child]).includes('child limited'));
    assert(row({}, [{...child, compiled:false}]).includes('未编译'));
    assert.equal(moduleApi.buildFeatureRow(child), '');
  },
  escape() {
    const reason = '<img src=x onerror=alert(1)>"';
    const html = row({runtimeDisabled:true, runtimeDisableReason:reason});
    assert(html.includes('&lt;img'));
    assert(!html.includes('<img'));
    assert(html.includes('&quot;'));
    assert(html.includes('运行受限'));
  },
  estimates() {
    moduleApi.updateRamMonitor({free8KB:0, largest8KB:32, activeRamB:4096});
    assert.equal(elements['ram-free8'].textContent, '0KB');
    assert.equal(elements['ram-largest8'].textContent, '32KB');
    assert.equal(elements['ram-active'].textContent, '4.0KB');
    assert(elements['ram-active'].title.includes('静态 RAM 估算'));
    moduleApi.updateRamMonitor();
    for (const id of ['ram-free8', 'ram-largest8', 'ram-active'])
      assert.equal(elements[id].textContent, '--');
    moduleApi._featureState = [{...base}];
    const html = moduleApi.renderGroupTables(moduleApi._featureState);
    assert(html.includes('Flash 估算') && html.includes('RAM 估算'));
    assert(html.includes('不是实测占用'));
  },
  instances() {
    const known = {instanceScope:'driver_initialization', instanceObserved:true,
      instanceState:'initialized', initializedInstances:2};
    let html = row(known);
    assert(html.includes('已初始化 2 个实例'));
    assert(html.includes('已准入') && !html.includes('实例状态未确认'));
    assert(!html.includes('驱动已初始化') && !html.includes('实例已停止'));
    assert(!html.includes('不等于物理工作正常'));
    assert(row({...known, onDemand:true}).includes('已准入 · 按需使用'));
    assert(row({...known, userEnabled:false, active:false}).includes('用户未启用'));
    assert(row({...known, savedUserEnabled:false}).includes('待保存 · 启用'));
    assert(row({...known, requiresRestart:true, bootEnabled:false}).includes('重启后启用'));
    assert(row({...known, active:false, runtimeDisabled:true}).includes('运行受限'));
    assert(!row({...known, compiled:false}).includes('已准入'));
  },
  invalid_instances() {
    const known = {instanceScope:'driver_initialization', instanceObserved:true,
      instanceState:'initialized', initializedInstances:2};
    for (const count of [undefined,null,0,-1,1.5,65536,'2','<img src=x>',NaN,Infinity]) {
      const html = row({...known, initializedInstances:count});
      assert(!html.includes(' 个实例'));
      assert(html.includes('已准入') && !html.includes('实例状态未确认'));
      assert(!html.includes('<img'));
    }
    for (const change of [{instanceScope:'physical_health'}, {instanceObserved:'true'},
      {instanceState:'__proto__'}, {instanceState:'constructor'}, {instanceState:'<img src=x>'},
      {instanceState:'not_initialized', initializedInstances:1}]) {
      const html = row({...known, ...change});
      assert(html.includes('已准入') && !html.includes('<img'));
    }
  },
  lifecycle() {
    const service = {instanceScope:'service_lifecycle', instanceObserved:true};
    for (const [instanceState,label] of Object.entries({allocated:'实例已分配', running:'实例运行中',
      stopped:'实例已停止', retiring:'实例退出中'})) {
      const value = {...service, instanceState};
      const html = row(value);
      assert(!html.includes(label) && !html.includes('驱动已初始化'));
      assert(!html.includes('实例状态未确认'));
      assert(!html.includes('已停止仍可保留资源'));
      assert(row({...value, userEnabled:false, active:false}).includes('用户未启用'));
      assert(row({...value, savedUserEnabled:false}).includes('待保存 · 启用'));
      assert(row({...value, requiresRestart:true, bootEnabled:false}).includes('重启后启用'));
      assert(row({...value, active:false, runtimeDisabled:true}).includes('运行受限'));
      assert(!row({...value, compiled:false}).includes('已准入'));
    }
  },
  invalid_lifecycle() {
    const service = {instanceScope:'service_lifecycle', instanceObserved:true, instanceState:'running'};
    for (const change of [{instanceScope:'driver_initialization'}, {instanceObserved:false},
      {instanceObserved:'true'}, {instanceState:'constructor'}, {instanceState:'__proto__'},
      {instanceState:'<img src=x>'}, ...[0,1,null,'1'].map(initializedInstances=>({initializedInstances}))]) {
      const html = row({...service,...change});
      assert(html.includes('已准入') && !html.includes('实例运行中'));
      assert(!html.includes('<img') && !html.includes('function Object'));
    }
    assert(!row({...service, instanceState:'initialized', initializedInstances:1}).includes('驱动已初始化'));
  },
  unknown_instances() {
    const unknown = {instanceScope:'service_lifecycle', instanceObserved:false, instanceState:'unobserved'};
    for (const [instanceReason,label] of Object.entries({no_dedicated_instance:'无独立实例',
      shared_execution_owner:'共用执行服务', observer_not_registered:'观察者尚未建立',
      owner_snapshot_unavailable:'服务尚未提供快照', synchronization_unavailable:'同步条件未就绪',
      backend_unavailable:'后端不可用', invalid_snapshot:'快照不一致'})) {
      const html = row({...unknown,instanceReason,initializedInstances:8});
      assert(!html.includes(label) && !html.includes('实例状态未确认'));
      assert(!html.includes('× 8') && !html.includes('实例已停止'));
    }
    for (const instanceReason of ['<img src=x onerror=alert(1)>"','constructor','__proto__']) {
      const html = row({...unknown,instanceReason});
      assert(!html.includes('<img') && !html.includes('function Object'));
    }
    const busy = row({...unknown,instanceState:'busy',instanceReason:'observation_busy',initializedInstances:8});
    assert(!busy.includes('实例观测忙') && !busy.includes('× 8'));
  },
  static_and_execution_scope() {
    const staticResource = {instanceScope:'static_resource', instanceObserved:false,
      instanceState:'unobserved', instanceReason:'no_dedicated_instance'};
    assert(!row(staticResource).includes('静态资源 · 无独立实例'));
    assert(!row({...staticResource, instanceObserved:true}).includes('静态资源 · 无独立实例'));
    assert(!row({...staticResource, initializedInstances:0}).includes('静态资源 · 无独立实例'));
    const execution = {instanceScope:'execution_activity', instanceObserved:true};
    assert(!row({...execution, instanceState:'running'}).includes('命令正在执行'));
    assert(!row({...execution, instanceState:'idle'}).includes('当前无命令执行'));
    assert(!row({...execution, instanceState:'stopped'}).includes('实例已停止'));
    assert(!row({...execution, instanceState:'running', initializedInstances:1}).includes('命令正在执行'));
    assert(row({...execution, instanceState:'running', savedUserEnabled:false}).includes('待保存 · 启用'));
  },
  optional_dependency_keeps_firmware_ota_available() {
    const child = {key:'otaFs',name:null,dependsOn:'ota',compiled:false,userEnabled:false,
      bundleRequired:false,instanceReason:'implementation_missing'};
    const html = row({key:'ota'}, [child]);
    assert(!html.includes('data-feature-locked') && html.includes(' checked'));
    moduleApi.renderFeatureList = () => {};
    moduleApi.onFeatureToggle('ota', false);
    moduleApi.onFeatureToggle('ota', true);
    assert.equal(child.userEnabled, false);
    assert(row({key:'logViewer'}, [{...child,key:'fileLogging',dependsOn:'logViewer',bundleRequired:true}]).includes('未编译'));
  },
  owner_scope() {
    const scope = {instanceScope:'owner_lifetime', instanceObserved:true};
    for (const [state, label] of Object.entries({allocated:'管理器已创建', retiring:'管理器销毁中', owner_absent:'管理器未创建'})) {
      const html = row({...scope, instanceState:state});
      assert(!html.includes(label) && !html.includes('管理器创建不代表服务运行'));
      assert(!html.includes('实例运行中') && !html.includes('驱动已初始化'));
      assert(!row({...scope, instanceState:state, initializedInstances:1}).includes(label));
      assert(!row({...scope, instanceState:state, instanceObserved:false}).includes(label));
    }
    for (const state of ['running', 'stopped', 'initialized', 'idle']) {
      const html = row({...scope, instanceState:state});
      assert(!html.includes('管理器已创建') && !html.includes('实例运行中') && !html.includes('实例已停止'));
    }
    assert(row({...scope,instanceState:'allocated',savedUserEnabled:false}).includes('待保存 · 启用'));
  },
  tls_scope() {
    const scope = {instanceScope:'transport_allocation', instanceObserved:true};
    for (const [state, label] of Object.entries({allocated:'TLS 对象已分配', retiring:'TLS 对象释放中', stopped:'TLS 对象未分配'})) {
      const html = row({...scope, instanceState:state});
      assert(!html.includes(label) && !html.includes('TLS 对象分配不证明握手或证书验证'));
      assert(!row({...scope, instanceState:state, initializedInstances:0}).includes(label));
    }
    assert(!row({...scope,instanceState:'running'}).includes('实例运行中'));
    assert(!row({...scope,instanceState:'allocated',instanceObserved:false}).includes('TLS 对象已分配'));
  },
  async stale() {
    moduleApi.renderFeatureList = () => {};
    let finish;
    response = new Promise(resolve => { finish = resolve; });
    const old = moduleApi.loadFeatureStatus();
    response = {success:true,data:{features:[{...base,name:'new'}]}};
    await moduleApi.loadFeatureStatus();
    finish({success:true,data:{features:[]}});
    await old;
    assert.equal(moduleApi._featureState[0].name, 'new');
    moduleApi.onFeatureToggle('sample', false);
    assert(moduleApi._featureDirty);
    moduleApi.onFeatureToggle('sample', true);
    assert(!moduleApi._featureDirty);
  },
  async robot() {
    moduleApi.renderFeatureList = () => {};
    const robot = {...base, key:'robot', name:'机器人', savedUserEnabled:false, userEnabled:false};
    const ros = {...robot, key:'microRos', name:'micro-ROS', dependsOn:'robot'};
    moduleApi._featureState = [robot, ros];
    assert(moduleApi.buildFeatureRow(ros).includes('data-feature-locked'));
    await moduleApi.onFeatureToggle('microRos', true);
    assert(!robot.userEnabled && !ros.userEnabled);
    await moduleApi.onFeatureToggle('robot', true);
    assert(robot.userEnabled && !ros.userEnabled);
    assert(!moduleApi.buildFeatureRow(ros).includes('data-feature-locked'));
    await moduleApi.onFeatureToggle('microRos', true);
    await moduleApi.onFeatureToggle('robot', false);
    assert(!ros.userEnabled && !moduleApi._featureDirty);
    await moduleApi.onFeatureToggle('robot', true);
    assert(robot.userEnabled && !ros.userEnabled);
    await moduleApi.onFeatureToggle('microRos', true);
    await moduleApi.onFeatureToggle('microRos', false);
    assert(robot.userEnabled && !ros.userEnabled);
  },
  async font() {
    moduleApi.renderFeatureList = () => {};
    const lcd = {...base, key:'lcd', savedUserEnabled:true, userEnabled:true};
    const font = {...lcd, key:'lcdGb2312', name:'GB2312', dependsOn:'lcd'};
    moduleApi._featureState = [lcd, font];
    await moduleApi.onFeatureToggle('lcd', false);
    assert.equal(font.userEnabled, false);
    assert.equal(font.savedUserEnabled, true);
    assert(moduleApi.buildFeatureRow(font).includes('待保存 · 停用'));
    await moduleApi.onFeatureToggle('lcd', true);
    assert.equal(font.userEnabled, true);
    assert(!moduleApi._featureDirty);
    await moduleApi.onFeatureToggle('lcdGb2312', false);
    await moduleApi.onFeatureToggle('lcd', false);
    await moduleApi.onFeatureToggle('lcd', true);
    assert.equal(font.userEnabled, false);
    assert(moduleApi._featureDirty);
  },
  async load() {
    response = {success:true, data:{features:[{...base, userEnabled:false}], summary:{activeRamB:0}}};
    moduleApi.renderFeatureList = () => {};
    await moduleApi.loadFeatureStatus();
    assert.equal(moduleApi._featureState[0].savedUserEnabled, false);
    assert.equal(moduleApi._featureDirty, false);
    assert.equal(elements['features-save-btn'].disabled, true);
    moduleApi._featureState[0].userEnabled = true;
    assert.equal(moduleApi._featureState[0].savedUserEnabled, false);
    assert(moduleApi.buildFeatureRow(moduleApi._featureState[0]).includes('待保存 · 启用'));
  }
};
Promise.resolve(cases[process.argv[2]]()).then(() => console.log(process.argv[2] + ': PASS'))
  .catch(error => { console.error(error); process.exitCode = 1; });
'''


class FeatureAdmissionWebTests(unittest.TestCase):
    def run_case(self, name):
        node = shutil.which('node')
        if not node:
            self.skipTest('Node.js required')
        result = subprocess.run([node, '-e', SCRIPT,
                                 str(ROOT / 'web-src/modules/runtime/feature-config.js'), name],
                                capture_output=True, text=True, encoding='utf-8',
                                errors='replace', timeout=15, cwd=ROOT)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn(name + ': PASS', result.stdout)

    def test_admission_never_claims_instance_running_or_released(self):
        self.run_case('admission')

    def test_build_selection_boot_state_and_service_observation_are_independent(self):
        self.run_case('layers')

    def test_save_only_submits_edits_and_checks_fresh_readback_before_success(self):
        self.run_case('save_without_restart')

    def test_only_audio_builds_deliver_local_audio_controls_and_code(self):
        self.run_case('published_audio')

    def test_all_admission_failure_reasons_render(self):
        self.run_case('reasons')

    def test_unsaved_intent_and_restart_are_separate(self):
        self.run_case('preview')

    def test_hidden_bundle_member_degradation_is_visible(self):
        self.run_case('child')

    def test_runtime_diagnostics_are_html_escaped(self):
        self.run_case('escape')

    def test_estimates_do_not_replace_measured_dram(self):
        self.run_case('estimates')

    def test_status_load_captures_saved_intent_before_editing(self):
        self.run_case('load')

    def test_refresh_race_and_reverting_an_edit(self):
        self.run_case('stale')

    def test_lcd_dependency_preview_and_undo_preserve_the_font_draft(self):
        self.run_case('font')

    def test_robot_draft_does_not_implicitly_enable_micro_ros(self):
        self.run_case('robot')

    def test_instance_observation_remains_separate_from_intent_and_admission(self):
        self.run_case('instances')

    def test_invalid_instance_payloads_never_invent_known_states(self):
        self.run_case('invalid_instances')

    def test_actual_service_states_do_not_override_user_intent(self):
        self.run_case('lifecycle')

    def test_service_scope_rejects_driver_counts_and_malformed_states(self):
        self.run_case('invalid_lifecycle')

    def test_unknown_coverage_reasons_are_bounded_and_never_reuse_counts(self):
        self.run_case('unknown_instances')

    def test_static_resources_and_execution_activity_are_not_instance_lifecycles(self):
        self.run_case('static_and_execution_scope')

    def test_unsupported_optional_filesystem_ota_does_not_lock_firmware_ota(self):
        self.run_case('optional_dependency_keeps_firmware_ota_available')

    def test_manager_owners_do_not_claim_service_running_or_driver_counts(self):
        self.run_case('owner_scope')

    def test_tls_allocation_does_not_claim_a_live_authenticated_connection(self):
        self.run_case('tls_scope')


if __name__ == '__main__':
    unittest.main()
