"""Offline collection and voice drafts. No devices or writes."""
from pathlib import Path
import shutil
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = r'''
const assert = require('assert/strict'), fs = require('fs'), vm = require('vm');
const els = new Map();
const el = id => { if (!els.has(id)) els.set(id, {value:'',checked:false,disabled:false,textContent:'',
    dataset:{},classList:{toggle(){}},previousElementSibling:{},parentElement:{classList:{toggle(){}},insertAdjacentHTML(){}},
    querySelector(s){return s.startsWith('option')?null:el(s);},appendChild(){},addEventListener(e,fn){this[e]=fn;},
    replaceChildren(){this.value='';this.replaced=true;}}); return els.get(id); };
const flags=['enabled','report','record-history','panel-control'];
const controls=['name',...flags].map(key=>el('periph-exec-'+key));
el('periph-exec-form').querySelectorAll=selector=>{
    assert.equal(selector,'input,select,textarea');return controls;
};
let pageGeneration=2;
const app = {_peEditorDataReady:true,_peVoiceDraftAvailable:true,guardDeveloperModeAction:()=>true,_peEditLoadSeq:1,
    _getPeriphExecPageGeneration:()=>pageGeneration,
    _isPeriphExecEditLoadActive:(seq,page)=>seq===app._peEditLoadSeq&&page===pageGeneration};
const voice={id:4294967295,above:true,value:23,enable:false,name:'客厅灯',remainingMs:300000};
let reply=voice, now=0, requests=0, reason, httpError, success=true;
const timers=new Set(), calls=[];
function schedule(fn,delay){ const timer={due:now+delay,fn}; timers.add(timer);return timer; }
function advance(ms){
    now+=ms;
    for(const timer of timers)if(timer.due<=now){timers.delete(timer);timer.fn();}
}
async function apiPost(path,body){
    calls.push([path,JSON.stringify(body)]);
    requests++;
    if(httpError)throw {status:httpError,message:'unexpected server details'};
    return {success,data:{draft:reply,reason}};
}
vm.runInNewContext(fs.readFileSync('web-src/modules/runtime/periph-exec-templates.js','utf8'),
    {AppState:app,document:{getElementById:el,createElement:()=>({})},apiPost,performance:{now:()=>now},
        setTimeout:schedule,clearTimeout:timer=>timers.delete(timer)});
app._pePeripherals = [{id:'rtc',name:'RTC',type:50,enabled:true},{id:'sensor',type:38,enabled:true,params:{driverName:'SHT31'}},{id:'relay',type:12}];
app._peTypeCatalog = [{value:50,implemented:true,featureActive:true},{value:38,implemented:true,featureActive:true,
    driverDescriptors:[{name:'SHT31',compiled:true,featureActive:true,minIntervalMs:10000,channels:[{name:'temperature',unit:'C',mode:0},{name:'mode2',unit:'V',mode:2}]}]}];
const rtc = {kind:'rtc-read',target:'rtc',interval:'60',channel:'',property:''};
const sensor = {kind:'configured-sensor',target:'sensor',interval:'60',channel:'temperature',property:'roomTemp'};
const modbus = {kind:'configured-modbus',target:'0',interval:'60',channel:'',property:'',reviewed:true};
app._masterTasks = [{name:'Meter',enabled:true,slaveAddress:1,functionCode:3,startAddress:0,quantity:2,mappings:[{sensorId:'meterVoltage',regOffset:0,unit:'V'}]}];
app._peTemplateModbusConfig = {enabled:true,transferType:0,master:{tasks:app._masterTasks}};
const build = input => app._buildPeriphExecTemplateDraft(input);
function fill(input) { for (const [key,value] of Object.entries(input)) { if(key==='reviewed') el('pe-template-modbus-reviewed').checked=value; else el('pe-template-'+key).value=value; } }
const selected={kind:'voice',target:'relay',channel:'sensor_temperature',level:'0'};
function voiceEditor(){
    app._pePeripherals[2].enabled=true;
    app._peSensorSources=[{id:selected.channel,periphId:'sensor',unit:'℃'}];
    app._resetPeriphExecTemplateWizard(true);
    fill({kind:'voice'});
    el('pe-template-wizard').change({target:el('pe-template-kind')});
    return el('pe-template-read').click();
}
function consent(checked){
    const target=el('pe-template-confirm');target.checked=checked;
    el('pe-template-wizard').change({target});
}
function previewVoice(){
    fill(selected);el('pe-template-review').click();assert(app._peTemplatePreview);
    consent(true);assert.equal(el('pe-template-apply').disabled,false);
}
function assertUnchanged(){
    assert.equal(app._peTemplatePreview,null);
    assert.equal(el('pe-template-confirm').checked,false);
    assert.equal(el('pe-template-apply').disabled,true);
    for(const key of ['actions','triggers'])assert.equal(el('periph-exec-'+key).replaced,undefined);
}
const tests = {
    async voiceApply(){
        await voiceEditor();assert.equal(requests,1);assert(el('pe-template-intent').textContent.includes('关闭客厅灯'));
        for(const key of ['target','level','channel']) assert.equal(el('pe-template-'+key).value,'');
        let trigger,action;app._createPeriphExecTriggerElement=t=>trigger=t;app._createPeriphExecActionElement=a=>action=a;
        for(const key of flags)el('periph-exec-'+key).checked=true;
        previewVoice();assert.equal(action,undefined);
        await app.applyPeriphExecTemplate();assert.equal(requests,2);
        assert.deepEqual({...trigger},{triggerType:4,eventId:'ds:sensor_temperature',operatorType:2,compareValue:'23'});
        assert.deepEqual({...action},{actionType:0,targetPeriphId:'relay',actionValue:'',useReceivedValue:false});
        for(const key of flags)assert.equal(el('periph-exec-'+key).checked,false);
        assert.equal(timers.size,0);assert.throws(()=>build(selected));
    },
    async voiceSources(){
        reply={...voice,above:false,value:0,enable:true,name:'温'.repeat(12)};
        await voiceEditor();const d=build({...selected,level:'1'});
        assert.equal(d.triggers[0].operatorType,3);assert.equal(d.triggers[0].compareValue,'0');
        assert.equal(d.actions[0].actionType,1);assert(Buffer.byteLength(d.name)<=48);assert(d.name.endsWith(reply.name));
        for(const delta of [{target:''},{target:'sensor'},{channel:''},{level:''},{level:'30'}])assert.throws(()=>build({...selected,...delta}));
        app._pePeripherals[2].passive=true;assert.throws(()=>build(selected));app._pePeripherals[2].passive=false;
        app._pePeripherals[1].enabled=false;assert.throws(()=>build(selected));app._pePeripherals[1].enabled=true;
        app._peSensorSources[0].unit='F';assert.throws(()=>build(selected));app._peSensorSources[0].unit='C';
        app._peSensorSources[0].ruleEnabled=false;assert.throws(()=>build(selected));app._peSensorSources[0].ruleEnabled=true;
        app._pePeripherals.push({id:selected.channel,type:1,enabled:true});assert.throws(()=>build(selected));app._pePeripherals.pop();
        app._peDataSources=[{id:selected.channel}];assert.throws(()=>build(selected));
    },
    async voiceStale(){
        await voiceEditor();previewVoice();reply={...voice,id:2};await app.applyPeriphExecTemplate();
        assert.equal(el('periph-exec-actions').replaced,undefined);assert.equal(app._peTemplatePreview,null);
        await el('pe-template-read').click();previewVoice();now=300000;await app.applyPeriphExecTemplate();
        assert.equal(el('periph-exec-actions').replaced,undefined);assert.equal(app._peTemplatePreview,null);
    },
    async voiceInvalid(){
        await voiceEditor();
        for(const delta of [null,{id:0},{id:4294967296},{above:0},{value:100},{value:'5'},{name:'温'.repeat(13)},{name:'<script>'},{enable:'true'},{remainingMs:0},{remainingMs:300001},{remainingMs:1.5}]){
            reply=delta&&{...voice,...delta};await el('pe-template-read').click();assert.throws(()=>build(selected));
        }
    },
    async voiceNavigation(){
        const pending=voiceEditor();app._peEditLoadSeq++;app._resetPeriphExecTemplateWizard(false);
        await pending;assert.throws(()=>build(selected));assert.equal(requests,1);
        el('periph-exec-original-id').value='old';await el('pe-template-read').click();assert.equal(requests,1);
        el('periph-exec-original-id').value='';app._peVoiceDraftAvailable=false;
        await el('pe-template-read').click();assert.equal(requests,1);
        app._peVoiceDraftAvailable=true;app.guardDeveloperModeAction=()=>false;await el('pe-template-read').click();assert.equal(requests,1);
    },
    async voiceUnavailable(){
        reply=null;
        for (const [code,hint] of [['disabled','启用'],['unbound','绑定'],['missing','过期']]){
            reason=code;await voiceEditor();assert(el('pe-template-intent').textContent.includes(hint));
            assert.throws(()=>build(selected));
        }
        for (const [status,hint] of [[401,'权限'],[403,'权限'],[400,'支持'],[404,'支持'],[409,'启用'],[503,'重试']]){
            httpError=status;await el('pe-template-read').click();
            assert(el('pe-template-intent').textContent.includes(hint));
            assert.equal(el('pe-template-read').disabled,false);
        }
    },
    async voiceRecheck(){
        await voiceEditor();previewVoice();
        const pending=app.applyPeriphExecTemplate();
        app._invalidatePeriphExecTemplatePreview();
        fill({...selected,level:'1'});app.previewPeriphExecTemplate();el('pe-template-confirm').checked=true;
        await pending;assert.equal(el('periph-exec-actions').replaced,undefined);
        previewVoice();const expired=app.applyPeriphExecTemplate();now=300000;
        await expired;assert.equal(el('periph-exec-actions').replaced,undefined);assert.throws(()=>build(selected));
        await voiceEditor();previewVoice();const revoked=app.applyPeriphExecTemplate();
        app.guardDeveloperModeAction=()=>false;
        await revoked;assert.equal(el('periph-exec-actions').replaced,undefined);assert.throws(()=>build(selected));
    },
    async voiceExpiry(){
        reply={...voice,remainingMs:120};
        const late=voiceEditor();advance(120);await late;
        assert.throws(()=>build(selected));assert.equal(timers.size,0);
        const read=el('pe-template-read').click();advance(50);await read;
        previewVoice();advance(69);assert(app._peTemplatePreview);
        const pending=el('pe-template-apply').click();
        advance(1);assertUnchanged();await pending;
        assertUnchanged();assert.equal(timers.size,0);assert.throws(()=>build(selected));
        assert.match(el('pe-template-intent').textContent,/已过期/);
        assert.equal(el('pe-template-read').disabled,false);
        await voiceEditor();advance(90);await el('pe-template-read').click();
        assert.equal(timers.size,1);advance(30);previewVoice();
        app._resetPeriphExecTemplateWizard(false);assert.equal(timers.size,0);
    },
    async voiceCrossPage(){
        await voiceEditor();previewVoice();
        const pending=el('pe-template-apply').click();
        pageGeneration++;
        el('pe-template-intent').textContent='新页面';
        await pending;assert.equal(el('pe-template-intent').textContent,'新页面');
        assert.equal(el('periph-exec-actions').replaced,undefined);
        app._resetPeriphExecTemplateWizard(false);assert.equal(timers.size,0);
        httpError=503;const old=voiceEditor();
        fill({kind:'rtc-read'});el('pe-template-wizard').change({target:el('pe-template-kind')});
        httpError=null;reply={...voice,name:'新草案'};
        fill({kind:'voice'});el('pe-template-wizard').change({target:el('pe-template-kind')});
        const current=el('pe-template-read').click();
        await Promise.all([old,current]);assert.match(el('pe-template-intent').textContent,/新草案/);
        previewVoice();assert.equal(timers.size,1);
    },
    async voiceReadbackFailures(){
        for(const delta of [{above:false},{value:24},{enable:true},{name:'其他灯'},{http:401},{http:503},{failed:true}]){
            reply=voice;httpError=null;success=true;await voiceEditor();previewVoice();
            reply={...voice,...delta};httpError=delta.http;success=!delta.failed;
            await el('pe-template-apply').click();assertUnchanged();assert.throws(()=>build(selected));
            assert.equal(timers.size,0);assert.equal(el('pe-template-read').disabled,false);
            const hint=el('pe-template-intent').textContent;
            assert.doesNotMatch(hint,/unexpected server details/);
            assert.match(hint,delta.http===401?/权限/:delta.http===503?/重试/:/重新确认/);
        }
    },
    async voiceFormEdits(){
        await voiceEditor();
        const name=el('periph-exec-name'), enabled=el('periph-exec-enabled');
        for(const edit of [()=>name.value='手动输入',()=>enabled.checked=true,
            ()=>controls.push({type:'text',value:'手动添加的动作'})]){
            previewVoice();const pending=el('pe-template-apply').click();
            edit();const expected=JSON.stringify(controls);
            await pending;assertUnchanged();assert.equal(JSON.stringify(controls),expected);
            assert.match(el('pe-template-preview').textContent,/重新预览/);
        }
        previewVoice();const pending=el('pe-template-apply').click();
        consent(false);consent(true);await el('pe-template-apply').click();await pending;
        assert.equal(requests,5);assert.equal(name.value,'手动输入');
        assert.equal(el('periph-exec-actions').replaced,undefined);
    },
    async voiceEditingGuards(){
        for(const change of [()=>app._peSavePending=true,()=>app._pePeripherals[2].featureActive=false,
            ()=>app._peSensorSources[0].ruleEnabled=false]){
            await voiceEditor();previewVoice();const pending=el('pe-template-apply').click();
            change();await pending;assertUnchanged();
            app._peSavePending=false;app._pePeripherals[2].featureActive=true;
        }
    },
    modbus(){const d=build(modbus),a=d.actions[0];assert.equal(d.enabled,false);assert.equal(a.actionType,18);assert.equal(a.targetPeriphId,'');assert.equal(a.useReceivedValue,false);assert.deepEqual(JSON.parse(a.actionValue),{poll:[0]});},
    modbusConsent(){for(const reviewed of [false,undefined,1,'true'])assert.throws(()=>build({...modbus,reviewed}));},
    modbusIndex(){for(const target of ['', '-1','01','1','0.1','modbus:0','0e0','9'.repeat(30)])assert.throws(()=>build({...modbus,target}));},
    modbusProtocol(){for(const value of [false,0,undefined]){app._peTemplateModbusConfig.enabled=value;assert.throws(()=>build(modbus));}app._peTemplateModbusConfig.enabled=true;for(const value of [1,'0',undefined]){app._peTemplateModbusConfig.transferType=value;assert.throws(()=>build(modbus));}app._peTemplateModbusConfig.transferType=0;app._peTemplateModbusConfig.degraded=true;assert.throws(()=>build(modbus));},
    modbusTask(){const t=app._masterTasks[0];for(const fc of [0,1,2,5,6,15,16,23,'3',true]){t.functionCode=fc;assert.throws(()=>build(modbus));}t.functionCode=4;assert.equal(build(modbus).actions[0].actionType,18);for(const value of [false,0,undefined]){t.enabled=value;assert.throws(()=>build(modbus));}},
    modbusRange(){const t=app._masterTasks[0];for(const [key,bad] of Object.entries({slaveAddress:[0,248,1.5,'1',true],startAddress:[-1,65536,0.5,'0'],quantity:[0,65,1.5,'1']})){const original=t[key];for(const value of bad){t[key]=value;assert.throws(()=>build(modbus));}t[key]=original;}t.startAddress=65535;assert.throws(()=>build(modbus));t.quantity=1;assert.equal(build(modbus).actions[0].actionType,18);},
    modbusMappings(){const t=app._masterTasks[0];for(const mappings of [null,[],[{}],[{sensorId:'v'}],[{sensorId:'1bad',regOffset:0}],[{sensorId:'v',regOffset:-1}],[{sensorId:'v',regOffset:2}],[{sensorId:'v',regOffset:'0'}]]){t.mappings=mappings;assert.throws(()=>build(modbus));}},
    modbusStale(){fill(modbus);app.previewPeriphExecTemplate();assert(app._peTemplatePreview);el('pe-template-confirm').checked=true;app._masterTasks[0].slaveAddress=2;app.applyPeriphExecTemplate();assert.equal(app._peTemplatePreview,null);assert.equal(el('periph-exec-actions').replaced,undefined);},
    modbusApply(){fill(modbus);app.previewPeriphExecTemplate();el('pe-template-confirm').checked=true;let actions=[];app._createPeriphExecTriggerElement=()=>{};app._createPeriphExecActionElement=d=>actions.push(d);app.applyPeriphExecTemplate();assert.equal(actions.length,1);assert.deepEqual(JSON.parse(actions[0].actionValue),{poll:[0]});assert.equal(el('periph-exec-enabled').checked,false);},
    rtc(){const d=build(rtc);assert.equal(d.enabled,false);assert.equal(d.actions[0].actionType,36);assert.equal(d.actions[0].actionValue,'');assert.equal(d.actions[0].useReceivedValue,false);assert.equal(d.recordHistory,false);assert.equal(d.allowPanelControl,false);assert.equal(d.reportAfterExec,true);},
    sensor(){const d=build(sensor),v=JSON.parse(d.actions[0].actionValue);assert.equal(d.actions[0].actionType,19);assert.equal(v.channelField,'temperature');assert.equal(v.dataField,'roomTemp');assert.equal(v.periphId,'sensor');assert.equal(v.scaleFactor,1);assert.equal(v.offset,0);assert.equal(v.unit,'C');assert.equal(d.enabled,false);},
    interval(){for(const n of ['',0,-1,'x',1.5,4,86401,Infinity])assert.throws(()=>build({...rtc,interval:n}));for(const n of [5,86400])assert.equal(build({...rtc,interval:n}).triggers[0].intervalSec,n);assert.throws(()=>build({...sensor,interval:9}));},
    fields(){for(const s of ['', '1temp','a.b','<img>','a'.repeat(64)])assert.throws(()=>build({...sensor,property:s}));for(const s of ['_x','a'.repeat(63)])assert.equal(JSON.parse(build({...sensor,property:s}).actions[0].actionValue).dataField,s);},
    targets(){for(const target of ['', 'gone','relay','modbus:0','sensor'])assert.throws(()=>build({...rtc,target}));assert.throws(()=>build({...sensor,target:'rtc'}));},
    channels(){assert.throws(()=>build({...sensor,channel:''}));assert.throws(()=>build({...sensor,channel:'mode2'}));app._pePeripherals[1].params.mode=1;assert.equal(JSON.parse(build({...sensor,channel:'mode2'}).actions[0].actionValue).channelField,'mode2');},
    disabled(){app._pePeripherals[0].enabled=false;assert.throws(()=>build(rtc));app._pePeripherals[0].enabled=true;app._peTypeCatalog[0].featureActive=false;assert.throws(()=>build(rtc));},
    capability(){app._peTypeCatalog=[];assert.throws(()=>build(rtc));assert.throws(()=>build(sensor));},
    driver(){app._peTypeCatalog[1].driverDescriptors[0].compiled=false;assert.throws(()=>build(sensor));},
    loading(){app._peEditorDataReady=false;assert.throws(()=>build(rtc));},
    existing(){el('periph-exec-original-id').value='saved-rule';assert.throws(()=>build(rtc));},
    unknown(){for(const kind of ['','rtc-set','output','__proto__'])assert.throws(()=>build({...rtc,kind}));},
    preview(){fill(rtc);app.previewPeriphExecTemplate();assert(app._peTemplatePreview);assert.equal(el('periph-exec-name').value,'');assert.equal(el('pe-template-apply').disabled,true);assert(el('pe-template-preview').textContent.includes('MQTT'));},
    apply(){fill(sensor);app.previewPeriphExecTemplate();el('pe-template-confirm').checked=true;let actions=[],triggers=[];app._createPeriphExecTriggerElement=d=>triggers.push(d);app._createPeriphExecActionElement=d=>actions.push(d);app.applyPeriphExecTemplate();assert.equal(actions.length,1);assert.equal(actions[0].actionType,19);assert.equal(triggers[0].intervalSec,60);assert.equal(el('periph-exec-enabled').checked,false);assert.equal(app._peTemplatePreview,null);assert.equal(el('periph-exec-report').checked,true);},
    consent(){fill(rtc);app.previewPeriphExecTemplate();app.applyPeriphExecTemplate();assert.equal(el('periph-exec-triggers').replaced,undefined);},
    stale(){fill(rtc);app.previewPeriphExecTemplate();el('pe-template-confirm').checked=true;el('pe-template-interval').value='100';app.applyPeriphExecTemplate();assert.equal(el('periph-exec-triggers').replaced,undefined);assert.equal(app._peTemplatePreview,null);},
    staleCapability(){fill(rtc);app.previewPeriphExecTemplate();el('pe-template-confirm').checked=true;app._pePeripherals=[];app.applyPeriphExecTemplate();assert.equal(el('periph-exec-triggers').replaced,undefined);assert.equal(app._peTemplatePreview,null);},
    permission(){fill(rtc);app.previewPeriphExecTemplate();el('pe-template-confirm').checked=true;app.guardDeveloperModeAction=()=>false;app.applyPeriphExecTemplate();assert.equal(el('periph-exec-triggers').replaced,undefined);},
    saving(){fill(rtc);app.previewPeriphExecTemplate();el('pe-template-confirm').checked=true;app._peSavePending=true;app.applyPeriphExecTemplate();assert.equal(el('periph-exec-triggers').replaced,undefined);},
    utf8(){for(const name of ['很长的多字节名称'.repeat(8),'a'.repeat(100),'🌡️'.repeat(30)]){app._pePeripherals[0].name=name;assert(Buffer.byteLength(build(rtc).name,'utf8')<=48);}app._pePeripherals[0].id='温'.repeat(14);assert.throws(()=>build({...rtc,target:app._pePeripherals[0].id}));}
};
Promise.resolve(tests[process.argv[1]]()).then(()=>{
    // Assert outside the production catch block, including rejected requests.
    for(const call of calls)assert.deepEqual(call,['/api/features/voice','{"command":"draft"}']);
}).catch(error=>{console.error(error);process.exitCode=1;});
'''

class PeriphExecTemplateTests(unittest.TestCase):
    def run_case(self, case):
        node = shutil.which('node')
        if not node:
            self.skipTest('Node.js required')
        result = subprocess.run([node, '-e', SCRIPT, case], cwd=ROOT, capture_output=True, text=True, timeout=20)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

for _case in ('voiceApply','voiceSources','voiceStale','voiceInvalid','voiceNavigation','voiceUnavailable','voiceRecheck',
              'voiceExpiry','voiceCrossPage','voiceReadbackFailures','voiceFormEdits','voiceEditingGuards',
              'modbus','modbusConsent','modbusIndex','modbusProtocol','modbusTask','modbusRange','modbusMappings','modbusStale','modbusApply',
              'rtc','sensor','interval','fields','targets','channels','disabled','capability','driver','loading','existing',
              'unknown','preview','apply','consent','stale','staleCapability','permission','saving','utf8'):
    setattr(PeriphExecTemplateTests, 'test_' + _case, lambda self, case=_case: self.run_case(case))

if __name__ == '__main__':
    unittest.main()
