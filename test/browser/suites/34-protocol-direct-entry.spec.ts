import { test, expect } from '@playwright/test';
import { test as offline } from '../fixtures/base.fixture';
import { enableOptionalUiFeatures } from '../fixtures/optional-features.fixture';
import { readFileSync } from 'node:fs';
import { resolve } from 'node:path';
const root=resolve(__dirname,'../../..');
const source=(file:string)=>readFileSync(resolve(root,file),'utf8');

test('direct protocol entry renders Modbus without loading peripherals or i18n', async ({page})=>{
 const errors:string[]=[];page.on('pageerror',error=>errors.push(error.message));
 await page.setContent(source('web-src/pages/protocol.html')+source('web-src/pages/fragments/protocol-modbus-rtu.html'));
 await page.evaluate(()=>{
  const w=window as any;
  w.escapeHtml=(s:any)=>String(s??'');
  w.Notification={error:(s:string)=>{w.__notification=s;}};
  w.AppState={applyDeveloperModeState(){},isDeveloperModeEnabled:()=>true,getDeveloperModeDisabledText:()=>'',
   showElement(){},hideElement(){},
   _setText(id:string,text:string){const el=document.getElementById(id);if(el)el.textContent=text;},
   _setCheckbox(id:string,v:boolean){const el=document.getElementById(id) as HTMLInputElement;if(el)el.checked=v;},
   _setValue(id:string,v:any){const el=document.getElementById(id) as HTMLInputElement;if(el)el.value=String(v);}};
  w.apiGet=w.apiGetFresh=async(path:string,params:any={})=>{
   if(path==='/api/peripherals')return {success:true,data:[{id:'rs485',name:'RS485 UART1',type:1,enabled:true}]};
   if(path==='/api/peripherals/')return {success:true,data:{pins:[18,17],params:{baudRate:9600}}};
   return {success:true,data:{}};
  };
 });
 for(const file of ['common','protocol-config','modbus-config'])await page.addScriptTag({content:source(`web-src/modules/runtime/protocol/${file}.js`)});
 await page.evaluate(()=>{
  const w=window as any,a=w.AppState;
  if(typeof w.t!=='undefined')throw new Error('Regression must start without global translator');
  a.refreshMasterStatus=()=>{};a._startMasterStatusRefresh=()=>{};
  a._fillProtocolForm('modbus-rtu',{modbusRtu:{enabled:true,peripheralId:'rs485',master:{
   tasks:Array.from({length:5},(_,i)=>({name:'Sensor '+i,enabled:true,slaveAddress:i+1,mappings:[{}]})),
   devices:[{name:'Relay',deviceType:'relay',enabled:true,slaveAddress:6}]}}});
 });
 await expect(page.locator('#all-devices-body tr')).toHaveCount(6);
 await expect(page.locator('#rtu-peripheral-id')).toHaveValue('rs485');
 await expect(page.locator('#rtu-role')).toHaveValue('master');
 await expect(page.locator('#rtu-role')).toBeDisabled();
 await expect(page.locator('#rtu-slave-gate')).toHaveText('固件未编入只读从站');
 await expect(page.locator('#all-devices-body')).toContainText('映射');
 await expect(page.locator('#all-devices-body tr').last()).toContainText('Relay');
 // The common module's lazy-control failure notification must be self-contained too.
 await page.evaluate(()=>{
  const w=window as any;
  w.ModuleLoader={loadModule(_name:string,done:()=>void){done();}};
  w.AppState._openModbusControlModal(0,null);
 });
 expect(await page.evaluate(()=>(window as any).__notification)).toBe('加载失败，请刷新重试');
 expect(errors).toEqual([]);
});

