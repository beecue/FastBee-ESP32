'use strict';
const el = id => document.getElementById(id);
const buttons = ['join', 'leave', 'start', 'stop', 'end'];
const enc = new TextEncoder();
const states = {
    idle: '待配网', joining: '连接中', retry: '等待重连', online: '已获取地址',
    exhausted: '重试已用完', timeout: '获取地址超时', off: '已停止', waiting: '等待 STA',
    connecting: '连接代理中', subscribing: '等待订阅确认', probing: '等待回执和回包',
    verified: '本轮回环完成', rejected: '代理地址不可用', failed: '通信失败', low: '内存不足'
};
let busy = false, closed = false, timer, live;
function disable() {
    for (const id of buttons) el(id).disabled = true;
}
function show(s) {
    el('summary').textContent = 'T0' + s.stage + ' · C6 ' + s.cp + ' · 会话剩余 ' + s.left + ' 秒';
    el('wifi').textContent = (states[s.wifi] || '未知') + ' · 已安排重试 ' + s.retries + ' 次';
    el('probe').hidden = s.stage !== 7;
    el('mqtt').textContent = (states[s.mqtt] || '未知') + ' · PUBACK ' + (s.ack ? '已收到' : '未收到') +
        ' · 回包 ' + (s.echo ? '匹配' : '未匹配') + ' · 已完成 ' + s.rounds + ' 轮';
    el('memory').textContent = '内部可用 ' + s.dram + ' B，最低 ' + s.low + ' B，最大连续块 ' +
        s.largest + ' B，PSRAM 可用 ' + s.psram + ' B，主任务栈最小余量 ' + s.stack + ' B';
    el('join').disabled = !!s.active;
    el('leave').disabled = !s.active;
    el('start').disabled = s.stage !== 7 || !s.online;
    el('stop').disabled = s.stage !== 7 || s.mqtt === 'off';
    el('end').disabled = false;
}
async function refresh(body) {
    if (closed || busy) {
        if (body) {
            body.fill(0);
            if (!closed) el('message').textContent = '正在回读，本次操作未发送。';
        }
        return;
    }
    busy = true;
    clearTimeout(timer);
    live = new AbortController();
    const deadline = setTimeout(() => live.abort(), 4500);
    const options = {cache: 'no-store', credentials: 'omit', redirect: 'error', signal: live.signal};
    try {
        if (body) {
            disable();
            const response = await fetch('/control', {...options, method: 'POST', body,
                headers: {'Content-Type': 'application/octet-stream'}});
            if (closed) return;
            el('message').textContent = response.status === 202 ? '请求已排队，请核对下方状态。' : '请求被拒绝，请检查状态。';
        } else {
            const response = await fetch('/status', options);
            if (!response.ok) throw new Error();
            const state = await response.json();
            if (!closed) show(state);
        }
    } catch {
        if (closed) return;
        disable();
        el('summary').textContent = '无法回读，请检查热点或会话是否结束。';
        if (body) el('message').textContent = '请求结果未知，请先核对状态。';
    } finally {
        if (body) body.fill(0);
        busy = false;
        clearTimeout(deadline);
        if (!closed) timer = setTimeout(() => refresh(), body ? 500 : 2500);
    }
}
function join() {
    const name = enc.encode(el('ssid').value), key = enc.encode(el('pass').value);
    el('ssid').value = el('pass').value = '';
    try {
        if (!name.length || name.length > 31 || name.some(x => x < 32 || x === 127) ||
            key.length < 8 || key.length > 63 || key.some(x => x < 32 || x > 126)) {
            el('message').textContent = '请核对网络名称和测试密码的字节数及字符范围。';
            return;
        }
        const body = new Uint8Array(2 + name.length + key.length);
        body.set([74, name.length]);
        body.set(name, 2);
        body.set(key, name.length + 2);
        refresh(body);
    } finally {
        name.fill(0);
        key.fill(0);
    }
}
function probe() {
    const parts = el('broker').value.split('.');
    if (parts.length !== 4 || parts.some(x => !/^(0|[1-9]\d{0,2})$/.test(x) || Number(x) > 255)) {
        el('message').textContent = '请输入完整的 IPv4 地址。';
        return;
    }
    refresh(Uint8Array.of(77, ...parts.map(Number)));
}
el('join').onclick = join;
el('start').onclick = probe;
for (const [id, op] of [['leave', 76], ['stop', 68], ['end', 88]])
    el(id).onclick = () => refresh(Uint8Array.of(op));
window.addEventListener('pagehide', () => {
    closed = true;
    clearTimeout(timer);
    live?.abort();
    el('ssid').value = el('pass').value = el('broker').value = '';
    disable();
});
refresh();
