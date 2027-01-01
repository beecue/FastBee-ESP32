import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { createRequire } from 'node:module';
import { screenPackage } from '../../scripts/export-screen-editor.mjs';

const {chromium} = createRequire(new URL('../browser/package.json',import.meta.url))('@playwright/test');
const fixture = JSON.parse(readFileSync(new URL('../fixtures/screen/ai-design-v1.json',import.meta.url)));
async function openEditorPage(t, html, viewport, hasTouch = false) {
    const assets = screenPackage();
    const browser = await chromium.launch();
    t.after(()=>browser.close());
    const page = await browser.newPage({viewport,hasTouch,reducedMotion:'reduce',serviceWorkers:'block'});
    const errors = [], requests = [];
    page.on('pageerror',e=>errors.push(e.stack));
    await page.route('**/*',route=>{
        const url = new URL(route.request().url());
        const file = url.pathname.slice(1);
        if(url.origin!=='http://localhost') {requests.push(url.origin);return route.abort();}
        if(file==='') return route.fulfill({contentType:'text/html',body:html});
        if(!Object.hasOwn(assets,file)) {requests.push(file);return route.abort();}
        return route.fulfill({contentType:'text/javascript',body:assets[file]});
    });
    await page.goto('http://localhost/');
    return {page, errors, requests};
}

test('touch palette cancel, drop, undo and voice template do not access the device', async t => {
    const {page,errors,requests} = await openEditorPage(t, '<div id="host"></div>', {width:1366,height:950}, true);
    page.setDefaultTimeout(4000);
    const before = await page.evaluate(async f=>{
        const {mountScreen} = await import('/embedded.mjs');
        f.capabilities.voiceChatCompiled = true;
        f.capabilities.systemActions = ['sleep'];
        f.existing.pages[0].cards = [];
        window.panel = mountScreen(document.querySelector('#host'), {
            mode:'edit',config:f.existing,capabilities:f.capabilities,choices:f.choices,displays:[f.display]
        });
        return panel.snapshot();
    }, fixture);
    const cdp = await page.context().newCDPSession(page);
    const touch = (type, ...touchPoints) => cdp.send('Input.dispatchTouchEvent',{type,touchPoints});
    const snapshot = () => page.evaluate(()=>panel.snapshot());
    const icon = page.locator('[data-sp-add="data"] .sp-icon');
    const canvas = page.locator('#sp-editor-canvas');
    for (const cancel of [true,false]) {
        await icon.scrollIntoViewIfNeeded();
        const r = await icon.boundingBox();
        const x = r.x + r.width/2, y = r.y + r.height/2;
        await touch('touchStart',{x,y});
        await touch('touchMove',{x:x+28,y});
        await page.locator('.sp-drag-label').waitFor();
        const box = await canvas.boundingBox();
        await touch('touchMove',{x:box.x+box.width/2,y:box.y+box.height/2});
        await touch(cancel ? 'touchCancel' : 'touchEnd');
        await page.locator('.sp-drag-label').waitFor({state:'detached'});
        if (cancel) assert.deepEqual(await snapshot(),before);
    }
    const cards = (await snapshot()).pages[0].cards;
    assert.equal(cards.length,1);
    assert.ok(cards[0].rect.w > 0 && cards[0].rect.x > 0);
    await page.locator('#sp-undo').click();
    assert.deepEqual(await snapshot(),before);
    await page.locator('[data-sp-add="clock"]').dragTo(canvas,{targetPosition:{x:80,y:80}});
    assert.equal((await snapshot()).pages[0].cards.length,1);
    await page.locator('#sp-undo').click();
    assert.deepEqual(await snapshot(),before);
    assert.equal(await page.locator('#sp-voice-page').evaluate(el=>el.hidden),false);
    await page.locator('#sp-page-preset').selectOption('voice-chat');
    page.once('dialog', dialog=>dialog.accept('AI 语音'));
    await page.locator('#sp-page-add').click();
    const voice = (await snapshot()).pages.at(-1);
    assert.equal(voice.cards[0].systemActionId,'voice-chat');
    assert.ok(voice.cards[0].rect.w > 400);
    assert.deepEqual(await page.evaluate(()=>panel.validate()),[]);
    assert.equal(await page.locator('#sp-monitor').count(),0);
    assert.deepEqual(errors,[]);
    assert.deepEqual(requests,[]);
});

