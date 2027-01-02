"""Exercise every production component's wire roundtrip and draft recovery."""
import subprocess
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PROBE = r'''
const assert=require('node:assert/strict'),fs=require('node:fs'),vm=require('node:vm');
const {minifyJS}=require('./scripts/minify-js');
for(const minified of [false,true]) {
 const storage=new Map(),timers=new Map();let timer=0;
 const box={AppState:{},structuredClone,console,location:{host:'device.test'},
  setTimeout:fn=>{timers.set(++timer,fn);return timer;},clearTimeout:id=>timers.delete(id),
  localStorage:{getItem:k=>storage.get(k)||null,setItem:(k,v)=>storage.set(k,v),removeItem:k=>storage.delete(k)}};
 box.window=box;vm.createContext(box);
 for(const n of ['screen-panel-model','screen-panel-geometry','screen-panel']) {
  const s=fs.readFileSync('web-src/modules/runtime/'+n+'.js','utf8');vm.runInContext(minified?minifyJS(s):s,box);
 }
 const app=box.AppState,h=app._screenPanelModelHelpers,m=app._spEnsureModel();
 const plain=x=>JSON.parse(JSON.stringify(x));
 m.choices=[{kind:'source',type:'number',ref:'sensor.a',unit:'C'},
  {kind:'source',type:'number',ref:'sensor.b',unit:'C'},
  ...['switch','number','action','motor'].map(type=>({kind:'control',type,ref:'rule.'+type,available:true,allowPanelControl:true}))];
 if(process.argv[1]==='roundtrip') {
  m.capabilities={systemActions:['jc-snapshot','voice-chat']};
  for(const kind of Object.keys(h.CARD_DEFAULTS)) for(const display of kind==='control'?['number','switch','action']:['']) {
   const c=h.defaultConfig();c.settings.allowSystemRestart=true;
   const card=Object.assign({id:'component',kind,precision:1,rect:{x:8,y:8,w:440,h:340}},h.CARD_DEFAULTS[kind]);
   if(display) {card.display=display;card.controlRef='rule.'+display;card.confirm=false;}
   if(kind==='motor')card.controlRef='rule.motor';
   if(kind==='page-link')card.targetPageId='home';
   if(h.SOURCE_KINDS.includes(kind) && kind!=='weather')card.sourceRef='sensor.a';
   if(kind==='bar')card.sourceRefs=['sensor.a','sensor.b'];
   if(['bar','gauge'].includes(kind)||display==='number') {card.min=-12.5;card.max=82.5;card.step=0.5;card.initialValue=1.5;}
   c.pages[0].layoutMode='canvas';c.pages[0].cards=[card];
   const wire=h.sanitizeConfig(c,m.choices),loaded=h.normalizeConfig(wire);
   assert.deepEqual(plain(h.sanitizeConfig(loaded,m.choices)),plain(wire),kind+':'+display+' must roundtrip');
   if(display)assert.equal(loaded.pages[0].cards[0].confirm,false);
   m.config=loaded;assert.deepEqual(plain(app._spValidateConfig(loaded).errors),[],kind+':'+display);
  }
  // Older editor display names must still resolve through the current rule type.
  const legacy=h.defaultConfig();
  legacy.pages[0].cards=['switch','number','action','missing'].map(type=>({
   kind:'control',id:'control-'+type,display:'legacy',controlRef:'rule.'+type
  }));
  assert.deepEqual(plain(h.sanitizeConfig(legacy,m.choices).pages[0].cards.map(c=>c.visualType)),
   ['switch','number','action','action']);
  // A cached bar entry can outlive a change to series order. Ignore stale positions,
  // preserve the current source order and never treat an unknown value as a zero.
  box.escapeHtml=String;
  const hold=Object.assign({},h.CARD_DEFAULTS.control,{id:'hold',kind:'control',title:'按住驾驶',display:'action',
   controlRef:'robot.hold',confirm:true,rect:{x:8,y:8,w:440,h:340}});
  const layout=h.defaultConfig();
  layout.pages[0].layoutMode='canvas';layout.pages[0].cards=[hold];
  m.choices.push({kind:'control',type:'action',ref:'robot.hold',label:'按住驾驶',available:true,requiresConfirmation:true});
  m.config=layout;
  assert.deepEqual(plain(app._spValidateConfig(layout).errors),[]);
  const drivePreview=app._spCardContent(hold);
  assert.ok(drivePreview.includes('松开即停') && drivePreview.includes('disabled') && !drivePreview.includes('执行一次'));
  const saved=h.sanitizeConfig(layout,m.choices).pages[0].cards[0];
  assert.equal(saved.requireConfirmation,true);
  assert.equal(saved.controlRef,'robot.hold');
  for(const delta of [{confirm:false},{title:'执行'},{display:'switch'}]){
   layout.pages[0].cards[0]={...hold,...delta};
   assert.ok(app._spValidateConfig(layout).errors.length);
  }
  layout.pages[0].cards[0]=hold;
  m.choices.pop();
  assert.ok(app._spValidateConfig(layout).errors.length);
  const bar={kind:'bar',id:'bars',sourceRef:'sensor.a',sourceRefs:['sensor.a','sensor.b'],min:0,max:100,precision:1};
  const a={sourceRef:'sensor.a',quality:'good',value:25};
  const b={sourceRef:'sensor.b',quality:'good',value:75};
  m.state={cards:[{id:bar.id,sourceRef:bar.sourceRef,series:[b,a]}],
   items:{'sensor.a':a,'sensor.b':{...b,value:null}}};
  const fallback=app._spCardContent(bar);
  assert.match(fallback,/25\.0 C/);
  assert.match(fallback,/<strong>--<\/strong>/);
  assert.doesNotMatch(fallback,/75\.0 C|sp-card-value-row/);
  m.state.cards[0].series=[a,b];
  const current=app._spCardContent(bar);
  assert.match(current,/25\.0 C.*75\.0 C/);
  for(const kind of ['data','bar','gauge']) {
   const html=app._spCardContent({...bar,kind,sourceRefs:[]});
   assert.equal((html.match(/sp-card-value-row/g)||[]).length,1,kind);
   if(kind==='bar')assert.match(html,/--sp-progress:25\.0%/);
   if(kind==='gauge')assert.match(html,/sp-gauge-fill/);
  }
  const keepAwake=h.defaultConfig();
  keepAwake.settings.idleSleepSeconds=0;
  keepAwake.pages[0].layoutMode='canvas';
  keepAwake.pages[0].cards=[{id:'keep-awake',kind:'sleep-time',display:'switch',title:'屏幕常亮',precision:1,rect:{x:8,y:8,w:220,h:144}}];
  const keepWire=h.sanitizeConfig(keepAwake,m.choices);
  assert.equal(keepWire.pages[0].cards[0].visualType,'switch');
  const keepLoaded=h.normalizeConfig(keepWire);
  assert.equal(keepLoaded.pages[0].cards[0].display,'switch');
  assert.deepEqual(plain(h.sanitizeConfig(keepLoaded,m.choices)),plain(keepWire));
  assert.deepEqual(plain(app._spValidateConfig(keepLoaded).errors),[]);
  const keepPreview=app._spSystemPreview(keepLoaded.pages[0].cards[0],keepLoaded.settings);
  assert.ok(keepPreview.includes('role="switch"'));
  assert.ok(keepPreview.includes('aria-checked="true"'));
  keepLoaded.settings.idleSleepSeconds=30;
  assert.ok(app._spSystemPreview(keepLoaded.pages[0].cards[0],keepLoaded.settings).includes('aria-checked="false"'));
  const sleepSelect=h.normalizeConfig({pages:[{id:'system',layoutMode:'canvas',cards:[
   {id:'sleep-select',kind:'sleep-time',display:'select',rect:{x:8,y:8,w:220,h:144}}]}]});
  assert.equal(h.sanitizeConfig(sleepSelect,m.choices).pages[0].cards[0].visualType,'select');
 } else if(process.argv[1]==='jc-unsupported') {
  const c=h.defaultConfig();
  c.pages[0].layoutMode='canvas';
  c.pages[0].cards=[Object.assign({id:'photo',kind:'jc-snapshot',rect:{x:8,y:8,w:440,h:340}},h.CARD_DEFAULTS['jc-snapshot'])];
  const wire=h.sanitizeConfig(c,m.choices);
  app.currentPage='screen-panel';
  box.document={getElementById:()=>null};
  m.config=h.defaultConfig();m.capabilities={systemActions:['volume','local-audio']};
  const prior=JSON.stringify(m.config);
  assert.ok(app._spValidateConfig(h.normalizeConfig(wire)).errors.some(error=>error.includes('不支持本机拍照')));
  let message='';
  app._spSetMessage=text=>{message=text};
  app._spImportConfig({size:400,text:async()=>JSON.stringify(wire)}).then(result=>{
   assert.equal(result,false);
   assert.match(message,/不支持本机拍照/);
   assert.equal(JSON.stringify(m.config),prior);
  }).catch(e=>{console.error(e);process.exitCode=1;});
 } else if(process.argv[1]==='unbound') {
  m.config=h.normalizeConfig({pages:[{id:'home',title:'Controls',layoutMode:'canvas',cards:[
   {id:'control',kind:'control',display:'action',rect:{x:8,y:8,w:220,h:144}}]}]});
  const errors=app._spValidateConfig(m.config).errors;assert.equal(errors.length,1);
  assert.ok(errors[0].includes('未选择控制项'));
 } else {
  m.deviceMac='E8:3D:C1:F7:65:44';m.revision=33;m.savedConfig=h.defaultConfig();m.config=h.clone(m.savedConfig);
  m.config.pages[0].title='Local draft';m.dirty=true;
  app._spPersistDraftSoon();for(const fn of timers.values())fn();timers.clear();
  const remote=h.clone(m.savedConfig);remote.settings.brightnessPercent=52;
  if(process.argv[1]==='draft-conflict')remote.pages[0].title='Remote edit';
  const restored=app._spRestoreDraft(remote,34);assert.ok(restored);
  assert.equal(restored.config.pages[0].title,'Local draft');
  assert.equal(restored.config.settings.brightnessPercent,52);
  if(process.argv[1]==='draft-conflict') {
   assert.equal(restored.baseRevision,33);assert.equal(restored.baseConfig.pages[0].title,m.savedConfig.pages[0].title);
   assert.deepEqual(plain(restored.conflict.paths),['pages']);
  } else {assert.equal(restored.baseRevision,34);assert.equal(restored.conflict,null);}
  m.recoverableDraft=restored;app._spMarkDirty=()=>{};let message='';app._spSetMessage=s=>message=s;
  app._spRecoverDraft();assert.equal(m.revision,restored.baseRevision);assert.equal(m.savedConfig,restored.baseConfig);
  assert.equal(!!message,process.argv[1]==='draft-conflict');
  m.deviceMac='14:C1:9F:C1:52:D8';assert.equal(app._spRestoreDraft(remote,34),null);
 }
}
'''


