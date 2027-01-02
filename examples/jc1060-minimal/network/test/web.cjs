// All browser requests are fulfilled in memory. Never navigate to the board or a LAN address.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const { chromium } = require('../../../../test/browser/node_modules/playwright');
const origin = 'http://jc.test.invalid';
const read = name => fs.readFileSync(path.join(__dirname, '../main', name), 'utf8');
const source = read('app.js');
assert(!/localStorage|sessionStorage|indexedDB|innerHTML|document\.cookie|console\./.test(source));
const header = read('management.cpp');
const policy = header.split('"Content-Security-Policy",')[1].split(') != ESP_OK')[0].match(/"[^"]+"/g)
    .map(s => JSON.parse(s)).join('');
const headers = {'Cache-Control':'no-store','Referrer-Policy':'no-referrer',
    'X-Content-Type-Options':'nosniff','Content-Security-Policy':policy};

async function check(browser, stage, width) {
    const ctx = await browser.newContext({viewport:{width, height:820}, serviceWorkers:'block', offline:true});
    const page = await ctx.newPage();
    page.setDefaultTimeout(6000);
    const faults = [], actions = [];
    let fail = false;
    const state = {stage, cp:'2.3.2', left:599, wifi:'idle', active:0, online:0, retries:0,
        mqtt:'off', ack:0,echo:0,rounds:0,dram:139200,largest:82000,low:120000,psram:30000000,stack:4500};
    page.on('pageerror', () => faults.push('script'));
    await ctx.route('**/*', async route => {
        const req = route.request();
        const url = new URL(req.url());
        if (url.origin !== origin || url.search) {
            faults.push('unexpected target');
            return route.abort();
        }
        switch (url.pathname) {
            case '/': return route.fulfill({headers,contentType:'text/html; charset=utf-8',body:read('index.html')});
            case '/app.js': return route.fulfill({headers,contentType:'application/javascript',body:source});
            case '/favicon.ico': return route.fulfill({status:204});
            case '/status':
                if (fail) return route.abort();
                return route.fulfill({headers,json:state});
            case '/control': {
                const bytes = req.postDataBuffer();
                const h = req.headers();
                if (h.origin !== origin || h['content-type'] !== 'application/octet-stream' ||
                    req.method() !== 'POST' || !bytes) faults.push('bad request');
                const op = bytes[0];
                actions.push(op);
                if (op === 74) {
                    if (bytes[1] !== 6 || bytes.length !== 20) faults.push('encoding');
                    Object.assign(state, {wifi:'online',active:1,online:1});
                }
                if (op === 77) {
                    if (bytes.toString('hex') !== '4dc0a82312') faults.push('broker');
                    Object.assign(state, {mqtt:'verified',ack:1,echo:1,rounds:1});
                }
                if (op === 76) fail = true;
                return route.fulfill({headers,status:202,body:'queued'});
            }
            default: faults.push('unexpected route'); return route.abort();
        }
    });
    await page.goto(origin + '/');
    await page.waitForSelector('#join:enabled');
    assert.equal(await page.isVisible('#probe'), stage === 7);
    assert.equal(await page.isDisabled('#start'), true);
    await page.fill('#ssid', '测'.repeat(11));
    await page.fill('#pass', 'x'.repeat(12));
    await page.click('#join');
    assert.equal(actions.length, 0);
    assert.equal(await page.inputValue('#pass'), '');
    await page.fill('#ssid', '测试');
    await page.fill('#pass', 'z'.repeat(12));
    await page.click('#join');
    await page.waitForSelector('#leave:enabled');
    assert.equal(await page.inputValue('#pass'), '');
    assert.equal(await page.inputValue('#ssid'), '');
    assert.match(await page.innerText('#wifi'), /已获取地址/);
    if (stage === 7) {
        await page.fill('#broker','192.168.35.256');
        await page.click('#start');
        assert.equal(actions.length, 1);
        await page.fill('#broker','192.168.35.18');
        await page.click('#start');
        await page.waitForSelector('#stop:enabled');
        assert.match(await page.innerText('#mqtt'), /本轮回环完成/);
    }
    assert(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth));
    await page.click('#leave');
    await page.getByText(/无法回读/).waitFor();
    assert(await page.isDisabled('#join'));
    assert.deepEqual(actions, stage === 7 ? [74,77,76] : [74,76]);
    assert.deepEqual(faults, []);
    await ctx.close();
    console.log('PASS mocked browser T0' + stage, width, 'px, no external requests');
}
(async () => {
    const browser = await chromium.launch({headless:true, args:['--disable-background-networking']});
    try {
        await check(browser, 6, 360);
        await check(browser, 7, 320);
    } finally {
        await browser.close();
    }
})().catch(error => {
    console.error(error.name, error.message.split('\n')[0]);
    process.exitCode = 1;
});