test('embedded preview and editor work independently, with no device access',async t => {
    const {page, errors, requests} = await openEditorPage(t,
        '<div id="a" style="width:360px"></div><div id="b"></div>',{width:1400,height:900});
    await page.evaluate(async f=>{
        const {mountScreen} = await import('/embedded.mjs');
        const opts = {config:f.existing,capabilities:f.capabilities,choices:f.choices,displays:[f.display]};
        window.preview = mountScreen(document.querySelector('#a'),opts);
        window.editor = mountScreen(document.querySelector('#b'),{...opts,mode:'edit'});
    }, fixture);
    page.setDefaultTimeout(2000);
    await page.locator('#a [data-sp-editor-page="detail"]').last().click();
    assert.deepEqual(await page.evaluate(()=>[preview.selection().page,editor.selection().page]),['detail','overview']);
    await page.locator('#a [data-sp-editor-page="overview"]').click();
    await page.locator('#a [data-card-id="detailLink"]').click();
    assert.equal(await page.evaluate(()=>preview.selection().page),'detail');
    await page.locator('#b #sp-editor-canvas [data-card-id="t1"]').click();
    assert.deepEqual(await page.evaluate(()=>editor.selection().cards),['t1']);
    assert.deepEqual(await page.evaluate(()=>editor.validate()),[]);
    const before = await page.evaluate(()=>editor.snapshot());
    await page.evaluate(()=>{
        const next = editor.snapshot();
        next.pages[0].cards[0].title = '编辑后';
        editor.replace(next);
    });
    await page.locator('#b #sp-undo').click();
    assert.deepEqual(await page.evaluate(()=>editor.snapshot()),before);
    await page.locator('#b #sp-redo').click();
    assert.equal(await page.evaluate(()=>editor.snapshot().pages[0].cards[0].title),'编辑后');
    assert.equal(await page.evaluate(()=>preview.snapshot().pages[0].cards[0].title),'温度');
    await page.evaluate(()=>{ preview.destroy();editor.destroy(); });
    assert.equal(await page.locator('.sp-render-surface').count(),0);
    assert.deepEqual(errors,[]);
    assert.deepEqual(requests,[]);
});

test('embedded read-only preview stays locked after Escape and still allows page navigation',async t => {
    const {page,errors,requests} = await openEditorPage(t,
        '<div id="host" style="width:720px"></div>',{width:1024,height:900});
    page.setDefaultTimeout(4000);
    const mount = mode => page.evaluate(async ({f,mode})=>{
        window.panel?.destroy();
        const {mountScreen} = await import('/embedded.mjs');
        window.changes = 0;
        window.panel = mountScreen(document.querySelector('#host'),{
            mode,config:f.existing,capabilities:f.capabilities,choices:f.choices,displays:[f.display],
            onChange:()=>window.changes++
        });
        return panel.snapshot();
    },{f:fixture,mode});
    const isPreview = () => page.locator('#sp-config').evaluate(el=>el.classList.contains('is-preview'));
    const link = page.locator('#sp-editor-canvas [data-card-id="detailLink"]');
    const before = await mount('preview');
    await link.press('Escape');
    assert.equal(await isPreview(),true);
    const {x,y,width,height} = await page.locator('#sp-editor-canvas [data-card-id="t1"]').boundingBox();
    await page.mouse.move(x+width/2,y+height/2);
    await page.mouse.down();
    await page.mouse.move(x+width/2+60,y+height/2,{steps:6});
    await page.mouse.up();
    assert.deepEqual(await page.evaluate(()=>panel.selection().cards),[]);
    await page.locator('#sp-preview-toggle').evaluate(el=>el.click());
    assert.equal(await isPreview(),true);
    for (const key of ['Enter','Space']) {
        await link.press(key);
        assert.equal(await page.evaluate(()=>panel.selection().page),'detail');
        await page.locator('.sp-device-footer [data-sp-editor-page="overview"]').click();
    }
    assert.deepEqual(await page.evaluate(()=>panel.snapshot()),before);
    assert.equal(await page.evaluate(()=>window.changes),0);
    await assert.rejects(page.evaluate(()=>panel.replace(panel.snapshot())),/SCREEN_READ_ONLY/);
    await mount('edit');
    await page.locator('#sp-preview-toggle').click();
    assert.equal(await isPreview(),true);
    await link.press('Escape');
    assert.equal(await isPreview(),false);
    await page.evaluate(()=>panel.destroy());
    assert.deepEqual(errors,[]);
    assert.deepEqual(requests,[]);
});

async function verifyCanvas(canvas, width, height, rotation, expected, nav) {
    const info = await canvas.evaluate(el => {
        const box = node => {
            const {x,y,width:w,height:h} = node.getBoundingClientRect();
            return {x,y,w,h};
        };
        const footer = el.querySelector('.sp-device-footer');
        return {
            screen:box(el), footer:box(footer),
            nav:[...footer.querySelectorAll('button')].map(e=>e.dataset.spEditorPage),
            active:footer.querySelector('[aria-current]')?.dataset.spEditorPage,
            cards:[...el.querySelectorAll('.sp-panel-card')].map(box),
            output:[el.dataset.outputWidth,el.dataset.outputHeight,el.dataset.rotation].map(Number)
        };
    });
    const {screen, cards:[a,b], footer} = info;
    assert.deepEqual(info.output,[width,height,rotation]);
    assert.deepEqual(info.nav,nav);
    assert.equal(info.active,nav[0]);
    assert.ok(Math.abs(footer.y+footer.h-screen.y-screen.h)<2);
    assert.ok(Math.abs(footer.h/screen.h*height-72)<2);
    for (const c of [a,b]) {
        assert.ok(c.w>0 && c.h>0 && c.x>=screen.x-1 && c.y>=screen.y-1);
        assert.ok(c.x+c.w<=screen.x+screen.w+1 && c.y+c.h<=footer.y+1);
    }
    assert.ok(a.x+a.w<=b.x+1 || b.x+b.w<=a.x+1 || a.y+a.h<=b.y+1 || b.y+b.h<=a.y+1);
    const {x,y,w,h} = expected;
    const position = rotation ? [width-y-h,x,h,w] : [x,y,w,h];
    const drawn = [a.x-screen.x,a.y-screen.y,a.w,a.h];
    const scale = [screen.w/width,(screen.h-footer.h)/height];
    for (let i=0; i<4; i++) assert.ok(Math.abs(drawn[i]-position[i]*scale[i%2])<2.2);
    return {centerX:a.x+a.w/2, centerY:a.y+a.h/2, scale};
}

