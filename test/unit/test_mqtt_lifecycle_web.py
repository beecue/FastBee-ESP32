"""Prepared lifecycle feedback tests against the real Web module; never contacts a device."""
import subprocess
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PROBE = r'''
const fs=require('fs'),vm=require('vm'),assert=require('assert');
const mode=process.argv[2], requests=[];
const nodes={}, timers=new Map(), reads=[], paths=[];
let token=0;
const timer=(fn,ms)=>{timers.set(++token,{fn,ms});return token};
const clear=id=>timers.delete(id);
const tick=(ms)=>{
 const entry=[...timers].find(([,t])=>t.ms===ms);
 assert(entry,'missing timer for '+ms);
 clear(entry[0]);
 return entry[1].fn();
};
const result=nodes['mqtt-test-result']={style:{},textContent:''};
const button={disabled:false,textContent:''};
nodes['mqtt-enabled']={checked:false};
for(const id of ['badge','server','clientid','reconnects','reason']) {
 const e={textContent:'',title:'',className:'',removeAttribute:()=>{}};
 e.classList={add:()=>{},remove:()=>{},contains:name=>e.className.split(/\s+/).includes(name)};
 nodes['mqtt-status-'+id]=e;
}
const box={AppState:{},window:{isPageAbortError:()=>false},console,
 document:{getElementById:id=>nodes[id]||null,querySelector:()=>button},
 setTimeout:timer,clearTimeout:clear,setInterval:timer,clearInterval:clear,
 apiGetPressureAwareInterval:(id,ms)=>{assert.strictEqual(id,'mqttDeferred');assert.strictEqual(ms,2000);return 4700},
 apiGetSilent:path=>new Promise((resolve,reject)=>{paths.push('GET '+path);reads.push({resolve,reject})}),
 apiPostSilent:path=>new Promise((resolve,reject)=>{paths.push('POST '+path);requests.push({resolve,reject})})};
vm.runInNewContext(fs.readFileSync(process.argv[1],'utf8'),box);
const app=box.AppState,badge=nodes['mqtt-status-badge'],reason=nodes['mqtt-status-reason'];
app._mqttStatusRequestSeq=1;app._mqttLitePollStopped=false;
const base={enabled:true,initialized:true,connected:false,autoReconnect:true,networkConnected:true,
 lastErrorCode:0,lastErrorClass:'none',reconnectCount:0};
const unknown=()=>{assert.strictEqual(badge.textContent,'状态未确认');assert(!badge.className.includes('online'));};
const flush=async()=>{await Promise.resolve();await Promise.resolve();};
(async()=>{
 const reply=(i,data)=>reads[i].resolve({success:true,data});
 const start=()=>app._scheduleMqttDeferredStatusPoll(0,null,result);
 const staleLabels=()=>{
  badge.textContent='已连接';badge.className='mqtt-status-online';
  result.textContent='测试连接成功！';
 };
 if(mode==='refresh_memory'||mode==='refresh_late'||mode==='refresh_late_failure') {
  app.refreshMqttStatus();
  assert.strictEqual(reads.length,1);assert(button.disabled);
  assert.deepStrictEqual([...timers.values()],[]);
  const late=mode!=='refresh_memory';
  staleLabels();
  if(late){
   const prior=app._mqttStatusRequest;
   app.refreshMqttStatus();
   assert.strictEqual(reads.length,1); // Governor would deduplicate a second read now.
   if(mode==='refresh_late_failure')reads[0].reject({status:503,_handled:true});
   else reply(0,{...base,connected:true});
   await prior;
   assert.strictEqual(reads.length,2);assert(button.disabled);
   assert.strictEqual(app._mqttStatus,null);
  }
  const op=app._mqttStatusRequest;
  reply(+late,{...base,connected:true,testConnected:true,lifecycleBusy:true,
       disabledByMemory:!late,stoppedByMemory:late,statusReason:'切换中'});
  await op;
  const text=result.textContent;
  assert(text.includes(late?'自动重连':'重新启用'));assert(!button.disabled);
  assert.strictEqual(app._mqttStatus.protection,late?-14:-13);
  assert.strictEqual(app._mqttStatusRead,null);
  assert.strictEqual(result.textContent,text);assert.strictEqual(badge.textContent,'内存保护');
  assert.strictEqual(timers.size,0);assert.strictEqual(requests.length,0);
 } else if(mode==='deferred_last'||mode==='deferred_timeout'||mode==='deferred_business') {
  start();
  for(let i=0;i<15;i++) {
   staleLabels();
   assert.strictEqual(timers.size,1);
   const done=tick(4700);
   assert.strictEqual(timers.size,0);
   const active=app._loadMqttStatus();
   assert.strictEqual(active,app._mqttStatusRequest);
   assert.strictEqual(reads.length,i+1);
   if(i===0) reads[i].reject({status:503,_handled:true});
   else if(i===1) reads[i].reject(new SyntaxError('partial body'));
   else if(i===2) reply(i,{...base,connected:true,stateAvailable:false,testConnected:true});
   else if(i===3) reply(i,{...base,connected:true,testRestorePending:true,testConnected:true});
   else if(i===4) reply(i,{...base,connected:true,connectionTestOnly:true});
   else if(i===5) reply(i,{connected:true});
   else reply(i,{...base,connected:i===14&&mode==='deferred_business',
       testConnected:i===14&&mode==='deferred_last'});
   await done;
  }
  assert.deepStrictEqual(paths,Array(15).fill('GET /api/mqtt/status'));
  assert.strictEqual(timers.size,0);assert.strictEqual(app._mqttTest,null);
  assert.strictEqual(result.textContent,mode==='deferred_last'?'测试连接成功！':
    mode==='deferred_business'?'业务已连接':'异步连接超时，请检查配置或查看日志');
 } else if(mode==='new_test'||mode==='deferred_leave'||mode==='queued_leave') {
  start();const old=tick(4700);
  let current;
  if(mode!=='deferred_leave'){start();current=tick(4700);}
  if(mode!=='new_test')app._stopMqttStatusPolling();
  assert.strictEqual(reads.length,1);
  const before=[result.textContent,badge.textContent];
  reply(0,{...base,testConnected:true});await old;
  assert.deepStrictEqual([result.textContent,badge.textContent],before);
  if(mode==='new_test'){
   assert.strictEqual(reads.length,2);
   reply(1,{...base,testRestoreBlocked:true,testConnected:true,connected:true});
   await current;assert(result.textContent.includes('尚未确认恢复'));
  } else {
   await current;
   assert.strictEqual(reads.length,1);
   assert.deepStrictEqual([result.textContent,badge.textContent],before);
  }
  assert.strictEqual(app._mqttStatusRead,null);
  assert.strictEqual(requests.length,0);assert.strictEqual(timers.size,0);
 } else if(mode==='deferred_auth'||mode==='deferred_cancelled') {
  start();const current=tick(4700);
  if(mode==='deferred_auth')reads[0].reject({status:401,_handled:true});
  else reply(0,{...base,reconnectCancellationRequested:true,connected:true,testConnected:true});
  await current;
  assert(result.textContent.includes(mode==='deferred_auth'?'登录已过期':'手动重新连接'));
  assert.strictEqual(requests.length,0);assert.strictEqual(timers.size,0);
 } else if(mode==='worker_pending') {
  app._updateMqttStatusUI({...base,reconnectStopPending:true,reconnectCancellationRequested:true,connected:true});
  unknown();assert.strictEqual(requests.length,0);assert(reason.textContent.includes('等待后台任务退出'));
 } else if(mode==='worker_cancelled') {
  app._updateMqttStatusUI({...base,reconnectCancellationRequested:true,stopped:true});
  assert.strictEqual(requests.length,0);assert(!badge.className.includes('online'));
  assert(reason.textContent.includes('手动重新连接'));
 } else if(mode==='busy') {
  app._updateMqttStatusUI({...base,lifecycleBusy:true,statusReason:'切换中'});
  unknown();assert.strictEqual(requests.length,0);assert.strictEqual(reason.textContent,'切换中');
 } else if(mode==='unavailable_connected') {
  app._updateMqttStatusUI({...base,stateAvailable:false,connected:true,testConnected:true});
  unknown();assert.strictEqual(requests.length,0);assert.strictEqual(nodes['mqtt-status-reconnects'].textContent,'--');
 } else if(mode==='pending_timeout') {
  app._mqttConnectingStartTime=1;
  app._updateMqttStatusUI({...base,lifecyclePending:true,connecting:true});
  unknown();assert.strictEqual(app._mqttConnectingStartTime,0);assert.strictEqual(requests.length,0);
 } else if(mode==='memory') {
  app._updateMqttStatusUI({...base,lifecycleBusy:true,stoppedByMemory:true,lastErrorCode:-14});
  assert.strictEqual(badge.textContent,'内存保护');assert.strictEqual(requests.length,0);
 } else if(mode==='test_pending'||mode==='test_restore_blocked'||mode==='test_probe') {
  app._updateMqttStatusUI({...base,testConnected:true});
  assert.strictEqual(app._mqttStatus.tested,true);
  app._updateMqttStatusUI({...base,connected:true,testConnected:true,
   testRestorePending:mode==='test_pending',testRestoreBlocked:mode==='test_restore_blocked',
   connectionTestOnly:mode==='test_probe'});
  assert.strictEqual(requests.length,0);assert(!badge.className.includes('online'));
  assert.strictEqual(app._mqttStatus.tested,false);
  assert.strictEqual(app._mqttStatus.online,false);
  assert.strictEqual(badge.textContent,mode==='test_restore_blocked'?'配置恢复待处理':'测试已连接，待恢复');
 } else {
  if(mode==='pending_reply') {
   app._mqttLitePollStopped=true;app._startMqttStatusPolling();
   assert.strictEqual(app._mqttLitePollStopped,false);
  }
  app._updateMqttStatusUI(base);assert.strictEqual(requests.length,1);
  if(mode==='pending_reply'||mode==='busy_reply') {
   requests[0].resolve({success:mode==='pending_reply',data:{reconnecting:false,
    lifecyclePending:mode==='pending_reply',lifecycleBusy:mode==='busy_reply',statusReason:'等待在途操作'}});
   await flush();unknown();assert.strictEqual(reason.textContent,'等待在途操作');
  } else if(mode==='rejected_reply') {
   requests[0].resolve({success:false,data:{statusReason:'启动失败'}});
   await flush();assert.strictEqual(badge.textContent,'连接失败');assert.strictEqual(reason.textContent,'启动失败');
  } else if(mode==='stale_reply'||mode==='stale_failure'||mode==='page_left') {
   if(mode==='page_left')app._stopMqttStatusPolling();
   else app._mqttStatusRequestSeq++;
   app._mqttAutoReconnectTriggered=true;
   app._updateMqttStatusUI({...base,connected:true});
   const before=badge.textContent;
   if(mode==='stale_failure')requests[0].reject(new Error('old request'));
   else requests[0].resolve({success:false,data:{lifecycleBusy:true,statusReason:'old request'}});
   await flush();assert.strictEqual(badge.textContent,before);assert.strictEqual(before,'已连接');
  } else throw new Error(mode);
 }
})().catch(err=>{console.error(err);process.exitCode=1;});
'''


class MqttLifecycleWebTests(unittest.TestCase):
    def check(self, case):
        result = subprocess.run(['node', '-e', PROBE,
            str(ROOT/'web-src/modules/runtime/protocol/mqtt-config.js'), case],
            capture_output=True, text=True, timeout=15)
        self.assertEqual(result.returncode, 0, result.stdout+result.stderr)


for _case in ('refresh_memory', 'refresh_late', 'deferred_last', 'deferred_timeout',
              'deferred_business', 'deferred_leave', 'new_test', 'deferred_auth',
              'deferred_cancelled', 'test_pending', 'test_restore_blocked', 'test_probe',
              'busy', 'unavailable_connected', 'pending_timeout', 'memory', 'pending_reply',
              'busy_reply', 'rejected_reply', 'stale_reply', 'stale_failure', 'page_left',
              'worker_pending', 'worker_cancelled', 'refresh_late_failure', 'queued_leave'):
    setattr(MqttLifecycleWebTests, 'test_'+_case, lambda self, case=_case:self.check(case))

if __name__ == '__main__':
    unittest.main()