test('Modbus distinguishes missing, stopped, stale and zero samples across HTTP and SSE', async ({page})=>{
 await page.setViewportSize({width:360,height:740});
 await page.clock.install();
 await page.setContent(source('web-src/pages/fragments/protocol-modbus-rtu.html'));
 await page.addStyleTag({path:resolve(root,'web-src/css/main.css')});
 const badge=page.locator('#master-risk-badge'), rate=page.locator('#master-timeout-rate');
 const grid=page.locator('#master-data-grid'), total=page.locator('#master-stat-total');
 await expect(badge).toHaveText('加载中');
 await expect(rate).toHaveText('--');
 await page.evaluate(()=>{
  const w=window as any;
  w.escapeHtml=(s:any)=>String(s);
  w.AppState={
   _setText(id:string,value:any){document.getElementById(id)!.textContent=String(value);},
   connectSSE(){},onSSEEvent(_name:string,fn:any){w.pushStatus=fn;},offSSEEvent(){}
  };
  w.requests=[];
  w.apiGet=w.apiGetFresh=(path:string)=>new Promise((resolve,reject)=>w.requests.push({path,resolve,reject}));
  w.good={mode:'master',totalPolls:2,successPolls:2,failedPolls:0,timeoutPolls:0,
   health:{riskLevel:'low',enabledTaskCount:1,minPollInterval:5,timeoutRate:0},
   tasks:[{enabled:true,name:'房间温度',status:'pending'}]};
 });
 await page.addScriptTag({content:source('web-src/modules/runtime/protocol/protocol-config.js')});
 await page.evaluate(()=>{const w=window as any;w.AppState._startMasterStatusRefresh();});
 expect(await page.evaluate(()=>(window as any).requests.map((r:any)=>r.path))).toEqual(['/api/modbus/status?full=1']);
 await page.evaluate(()=>{const w=window as any;w.requests.shift().resolve({success:true,data:w.good});});
 await expect(badge).toHaveText('低');
 await expect(rate).toHaveText('0%');
 await expect(grid).toContainText('房间温度');
 await page.evaluate(()=>{
  const a=(window as any).AppState;
  a._stopMasterStatusRefresh();
  a._startMasterStatusRefresh();
 });
 await expect(badge).toHaveText('加载中');
 expect(await page.evaluate(()=>(window as any).requests.map((r:any)=>r.path))).toEqual(['/api/modbus/status?full=1']);
 // 首次请求中两个摘要倒退，或已显示有效快照后刷新中倒退，都必须撤销旧请求。
 for(const first of [true,false]){
  await page.evaluate(async initial=>{
   const w=window as any,a=w.AppState;
   const pending=initial?null:a.refreshMasterStatusFresh();
   const push=(n:number)=>w.pushStatus({data:JSON.stringify({
    totalPolls:n,successPolls:n,failedPolls:0,timeoutPolls:0
   })});
   if(initial)push(3);
   push(1);
   w.requests.shift().resolve({success:true,data:w.good});
   await pending;
  },first);
  await expect(badge).toHaveText('已过期');
  await expect(grid).toBeEmpty();
  await expect(rate).toHaveText('--');
  await expect(total).toHaveText('--');
  await page.evaluate(async()=>{
   const w=window as any,a=w.AppState;
   const fresh=a.refreshMasterStatusFresh();
   w.requests.shift().resolve({success:true,data:w.good});
   await fresh;
  });
  await expect(badge).toHaveText('低');
  await expect(rate).toHaveText('0%');
  await expect(total).toHaveText('2');
  await expect(grid).toContainText('房间温度');
 }
 await page.evaluate(()=>{
  const w=window as any;
  w.pushStatus({data:JSON.stringify({totalPolls:3,successPolls:3,failedPolls:0,timeoutPolls:0})});
 });
 await expect(total).toHaveText('3');
 await expect(badge).toHaveText('低');
 await expect(grid).toContainText('房间温度');
 await page.evaluate(async()=>{
  const w=window as any,a=w.AppState;
  const old=a.refreshMasterStatus(),latest=a.refreshMasterStatusFresh();
  w.requests.pop().reject({status:503});await latest;
  w.requests.pop().resolve({success:true,data:w.good});await old;
 });
 await expect(badge).toHaveText('获取失败');
 await expect(page.locator('#master-health-warnings')).toContainText('上次获取');
 await expect(grid).toBeEmpty();
 await expect(rate).toHaveText('--');
 await expect(total).toHaveText('--');
 await page.evaluate(()=>{
  const w=window as any;
  w.pushStatus({data:JSON.stringify({totalPolls:4,successPolls:4,failedPolls:0,timeoutPolls:0})});
 });
 await expect(badge).toHaveText('获取失败');
 await expect(grid).toBeEmpty();
 await expect(rate).toHaveText('--');
 await expect(total).toHaveText('--');
 await page.evaluate(()=>{const w=window as any;w.AppState._updateModbusStatusUI({...w.good,health:null});});
 await expect(badge).not.toHaveClass(/risk-low/);
 await page.evaluate(()=>{const w=window as any;w.AppState._updateModbusStatusUI({...w.good,health:{...w.good.health,timeoutRate:null}});});
 await expect(rate).toHaveText('--');
 await expect(badge).toHaveText('获取失败');
 await page.evaluate(()=>{const w=window as any;w.AppState._updateModbusStatusUI({...w.good,status:'stopped'});});
 await expect(badge).toHaveText('未运行');
 await page.evaluate(()=>{
  const a=(window as any).AppState;
  a._protocolConfig={modbusRtu:{enabled:false}};
  a._updateModbusStatusUI({status:'stopped'});
  a._protocolConfig=null;
 });
 await expect(badge).toHaveText('未启用');
 await page.evaluate(()=>{const w=window as any;w.AppState._updateModbusStatusUI({...w.good,totalPolls:0,successPolls:0});});
 await expect(badge).toHaveText('暂无样本');
 await expect(total).toHaveText('0');
 await expect(rate).toHaveText('--');
 await page.evaluate(()=>{const w=window as any;w.AppState._updateModbusStatusUI(w.good);});
 await page.clock.fastForward(31000);
 await expect(badge).toHaveText('已过期');
 await expect(grid).toBeEmpty();
 await page.evaluate(async()=>{
  const w=window as any,a=w.AppState;
  const recovery=a.refreshMasterStatusFresh();
  w.requests.pop().resolve({success:true,data:w.good});await recovery;
  const late=a.refreshMasterStatusFresh();a._stopMasterStatusRefresh();
  w.requests.pop().reject(new Error('offline'));await late;
  w.pushStatus({data:JSON.stringify({status:'stopped'})});
 });
 await expect(badge).toHaveText('低');
 await expect(total).toHaveText('2');
 await expect(grid).toContainText('房间温度');
 expect(await page.locator('#master-status-section').evaluate(el=>el.scrollWidth<=el.clientWidth+1)).toBe(true);
});

