"""Exercise screen editor multi-resource saves and weather status with real methods."""
import json
import subprocess
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PROBE = r"""
const fs=require('fs'),vm=require('vm');
const {minifyJS}=require('./scripts/minify-js');
async function run(minified) {
 const fields={}; const get=id=>fields[id]||(fields[id]={value:'',checked:false,textContent:'',classList:{toggle(){}}});
 const sandbox={AppState:{},console,document:{getElementById:get},escapeHtml:String,setTimeout,clearTimeout,TextEncoder};sandbox.window=sandbox;
 const context=vm.createContext(sandbox);
 for(const file of ['screen-panel-model','screen-panel-geometry','screen-panel']) {const src=fs.readFileSync('web-src/modules/runtime/'+file+'.js','utf8');vm.runInContext(minified?minifyJS(src):src,context);}
 const app=sandbox.AppState,m=app._spEnsureModel(),renderWeather=app._spRenderWeather;
 const labels=['Air temperature','Air humidity','System uptime','心知天气 temperature','用户自定义'].map(label=>app._screenPanelModelHelpers.choiceLabel({label}));m.weather={revision:3,enabled:true,hasApiKey:true};m.historyConfig={revision:7,enabled:true,sourceAllowlist:['legacy.missing']};m.historyDraft=structuredClone(m.historyConfig);
 Object.assign(app,{guardDeveloperModeAction:()=>true,_spRenderAll(){},_spRenderDirtyState(){},_spRenderHistorySettings(){},_spRenderWeather(){},_spSetMessage(message){get('sp-page-message').textContent=message;},_spValidateConfig(){return {errors:[]};}});
 get('sp-weather-enabled').checked=true;get('sp-weather-location').value='beijing';get('sp-weather-interval').value='1800';get('sp-weather-key').value='';
 const legacy=app._spWeatherPayload();
 m.weather.provider='seniverse';get('sp-weather-provider').value='open-meteo';
 get('sp-weather-location').value=' 北京 ';get('sp-weather-clear-key').checked=true;get('sp-weather-key').value='must-not-appear';
 const keyless=app._spWeatherPayload();
 app._spWeatherProviderChanged();
 const reset={key:get('sp-weather-key').value,clear:get('sp-weather-clear-key').checked};
 get('sp-weather-provider').value='seniverse';get('sp-weather-clear-key').checked=true;
 const clear=app._spWeatherPayload();app._spWeatherProviderChanged();
 delete m.weather.provider;get('sp-weather-location').value='beijing';
 app._spWeatherStatus({blocked:true,pending:false,automaticRetryAfterMs:null,manualRetryAfterMs:9000,error:'waiting-time'});
 const blocked={text:get('sp-weather-status').textContent,disabled:get('sp-weather-refresh').disabled};
 app._spWeatherStatus({blocked:false,pending:false,automaticRetryAfterMs:2400,manualRetryAfterMs:0,error:'network'});
 const scheduled={text:get('sp-weather-status').textContent,disabled:get('sp-weather-refresh').disabled};
 app._spWeatherStatus({pending:false,manualRetryAfterMs:3000,automaticRetryAfterMs:null,seenAt:Date.now()-5000});
 const expired={disabled:get('sp-weather-refresh').disabled,remaining:m.weatherStatus.manualRetryAfterMs};
 app._spWeatherStatus({stale:true,preview:{temperature:26.5}});
 m.state.items['weather.local']={quality:'stale',temperature:26.5,text:'26.5℃'};
 const stale={status:get('sp-weather-status').textContent,card:app._spCardContent({kind:'weather',sourceRef:'weather.local'})};
 const applicationCases = [
  { application:{applied:true,revision:21,status:'applied'} },
  { application:{status:'running',appliedRevision:21} },
  { appliedRevision:21,application:{status:'running'} },
  { application:{applied:false,revision:21,status:'pending'} },
  { application:{applied:true,revision:21,status:'apply_failed',error:'driver failed'} },
  { application:{applied:true,revision:21,status:'applied',restartRequired:true} },
  { revision:21,application:{revision:21} },
  { application:{status:'running',appliedRevision:20} },
  ...[{running:false},{running:true},{running:false,error:'SCREEN_DISPLAY_NOT_CONFIGURED'},
      {running:false,error:'SCREEN_PANEL_DRAM_LOW'},{running:false,error:'SCREEN_RENDER_INIT_FAILED'},
      {running:true,error:'SCREEN_SNAPSHOT_UNAVAILABLE'}].map(runtime=>({application:{status:'applied',revision:21,runtime}}))
 ];
 const applications=[];
 for (const state of applicationCases) {
  sandbox.apiGet=async()=>({success:true,data:state}); sandbox.apiGetFresh=sandbox.apiGet;
  await app._spRefreshState(false); app._spApplyStatus();
  applications.push({revision:app._screenPanelModelHelpers.displayStateMeta(m.application).appliedRevision,summary:get('sp-apply-summary').textContent,badge:get('sp-runtime-badge').textContent});
 }
 const posts=[];sandbox.apiGet=async()=>({success:true,data:[]});sandbox.apiGetFresh=sandbox.apiGet;
 sandbox.apiPostJson=async(path,body)=>{posts.push({path,body});if(path.includes('/weather'))return {success:true,data:{revision:4,enabled:true,hasApiKey:true}};return {success:true,data:{config:{revision:8,enabled:body.enabled,sourceAllowlist:body.sourceAllowlist}}};};
 app._spLoadAllChoices=async()=>({items:[]});app._spSave=async()=>{get('sp-page-message').textContent='layout rejected';return false;};
 m.config.pages[0].cards=[{id:'trend',kind:'line',sourceRef:'sensor.temp'}];m.dirty=true;m.weatherDirty=true;
 m.historyConfig.maxSources=1;
 const invalid=await app._spSaveAll();const preflight={result:invalid,posts:posts.length};
 m.historyConfig.maxSources=16;
 const partial=await app._spSaveAll();const first=JSON.parse(JSON.stringify(posts));
 const retained={weatherRevision:m.weather.revision,weatherDirty:m.weatherDirty,historyRevision:m.historyConfig.revision,dirty:m.dirty,message:get('sp-page-message').textContent};
 app._spSave=async()=>{m.dirty=false;m.persisted=true;return true;};
 const retried=await app._spSaveAll();
 const postCount=posts.length;
 m.weather={revision:4,enabled:true,provider:'open-meteo',hasApiKey:false};m.weatherDirty=true;
 get('sp-weather-location').value='上海';get('sp-weather-provider').value='open-meteo';
 m.historyConfig=null;m.dirty=true;m.config.pages[0].cards=[{id:'weather',kind:'weather',sourceRef:'weather.keep'}];
 app._spLoadAllChoices=async()=>({items:[{kind:'weather',sourceRef:'weather.local'}]});
 app._spSave=async()=>{m.dirty=false;return true;};
 sandbox.apiPostJson=async(path,body)=>{posts.push({path,body});return {success:true,data:{...body,revision:5,id:'local'}};};
 const combined={saved:await app._spSaveAll(),source:m.config.pages[0].cards[0].sourceRef,posts:posts.slice(postCount)};
 const h=app._screenPanelModelHelpers;
 // A legacy source is absent from choices. Validate all other cards before
 // writing and leave the original untouched when a rule prevents migration.
 app._spValidateConfig=config=>h.validateConfig(config,app);
 m.weather={id:'local',revision:5,enabled:false,provider:'open-meteo',migration:{required:true}};
 m.weatherDirty=true;
 m.config=h.normalizeConfig({pages:[{id:'home',layoutMode:'canvas',cards:[
  {id:'old',kind:'weather',sourceRef:'weather.one',title:'原天气卡',rect:{x:12,y:12,w:210,h:120}},
  {id:'placeholder',kind:'weather',sourceRef:'weather.local',rect:{x:230,y:12,w:210,h:120}},
  {id:'data',kind:'data',sourceRef:'sensor.keep',rect:{x:12,y:150,w:210,h:100}}
 ]}]});
 const before=JSON.stringify(m.config),migrationPosts=[];
 let reject=true;
 sandbox.apiPostJson=async(path,body)=>{
   migrationPosts.push([path,body.legacySourceId]);
   return reject ? {success:false,error:'Weather migration would remove a referenced source'} :
     {success:true,data:{enabled:true,revision:6,provider:'open-meteo',id:'two'}};
 };
 get('sp-weather-legacy').value='two';
 const invalidData=await app._spSaveAll();
 m.choices.push({type:'number',sourceRef:'sensor.keep'});
 get('sp-weather-legacy').value='';
 const missingChoice=await app._spSaveAll();
 get('sp-weather-legacy').value='two';
 const blockedSave=await app._spSaveAll();
 const unchanged=JSON.stringify(m.config)===before && m.weatherDirty;
 reject=false;
 app._spLoadAllChoices=async()=>({items:[{kind:'weather',sourceRef:'weather.two'},{type:'number',sourceRef:'sensor.keep'}]});
 app._spSave=async()=>!app._spValidateConfig(m.config).errors.length;
 const migrated=await app._spSaveAll();
 const expected=JSON.parse(before);
 expected.pages[0].cards[0].sourceRef=expected.pages[0].cards[1].sourceRef='weather.two';
 const migration={invalidData,missingChoice,blockedSave,unchanged,migrated,migrationPosts,onlyWeather:JSON.stringify(expected)===JSON.stringify(m.config)};
 const current=h.defaultConfig();current.displayRef='display.keep';current.settings.brightnessPercent=55;current.pages[0].rotation=90;
 current.pages[0].cards=[{kind:'weather',sourceRef:'weather.keep'},{kind:'motor',controlRef:'motor.existing'}];
 const presets=[];
 app.currentPage='screen-panel';app._spMarkDirty=()=>{};
 for(const second of ['voice','status']){
   const pages=['overview',second,'motor','home'].map(id=>({id,title:id,layoutMode:'canvas',cards:[]}));
   pages[0].cards=[{kind:'clock'},{kind:'weather',title:'天气',sourceRef:'weather.local'}];
   pages[2].cards=[{kind:'control',visualType:'motor',controlRef:'motor.must-not-bind',bindingFingerprint:'unsafe'}];
   pages[3].cards=(second==='voice'?['local-audio','brightness','touch-beep','sleep']:['brightness','sleep-time','touch-beep','sleep'])
       .map(systemActionId=>({kind:'system',systemActionId}));
   pages[3].cards.push({kind:'system',visualType:'action',systemActionId:'restart',requireConfirmation:true});
   const data={config:{pages,settings:{allowSystemRestart:true,homePageId:'overview',bottomNavPageIds:pages.map(p=>p.id)}}};
   sandbox.apiGet=async(path,args)=>({success:path==='/api/screen-panel/config'&&args.preset===1,data});
   m.config=h.clone(current);m.selectedPageId='home';m.capabilities={fourPageTemplate:second};
   sandbox.FBConfirm=async()=>false;await app._spGenerateThreeScreenTemplate(true);
   if(m.config.pages.length!==1)throw new Error('cancel replaced layout');
   sandbox.FBConfirm=async()=>true;await app._spGenerateThreeScreenTemplate(true);
   presets.push(h.sanitizeConfig(m.config));
   if(m.config.settings.allowSystemRestart || m.config.pages[3].cards.some(c=>c.kind==='restart'))
     throw new Error('preset escalated restart permission');
   m.config=h.clone(current);m.config.settings.allowSystemRestart=true;
   await app._spGenerateThreeScreenTemplate(true);
   const restart=h.sanitizeConfig(m.config).pages[3].cards.find(c=>c.systemActionId==='restart');
   if(!restart?.requireConfirmation)throw new Error('missing confirmed restart');
 }
 const fresh=h.buildPageTemplate('weather',current,[{kind:'weather',sourceRef:'weather.local',available:false}],{width:480,height:480},0,'w').cards[1].sourceRef;
 const assert=require('node:assert/strict');
 sandbox.document.querySelectorAll=()=>[];
 Object.assign(app,{_spRenderAutoSleep(){},_spRenderPreview(){},_spCancelInteraction(){},_spOrderPointerUp(){},
   _spRenderWeather:renderWeather,_spValidateConfig:()=>({errors:[]})});
 m.config=h.defaultConfig();m.config.settings.brightnessPercent=42;
 m.capabilities={brightnessContinuous:true,brightnessSoftware:true,buzzer:true};
 app._spRenderSettings();
 assert.equal(get('sp-brightness-output').textContent,'画面42%');
 app._spBrightness('0');assert.equal(get('sp-brightness-output').textContent,'画面最低亮度');
 m.capabilities.brightnessSoftware=false;app._spRenderSettings();
 assert.equal(get('sp-brightness-output').textContent,'42%');
 assert.equal(h.CARD_DEFAULTS.buzzer.title,'蜂鸣器');assert.equal(h.CARD_LABELS.buzzer,'蜂鸣器');
 assert.equal(h.CARD_LABELS['touch-beep'],'触摸音');

 // A real save returns an idle snapshot. The worker supplies a result later.
 m.persisted=true;m.dirty=false;m.loadId=10;
 m.weather={revision:7,enabled:true,provider:'open-meteo',id:'local',location:'beijing'};
 app._spRenderWeather();m.weatherDirty=true;get('sp-weather-location').value='qujing';
 sandbox.apiPostJson=async(path,body)=>{
   assert.equal(path,'/api/screen-panel/weather');assert.equal(body.location,'qujing');
   return {success:true,data:{...m.weather,revision:8,location:body.location,status:{status:'idle',preview:{}}}};
 };
 assert(await app._spSaveAll());
 const status=get('sp-weather-status');status.offsetWidth=240;
 assert.equal(status.textContent,'暂无天气数据');
 sandbox.apiGetFresh=async path=>({success:path==='/api/screen-panel/state',data:{items:{}}});
 const result=(temperature,revision=8)=>({success:true,data:{revision,id:'local',status:{
   status:'ready',preview:{city:'曲靖',temperature},automaticRetryAfterMs:1800000}}});
 const reads=[];let manual=0;
 sandbox.apiGetSilentFresh=async path=>{reads.push(path);return result(13.5);};
 sandbox.apiPost=async path=>{manual++;return {success:true,data:result(14).data.status};};
 await app._spRefreshState(false);
 assert.match(status.textContent,/曲靖.*13\.5℃/);
 await app._spRefreshState(false);
 assert.deepEqual(reads,['/api/screen-panel/weather']);assert.equal(manual,0);
 const expire=()=>{m.weatherStatus.automaticRetryAfterMs=0;};
 expire();status.offsetWidth=0;await app._spRefreshState(false);status.offsetWidth=240;
 m.weatherDirty=true;await app._spRefreshState(false);m.weatherDirty=false;
 m.weather.enabled=false;await app._spRefreshState(false);m.weather.enabled=true;
 m.saving=true;await app._spRefreshState(false);m.saving=false;
 assert.equal(reads.length,1);
 let release;
 sandbox.apiGetSilentFresh=path=>new Promise(resolve=>{reads.push(path);release=resolve;});
 const late=app._spRefreshWeather(true);
 await app._spRefreshWeather(true);assert.equal(reads.length,2);
 await app._spRefreshWeather();assert.equal(manual,1);
 release(result(99));await late;assert.match(status.textContent,/14℃/);
 expire();const mismatch=app._spRefreshWeather(true);
 release(result(98,7));await mismatch;assert.match(status.textContent,/14℃/);
 const editing=app._spRefreshWeather(true);
 m.weatherDirty=true;get('sp-weather-location').value='保留草稿';
 release(result(97));await editing;
 assert.equal(get('sp-weather-location').value,'保留草稿');assert.match(status.textContent,/14℃/);
 m.weatherDirty=false;
 const leaving=app._spRefreshWeather(true);m.weatherDirty=true;
 app._spStopStatePolling();
 release(result(96));await leaving;
 assert.equal(m.weatherDirty,false);assert.equal(m.loadId,11);assert.match(status.textContent,/14℃/);
 // pagehide also invalidates this generation when the browser retains the document.
 // A previously sent history POST may still succeed. It must not trigger another write.
 const oldHistory={revision:8,enabled:true,sourceAllowlist:[]};
 const draftHistory={...oldHistory,enabled:false};
 m.historyConfig=oldHistory;m.historyDraft=draftHistory;m.historyDirty=true;m.dirty=true;
 const requested=[];
 let acknowledge;
 sandbox.apiPostJson=path=>new Promise(resolve=>{requested.push(path);acknowledge=resolve;});
 app._spSave=async()=>{requested.push('layout');return true;};
 const saving=app._spSaveAll();
 assert.deepEqual(requested,['/api/periph-exec/history/config']);
 app._spStopStatePolling();
 acknowledge({success:true,data:{config:{...draftHistory,revision:9}}});
 const interrupted={saved:await saving,requested,untouched:m.historyConfig===oldHistory &&
   m.historyDraft===draftHistory && m.historyDirty && m.dirty,released:!m.saving&&!get('sp-config').inert};
 return {interrupted,legacy,keyless,reset,clear,combined,presets,fresh,applications,labels,blocked,scheduled,expired,stale,migration,preflight,partial,first,retained,retried,postCount};
}
(async()=>console.log(JSON.stringify([await run(false),await run(true)])))().catch(e=>{console.error(e);process.exit(1)});
"""

class ScreenEditorSaveTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        result = subprocess.run(['node', '-e', PROBE], cwd=ROOT, text=True, encoding='utf-8', capture_output=True)
        if result.returncode:
            raise AssertionError(result.stderr)
        cls.results = json.loads(result.stdout)

    def test_late_history_ack_cannot_overwrite_draft_or_start_layout_save(self):
        for result in self.results:
            self.assertEqual({'saved': False, 'requested': ['/api/periph-exec/history/config'],
                              'untouched': True, 'released': True}, result['interrupted'])

    def test_live_and_legacy_applied_versions_require_positive_status(self):
        for result in self.results:
            self.assertEqual([21, 21, 21, -1, -1, -1, -1, 20] + [21] * 6, [item['revision'] for item in result['applications']])
            self.assertEqual('已应用', result['applications'][0]['badge'])
            self.assertEqual(['运行待确认', '运行中', '未配置屏幕', '内存不足', '初始化失败', '运行降级'],
                             [item['badge'] for item in result['applications'][8:]])
            self.assertIn('SCREEN_PANEL_DRAM_LOW', result['applications'][11]['summary'])
            for item in result['applications']:
                self.assertNotIn('设备已应用版本', item['summary'])
            self.assertEqual('driver failed', result['applications'][4]['summary'])

    def test_known_default_labels_are_chinese_and_custom_names_unchanged(self):
        for result in self.results:
            self.assertEqual(['空气温度', '空气湿度', '运行时长', '心知天气温度', '用户自定义'], result['labels'])

    def test_real_scheduler_status_separates_auto_retry_and_manual_cooldown(self):
        for result in self.results:
            self.assertEqual({'text': 'waiting-time', 'disabled': True}, result['blocked'])
            self.assertIn('3 秒后', result['scheduled']['text'])
            self.assertFalse(result['scheduled']['disabled'])
            self.assertEqual({'disabled': False, 'remaining': 0}, result['expired'])

    def test_invalid_shared_history_prevents_any_weather_write(self):
        for result in self.results:
            self.assertEqual({'result': False, 'posts': 0}, result['preflight'])

    def test_weather_migration_rebinds_only_after_explicit_selection_and_server_acceptance(self):
        for result in self.results:
            self.assertEqual({'invalidData': False, 'missingChoice': False, 'blockedSave': False,
                              'unchanged': True, 'migrated': True, 'onlyWeather': True,
                              'migrationPosts': [['/api/screen-panel/weather', 'two']] * 2}, result['migration'])
            for value in result['stale'].values():
                self.assertIn('已过期', value)
                self.assertNotIn('26.5', value)

    def test_keyless_weather_never_forwards_an_old_key_or_implicit_clear(self):
        for result in self.results:
            self.assertNotIn('provider', result['legacy'])
            self.assertEqual({'expectedRevision': 3, 'enabled': True, 'provider': 'open-meteo',
                              'location': '北京', 'intervalSeconds': 1800, 'legacySourceId': ''}, result['keyless'])
            self.assertEqual({'key': '', 'clear': False}, result['reset'])
            self.assertTrue(result['clear']['clearApiKey'])
            self.assertFalse(result['clear']['enabled'])
            self.assertTrue(result['combined']['saved'])
            self.assertEqual('weather.keep', result['combined']['source'])
            self.assertEqual(['/api/screen-panel/weather'], [item['path'] for item in result['combined']['posts']])

    def test_four_page_presets_preserve_settings_weather_and_require_motor_rebinding(self):
        for result in self.results:
            self.assertEqual('weather.local', result['fresh'])
            for preset, second in zip(result['presets'], ('voice', 'status')):
                self.assertEqual('display.keep', preset['displayRef'])
                self.assertEqual(55, preset['settings']['brightnessPercent'])
                self.assertEqual(['overview', second, 'motor', 'home'], preset['settings']['bottomNavPageIds'])
                self.assertEqual('overview', preset['settings']['homePageId'])
                self.assertTrue(all(page['layoutMode'] == 'canvas' and page['rotation'] == 90 for page in preset['pages']))
                weather = preset['pages'][0]['cards'][1]
                self.assertEqual(('天气', 'weather.keep'), (weather['title'], weather['sourceRef']))
                motor = preset['pages'][2]['cards'][0]
                self.assertNotIn('controlRef', motor)
                self.assertTrue(motor['requireConfirmation'])
                self.assertEqual('motor', motor['visualType'])
                self.assertEqual(['local-audio', 'brightness', 'touch-beep', 'sleep'] if second == 'voice'
                                 else ['brightness', 'sleep-time', 'touch-beep', 'sleep'],
                                 [card['systemActionId'] for card in preset['pages'][3]['cards']])

    def test_partial_save_preserves_draft_and_retries_only_unsaved_layout(self):
        for result in self.results:
            self.assertFalse(result['partial'])
            self.assertTrue(result['retried'])
            self.assertEqual(2, result['postCount'])
            self.assertEqual(3, result['first'][0]['body']['expectedRevision'])
            self.assertEqual(7, result['first'][1]['body']['expectedRevision'])
            self.assertEqual(['legacy.missing', 'sensor.temp'], result['first'][1]['body']['sourceAllowlist'])
            self.assertEqual(8, result['retained']['historyRevision'])
            self.assertEqual(4, result['retained']['weatherRevision'])
            self.assertFalse(result['retained']['weatherDirty'])
            self.assertTrue(result['retained']['dirty'])
            self.assertIn('layout rejected', result['retained']['message'])
