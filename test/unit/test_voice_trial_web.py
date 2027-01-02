"""Offline exercise of the device pairing page and its real connector, with simulated HTTP."""
from pathlib import Path
import subprocess
import unittest


class VoiceTrialWebTest(unittest.TestCase):
    def test_hands_free_cannot_be_armed_by_legacy_http(self):
        route = (Path(__file__).resolve().parents[2] /
                 "src/network/handlers/FeatureRouteHandler.cpp").read_text(encoding="utf-8")
        start = route.index('if (command == "wakeHandsFree")')
        block = route[start:route.index('if (command == "wakeLearn")', start)]
        reject = block[block.index('if (enabled == "1")'):block.index('audio.setWakeHandsFree')]
        self.assertIn('sendError(request, 409', reject)
        self.assertIn('return;', reject)
        self.assertIn('audio.setWakeHandsFree(false)', block)
        self.assertEqual(route.count('audio.setWakeHandsFree('), 1)

    def test_voice_handoff(self):
        result = subprocess.run(["node", "-"], cwd=Path(__file__).resolve().parents[2],
                                input=SCRIPT, text=True, encoding="utf-8", timeout=15,
                                stdout=subprocess.PIPE, check=True)
        self.assertEqual(result.stdout, "done")


SCRIPT = r"""
const fs = require('fs'), vm = require('vm'), assert = require('node:assert/strict');
const {selectVoiceSource} = require('./scripts/web-voice-source');
const read = name => fs.readFileSync('web-src/' + name, 'utf8');
const html = 'pages/fragments/device-mcp.html', runtime = 'modules/runtime/device-mcp.js';
const connectorPath = 'modules/ai/ai-mcp-connector.js';
const fragment = read(html);
const selected = (path, enabled) => enabled === undefined ? read(path) :
    selectVoiceSource(path === html ? path : path.split('/').pop(), read(path), enabled);
const base = 'https://cloud.example:8443', challenge = '0f'.repeat(32);
const flush = () => new Promise(resolve => setImmediate(resolve));
const ok = data => ({success:true,data});
const grant = {authorized:true, expiresAt:Math.floor(Date.now()/1000)+60};
const reply = data => ({status:200,json:async()=>data});
const unbound = {bound:false,pending:false,failed:false};
const bound = {...unbound,bound:true};

async function page(options={}) {
    const elements = {}, timers = new Map(), events = new EventTarget(), local = [], cloud = [], writes = [];
    const fragment = selected(html, options.cachedVoice ? true : options.compiled);
    for (const [, id] of fragment.matchAll(/id="([^"]+)"/g)) {
        elements[id]={value:'',dataset:{},classList:{toggle(){}},addEventListener(type, fn){this[type]=fn;},focus(){}};
    }
    for (const [, id, attrs] of fragment.matchAll(/id="(ai-(?:voice|wake)-[^"]+)"([^>]*)>/g))
        for (const [, name, value] of attrs.matchAll(/data-(\w+)="([^"]+)"/g)) elements[id].dataset[name] = value;
    if (options.legacy) {
        delete elements['ai-voice-scope'];
        delete elements['ai-voice-read-status'];
    }
    const button = elements['ai-voice-trial'];
    const readStatus = elements['ai-voice-read-status'];
    const session = {cloudBase:base, deviceId:'demo', token:'test', tokenExpiresAt:Date.now()+300000,
        sessionExpiresAt:Date.now()+600000, selfService:options.selfService};
    let stored=options.noSession ? null : JSON.stringify(session);
    const app = {registerModule(name,methods){Object.assign(this,methods);},isDeveloperModeEnabled:()=>options.dev!==false};
    const context = {
        AppState:app, AbortController, URL, CustomEvent:Event, location:{origin:'http://device.test'},
        document:{getElementById:id=>elements[id],addEventListener(){},hidden:false},
        setTimeout(fn,ms){timers.set(ms,fn);return ms;}, clearTimeout:id=>timers.delete(id),
        setInterval(){return 1;},clearInterval(){},
        addEventListener:events.addEventListener.bind(events),removeEventListener:events.removeEventListener.bind(events),
        dispatchEvent:events.dispatchEvent.bind(events),
        sessionStorage:{getItem:()=>stored,setItem:(k,v)=>writes.push(stored=v),removeItem(){stored=null;}},
        FBConfirm:async data=>{options.prompt=data.message;return options.consent??true;},
        apiGet:async url=>ok(url==='/api/ai/config' ?
            {mcpConfigBridge:true,mcpBaseUrl:options.base||base,voiceChat:options.feature!==false,
                voiceBinding:options.binding===true} :
            {deviceId:'demo',chip:{macAddress:'00:00:00:00:00:01'}}),
        apiPost:async (path,body,timeout)=>{
            local.push({path,...body,timeout});
            if(body.command==='status') return options.status?.shift() || ok(unbound);
            if(body.command==='forget') return options.forget || ok(unbound);
            if(['wakeLearn','wakeClear','wakeHandsFree'].includes(body.command)) return options.wake;
            if(body.command==='prepare') return options.prepare||ok({challenge,origin:base});
            return {success:!options.openFailed};
        },
        apiPostJson:async path=>{local.push({path,command:'selfPair'});return {success:false};},
        fetch:async (url,init)=>{
            if(url.endsWith('/jobs/poll')) return new Promise(()=>{});
            if(url.endsWith('/heartbeat')) return options.heartbeat||reply({});
            cloud.push({url,...init});
            if(url.endsWith('/pair')) return reply({...session,connectorToken:'test'});
            return options.authorize||reply(grant);
        }
    };
    context.window=context;
    vm.createContext(context);
    for(const path of [connectorPath,runtime]) {
        vm.runInContext(selected(path, options.compiled),context);
    }
    await app.loadDeviceMcpConfig();
    await flush();
    return {app,button,readStatus,elements,local,cloud,writes,timers,commands:()=>local.map(x=>x.command),
        connector:context.FastBeeAiMcpConnector};
}

(async()=>{
    for (const path of [html, runtime]) {
        const name = path === html ? path : 'device-mcp.js';
        assert.doesNotMatch(selected(path, true), /mcp-voice:/);
        assert.doesNotMatch(selected(path, false), /ai-wake|ai-voice-(?:trial|bind|refresh|forget|scope)|\/api\/features\/voice/);
        for (const enabled of [true, false]) {
            assert.throws(() => selectVoiceSource(name, read(path).replace('mcp-voice:start', 'missing'), enabled), /markers/);
            assert.throws(() => selectVoiceSource(name, read(path).repeat(2), enabled), /markers/);
        }
    }
    assert.doesNotMatch(selected(html, false), /ai-voice-|ai-wake/);
    assert.doesNotMatch(selected(runtime, false), /pairEnterprise|voiceOrigin|renderVoice|\.pair\(/);
    assert.equal(selected(connectorPath, true), read(connectorPath));
    assert.throws(() => selectVoiceSource('ai-mcp-connector.js',
        read(connectorPath).replace('async function startVoiceTrial', 'async function changed'), false), /functions/);
    const full = await page({compiled:true,selfService:true});
    assert.equal(full.elements['ai-voice-enterprise'].hidden,false);
    // The page can still have the old voice-enabled HTML following an upgrade.
    const off = await page({compiled:false,selfService:true,binding:true,cachedVoice:true});
    assert.deepEqual(Object.keys(off.connector), Object.keys(full.connector));
    assert.equal(off.elements['ai-voice-panel'].hidden,true);
    assert.equal(off.elements['ai-voice-enterprise'].hidden,true);
    assert.equal(off.elements['ai-voice-switch'].disabled,true);
    assert.equal(off.elements['ai-voice-pair'].disabled,true);
    off.elements['ai-voice-code'].value='private-code';
    off.elements['ai-voice-license'].value='private-license';
    assert.equal(off.elements['ai-voice-switch'].click,undefined);
    assert.equal(off.elements['ai-voice-pair'].click,undefined);
    assert.equal(off.elements['ai-voice-credentials'].open,false);
    assert.equal(off.connector.status().selfService,true);
    off.readStatus.checked=true;
    off.app.cancelDeviceVoiceTrial();
    assert.equal(off.readStatus.checked,false);
    assert.equal(off.elements['ai-voice-code'].value,'');
    assert.equal(off.elements['ai-voice-license'].value,'');
    assert.doesNotMatch(JSON.stringify(off.writes),/private-(code|license)/);
    const ordinary = await page({compiled:false,binding:true});
    assert.equal(ordinary.elements['ai-voice-panel'],undefined);
    assert.deepEqual(Object.keys(ordinary.app),Object.keys(full.app));
    assert.equal(ordinary.connector.canStartVoiceTrial(base),false);
    assert.equal(await ordinary.connector.startVoiceTrial(base,true,true),false);
    assert.equal(await ordinary.connector.bindVoice(base,true),false);
    ordinary.connector.cancelVoiceTrial();
    assert.deepEqual([...off.commands(),...ordinary.commands()],[]);
    assert.deepEqual([...off.cloud,...ordinary.cloud],[]);
    ordinary.elements['ai-mcp-disconnect'].click();
    assert.equal(ordinary.connector.status().paired,false);
    assert.equal((await ordinary.connector.pair(base,'once')).error,'INVALID_ARGUMENT');
    const pendingPair=ordinary.connector.pair(base,'once','private-license');
    ordinary.app.cancelDeviceVoiceTrial();
    assert.equal((await pendingPair).ok,false);
    await flush();
    assert.equal(ordinary.connector.status().paired,false);
    assert.ok(!ordinary.cloud.some(x=>x.url.endsWith('/pair')));
    assert.ok((await ordinary.connector.pair(base,'once','private-license')).ok);
    assert.equal(ordinary.connector.status().paired,true);
    assert.doesNotMatch(JSON.stringify(ordinary.writes),/private-license/);
    assert.deepEqual((await page({compiled:false,noSession:true})).commands(),['selfPair']);
    for(const opts of [{feature:false},{selfService:true},{base:'http://cloud.example'},
        {base:base+'/path'},{base:'https://elsewhere.example'},{heartbeat:{status:403,json:async()=>({})}}]){
        const p=await page(opts);
        assert.ok(p.button.hidden && p.button.disabled);
        assert.ok(p.elements['ai-voice-scope'].hidden && p.readStatus.disabled && !p.readStatus.checked);
        await p.button.click();
        assert.deepEqual(p.local,[]);
        if(opts.feature===false) assert.ok(p.elements['ai-voice-enterprise'].hidden);
    }
    const legacy = await page({legacy:true});
    await legacy.button.click();
    assert.equal(JSON.parse(legacy.cloud[0].body).readStatus,false);
    const opts={consent:false}, p=await page(opts);
    assert.equal(p.button.hidden,false);
    assert.equal(p.readStatus.checked,false);
    assert.equal(p.readStatus.disabled,false);
    assert.equal(p.elements['ai-voice-scope'].hidden,false);
    p.readStatus.checked=true;
    await p.button.click();
    assert.match(opts.prompt,/按住说话.*上传/);
    assert.match(opts.prompt,/本机最近有效的 MQTT 连接状态和可用内存/);
    assert.equal(p.readStatus.checked,false);
    assert.deepEqual(p.local,[]);
    opts.consent=true;
    await Promise.all([p.button.click(),p.button.click()]);
    assert.deepEqual(p.commands(),['prepare','open']);
    assert.ok(p.local.every(x=>x.path==='/api/features/voice' && x.timeout>0));
    assert.equal(p.local[1].challenge,challenge);
    assert.equal(p.cloud.length,1);
    const auth=p.cloud[0];
    assert.equal(auth.url,base+'/connector/v1/voice/authorize');
    assert.equal(auth.headers.Authorization,'Bearer test');
    assert.equal(auth.redirect,'error');
    assert.deepEqual(JSON.parse(auth.body),{challenge,consent:true,readStatus:false});
    assert.match(opts.prompt,/本次不授权读取设备状态/);
    assert.deepEqual(p.writes,[]);
    assert.match(p.elements['ai-voice-status'].textContent,/已提交云端核验/);
    p.app.unloadDeviceMcpConfig();
    assert.deepEqual(p.commands(),['prepare','open']);

    const optIn={}, scoped=await page(optIn);
    scoped.readStatus.checked=true;
    const handoff=scoped.button.click();
    assert.ok(scoped.readStatus.disabled && !scoped.readStatus.checked);
    await handoff;
    assert.match(optIn.prompt,/本次试用仅允许查询.*MQTT.*可用内存.*不允许控制设备/);
    assert.deepEqual(JSON.parse(scoped.cloud[0].body),{challenge,consent:true,readStatus:true});
    assert.deepEqual(scoped.writes,[]);
    await scoped.button.click();
    assert.equal(JSON.parse(scoped.cloud[1].body).readStatus,false);
    scoped.readStatus.checked=true;
    scoped.app.cancelDeviceVoiceTrial();
    assert.equal(scoped.readStatus.checked,false);

    let confirm;
    const delayedConsent=new Promise(resolve=>{confirm=resolve;});
    const disconnected=await page({consent:delayedConsent});
    disconnected.readStatus.checked=true;
    const attempt=disconnected.button.click();
    disconnected.elements['ai-mcp-disconnect'].click();
    confirm(true);
    await attempt;
    assert.deepEqual(disconnected.commands(),[]);
    assert.ok(disconnected.readStatus.disabled && !disconnected.readStatus.checked);

    for(const opts of [{prepare:ok({challenge,origin:'https://wrong.example'})},
        {authorize:reply({authorized:false})},{authorize:reply({...grant,expiresAt:1})},{openFailed:true}]){
        const f=await page(opts);
        f.readStatus.checked=true;
        await f.button.click();
        assert.equal(f.readStatus.checked,false);
        assert.deepEqual(f.commands(),opts.openFailed?['prepare','open','cancel']:['prepare','cancel']);
        assert.equal(f.local.at(-1).challenge,challenge);
        if(opts.prepare) assert.equal(f.cloud.length,0);
    }
    const malformed=await page({prepare:ok({origin:base,challenge:challenge.toUpperCase()})});
    await malformed.button.click();
    assert.equal(malformed.cloud.length,0);
    for(const stage of ['prepare','authorize','timeout']){
        let complete;
        const delayed=new Promise(resolve=>{complete=resolve;});
        const late=await page(stage==='prepare'?{prepare:delayed}:{authorize:delayed});
        const run=late.button.click();
        await flush();
        if(stage==='prepare') late.app.unloadDeviceMcpConfig();
        if(stage==='authorize') late.connector.revoke();
        if(stage==='timeout') late.timers.get(16000)();
        await run;
        complete(stage==='prepare'?ok({challenge,origin:base}):reply(grant));
        await flush();
        assert.deepEqual(late.commands(),['prepare','cancel']);
    }

    const e=await page({selfService:true});
    assert.equal(e.elements['ai-voice-enterprise'].hidden,false);
    e.elements['ai-mcp-disconnect'].click();
    e.elements['ai-voice-code'].value='once-only';
    e.elements['ai-voice-license'].value='demo-license';
    await e.elements['ai-voice-pair'].click();
    await flush();
    const pairing=e.cloud.find(x=>x.url===base+'/connector/v1/pair');
    assert.equal(JSON.parse(pairing.body).device.authorizationCode,'demo-license');
    assert.equal(e.elements['ai-voice-license'].value,'');
    assert.equal(e.elements['ai-voice-code'].value,'');
    assert.doesNotMatch(JSON.stringify(e.writes),/once-only|demo-license/);
    assert.equal(e.button.hidden,false);

    const bindOptions={binding:true,consent:false,authorize:reply({...grant,persistent:true}),
        status:[ok(unbound),ok({...unbound,pending:true}),ok(bound)]};
    const b=await page(bindOptions);
    const bind=b.elements['ai-voice-bind'], forget=b.elements['ai-voice-forget'];
    assert.equal(bind.hidden,false);
    await bind.click();
    assert.match(bindOptions.prompt,/上传.*额度.*解除.*撤销/);
    assert.ok(bindOptions.prompt.includes(base));
    assert.deepEqual(b.commands(),['status']);
    bindOptions.consent=true;
    b.readStatus.checked=true;
    await Promise.all([bind.click(),bind.click()]);
    assert.deepEqual(b.commands(),['status','prepare','open','status']);
    assert.equal(b.local[1].persistent,'true');
    assert.equal(b.local[2].persistent,'true');
    assert.equal(b.local[2].challenge,challenge);
    assert.deepEqual(JSON.parse(b.cloud[0].body),{challenge,consent:true,persistent:true,readStatus:false});
    assert.ok(bind.hidden && b.button.hidden && forget.hidden && !b.readStatus.checked);
    assert.match(b.elements['ai-voice-binding'].textContent,/核验/);
    b.timers.get(1500)();
    await flush();
    assert.match(b.elements['ai-voice-binding'].textContent,/已绑定/);
    assert.equal(forget.hidden,false);
    bindOptions.consent=false;
    await forget.click();
    assert.match(bindOptions.prompt,/云端授权/);
    assert.equal(b.commands().at(-1),'status');
    bindOptions.consent=true;
    await forget.click();
    assert.equal(b.commands().at(-1),'forget');
    assert.equal(b.cloud.length,1);
    assert.ok(forget.hidden && !bind.hidden);
    assert.deepEqual(b.writes,[]);

    const downgrade=await page({binding:true});
    await downgrade.elements['ai-voice-bind'].click();
    assert.deepEqual(downgrade.commands(),['status','prepare','cancel']);
    const self=await page({binding:true,selfService:true});
    assert.ok(self.elements['ai-voice-bind'].hidden);
    await self.elements['ai-voice-bind'].click();
    assert.deepEqual(self.commands(),['status']);
    assert.equal(self.elements['ai-voice-switch'].hidden,false);
    assert.equal(self.connector.status().paired,true);
    self.elements['ai-voice-switch'].click();
    assert.equal(self.connector.status().paired,false);
    assert.equal(self.elements['ai-voice-credentials'].open,true);
    assert.ok(self.elements['ai-voice-switch'].hidden);
    assert.deepEqual(self.commands(),['status']);
    for (const response of [ok(bound),ok({...bound,failed:true}),ok({bound:false}),{success:false}]) {
        const standalone=await page({binding:true,noSession:true,feature:false,status:[response]});
        assert.deepEqual(standalone.commands(),['status']);
        assert.deepEqual(standalone.cloud,[]);
        assert.equal(standalone.elements['ai-voice-forget'].hidden,!response.data?.bound);
        assert.ok(standalone.button.hidden && standalone.elements['ai-voice-bind'].hidden);
    }
    // A failed turn can leave the binding intact. Only a transport failure
    // implies a network hint. Never copy unknown peer text into the status.
    for (const reason of ['NETWORK','AUDIO_NO_MEMORY','AUDIO_RX','VOICE_SUBMIT','untrusted',undefined]) {
        const speech = reason ? {reason} : undefined;
        const linked = await page({binding:true,noSession:true,status:[ok({...bound,failed:true,speech}),ok(bound)]});
        const status = linked.elements['ai-voice-binding'];
        assert.match(status.textContent,/本机已绑定。上次对话失败/);
        assert.equal(status.textContent.includes('请联网'),reason === 'NETWORK');
        assert.doesNotMatch(status.textContent,/untrusted|AUDIO_|VOICE_/);
        assert.ok(!linked.elements['ai-voice-forget'].hidden && linked.elements['ai-voice-bind'].hidden);
        await linked.elements['ai-voice-refresh'].click();
        assert.match(status.textContent,/本机已绑定.*按住说话/);
        assert.doesNotMatch(status.textContent,/失败|请联网/);
        assert.deepEqual(linked.commands(),['status','status']);
        assert.deepEqual(linked.cloud,[]);
    }
    const interrupted=await page({binding:true,status:[ok({...unbound,pending:true})]});
    interrupted.app.cancelDeviceVoiceTrial();
    assert.ok(!interrupted.timers.has(1500));
    const failed=await page({binding:true,status:[ok(bound)],forget:{success:false}});
    await failed.elements['ai-voice-forget'].click();
    assert.match(failed.elements['ai-voice-binding'].textContent,/未知/);
    assert.ok(failed.elements['ai-voice-bind'].hidden);
    assert.deepEqual(failed.commands(),['status','forget']);

    // Local wake enrolment shares the voice status request and never needs an online session.
    assert.ok(failed.elements['ai-wake'].hidden && b.elements['ai-wake'].hidden);
    for (const text of ['180 秒','本地录放','三次','授权','不识别文字','各页面和息屏','自动切到语音页','按住说话','不会自动上传'])
        assert.ok(fragment.includes(text));
    const status = (state='off', fields={}) => ok({...bound,wake:{
        word:'小蜜蜂',state,count:0,enabled:false,remainingMs:0,...fields
    }});
    const settings = {binding:true,noSession:true,status:[status()],consent:false};
    const handsOptions={binding:true,noSession:true,consent:false,
        status:[status('listening',{enabled:true,count:3,handsFree:false})]};
    const hands=await page(handsOptions), toggle=hands.elements['ai-wake-handsfree'];
    assert.ok(toggle.hidden);
    await toggle.click();
    assert.deepEqual(hands.commands(),['status']);
    assert.match(fragment,/按住确认键 2 秒/);
    const active = await page({binding:true,noSession:true,
        status:[status('listening',{enabled:true,count:3,handsFree:true})],
        wake:status('listening',{enabled:true,count:3,handsFree:true})});
    const revoke = active.elements['ai-wake-handsfree'];
    assert.equal(revoke.textContent,'关闭免提');
    assert.ok(!revoke.hidden && !revoke.disabled);
    await Promise.all([revoke.click(),revoke.click()]);
    assert.deepEqual(active.commands(),['status','wakeHandsFree']);
    assert.equal(active.local.at(-1).enabled,'0');
    assert.ok(revoke.hidden);
    assert.match(active.elements['ai-voice-binding'].textContent,/刷新状态/);
    const locked = await page({...settings,dev:false,status:[status()]});
    assert.ok(locked.elements['ai-wake'].hidden);
    await locked.elements['ai-wake-clear'].click();
    assert.deepEqual(locked.commands(),['status']);
    const w = await page(settings);
    assert.ok(w.elements['ai-wake-handsfree'].hidden);
    const panel = w.elements['ai-wake'], input = w.elements['ai-wake-word'], message = w.elements['ai-wake-state'];
    const learn = w.elements['ai-wake-learn'], clear = w.elements['ai-wake-clear'], refresh = w.elements['ai-voice-refresh'];
    assert.ok(!panel.hidden && !panel.disabled && !learn.disabled);
    assert.equal(input.value,'小蜜蜂');
    assert.match(message.textContent,/未监听/);
    for (const invalid of ['蜜蜂','小蜜蜂!','abc','小 蜜蜂','一二三四五六七']) {
        input.value=invalid;
        await learn.click();
        assert.match(message.textContent,/3～6/);
    }
    assert.equal(settings.prompt,undefined);
    const word = input.value = '你好小蜜蜂呀';
    await learn.click();
    assert.match(settings.prompt,/声学特征仅保存在设备/);
    assert.deepEqual(w.commands(),['status']);
    settings.consent=true;
    settings.wake=status('learning',{word,remainingMs:179999});
    await Promise.all([learn.click(),learn.click()]);
    assert.deepEqual(w.commands(),['status','wakeLearn']);
    assert.equal(w.local.at(-1).word,word);
    assert.match(message.textContent,/录入中.*0\/3.*180 秒/);
    for (const [state, description] of Object.entries({
        retry:'重录',failed:'失败',ready:'暂停监听',listening:'本机监听',awake:'已唤醒'
    })) {
        const enabled = ['ready','listening','awake'].includes(state);
        settings.status.push(status(state,{word,count:enabled ? 3 : 1,enabled}));
        await refresh.click();
        assert.equal(w.commands().at(-1),'status');
        assert.ok(message.textContent.includes(description));
        assert.equal(message.textContent.includes('已启用'),enabled);
    }
    const n=w.local.length;
    settings.consent=false;
    await clear.click();
    assert.equal(w.local.length,n);
    settings.consent=true;
    settings.wake={success:false};
    await clear.click();
    assert.equal(w.commands().at(-1),'wakeClear');
    assert.ok(!('word' in w.local.at(-1)));
    assert.match(w.elements['ai-voice-binding'].textContent,/刷新状态/);
    assert.ok(panel.hidden && !refresh.disabled);
    await clear.click();
    assert.equal(w.local.length,n+1);
    settings.status.push(status('off',{count:4}),status('ready',{word,enabled:true,count:3}));
    await refresh.click();
    assert.ok(panel.hidden);
    await refresh.click();
    assert.ok(!panel.hidden && !panel.disabled);
    settings.wake=status();
    await clear.click();
    assert.equal(w.commands().at(-1),'wakeClear');
    assert.equal(input.value,'小蜜蜂');
    assert.match(message.textContent,/未监听/);
    assert.deepEqual(w.cloud,[]);
    assert.deepEqual(w.writes,[]);
    const before=w.local.length;
    let accept;
    settings.consent=new Promise(resolve=>{accept=resolve;});
    const waiting=learn.click();
    w.app.unloadDeviceMcpConfig();
    accept(true);
    await waiting;
    assert.equal(w.local.length,before);
    const paused=await page({...settings,feature:false,status:[status('ready',{word,enabled:true,count:3})]});
    assert.ok(!paused.elements['ai-wake'].hidden && paused.elements['ai-wake-learn'].disabled);
    await paused.elements['ai-wake-clear'].click();
    assert.deepEqual(paused.commands(),['status','wakeClear']);
    let complete;
    const lateOpts={binding:true,noSession:true,status:[status()],wake:new Promise(resolve=>{complete=resolve;})};
    const lateWake=await page(lateOpts);
    const pending=lateWake.elements['ai-wake-learn'].click();
    await flush();
    lateWake.app.unloadDeviceMcpConfig();
    complete(status('learning'));
    await pending;
    assert.ok(lateWake.elements['ai-wake'].hidden);
    assert.match(lateWake.elements['ai-wake-state'].textContent,/未监听/);
    process.stdout.write('done');
})().catch(err=>{console.error(err);process.exitCode=1;});
"""