offline('published mobile UI reports a real zero and only reads back a queued action', async ({authPage: page})=>{
 expect(new URL(page.url()).hostname).toBe('127.0.0.2');
 await page.setViewportSize({width:360,height:740});
 await enableOptionalUiFeatures(page,['deviceControl','modbus','mqtt']);
 const receipt={operationId:42,executionBootId:911,queuedAt:380,peripheralConfigEpoch:3};
 const writes:any[]=[], reads:URL[]=[];
 await page.route('**/api/protocol/config*',route=>route.fulfill({json:{success:true,data:{
  mqtt:{enabled:false},modbusRtu:{enabled:true,mode:'master',master:{devices:[],tasks:[]}}
 }}}));
 await page.route('**/api/modbus/status*',route=>route.fulfill({json:{success:true,data:{
  mode:'master',totalPolls:2,successPolls:2,failedPolls:0,timeoutPolls:0,
  health:{riskLevel:'low',enabledTaskCount:1,minPollInterval:5,timeoutRate:0},tasks:[]
 }}}));
 await page.route('**/api/periph-exec/controls*',route=>route.fulfill({json:{success:true,
  data:{modbus:[{id:'poll',name:'读一次',actionType:18}]}
 }}));
 await page.route('**/api/periph-exec/run*',route=>{
  const req=route.request(), body=req.postData()||'';
  writes.push({method:req.method(),payload:body.startsWith('{')?JSON.parse(body):Object.fromEntries(new URLSearchParams(body))});
  return route.fulfill({json:{success:true,state:'queued',...receipt}});
 });
 await page.route('**/api/periph-exec/results*',route=>{
  const req=route.request();
  if(req.method()!=='GET') writes.push({method:req.method()});
  reads.push(new URL(req.url()));
  return route.fulfill({json:{success:true,data:[{...receipt,ruleId:'poll',state:reads.length===1?'queued':'success'}]}});
 });
 await page.evaluate(()=>(window as any).AppState.changePage('protocol'));
 await page.locator('#protocol-page [data-tab="modbus-rtu"]').click();
 await expect(page.locator('#master-risk-badge')).toHaveText('低');
 await expect(page.locator('#master-timeout-rate')).toHaveText('0%');
 expect(await page.locator('#master-status-section').evaluate(el=>el.scrollWidth<=el.clientWidth+1)).toBe(true);
 await page.evaluate(()=>(window as any).AppState.changePage('device-control'));
 await page.locator('#dc-content button[data-id="poll"]').click();
 await expect.poll(()=>reads.length).toBe(2);
 expect(writes).toHaveLength(1);
 expect(writes[0].method).toBe('POST');
 expect(writes[0].payload.id).toBe('poll');
 expect(String(writes[0].payload.includeBoot)).toBe('1');
 for(const url of reads) {
  expect(url.searchParams.get('operationId')).toBe('42');
  expect(url.searchParams.get('includeBoot')).toBe('1');
  expect(url.searchParams.get('limit')).toBe('1');
 }
 await expect(page.locator('#dc-content button[data-id="poll"]')).toBeEnabled();
 await expect(page.locator('#device-control-pending')).toBeEmpty();
});


