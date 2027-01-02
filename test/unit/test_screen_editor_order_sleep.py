"""Run real editor ordering/sleep methods in source and minified form, offline."""
import json
import subprocess
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PROBE = r"""
const fs = require('fs'), vm = require('vm');
const { minifyJS } = require('./scripts/minify-js');
async function run(minified) {
 const fields = {};
 const box = () => ({ value:'', checked:false, disabled:false, title:'', textContent:'',
  options:[{value:'0'},{value:'30'},{value:'120'}], appendChild(option){this.options.push(option);},
  classList:{toggle(){},remove(){}} });
 for (const id of ['sp-idle-sleep','sp-auto-sleep-enabled','sp-sleep-capability']) fields[id]=box();
 const sandbox = {AppState:{},console,escapeHtml:String,setTimeout,clearTimeout,
  document:{getElementById:id=>fields[id]||null,createElement:()=>box()}};
 const lifecycle = {}, timers = new Set();
 sandbox.AppState.onPageHide = (page, fn) => { if (page === 'screen-panel') lifecycle.hide=fn; };
 sandbox.AppState.onPageShow = (page, fn) => { if (page === 'screen-panel') lifecycle.show=fn; };
 sandbox.addEventListener = (event, fn) => { lifecycle[event]=fn; };
 sandbox.setInterval = (fn, ms) => {
  if (ms !== 8000) throw Error('unexpected interval');
  timers.add(fn); return fn;
 };
 sandbox.clearInterval = fn => timers.delete(fn);
 sandbox.window=sandbox;
 const context=vm.createContext(sandbox);
 for(const name of ['screen-panel-model','screen-panel-geometry','screen-panel']) {
  const source=fs.readFileSync('web-src/modules/runtime/'+name+'.js','utf8');
  vm.runInContext(minified?minifyJS(source):source,context);
 }
 const app=sandbox.AppState, h=app._screenPanelModelHelpers, m=app._spEnsureModel();
 app._spRenderAll=()=>{}; app._spRenderDirtyState=()=>{}; app._spPersistDraftSoon=()=>{};
 let error=''; app._spSetLayoutError=value=>{error=value;};
 m.loaded=true; m.capabilities={sleep:true};
 m.config=h.normalizeConfig({settings:{homePageId:'b',bottomNavPageIds:['a','b','c'],idleSleepSeconds:45},
  pages:['a','b','c'].map(id=>({id,title:id,layoutMode:'template',cards:[
   {id:id+'1',kind:'data',sourceRef:'sensor.temperature',size:'small'},
   {id:id+'2',kind:'control',controlRef:'relay.6.1',display:'switch',size:'small'},
   {id:id+'3',kind:'clock',size:'small'}]}))});
 for(const page of m.config.pages)app._spLayoutTemplatePage(page);
 m.savedConfig=h.clone(m.config); m.selectedPageId='b';
 const initial=JSON.stringify(h.sanitizeConfig(m.config));
 // Ensure cancellation unregisters the exact listener functions, including
 // listeners attached before a browser rejects pointer capture.
 const listeners = new Set();
 function track(target) {
  const registrations = new Map();
  target.addEventListener = (name, fn) => {
   if (registrations.has(name)) throw new Error('duplicate ' + name);
   const entry = {fn};
   registrations.set(name, entry); listeners.add(entry);
  };
  target.removeEventListener = (name, fn) => {
   const entry = registrations.get(name);
   if (!entry || entry.fn !== fn) throw new Error('unexpected removal ' + name);
   registrations.delete(name); listeners.delete(entry);
  };
  return (name, event) => registrations.get(name).fn(event);
 }
 const dispatchWindow = track(sandbox), dispatchDocument = track(sandbox.document);
 const pointer = {button:0,isPrimary:true,pointerId:5,preventDefault(){}};
 const canvas = {getBoundingClientRect:()=>({}),appendChild(el){el.remove=()=>{};},
  hasPointerCapture:()=>false,setPointerCapture(){}};
 track(canvas);
 const counts = [];
 for (let i=0; i<2; ++i) {
  app._spOrderPointerDown(pointer, 'page', {dataset:{pageId:'b'},classList:{remove(){}}});
  Object.assign(m.orderPointer,{moved:true,targetId:'c'});
  dispatchWindow('pagehide', {});
  counts.push(listeners.size);
 }
 app._spMarquee(pointer,canvas);
 dispatchDocument('pointercancel',{pointerId:6,type:'pointercancel'});
 const ignoredOtherPointer = !!m.pointer;
 dispatchDocument('pointercancel',{pointerId:5,type:'pointercancel'});
 counts.push(listeners.size);
 canvas.setPointerCapture=()=>{throw new Error('capture unavailable');};
 app._spMarquee(pointer,canvas);
 counts.push(listeners.size);
 const cancelled = {counts,ignoredOtherPointer,inactive:!m.pointer&&!m.orderPointer,
  unchanged:initial===JSON.stringify(h.sanitizeConfig(m.config))&&!m.undo.length};
 const nav=(()=>{
   const start=m.config;
   const settings={homePageId:'b',bottomNavPageIds:['c','b','a','d','e'],compactNavigation:false};
   m.config=h.normalizeConfig({settings,pages:['a','b','c','d','e'].map(id=>({id,cards:[]}))});
   const wire=()=>h.sanitizeConfig(m.config).settings;
   const legacy=wire();
   m.capabilities.compactNavigation='true';
   const gated=!app._spEditNav('remove','a')&&!m.undo.length;
   m.capabilities.compactNavigation=true;
   const node=dataset=>({dataset,classList:{add(){},remove(){}}});
   function touch(kind,id,to,cancel=false) {
     const el=node(kind==='nav'?{spPin:id}:{pageId:id});
     const hit=node(to?{spPin:to}:{});
     hit.closest=selector=>selector.includes('.sp-device-footer')||to&&selector==='[data-sp-pin]'?hit:null;
     sandbox.document.elementFromPoint=()=>hit;
     app._spOrderPointerDown({...pointer,pointerType:'touch',target:{closest:()=>el},clientX:12,clientY:12},kind,el);
     const end={pointerId:5,clientX:116,clientY:18};
     dispatchDocument('pointermove',end);
     const type=cancel?'pointercancel':'pointerup';
     dispatchDocument(type,{...end,type});
   }
   touch('nav','c','a',true);
   const clean=!m.undo.length&&!listeners.size;
   touch('nav','c','a');
   const moved=wire(), first=m.undo.length;
   app._spReorderItem('page','a','e');
   const ordered=wire().bottomNavPageIds;
   app._spEditNav('remove','a');
   touch('page','a','e');
   const pinned=wire().bottomNavPageIds;
   m.config.pages.push(h.normalizeConfig({pages:[{id:'f'}]}).pages[0]);
   app._spMarkDirty();
   const overflow=wire().bottomNavPageIds;
   m.selectedPageId='f';
   app._spSetHomePage();
   const home=wire().bottomNavPageIds;
   m.capabilities.compactNavigation=false;
   const rejected=h.validateConfig(m.config,app).errors.includes('设备不支持精简底栏');
   app._spEditNav('auto');
   const reset=wire();
   delete sandbox.document.elementFromPoint;
   delete m.capabilities.compactNavigation;
   m.config=start;m.undo=[];m.redo=[];m.selectedPageId='b';m.dirty=false;
   return {gated,clean,first,moved,ordered,pinned,overflow,home,rejected,
     omitted:![legacy,reset].some(s=>Object.hasOwn(s,'compactNavigation'))};
 })();
 app._spReorderItem('page','c','a');
 const pageOrder={ids:m.config.pages.map(p=>p.id),nav:m.config.settings.bottomNavPageIds,
  home:m.config.settings.homePageId,selected:m.selectedPageId,undo:m.undo.length};
 app._spUndo(); const undoExact=JSON.stringify(h.sanitizeConfig(m.config))===initial;
 app._spRedo(); const redoOrder=m.config.pages.map(p=>p.id);
 let history=m.undo.length;
 app._spReorderItem('page','missing','a');app._spReorderItem('page','a','a');
 const noopHistory=m.undo.length===history;
 const originalPage=JSON.stringify(m.config.pages.find(p=>p.id==='b'));
 const moved=app._spReorderItem('card','b3','b1');
 const page=m.config.pages.find(p=>p.id==='b');
 const cardOrder={moved,ids:page.cards.map(c=>c.id),valid:!h.templatePageNeedsLayout(page,m.config,app),
  source:page.cards.find(c=>c.id==='b1').sourceRef,control:page.cards.find(c=>c.id==='b2').controlRef};
 app._spUndo();const cardUndoExact=JSON.stringify(m.config.pages.find(p=>p.id==='b'))===originalPage;
 m.config.pages.find(p=>p.id==='b').layoutMode='canvas';history=m.undo.length;
 const canvasRejected=app._spReorderItem('card','b3','b1')===false && m.undo.length===history;
 const tiny=m.config.pages.find(p=>p.id==='b');tiny.layoutMode='template';tiny.canvas={width:80,height:80};
 const tinyBefore=JSON.stringify(tiny);history=m.undo.length;
 const overflowRejected=app._spReorderItem('card','b3','b1')===false && m.undo.length===history && JSON.stringify(tiny)===tinyBefore;
 app._spRenderAutoSleep(); app._spSetAutoSleepEnabled(false);app._spRenderAutoSleep();
 const disabled={value:m.config.settings.idleSleepSeconds,checked:fields['sp-auto-sleep-enabled'].checked,delayDisabled:fields['sp-idle-sleep'].disabled};
 app._spSetAutoSleepEnabled(true);app._spRenderAutoSleep();
 const restored={value:m.config.settings.idleSleepSeconds,checked:fields['sp-auto-sleep-enabled'].checked,custom:fields['sp-idle-sleep'].options.some(o=>Number(o.value)===45)};
 m.capabilities.sleep=false;app._spRenderAutoSleep();
 const canDisableUnsupported=!fields['sp-auto-sleep-enabled'].disabled;
 app._spSetAutoSleepEnabled(false);app._spRenderAutoSleep();history=m.undo.length;
 app._spSetAutoSleepEnabled(true);app._spRenderAutoSleep();
 const unsupported={value:m.config.settings.idleSleepSeconds,toggleDisabled:fields['sp-auto-sleep-enabled'].disabled,unchangedHistory:m.undo.length===history};
 const wire=h.sanitizeConfig(m.config);
 const invalidTimeouts=[-1,0.5,86401,'30'].map(value=>{
  const copy=h.defaultConfig();copy.settings.idleSleepSeconds=value;
  return app._spValidateConfig(copy).errors.some(e=>e.includes('86400'));
 });
 const moves = [[],[0],[1,2],[0,1]].map(checkMove);
 function checkMove(indices) {
  // Drive the real pointer handlers in an isolated editor. Count position writes
  // per element so a second assignment of the same coordinates is observable.
  const editor=Object.create(app);
  const state={...m,config:h.clone(m.config),selectedPageId:'a',undo:[],redo:[],freePixels:true,preview:false};
  editor._spEnsureModel=()=>state;
  editor._spRenderInspector=()=>{};
  const page=editor._spCurrentPage();
  page.layoutMode='canvas'; page.rotation=0; page.canvas={width:480,height:480};
  const writes=[0,0,0];
  const surface=fields['sp-editor-canvas']=box();
  surface.style={removeProperty(){}}; surface.classList.add=()=>{};
  surface.getBoundingClientRect=()=>page.canvas;
  const cards=page.cards.map((card,i)=>{
   card.rect={x:16+i*128,y:16,w:96,h:96};
   const el=Object.assign(box(),{parentElement:surface,dataset:{cardId:card.id},setPointerCapture(){},
    style:{set left(value){++writes[i];}}});
   el.closest=selector=>selector==='[data-sp-resize]'?null:el;
   track(el);
   return el;
  });
  surface.querySelectorAll=()=>cards;
  editor._spSelect(indices.map(i=>page.cards[i].id));
  const event={...pointer,target:cards[0],clientX:0,clientY:0};
  editor._spPointerDown(event);
  const grouped=!!state.pointer.group;
  dispatchDocument('pointermove',{...event,clientX:24});
  const first=writes.slice();
  dispatchDocument('pointermove',{...event,clientX:128});
  const blocked=state.pointer.blocked && !state.undo.length;
  dispatchDocument('pointerup',{...event,type:'pointerup',clientX:128});
  const positions=()=>editor._spCurrentPage().cards.map(card=>card.rect.x);
  const moved=positions(), commits=state.undo.length;
  editor._spUndo();
  delete fields['sp-editor-canvas'];
  return {grouped,first,blocked,writes,moved,commits,restored:positions(),clean:!state.pointer&&!listeners.size};
 }
 const historyPaint = await checkHistoryPaint();
 async function checkHistoryPaint() {
  const assert=require('node:assert/strict');
  const editor=Object.create(app), pending=[], frames=new Map();
  const state=editor._spModel={...m,histories:{},loadId:1,deviceMac:'first',preview:false};
  const snapshot=()=>JSON.stringify([state.config,state.savedConfig,state.selectedPageId,state.selectedCardId,
   state.undo,state.redo,state.dirty]);
  const before=snapshot(), paints=[];
  let current, now=0, id=0;
  editor.currentPage='screen-panel';
  editor._spCurrentPage=()=>current;
  editor._spRenderSurface=(el,page,editing)=>{assert.equal(page,current); paints.push(editing);};
  sandbox.Date={now:()=>now};
  sandbox.requestAnimationFrame=fn=>{frames.set(id,fn); return id++;};
  sandbox.cancelAnimationFrame=key=>frames.delete(key);
  sandbox.apiGetFresh=(url,{sourceRef})=>new Promise((resolve,reject)=>{
   assert.equal(url,'/api/periph-exec/history');
   pending.push({sourceRef,ok:value=>resolve({success:true,data:{points:[value]}}),
    fail:()=>resolve({success:false}),reject:()=>reject(Error('offline'))});
  });
  const settle=()=>new Promise(setImmediate);
  const pageOf=(...refs)=>({cards:refs.map(sourceRef=>({kind:'line',sourceRef}))});
  function load(...refs) {
   const start=pending.length;
   editor._spLoadVisibleHistories(current=pageOf(...refs));
   return pending.slice(start);
  }
  function tick(expected) {
   // Frozen frame timestamps are valid. No timestamp-based debounce.
   const old=paints.length, jobs=[...frames.values()];
   frames.clear(); jobs.forEach(fn=>fn(0));
   assert.equal(paints.length-old,expected);
   assert.equal(frames.size,0);
  }
  try {
   const [a,b,c]=load('a','b','a','c','system.wifiRssi');
   assert.deepEqual(pending.map(p=>p.sourceRef),['a','b','c']);
   a.ok(10); b.ok(20); c.fail(); await settle();
   assert.equal(frames.size,1); assert.equal(paints.length,0);
   assert.equal(state.histories.c.stale,true); assert.equal(state.histories.c.points.length,0);
   assert.equal(state.histories.b.points[0],20);
   current=pageOf('b'); state.preview=true; tick(1);
   assert.deepEqual(paints,[false]); state.preview=false;
   now=7999; assert.equal(load('a','b').length,0);
   now=8000; const [late,slow]=load('a','b');
   late.reject(); await settle(); tick(1);
   assert.equal(state.histories.a.points[0],10); assert.equal(state.histories.a.stale,true);
   assert.equal(state.histories.b.loading,true);
   slow.ok(21); await settle(); tick(1);
   const [old]=load('x'); delete state.histories.x;
   const [live]=load('x'); old.ok(90); await settle();
   assert.equal(state.histories.x.loading,true); assert.equal(frames.size,0);
   live.ok(91); await settle();
   now+=8000; const [newer]=load('x'); tick(0);
   newer.ok(92); await settle(); tick(1);
   assert.equal(state.histories.x.points[0],92);
   for (const prop of ['pointer','orderPointer']) {
    load(prop)[0].ok(1); await settle();
    state[prop]={}; tick(0);
    load(prop+'-active')[0].ok(2); await settle();
    state[prop]=null; tick(0);
    assert.equal(state.histories[prop+'-active'].points[0],2);
   }
   load('removed')[0].ok(1); await settle(); current=pageOf('other'); tick(0);
   load('same-ref')[0].ok(1); await settle(); current.cards[0].kind='text'; tick(0);
   load('hidden')[0].ok(1); await settle(); editor.currentPage='other'; tick(0);
   editor.currentPage='screen-panel';
   load('machine')[0].ok(1); await settle(); state.deviceMac='second'; tick(0);
   load('detached')[0].ok(1); await settle(); editor._spModel={}; tick(0); editor._spModel=state;
   load('reload')[0].ok(1); await settle(); ++state.loadId;
   load('fresh')[0].ok(2); await settle(); tick(1);
   id=0; load('leave')[0].ok(1); await settle();
   const cancelled=frames.get(0);
   editor._spStopStatePolling();
   assert.equal(frames.size,0);
   load('return')[0].ok(1); await settle(); cancelled(0); tick(1);
   assert.equal(snapshot(),before);
   return paints;
  } finally {
   delete sandbox.apiGetFresh; delete sandbox.Date;
   delete sandbox.requestAnimationFrame; delete sandbox.cancelAnimationFrame;
  }
 }
 await checkPolling();
 async function checkPolling() {
  const assert=require('node:assert/strict');
  const editor=Object.create(app), pending=[], messages=[], paints=[];
  const state=editor._spModel={...m,histories:{},loadId:1,state:{},weatherStatus:null};
  editor.currentPage='screen-panel';
  editor._spRenderPreview=live=>paints.push(live);
  editor._spSetMessage=(message,kind)=>messages.push(kind);
  editor._spApplyStatus=editor._spRenderSystemCapabilities=()=>{};
  const settle=()=>new Promise(setImmediate);
  sandbox.apiGetFresh=url=>new Promise((resolve,reject)=>{
   assert.equal(url,'/api/screen-panel/state');
   pending.push({ok:value=>resolve({success:true,data:{value}}),fail:()=>reject(Error('offline'))});
  });
  try {
   editor._spStartStatePolling();
   const oldTick=state.stateTimer;
   sandbox.document.visibilityState='hidden'; oldTick();
   editor._spLoadVisibleHistories({cards:[{kind:'line',sourceRef:'hidden'}]});
   sandbox.document.visibilityState='visible';
   for (const prop of ['pointer','orderPointer']) { state[prop]={}; oldTick(); state[prop]=null; }
   assert.equal(pending.length,0);
   oldTick(); oldTick(); editor._spRefreshState(true); oldTick();
   assert.equal(pending.length,1);
   pending[0].ok(1); await settle();
   assert.deepEqual(messages,['success']); assert.deepEqual(paints,[true]);
   oldTick(); sandbox.document.visibilityState='hidden';
   pending[1].ok(2); await settle(); assert.equal(paints.length,1);
   sandbox.document.visibilityState='visible';
   editor._spRefreshState(true); pending[2].fail(); await settle();
   assert.deepEqual(messages,['success','error']); assert.equal(state.state.value,2);
   oldTick();
   const pages=[];
   const choices=editor._spLoadAllChoices(async (url,{page})=>{
    pages.push(page);return {data:{hasMore:true,items:[]}};
   });
   editor._spStopStatePolling(); await choices;
   assert.deepEqual(pages,[1]);
   editor._spStartStatePolling(); oldTick();
   assert.equal(pending.length,4);
   state.stateTimer();
   pending[3].ok(3); await settle();
   state.stateTimer(); assert.equal(pending.length,5);
   assert.equal(state.state.value,2);
   pending[4].ok(4); await settle();
   assert.equal(state.state.value,4); assert.deepEqual(paints,[true,true,true]);
  } finally {
   editor._spStopStatePolling();
   delete sandbox.apiGetFresh; delete sandbox.document.visibilityState;
  }
 }
 const leave = await checkLeave();
 async function checkLeave() {
  const pending=[], line={cards:[{kind:'line',sourceRef:'old'},{kind:'line',sourceRef:'expired'}]};
  let draws=0, surfaces=0, flushes=0;
  const before=JSON.stringify(m.config), undo=m.undo.length;
  app.currentPage='screen-panel'; m.loadId=7; m.loaded=true;
  fields['sp-preview-toggle']=box();
  sandbox.apiGet=(url,{sourceRef})=>new Promise((resolve,reject)=>{
   if (url!=='/api/periph-exec/history') throw Error(url);
   pending.push({sourceRef,resolve,reject});
  });
  app._spCurrentPage=()=>line;
  app._spRenderAll=()=>{ ++draws; app._spLoadVisibleHistories(line); };
  app._spRenderSurface=()=>{ ++surfaces; };
  const drag=()=>({moved:true,cleanup:h._spTrackPointer(()=>{},()=>{},()=>app._spCancelInteraction(),canvas)});
  lifecycle.show(); lifecycle.show();
  const single=timers.size===1;
  app._spLoadVisibleHistories({cards:line.cards.slice(0,1)});
  const old=m.histories.old;
  m.histories.expired={points:[],loadedAt:0};
  m.pointer=drag(); m.flushDraft=()=>{ ++flushes; };
  lifecycle.hide();
  const stopped=!m.pointer && !listeners.size && !timers.size && m.loadId===8;
  const silent=draws===0 && pending.length===1;
  pending[0].resolve({success:true,data:{points:[1]}});
  await new Promise(setImmediate);
  const stale=old===m.histories.old && surfaces===0;
  lifecycle.show();
  m.preview=true;
  lifecycle.pagehide({persisted:true});
  const preview=!m.preview && !timers.size && !draws && pending.length===1;
  lifecycle.pageshow({persisted:true});
  const returned=timers.size===1 && draws===1 && pending.length===3;
  m.pointer=drag(); app._spCancelInteraction();
  m.preview=true; app._spCancelInteraction();
  const samePage=draws===3 && !listeners.size && pending.length===3;
  lifecycle.hide();
  m.histories={};
  for (const request of pending.slice(1)) request.reject(Error('old device'));
  await new Promise(setImmediate);
  let reloads=0;
  m.loaded=false; app.loadScreenPanelPage=()=>{ ++reloads; };
  lifecycle.pageshow({persisted:false});
  lifecycle.pageshow({persisted:true});
  return {single,stopped,silent,stale,preview,returned,samePage,flushes,reloads,
   clean:!timers.size && !surfaces && !Object.keys(m.histories).length &&
    before===JSON.stringify(m.config) && undo===m.undo.length};
 }
 return {historyPaint,moves,leave,cancelled,nav,pageOrder,undoExact,redoOrder,noopHistory,cardOrder,cardUndoExact,canvasRejected,overflowRejected,error,
  disabled,restored,canDisableUnsupported,unsupported,wireTimeout:wire.settings.idleSleepSeconds,
  extraWireFields:Object.keys(wire.settings).filter(k=>/autoSleep|orderPointer/.test(k)),invalidTimeouts};
}
Promise.all([run(false),run(true)]).then(results=>console.log(JSON.stringify(results)));
"""


class ScreenEditorOrderSleepTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        result = subprocess.run(['node', '-e', PROBE], cwd=ROOT, text=True,
                                encoding='utf-8', capture_output=True, timeout=60)
        if result.returncode:
            raise AssertionError(result.stderr)
        cls.results = json.loads(result.stdout)

    def test_compact_navigation_touch_cancel_pin_limit_home_and_legacy_wire(self):
        for result in self.results:
            nav = result['nav']
            for field in ('gated', 'clean', 'rejected', 'omitted'):
                self.assertTrue(nav[field], field)
            self.assertEqual(1, nav['first'])
            self.assertIs(nav['moved']['compactNavigation'], True)
            self.assertEqual(['b', 'a', 'c', 'd', 'e'], nav['moved']['bottomNavPageIds'])
            self.assertEqual(nav['moved']['bottomNavPageIds'], nav['ordered'])
            self.assertEqual(['b', 'c', 'd', 'a', 'e'], nav['pinned'])
            self.assertEqual(['b', 'c', 'd', 'a'], nav['overflow'])
            self.assertEqual(['f', 'b', 'c', 'd'], nav['home'])

    def test_drag_writes_once_per_selected_card_and_preserves_last_valid_move(self):
        for result in self.results:
            self.assertEqual(4, len(result['moves']))
            for index, move in enumerate(result['moves']):
                grouped = index == 3
                expected = [1, int(grouped), 0]
                self.assertEqual({'grouped': grouped, 'first': expected, 'blocked': True,
                                  'writes': expected, 'moved': [40, 168 if grouped else 144, 272],
                                  'commits': 1, 'restored': [16, 144, 272], 'clean': True}, move)

    def test_visible_histories_update_independently_and_paint_once_per_frame(self):
        for result in self.results:
            self.assertEqual([False, True, True, True, True, True], result['historyPaint'])

    def test_leaving_cancels_without_redrawing_or_starting_history_loads(self):
        for result in self.results:
            self.assertEqual({'single': True, 'stopped': True, 'silent': True, 'stale': True,
                              'preview': True, 'returned': True, 'samePage': True, 'flushes': 3,
                              'reloads': 1, 'clean': True}, result['leave'])

    def test_cancelled_gestures_release_all_listeners_without_editing(self):
        for result in self.results:
            self.assertEqual({'counts': [0, 0, 0, 0], 'ignoredOtherPointer': True,
                              'inactive': True, 'unchanged': True}, result['cancelled'])

    def test_page_order_preserves_home_selection_and_navigation_membership(self):
        for result in self.results:
            self.assertEqual({'ids': ['c', 'a', 'b'], 'nav': ['c', 'a', 'b'],
                              'home': 'b', 'selected': 'b', 'undo': 1}, result['pageOrder'])

    def test_order_changes_are_undoable_and_noops_do_not_add_history(self):
        for result in self.results:
            self.assertTrue(result['undoExact'])
            self.assertEqual(['c', 'a', 'b'], result['redoOrder'])
            self.assertTrue(result['noopHistory'])

    def test_template_reorder_preserves_bindings_and_valid_geometry(self):
        for result in self.results:
            self.assertEqual({'moved': True, 'ids': ['b3', 'b1', 'b2'], 'valid': True,
                              'source': 'sensor.temperature', 'control': 'relay.6.1'}, result['cardOrder'])
            self.assertTrue(result['cardUndoExact'])

    def test_canvas_and_overflow_reordering_do_not_mutate_layout(self):
        for result in self.results:
            self.assertTrue(result['canvasRejected'])
            self.assertTrue(result['overflowRejected'])

    def test_auto_sleep_switch_maps_to_existing_zero_timeout_contract(self):
        for result in self.results:
            self.assertEqual({'value': 0, 'checked': False, 'delayDisabled': True}, result['disabled'])
            self.assertEqual(0, result['wireTimeout'])
            self.assertEqual([], result['extraWireFields'])

    def test_auto_sleep_restores_custom_delay_within_the_edit_session(self):
        for result in self.results:
            self.assertEqual({'value': 45, 'checked': True, 'custom': True}, result['restored'])

    def test_missing_wake_capability_allows_disable_but_prevents_enable(self):
        for result in self.results:
            self.assertTrue(result['canDisableUnsupported'])
            self.assertEqual({'value': 0, 'toggleDisabled': True, 'unchangedHistory': True}, result['unsupported'])

    def test_invalid_timeouts_are_rejected_before_saving(self):
        for result in self.results:
            self.assertTrue(all(result['invalidTimeouts']))


if __name__ == '__main__':
    unittest.main()