test('embedded geometry, rotated drag and non-first home with overflow navigation',async t => {
    const {page,errors,requests} = await openEditorPage(t,
        '<!doctype html><body style="margin:0"><div id="host"></div></body>',{width:1560,height:1100});
    const canvas = page.locator('#sp-editor-canvas');
    const selected = () => page.evaluate(()=>window.panel.selection().page);
    page.setDefaultTimeout(5000);
    for (const [w,h,rotation] of [[240,320,0],[240,320,90],[320,480,0],[320,480,90],
        [480,480,0],[800,480,0],[800,480,90],[1024,600,0]]) {
        const width=rotation?h:w, height=rotation?w:h;
        for (const count of [5,6,8]) await t.test(width+'x'+height+' / '+count+' pages',async () => {
            const {display,choices,capabilities,existing:config} = structuredClone(fixture);
            Object.assign(display.params,{width:w,height:h,rotation});
            const start={x:16,y:24,w:96,h:80};
            const home='p'+count;
            const template=config.pages[0];
            config.pages=Array.from({length:count},(_,i)=>({
                ...template,logicalWidth:w,logicalHeight:h,rotation,id:'p'+(i+1),title:'P'+(i+1),
                cards:[
                    {...template.cards[0],id:'d'+(i+1),rect:start},
                    {...template.cards[1],id:'l'+(i+1),rect:{x:24,y:h-80,w:96,h:64},pageId:i===count-1?'p1':home}
                ]
            }));
            config.settings.homePageId=home;
            config.settings.bottomNavPageIds=config.pages.slice(0,5).map(p=>p.id);
            const nav=[home,'p1','p2','p3',count>5?'__more__':'p4'];
            const mount=mode=>page.evaluate(async opts=>{
                window.panel?.destroy();
                const {mountScreen}=await import('/embedded.mjs');
                window.panel=mountScreen(document.querySelector('#host'),opts);
                return window.panel.validate();
            },{mode,config,choices,capabilities,displays:[display]});
            assert.deepEqual(await mount('edit'),[]);
            assert.equal(await selected(),home);
            await canvas.scrollIntoViewIfNeeded();
            let expected=start;
            for (const direction of [1,-1]) {
                const {centerX,centerY,scale}=await verifyCanvas(canvas,width,height,rotation,expected,nav);
                await page.mouse.move(centerX,centerY);
                await page.mouse.down();
                await page.mouse.move(centerX+(rotation?-24:24)*scale[0]*direction,
                    centerY+24*scale[1]*direction,{steps:5});
                await page.mouse.up();
                expected=direction===1?{...start,x:40,y:48}:start;
                assert.deepEqual(await page.evaluate(()=>window.panel.snapshot().pages.at(-1).cards[0].rect),expected);
                assert.deepEqual(await page.evaluate(()=>window.panel.validate()),[]);
            }
            await verifyCanvas(canvas,width,height,rotation,start,nav);
            assert.deepEqual(await mount('preview'),[]);
            await verifyCanvas(canvas,width,height,rotation,start,nav);
            const before=await page.evaluate(()=>window.panel.snapshot());
            await canvas.locator('[data-card-id="l'+count+'"]').click();
            assert.equal(await selected(),'p1');
            if(count>5) {
                await canvas.locator('[data-sp-editor-page="__more__"]').click();
                assert.equal(await canvas.locator('.sp-nav-more button').count(),count);
                await canvas.locator('.sp-nav-more [data-sp-editor-page="p'+(count-1)+'"]').click();
                assert.equal(await selected(),'p'+(count-1));
            }
            await canvas.locator('.sp-device-footer [data-sp-editor-page="'+home+'"]').click();
            assert.equal(await selected(),home);
            assert.deepEqual(await page.evaluate(()=>window.panel.snapshot()),before);
        });
    }
    await page.evaluate(()=>window.panel.destroy());
    assert.deepEqual(errors,[]);
    assert.deepEqual(requests,[]);
});
