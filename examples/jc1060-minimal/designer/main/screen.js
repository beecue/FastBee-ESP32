// The editor shares the project's model helpers. Only this board's five-page
// reference and presentation fields are accepted. No command or sensor routes.
const h = AppState._screenPanelModelHelpers;
const path = '/api/screen-panel/config';
const get = id => document.getElementById(id);
const canvas = get('board'), pen = canvas.getContext('2d');
const pages = ['jc-home','jc-monitor','jc-camera','jc-voice','jc-settings'];
const fields = ['x','y','w','h'];
const copy = value => JSON.parse(JSON.stringify(value));
const equal = (a,b) => JSON.stringify(a) === JSON.stringify(b);
let saved, draft, revision = 0, page = 0, card = 0, preview = false, pending, gone = false, drag;
const undo = [];
function note(text, warn = false) {
    get('note').textContent = text;
    get('note').classList.toggle('caution', warn);
}
function validName(s) {
    return typeof s === 'string' && s.trim() && enc.encode(s).length <= 64 && !/[\u0000-\u001f\u007f\ud800-\udfff]/.test(s);
}
function fits(p, r, index) {
    return fields.every(k => Number.isInteger(r[k])) && r.w >= 160 && r.h >= 112 &&
        r.x >= 0 && r.y >= 0 && r.x+r.w <= 1024 && r.y+r.h <= 600 &&
        !p.cards.some((other, i) => i !== index && h.rectsOverlap(r, other.rect));
}
function check(cfg) {
    if (cfg.schemaVersion !== 1 || cfg.displayRef !== null || cfg.pages.length !== 5 ||
        !equal(cfg.settings.bottomNavPageIds,pages) || !pages.includes(cfg.settings.homePageId)) throw Error();
    const s = cfg.settings;
    for (const [k,lo,hi] of [['brightnessPercent',10,100],['idleSleepSeconds',0,86400],['controlConfirmIdleSeconds',15,600]])
        if (!Number.isInteger(s[k]) || s[k] < lo || s[k] > hi) throw Error();
    for (const [i,p] of cfg.pages.entries()) {
        if (p.id !== pages[i] || p.logicalWidth !== 1024 || p.logicalHeight !== 600 ||
            p.cards.length !== [5,5,2,2,6][i] || p.rotation !== 0) throw Error();
        for (const item of [p,...p.cards]) {
            if (!validName(item.title)) throw Error();
            if (item.palette && Object.entries(item.palette).some(([k,v]) =>
                !['text','accent','card','background'].includes(k) || !h.validHex(v))) throw Error();
        }
        p.cards.forEach((c,j) => { if (!fits(p,c.rect,j)) throw Error(); });
    }
    if (cfg.pages[4].cards[0].actionValue !== s.brightnessPercent) throw Error();
    return cfg;
}
function fixed(cfg) {
    const v = copy(cfg);
    for (const key of ['brightnessPercent','idleSleepSeconds','controlConfirmIdleSeconds','homePageId']) delete v.settings[key];
    for (const p of v.pages) {
        delete p.title; delete p.palette;
        for (const c of p.cards) { delete c.title; delete c.rect; }
    }
    delete v.pages[4].cards[0].actionValue;
    return v;
}
function options(id, rows, selected) {
    get(id).replaceChildren(...rows.map((v,i) => new Option(v.title,String(i))));
    get(id).value = String(selected);
}
function colors(p) { return {...draft.settings.palette, ...p.palette}; }
function draw() {
    const p = draft.pages[page], ink = colors(p), ctx = pen;
    ctx.fillStyle = ink.background;
    if (p.background?.presetId === 'soft-gradient') {
        const grad = ctx.createLinearGradient(0,0,0,600);
        grad.addColorStop(0,ink.background); grad.addColorStop(1,ink.card); ctx.fillStyle = grad;
    }
    ctx.fillRect(0,0,1024,600);
    if (p.background?.presetId === 'grid') {
        ctx.fillStyle = ink.text + '13';
        for (let x=0;x<1024;x+=32) ctx.fillRect(x,0,1,528);
        for (let y=0;y<528;y+=32) ctx.fillRect(0,y,1024,1);
    }
    ctx.font = '500 24px sans-serif'; ctx.textBaseline = 'top';
    if (p.pixelArt) {
        ctx.fillStyle = ink.accent;
        for (let i=0;i<16;i++) {
            const bits = parseInt(p.pixelArt.slice(4*i,4*i+4),16);
            for (let j=0;j<16;j++) if (bits & (32768>>j)) ctx.fillRect(134+j*18,92+i*18,17,17);
        }
        ctx.fillText('待接入',210,393);
    }
    p.cards.forEach((c,i) => {
        const r = c.rect, y = Math.floor(r.y*.88), height = Math.floor((r.y+r.h)*.88)-y;
        const cl = {...ink,...c.palette}, active = !preview && card === i;
        ctx.beginPath(); ctx.roundRect(r.x+1,y+1,r.w-2,height-2,14);
        ctx.fillStyle = cl.card; ctx.fill(); ctx.lineWidth = active ? 4 : 1;
        ctx.strokeStyle = active ? cl.accent : cl.accent + '55'; ctx.stroke();
        ctx.fillStyle = cl.text; ctx.fillText(c.title,r.x+30,y+15,r.w-44);
        ctx.fillStyle = cl.accent;ctx.fillRect(r.x+16,y+16,4,22);
        const s = draft.settings;
        const text = c.pageId ? '> '+draft.pages[pages.indexOf(c.pageId)].title :
            c.kind === 'clock' ? '未校时' : c.kind === 'weather' ? '未绑定' :
            c.systemActionId === 'brightness' ? s.brightnessPercent+'%' :
            c.systemActionId === 'sleep-time' ? (s.idleSleepSeconds ? s.idleSleepSeconds+' s' : '常亮') :
            c.systemActionId === 'confirm-idle' ? s.controlConfirmIdleSeconds+' s' : '等待设备数据';
        ctx.fillText(text,r.x+18,y+52,r.w-36);
        if (c.systemActionId === 'brightness') ctx.fillRect(r.x+18,y+height-16,(r.w-36)*s.brightnessPercent/100,5);
        if (active) ctx.fillRect(r.x+r.w-21,y+height-21,16,16);
    });
    draft.pages.forEach((p,i) => {
        const x = Math.ceil(i*1024/5);
        ctx.fillStyle = ink.card; ctx.fillRect(x,528,205,72);
        ctx.fillStyle = i === page ? ink.accent : ink.text;
        if (i === page) ctx.fillRect(x,528,205,4);
        ctx.fillText(p.title,x+16,552,176);
    });
}
function display() {
    const p = draft.pages[page], c = p.cards[card], s = draft.settings, cl = colors(p);
    get('position').textContent = '第 '+(page+1)+' / 5 页 · '+p.cards.length+' 卡';
    get('pages').replaceChildren(...draft.pages.map((p,i) => {
        const button = document.createElement('button');
        button.textContent = p.title;
        button.className = 'subtle';
        button.setAttribute('aria-pressed',String(i === page));
        button.onclick = () => switchPage(i);
        return button;
    }));
    options('cardPick',p.cards,card); options('home',draft.pages,pages.indexOf(s.homePageId));
    get('cardTitle').value = c.title; get('pageTitle').value = p.title;
    get('bg').value = cl.background; get('accent').value = cl.accent;
    get('brightness').value = s.brightnessPercent; get('sleep').value = s.idleSleepSeconds;
    get('confirmIdle').value = s.controlConfirmIdleSeconds;
    fields.forEach(k => get(k).value = c.rect[k]);
    get('undo').disabled = !undo.length;
    get('saveLayout').disabled = equal(draft,saved);
    get('preview').setAttribute('aria-pressed',String(preview));
    get('preview').textContent = preview ? '退出预览' : '预览跳页';
    draw();
}
function switchPage(i) { drag = null; page = i; card = 0; display(); }
function changed(before) {
    if (!equal(before,draft)) {
        if (undo.length >= 12) undo.shift();
        undo.push(before);
        note('草稿已更改，尚未保存。');
    }
    display();
}
function mutate(fn) {
    const before = copy(draft);
    try { fn(draft.pages[page],draft.pages[page].cards[card],draft.settings);check(draft); }
    catch { draft = before; note('修改未应用。请检查标题、数值、卡片边界或重叠。',true);display();return; }
    changed(before);
}
get('cardPick').onchange = e => { card = Number(e.target.value); display(); };
get('home').onchange = e => mutate((p,c,s) => s.homePageId = pages[Number(e.target.value)]);
get('pageTitle').onchange = e => mutate(p => p.title = e.target.value);
get('cardTitle').onchange = e => mutate((p,c) => c.title = e.target.value);
for (const k of fields) get(k).onchange = e => mutate((p,c) => c.rect[k] = e.target.valueAsNumber);
for (const [k,key] of [['bg','background'],['accent','accent']])
    get(k).onchange = e => mutate(p => p.palette = {...p.palette,[key]:e.target.value});