for(const width of [360,1440])offline('published refresh and boot-bound manual query at '+width+'px', async ({authPage:page})=>{
 expect(new URL(page.url()).hostname).toBe('127.0.0.2');
 await page.setViewportSize({width,height:800});
 await enableOptionalUiFeatures(page,['deviceControl','modbus','mqtt']);
 const status:string[]=[],writes:any[]=[],reads:any[]=[];
 const receipt={operationId:73,executionBootId:921,queuedAt:128,peripheralConfigEpoch:1};
 await page.route('**/api/protocol/config*',route=>route.fulfill({json:{success:true,data:{
  mqtt:{enabled:false},modbusRtu:{enabled:true,mode:'master',master:{devices:[],tasks:[]}}
 }}}));
 await page.route('**/api/modbus/status*',route=>{
  status.push(route.request().method());
  return route.fulfill({json:{success:true,data:{
   mode:'master',totalPolls:2,successPolls:2,failedPolls:0,timeoutPolls:0,tasks:[],
   health:status.length===2?null:{riskLevel:'low',enabledTaskCount:1,minPollInterval:5,timeoutRate:0}
  }}});
 });
 await page.route('**/api/periph-exec/controls*',route=>route.fulfill({json:{success:true,
  data:{modbus:[{id:'poll',name:'读一次',actionType:18}]}
 }}));
 await page.route('**/api/periph-exec/run*',route=>{
  const req=route.request(),body=req.postData()||'';
  const data=body.startsWith('{')?JSON.parse(body):Object.fromEntries(new URLSearchParams(body));
  writes.push([req.method(),data.id,String(data.includeBoot)]);
  return route.fulfill({json:{success:true,state:'queued',...receipt}});
 });
 await page.route('**/api/periph-exec/results*',route=>{
  const req=route.request(),q=new URL(req.url()).searchParams;
  reads.push([req.method(),q.get('operationId'),q.get('includeBoot'),q.get('limit')]);
  const item={...receipt,ruleId:'poll',state:'success',durationMs:32};
  if(reads.length===1)item.operationId++;
  return route.fulfill({json:{success:true,data:reads.length===2?[]:[item]}});
 });
 await page.evaluate(()=>(window as any).AppState.changePage('protocol'));
 await page.locator('#protocol-page [data-tab="modbus-rtu"]').click();
 const badge=page.locator('#master-risk-badge'),rate=page.locator('#master-timeout-rate');
 const refresh=page.locator('#master-status-section').getByRole('button',{name:'刷新',exact:true});
 await expect(badge).toHaveText('低');
 await refresh.click();
 await expect(badge).toHaveText('获取失败');
 await expect(rate).toHaveText('--');
 await expect(page.locator('#master-stat-total')).toHaveText('--');
 await refresh.click();
 await expect(badge).toHaveText('低');
 await expect(rate).toHaveText('0%');
 expect(status).toEqual(['GET','GET','GET']);

 await page.evaluate(()=>(window as any).AppState.changePage('device-control'));
 await page.locator('#dc-content button[data-id="poll"]').click();
 const panel=page.locator('#device-control-pending');
 const button=panel.getByRole('button',{name:'查询本次结果'});
 await expect(panel).toContainText('poll · #73');
 await expect(panel).toContainText('未确认');
 await expect(panel).not.toContainText('执行完成');
 expect(reads).toHaveLength(1);
 await button.click();
 await expect.poll(()=>reads.length).toBe(2);
 await expect(button).toBeEnabled();
 await expect(panel).toContainText('未确认');
 await expect(panel).not.toContainText('执行完成');
 expect(await panel.evaluate(el=>el.scrollWidth<=el.clientWidth+1)).toBe(true);

 // 仅延迟第三个真实回环 GET 的交付。仍由正式按钮、请求治理器与观察函数处理。
 await page.evaluate(()=>{
  const w=window as any,get=w.apiGetFresh;
  w.apiGetFresh=async(...args:any[])=>{
   const result=await get(...args);
   if(args[0]==='/api/periph-exec/results'){
    await new Promise<void>(resolve=>{w.releaseQuery=resolve;});
   }
   return result;
  };
 });
 await button.evaluate((el:HTMLButtonElement)=>{el.click();el.click();});
 await expect(button).toBeDisabled();
 await expect.poll(()=>page.evaluate(()=>typeof (window as any).releaseQuery)).toBe('function');
 if(width===1440){
  await page.evaluate(()=>(window as any).AppState.changePage('protocol'));
  await expect(page.locator('#protocol-page')).toBeVisible();
 }
 await page.evaluate(async()=>{
  (window as any).releaseQuery();
  await new Promise<void>(resolve=>requestAnimationFrame(()=>resolve()));
 });
 if(width===360){
  await expect(panel).toContainText('不代表物理负载反馈');
  await expect(panel).toContainText('32 ms');
  await expect(button).toHaveCount(0);
 }else{
  await expect(page.locator('#device-control-pending > *')).toHaveCount(0);
  await expect(page.locator('body')).not.toContainText('不代表物理负载反馈');
 }
 expect(writes).toEqual([['POST','poll','1']]);
 expect(reads).toEqual(Array(3).fill(['GET','73','1','1']));
});