class ScreenComponentRoundtripTests(unittest.TestCase):
    def test_jc_media_compilation_and_missing_capability(self):
        result = subprocess.run(["node", "-e", r"""
const assert=require('node:assert/strict'),fs=require('node:fs'),vm=require('node:vm');
const {selectPanelMedia}=require('./scripts/build-web-modules');
const p4='esp32p4-F16R32';
(async()=>{
for(const [environment,macro,board] of [['esp32s3-F16R8','1',false],[p4,'0',false],[p4,undefined,false],[p4,'1',true]]) {
 const box={AppState:{},structuredClone,console,document:{getElementById:()=>null}};
 box.window=box;vm.createContext(box);
 const context={environment,
   definitions:{FASTBEE_BOARD_JC1060P470C:'1',FASTBEE_JC_P4_DISPLAY:'1',FASTBEE_JC_V3_APP:macro},
   compiledCapabilities:{screenPanel:true,voiceChat:false}};
 for(const name of ['screen-panel-model.js','screen-panel-geometry.js','screen-panel.js',
                    'pages/screen-panel.html','css/screen-panel.css']) {
   const js=name.endsWith('.js');
   const raw=fs.readFileSync('web-src/'+(js?'modules/runtime/':'')+name,'utf8');
   const source=selectPanelMedia(name,raw,context);
   if(!name.endsWith('.css'))assert.equal(source.includes('jc-snapshot'),board);
   if(name==='screen-panel-model.js'||name.endsWith('.css'))assert.equal(source.includes('sp-voice-preview'),!board);
   if(js)vm.runInContext(source,box);
 }
 const h=box.AppState._screenPanelModelHelpers;
 assert.equal(h.isSupportedCardInput({kind:'system',visualType:'action',systemActionId:'jc-snapshot'}),board);
 assert.equal(h.isSupportedCardInput({kind:'jc-snapshot'}),board);
 assert.equal(h.isSupportedCardInput({kind:'local-audio'}),true);
 const app=box.AppState,m=app._spEnsureModel();
 m.capabilities={systemActions:['local-audio']};
 const voice=app._spSystemPreview({kind:'voice-chat'},{});
 assert.doesNotMatch(voice,/undefined/);
 assert.match(voice,board?/disabled>当前设备不支持 AI 语音/:/sp-voice-preview/);
 assert.match(app._spSystemPreview({kind:'local-audio'},{}),/disabled>仅在设备触屏操作/);
 if(board){
   const enabled={...context,compiledCapabilities:{screenPanel:true,voiceChat:true}};
   const full=selectPanelMedia('screen-panel-model.js',fs.readFileSync('web-src/modules/runtime/screen-panel-model.js','utf8'),enabled);
   assert.match(full,/按住说话 · 松开上传/);
   assert.doesNotMatch(full,/sessionStorage|navigator\.mediaDevices/);
   app.currentPage='screen-panel';
   m.config=h.defaultConfig();
   m.config.pages[0].title='保留的草稿';
   const prior=JSON.stringify(m.config),old=h.defaultConfig();
   old.pages[0].cards=[Object.assign({id:'oldVoice',kind:'voice-chat',rect:{x:8,y:8,w:440,h:340}},h.CARD_DEFAULTS['voice-chat'])];
   const wire=h.sanitizeConfig(old,[]);
   assert.ok(app._spValidateConfig(h.normalizeConfig(wire)).errors.includes('当前设备不支持 AI 语音'));
   let message='';
   app._spSetMessage=text=>{message=text};
   for(const incoming of [wire,{pageTemplate:wire.pages[0]}]){
     assert.equal(await app._spImportConfig({size:400,text:async()=>JSON.stringify(incoming)}),false);
     assert.match(message,/不支持 AI 语音/);
     assert.equal(JSON.stringify(m.config),prior);
   }
 }
}
})().catch(error=>{console.error(error);process.exitCode=1;});
"""], cwd=ROOT, capture_output=True, text=True, encoding="utf-8")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def scenario(self, name):
        result = subprocess.run(['node', '-e', PROBE, name], cwd=ROOT,
                                capture_output=True, text=True, encoding='utf-8', timeout=25)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_every_component_preserves_wire_fields_and_validates(self):
        self.scenario('roundtrip')

    def test_jc_snapshot_unsupported_import_preserves_draft(self):
        self.scenario('jc-unsupported')

    def test_unbound_control_explains_required_configuration(self):
        self.scenario('unbound')

    def test_saved_draft_merges_new_device_settings_after_reload(self):
        self.scenario('draft-merge')

    def test_saved_draft_retains_original_baseline_on_layout_conflict(self):
        self.scenario('draft-conflict')