for (const [k,key] of [['brightness','brightnessPercent'],['sleep','idleSleepSeconds'],['confirmIdle','controlConfirmIdleSeconds']])
    get(k).onchange = e => mutate((p,c,s) => {
        s[key] = e.target.valueAsNumber;
        draft.pages[4].cards[0].actionValue = s.brightnessPercent;
    });
get('undo').onclick = () => {
    if (undo.length) {draft = undo.pop();display();note('已撤销上一步。');}
};
get('preview').onclick = () => { preview = !preview; drag = null; display(); };
function point(e) {
    const rect = canvas.getBoundingClientRect();
    return {x:(e.clientX-rect.left)*1024/rect.width, y:(e.clientY-rect.top)*600/rect.height};
}
canvas.onpointerdown = e => {
    if (pending || !draft || drag || !e.isPrimary) return;
    const {x,y} = point(e);
    if (y >= 528) return switchPage(Math.min(4,Math.floor(x*5/1024)));
    const i = draft.pages[page].cards.findIndex(({rect:r}) => x>=r.x && x<r.x+r.w &&
        y>=Math.floor(r.y*.88) && y<Math.floor((r.y+r.h)*.88));
    if (i < 0) return;
    card = i;
    const c = draft.pages[page].cards[card];
    if (preview) {
        if (c.pageId) switchPage(pages.indexOf(c.pageId));
        return;
    }
    canvas.setPointerCapture(e.pointerId);
    drag = {x,y,id:e.pointerId,before:copy(draft),r:{...c.rect},resize:x>c.rect.x+c.rect.w-38 && y>(c.rect.y+c.rect.h)*.88-38};
    display();
};
canvas.onpointermove = e => {
    if (!drag || drag.id !== e.pointerId) return;
    const pos = point(e), r = {...drag.r};
    r[drag.resize?'w':'x'] += h.snap(pos.x-drag.x,8);
    r[drag.resize?'h':'y'] += h.snap((pos.y-drag.y)/.88,8);
    const p = draft.pages[page];
    if (fits(p,r,card)) { p.cards[card].rect = r; draw(); }
};
canvas.onpointerup = e => {
    if (drag?.id === e.pointerId) { const before = drag.before; drag = null; changed(before); }
};
canvas.onpointercancel = canvas.onlostpointercapture = () => {
    if (drag) { draft = drag.before; drag = null; display(); }
};
async function sync(mode) {
    if (pending || gone || drag) return;
    if (mode === 'load' && draft && !equal(draft,saved) && !window.confirm('放弃本地草稿，重新读取设备布局？')) return;
    pending = new AbortController();
    get('tools').disabled = true;
    const timeout = setTimeout(() => pending?.abort(),9000);
    const opts = {signal:pending.signal,credentials:'omit',redirect:'error',cache:'no-store'};
    try {
        let reply;
        if (mode === 'save') {
            check(draft);
            const r = await fetch(path,{...opts,method:'POST',headers:{'Content-Type':'application/json'},
                body:JSON.stringify({expectedRevision:revision,config:draft})});
            if (r.status === 409) throw Error('版本冲突，已保留草稿。请核对后重新读取。');
            if (r.status === 422) throw Error('布局校验未通过，已保留草稿。');
            if (!r.ok) throw Error('保存结果未知，请先核对当前版本。');
            reply = await r.json();
        }
        const r = await fetch(path,opts);
        if (!r.ok) throw Error();
        const v = await r.json();
        if (gone) return;
        if (!Number.isInteger(v.revision) || v.revision < 1 || v.persisted !== false || v.storage !== 'psram') throw Error();
        check(v.config);
        get('version').textContent = '回读 v'+v.revision+' · '+(v.renderedRevision ? '已刷新 v'+v.renderedRevision : '未确认上屏');
        if (mode === 'save' && (v.revision !== reply.revision || !equal(v.config,draft) || !equal(reply.config,draft)))
            throw Error('回读不一致，草稿已保留，请核对设备版本。');
        if (mode === 'check' && draft && !equal(draft,v.config))
            throw Error('当前草稿与设备不同，未覆盖本地内容。');
        saved = v.config; revision = v.revision; draft = copy(saved); undo.length = 0;
        if (mode === 'load' || !page && !card) page = mode === 'load' ? pages.indexOf(saved.settings.homePageId) : page;
        if (mode === 'load') card = 0;
        display();
        note(mode === 'save' ? '已保存并回读一致，仅本次会话有效。' : '已核对设备布局，导出文件可跨重启保留。');
    } catch (error) {
        if (!gone) note(/^[\u4e00-\u9fff]/.test(error.message) ? error.message :
            '读取失败或结果未知，请核对后再操作。未自动重试保存。',true);
    } finally {
        clearTimeout(timeout); pending = null;
        if (!gone) get('tools').disabled = !saved;
    }
}
get('download').onclick = () => {
    const link = document.createElement('a');
    link.href = URL.createObjectURL(new Blob([JSON.stringify(saved,null,2)],{type:'application/json'}));
    link.download = 'jc-t08-v'+revision+'.json';link.click();
    setTimeout(() => URL.revokeObjectURL(link.href),3000);
};
get('upload').onclick = () => get('choose').click();
get('choose').onchange = async e => {
    const file = e.target.files[0], before = draft;
    e.target.value = '';
    if (!file) return;
    try {
        if (file.size > 32768) throw Error();
        const incoming = check(JSON.parse(new TextDecoder('utf-8',{fatal:true}).decode(await file.arrayBuffer())));
        if (gone || pending || before !== draft) return;
        if (!equal(fixed(incoming),fixed(saved))) throw Error();
        draft = incoming; changed(before); note('已导入草稿，核对后再保存。');
    } catch { if (!gone) note('无法导入。请使用同版本的 JC 五页布局文件。',true); }
};
get('saveLayout').onclick = () => sync('save');
get('reloadLayout').onclick = () => sync('load');
get('checkLayout').onclick = () => sync('check');
window.addEventListener('pagehide', () => {gone = true; pending?.abort();drag = null;});
sync('load');