for (const en of [false, true]) test('Modbus read-only slave mounts once and preserves drafts ' +
 (en ? 'en persisted' : 'zh-CN switch'), async ({page}) => {
 const {selectSource} = require('../../../scripts/optional-device-features');
 const {catalogs, translateHtml, translateScript} = require('../../../scripts/web-locale');
 const html = 'web-src/pages/fragments/protocol-modbus-rtu.html';
 const js = 'web-src/modules/runtime/protocol/protocol-config.js';
 const caps = {modbusSlave:true, uartFrames:true};
 const markup = selectSource(source(html),caps), code = selectSource(source(js),caps);
 const dict = en ? catalogs() : null;
 const errors:string[] = [];
 page.on('pageerror', e => errors.push(e.message));
 await page.setViewportSize({width:360,height:740});
 await page.setContent(en ? translateHtml(markup,dict,html,'en') : markup);
 await page.addStyleTag({content:source('web-src/css/main.css')});
 await page.addScriptTag({content:source('web-src/js/state.js')});
 await page.addScriptTag({content:en ? translateScript(code,dict,js) : code});
 const panel = page.locator('#rtu-role-fields');
 expect(await panel.locator('*').count()).toBeLessThanOrEqual(4);
 const address = page.locator('#rtu-slave-address'), key = page.locator('#rtu-slave-source');
 await expect(address).toBeDisabled();
 await page.evaluate(persisted => {
  const w = window as any, a = w.AppState;
  a.setupGlobalEventDelegation();
  a._loadUartPeripherals = (id:string) => {
   const select = document.getElementById('rtu-peripheral-id') as HTMLSelectElement;
   select.replaceChildren(new Option(id,id));
  };
  a.onModbusModeChange = a._loadModbusDevices = a._onTransferTypeChange = a._startMasterStatusRefresh = () => {};
  w.Notification = {warning(){}, error(){}, success(){}};
  w.writes = [];
  w.apiPost = async (_url:string, data:any) => {w.writes.push(data);return {success:true};};
  w.apiGetFresh = async (url:string) => {
   if (url === '/api/protocol/config') return {success:true,data:{modbusRtu:{
    enabled:true, peripheralId:'rs485', dePin:-1, mode:'slave', slaveAddress:w.readAddress, slaveSourceRef:'sensor.temp'
   }}};
   if (url !== '/api/modbus/status?full=1') throw Error(url);
   return {success:true,data:{mode:'slave',slave:{
    readOnly:true,transport:'ready',address:7,sourceRef:'sensor.temp',quality:1,ageMs:2,value:0
   }}};
  };
  const modbusRtu = {enabled:true,peripheralId:'rs485',mode:persisted?'slave':'master',
   slaveCompiled:true,slaveAdmitted:true,slaveAddress:7,slaveSourceRef:'sensor.temp'};
  a._fillProtocolForm('modbus-rtu',{modbusRtu});
 },en);
 const role = page.getByLabel(en ? 'Device role' : '本机角色');
 const status = panel.locator('#rtu-slave-status');
 if (!en) {
  await expect(status).toHaveCount(0);
  await role.selectOption('slave');
 }
 await expect(role).toHaveValue('slave');
 await expect(address).toHaveAccessibleName(en ? 'Slave address (1–247)' : '本机站号（1 至 247）');
 await expect(key).toHaveAccessibleName(en ? 'Numeric data source key (sourceRef)' : '数值观察键 sourceRef');
 await expect(address).toHaveValue('7');
 await expect(key).toHaveValue('sensor.temp');
 await expect(panel.getByRole('status')).toHaveCount(2);
 await expect(panel.locator('#rtu-slave-gate')).toContainText(en ? 'Resource checks passed' : '功能已准入');
 await expect(panel.locator('.field-hint')).toHaveCount(2);
 await expect(page.locator('#master-config-section')).toBeHidden();
 await address.fill('248');
 await key.fill('draft');
 await role.selectOption('master');
 await expect(address).toBeDisabled();
 await expect(key).toBeHidden();
 await role.selectOption('slave');
 await expect(key).toHaveValue('draft');
 await expect(address).toHaveValue('248');
 await expect(status).toHaveCount(1);
 const save = (readAddress:number) => page.evaluate(n => {
  const w = window as any;
  w.readAddress = n;
  return w.AppState.saveProtocolConfig('modbus-rtu-form');
 },readAddress);
 expect(await save(7)).toBe(false);
 await address.fill('7');
 await key.fill('<img>');
 expect(await save(7)).toBe(false);
 expect(await page.evaluate(() => (window as any).writes.length)).toBe(0);
 await key.fill('sensor.temp');
 const refresh = panel.getByRole('button',{name:en ? 'Refresh slave status' : '刷新从站状态'});
 await refresh.click();
 await expect(status).toContainText(en ? 'Value 0' : '值 0');
 expect(await save(8)).toBe(false);
 expect(await save(7)).toBe(true);
 const writes = await page.evaluate(() => (window as any).writes);
 expect(writes).toHaveLength(2);
 expect(writes[1]).toMatchObject({modbusRtu_mode:'slave',modbusRtu_slaveAddress:'7',modbusRtu_slaveSourceRef:'sensor.temp'});
 expect(writes[1]).not.toHaveProperty('modbusRtu_master_tasks');
 expect(writes[1]).not.toHaveProperty('modbusRtu_master_devices');
 await page.evaluate(async () => {
  const w = window as any, a = w.AppState;
  w.apiGetFresh = () => new Promise(resolve => {w.finish=resolve;});
  const pending = a.refreshMasterStatusFresh();
  a._stopMasterStatusRefresh();
  w.finish({success:false});
  await pending;
 });
 await expect(status).toContainText(en ? 'Value 0' : '值 0');
 expect(errors).toEqual([]);
});
