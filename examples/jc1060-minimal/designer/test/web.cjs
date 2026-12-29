// Browser intercepts all traffic. The configuration endpoint executes the built native Store.
const fs = require('node:fs');
const path = require('node:path');
const {execFileSync} = require('node:child_process');
const assert = require('node:assert/strict');
const {chromium} = require('../../../../test/browser/node_modules/playwright');
const dir = process.argv[2];
const read = file => fs.readFileSync(path.join(dir,file),'utf8');
const origin = 'http://jc.test.invalid';
const policy = read('management.cpp').split('"Content-Security-Policy",')[1].split(') != ESP_OK')[0]
    .match(/"[^"]+"/g).map(s=>JSON.parse(s)).join('');
const headers = {'Cache-Control':'no-store','Referrer-Policy':'no-referrer',
    'X-Content-Type-Options':'nosniff','Content-Security-Policy':policy};
const script = read('app.js');
assert(!/localStorage|indexedDB|sessionStorage|document\.cookie/.test(script));
const native = (preset,...posts) => {
    const lines = execFileSync(path.join(dir,'jc-layout.exe'),[path.join(dir,'schema.json'),path.join(dir,preset)],
        {input:posts.join('\n')+'\n',encoding:'utf8',timeout:10000,windowsHide:true}).trim().split('\n');
    return JSON.parse(lines[posts.length]);
};
async function exercise(browser,width) {
    const ctx = await browser.newContext({viewport:{width,height:1040}, offline:true,
        serviceWorkers:'block',acceptDownloads:true});
    const page = await ctx.newPage();
    const errors = [], posts = [];
    let current = native('boot.json'), reads = 0, attempts = 0, reject = false, lose = false;
    page.setDefaultTimeout(8000);
    page.on('pageerror',e => errors.push(e.message));
    await ctx.route('**/*',async route=>{
        const req = route.request(), url = new URL(req.url());
        if (url.origin !== origin || url.search) {errors.push('target');return route.abort();}
        const respond = (body,type) => route.fulfill({headers,body,contentType:type});
        switch (url.pathname) {
            case '/': return respond(read('index.html'),'text/html; charset=utf-8');
            case '/app.js': return respond(script,'application/javascript; charset=utf-8');
            case '/favicon.ico': return route.fulfill({status:204});
            case '/status': return route.fulfill({headers,json:{stage:8,cp:'2.3.2',wifi:'idle',mqtt:'off',
                retries:0,left:510,rounds:0,dram:149000,psram:30000000,stack:6100,largest:88000,low:120000}});
            case '/api/screen-panel/config':
                if (req.method()==='GET') {
                    ++reads;
                    if (lose) {lose=false;return route.abort();}
                    return route.fulfill({headers,json:current});
                }
                ++attempts;
                if (req.method()!=='POST'||req.headers().origin!==origin||
                    req.headers()['content-type']!=='application/json') errors.push('write headers');
                if (reject) return route.fulfill({headers,status:409,json:{accepted:false}});
                const body = req.postData();
                const result = native('schema.json',...posts,body);
                if (result.status===200) {posts.push(body);current=result;}
                return route.fulfill({headers,status:result.status,json:result});
            default: errors.push('other endpoint');return route.abort();
        }
    });
    await page.goto(origin+'/');
    await page.waitForSelector('#tools:enabled').catch(e=>{
        console.error(errors, 'status:', 'designer not initialized');throw e;
    });
    const home = current.config.pages.findIndex(p=>p.id===current.config.settings.homePageId);
    assert.equal(await page.inputValue('#pageTitle'),current.config.pages[home].title);
    assert.equal(await page.locator('#pages button').count(),5);
    assert(await page.isVisible('#probe'));
    assert(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth));
    const board = page.locator('#board');
    for (let i=0;i<5;i++) {
        await page.locator('#pages button').nth(i).click();
        assert.equal(await page.locator('#cardPick option').count(),[5,5,2,2,6][i]);
        if (width===1024) await board.screenshot({path:'web-'+i+'.png'});
    }
    // Preserve the actual boot previews. Geometry and conflict fixtures below use the pinned factory sample.
    if (read('boot.json')!==read('schema.json')) {
        current = native('schema.json');
        reads = 0;
        await page.reload();
        await page.waitForSelector('#tools:enabled');
    }
    await page.locator('#pages button').first().click();
    await page.click('#preview');
    await board.scrollIntoViewIfNeeded();
    const rect = await board.boundingBox();
    const xy = (x,y)=>({x:x*rect.width/1024,y:y*rect.height/600});
    await board.click({position:xy(475,410)});
    assert.match(await page.innerText('#position'), /3 \/ 5/);
    await board.click({position:xy(995,565)});
    assert.match(await page.innerText('#position'), /5 \/ 5/);
    await board.click({position:xy(220,105)});
    assert.equal(attempts,0);
    await page.click('#preview');
    await page.locator('#pages button').first().click();
    const edit = async (id,value)=>{
        await page.fill('#'+id,value);
        await page.locator('#'+id).blur();
    };
    const original = current.config.pages[0].cards[0];
    await edit('x','900');
    assert.equal(await page.inputValue('#x'),String(original.rect.x));
    if (width===1024) {
        await board.scrollIntoViewIfNeeded();
        const box=await board.boundingBox();
        await page.mouse.move(box.x+box.width*0.24,box.y+box.height*0.21);
        await page.mouse.down();
        await page.mouse.move(box.x+box.width*0.248,box.y+box.height*0.21,{steps:4});
        await page.mouse.up();
        assert.equal(await page.inputValue('#x'),String(original.rect.x+8));
        await page.click('#undo');
    }
    await edit('cardTitle','会话时钟');
    await page.selectOption('#home','1');
    await page.click('#saveLayout');
    await page.getByText(/已保存并回读一致/).waitFor();
    assert.equal(current.config.pages[0].cards[0].title,'会话时钟');
    assert.equal(current.config.settings.homePageId,'jc-monitor');
    assert.equal(current.revision,2);
    assert.equal(reads,2);
    const [download] = await Promise.all([page.waitForEvent('download'), page.click('#download')]);
    const exported = fs.readFileSync(await download.path());
    assert.deepEqual(JSON.parse(exported),current.config);
    await edit('cardTitle','保留草稿');
    reject=true;await page.click('#saveLayout');
    await page.getByText(/版本冲突/).waitFor();
    assert.equal(await page.inputValue('#cardTitle'),'保留草稿');
    reject=false;
    lose=true;await page.click('#saveLayout');
    await page.getByText(/读取失败或结果未知/).waitFor();
    assert.equal(attempts,3);
    assert.equal(await page.inputValue('#cardTitle'),'保留草稿');
    await page.click('#checkLayout');
    await page.getByText(/已核对设备布局/).waitFor();
    assert.equal(attempts,3);
    const bad=JSON.parse(exported);
    bad.pages[0].cards[0].controlRef='invalid';
    const upload=buffer=>page.setInputFiles('#choose',{name:'jc.json',mimeType:'application/json',buffer});
    await upload(Buffer.from(JSON.stringify(bad)));
    await page.getByText(/无法导入/).waitFor();
    await upload(exported);
    await page.getByText(/已导入草稿/).waitFor();
    assert.equal(await page.inputValue('#cardTitle'),'会话时钟');
    assert.equal(attempts,3);
    assert.deepEqual(errors,[]);
    await ctx.close();
    console.log('PASS',width,'px: 5 pages, 20 cards, navigation only, edit, native save + GET, conflict, unknown, export/import');
}
(async()=>{
    const browser=await chromium.launch({headless:true,args:['--disable-background-networking']});
    try {for(const w of [1024,320]) await exercise(browser,w);}
    finally {await browser.close();}
})().catch(e=>{console.error(e.stack);process.exitCode=1;});
