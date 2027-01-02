import {test} from 'node:test';
import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {createRequire} from 'node:module';
const {chromium} = createRequire(new URL('../browser/package.json',import.meta.url))('@playwright/test');
const source = readFileSync(new URL('../../web-src/modules/runtime/jc-monitor.js', import.meta.url),'utf8');

test('JC viewer only consumes fresh, complete frames of the same grant', async t=>{
    const browser = await chromium.launch();
    t.after(()=>browser.close());
    const page = await browser.newPage({viewport:{width:360,height:680},serviceWorkers:'block'});
    page.setDefaultTimeout(4000);
    const seen = [], errors = [];
    page.on('pageerror',e=>errors.push(e.message));
    const frame = Buffer.alloc(320*180*2);
    frame.writeUInt16LE(0xf800,0);
    frame.writeUInt16LE(0x07e0,2);
    const replies = [[202,'7'],[200,'7',frame],[200,'8',frame],[200,'9',frame.subarray(2)],
        [409,''],[202,'10'],[202,'10'],[202,'10'],[200,'4294967296',frame],[200,'11',frame]];
    let continueStream;
    const checkedFirstFrame = new Promise(resolve=>{continueStream=resolve;});
    await page.route('**/*', async route=>{
        const req = route.request(), path = new URL(req.url()).pathname;
        if (path === '/') return route.fulfill({contentType:'text/html',body:'<!DOCTYPE html><body></body>'});
        seen.push([path,req.method(),req.headers()['x-fastbee-view'],req.postData()]);
        if (seen.length === 3) await checkedFirstFrame;
        const [status,grant,body] = replies.shift() || [500,''];
        return route.fulfill({status,headers:{'X-FastBee-View':grant},body});
    });
    await page.goto('http://localhost/');
    await page.addStyleTag({content:'.fb-btn{display:inline-flex}'});
    await page.evaluate(()=>{
        window.AppState={registerModule:(_,methods)=>Object.assign(window.AppState,methods)};
        window.model={};
    });
    await page.addScriptTag({content:source});
    await page.evaluate(()=>AppState.openJcMonitor(document.body,model));
    assert.deepEqual(seen,[]);
    const view = page.getByRole('button',{name:'查看画面'}), canvas = page.locator('canvas');
    await view.click();
    await canvas.waitFor();
    assert.equal(await view.isVisible(),false);
    await page.evaluate(()=>document.querySelector('dialog button').click());
    assert.deepEqual(await canvas.evaluate(el=>[...el.getContext('2d').getImageData(0,0,2,1).data]),
        [255,0,0,255,0,255,0,255]);
    continueStream();
    for (const count of [3,4,5,8,9]) {
        if (count !== 3) await view.click();
        await view.waitFor();
        assert.equal(seen.length,count);
        assert.equal(await canvas.isVisible(),false);
        assert.equal(await canvas.evaluate(el=>el.getContext('2d').getImageData(0,0,1,1).data[3]),0);
    }
    await view.click();
    await canvas.waitFor();
    await page.evaluate(()=>window.dispatchEvent(new Event('pagehide')));
    await page.locator('dialog').waitFor({state:'detached'});
    await page.waitForTimeout(650);
    assert.deepEqual(seen,['start','7','7','start','start','start','10','10','start','start']
        .map(id=>['/api/screen-panel/monitor','POST',id,null]));
    assert.deepEqual(errors,[]);
});

test('JC dialog isolates editor shortcuts and drops held requests on close or session loss', async t=>{
    const browser = await chromium.launch();
    t.after(()=>browser.close());
    const page = await browser.newPage({serviceWorkers:'block'});
    page.setDefaultTimeout(4000);
    const errors = [];
    page.on('pageerror',e=>errors.push(e.message));
    await page.setContent('<input id="login"><main id="app-container"></main>');
    await page.evaluate(()=>{
        window.AppState={registerModule:(_,methods)=>Object.assign(window.AppState,methods)};
        window.model={};
        const root=document.querySelector('main');
        window.launch=()=>AppState.openJcMonitor(root,model);
        window.edits=0;
        root.addEventListener('keydown',e=>{
            if (e.key==='Delete'||(e.ctrlKey && ['z','v'].includes(e.key))) ++window.edits;
        });
        window.views=[];
        window.fetch=(_,options)=>{
            const view=options.headers['X-FastBee-View'];
            window.views.push(view);
            if (view==='start') return Promise.resolve(new Response(new Uint8Array(115200),{
                headers:{'X-FastBee-View':'4294967295'}
            }));
            // Hold the second request. Deliver a late 401 even if already aborted.
            window.held=options.signal;
            return new Promise(resolve=>{window.expire=()=>resolve(new Response(null,{status:401}));});
        };
    });
    await page.addScriptTag({content:source});
    const view=page.getByRole('button',{name:'查看画面'});
    await page.evaluate(()=>launch());
    for (const key of ['Delete','Control+z','Control+v']) await view.press(key);
    assert.equal(await page.evaluate(()=>edits),0);
    for (const action of ['escape','stop','background','logout','401']) {
        await page.evaluate(()=>{ window.held=null; launch(); });
        assert.equal(await page.locator('dialog').count(),1);
        await view.click();
        await page.waitForFunction(()=>window.held && !held.aborted);
        await page.evaluate(()=>{
            window.oldCanvas=document.querySelector('canvas');
            window.alpha=()=>oldCanvas.getContext('2d').getImageData(0,0,1,1).data[3];
        });
        assert.equal(await page.evaluate(()=>alpha()),255);
        if (action==='escape') await page.getByRole('button',{name:'关闭'}).press('Escape');
        if (action==='stop') await page.evaluate(()=>model.stopJcMonitor());
        if (action==='background') await page.evaluate(()=>document.dispatchEvent(new Event('visibilitychange')));
        if (action==='401') await page.evaluate(()=>expire());
        if (action==='logout') await page.evaluate(()=>document.querySelector('main').classList.add('fb-hidden'));
        await page.locator('dialog').waitFor({state:'detached'});
        await page.locator('#login').focus();
        assert.deepEqual(await page.evaluate(()=>[held.aborted,model.stopJcMonitor,alpha(),document.activeElement.id]),
            [true,null,0,'login']);
        if (action!=='401') {
            if (action==='logout') {
                await page.evaluate(()=>launch());
                assert.equal(await page.locator('dialog').count(),0);
                await page.evaluate(()=>document.querySelector('main').classList.remove('fb-hidden'));
            }
            await page.evaluate(()=>{ launch(); expire(); });
            await view.waitFor();
            assert.equal(await page.evaluate(()=>typeof model.stopJcMonitor),'function');
        }
    }
    await page.waitForTimeout(650);
    assert.deepEqual(await page.evaluate(()=>views),Array(5).fill(['start','4294967295']).flat());
    assert.deepEqual(errors,[]);
});
