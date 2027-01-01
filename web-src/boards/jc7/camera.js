// Only bundled with jc-monitor on the integrated JC7 build. Loading either
// module does not open a camera, start a stream, or change a feature switch.
(function() {
    const base = '/api/camera/';
    const labels = {
        platform:'接入平台', name:'通道名称', sipIp:'SIP 服务器 IPv4', serverPort:'服务器端口',
        server:'服务器编号', domain:'SIP 域', device:'设备编号', channel:'通道编号',
        firstMediaPort:'平台媒体起始端口', lastMediaPort:'平台媒体结束端口', password:'平台密码',
        mediaIp:'媒体服务器 IPv4', algorithm:'认证方式', realm:'认证域',
        sipPort:'本机 SIP 端口', rtpPort:'本机 RTP 端口', lease:'注册有效期（秒）', heartbeat:'心跳间隔（秒）'
    };
    const numbers = ['serverPort','sipPort','rtpPort','firstMediaPort','lastMediaPort','lease','heartbeat'];
    const ids = ['device','channel','server'];
    const account = ['server','device','sipIp','serverPort','domain','realm','algorithm'];
    const algorithms = {md5:'MD5', sha256:'SHA-256', legacy:'MD5（无 qop）'};
    const fields = Object.keys(labels).filter(k => k !== 'platform' && k !== 'password');
    let state, serial = 0;
    const current = s => state === s && s.page.isConnected && AppState.currentPage === 'camera' &&
        !s.app?.classList.contains('fb-hidden');
    const writable = s => current(s) && AppState.isDeveloperModeEnabled() && !document.hidden;
    const discard = () => FBConfirm({title:'放弃修改', message:'放弃未保存的修改？'});
    const count = n => Number.isSafeInteger(n) && n >= 0 ? n : '—';
    const bytes = v => new TextEncoder().encode(v).length;
    const reveal = (node, visible) => node.classList.toggle('fb-hidden', !visible);

    async function get(name) {
        // A reopened page must not join a previous page's pending GET.
        const r = await apiGetSilentFresh(base + name, {_t:++serial});
        if (!r?.success || r.degraded || !r.data) throw new Error();
        return r.data;
    }
    function validRead(d) {
        const c = d?.config;
        return c && typeof d.revision === 'string' && /^(0|[1-9]\d{0,9})$/.test(d.revision) &&
            Number(d.revision) <= 4294967295 && typeof d.passwordConfigured === 'boolean' &&
            typeof c.video === 'boolean' && Object.keys(c).length === fields.length + 1 &&
            fields.every(k => numbers.includes(k) ? Number.isInteger(c[k]) : typeof c[k] === 'string') &&
            ['java', ...Object.keys(algorithms)].includes(c.algorithm);
    }
    function local(ip) {
        const a = ip.split('.');
        return ip !== location.hostname && a.length === 4 && a.every(v => /^(0|[1-9]\d{0,2})$/.test(v) && +v <= 255) &&
            (a[0] === '10' || a[0] === '172' && +a[1] >= 16 && +a[1] <= 31 || a[0] === '192' && a[1] === '168');
    }
    function makeFields(s) {
        let box = s.el('basic');
        box.replaceChildren();
        s.el('network').replaceChildren();
        for (const k in labels) {
            if (k === 'mediaIp') box = s.el('network');
            const group = document.createElement('div'), label = document.createElement('label');
            const options = k === 'platform' ? {edge:'FastBee-Edge', java:'FastBee Java'} : k === 'algorithm' ? algorithms : null;
            const input = document.createElement(options ? 'select' : 'input');
            group.className = 'fb-form-group';
            group.style.minWidth = '0';
            label.textContent = labels[k];
            label.htmlFor = input.id = 'gb-' + k;
            input.style.minHeight = '42px';
            if (options) {
                for (const key in options) input.add(new Option(options[key], key));
            } else {
                input.type = k === 'password' ? 'password' : 'text';
                input.autocomplete = k === 'password' ? 'new-password' : 'off';
                input.spellcheck = false;
                if (ids.includes(k) || numbers.includes(k)) input.inputMode = 'numeric';
                if (ids.includes(k)) input.placeholder = '20 位数字';
                if (k === 'realm') input.placeholder = '默认与 SIP 域相同';
                if (k === 'mediaIp') input.placeholder = '默认与 SIP 服务器相同';
            }
            group.append(label, input);
            box.append(group);
        }
    }
    function platform(s) {
        const el = s.el, java = el('platform').value === 'java';
        for (const k of ['realm','algorithm']) reveal(el(k).parentElement, !java);
        el('domain').placeholder = java ? '10 位数字' : '';
        el('domain').inputMode = java ? 'numeric' : 'text';
        el('name').placeholder = java ? '请使用 GB2312 支持的字符' : '';
    }
    function fill(s, saved) {
        const el = s.el, c = saved.config;
        s.saved = saved;
        s.dirty = false;
        s.conflict = false;
        for (const k of fields) el(k).value = numbers.includes(k) && !c[k] ? '' : c[k];
        el('platform').value = c.algorithm === 'java' ? 'java' : 'edge';
        if (c.algorithm === 'java' || !c.name) el('algorithm').value = 'md5';
        if (c.realm === c.domain) el('realm').value = '';
        if (c.mediaIp === c.sipIp) el('mediaIp').value = '';
        el('password').value = '';
        el('clear').checked = false;
        el('password').placeholder = saved.passwordConfigured ? '留空保留原密码' : '';
        el('video').checked = c.video;
        platform(s);
    }

    function draft(s) {
        const el = s.el, java = el('platform').value === 'java', c = {video:el('video').checked};
        for (const k of fields) {
            const v = el(k).value.trim();
            c[k] = numbers.includes(k) ? (/^\d+$/.test(v) ? Number(v) : NaN) : v;
        }
        if (java) c.algorithm = 'java';
        if (java || !c.realm) c.realm = c.domain;
        if (!c.mediaIp) c.mediaIp = c.sipIp;
        function invalid(k, message) {
            if (el('network').contains(el(k))) el('advanced').open = true;
            el('message').textContent = labels[k] + ' · ' + message;
            el(k).focus();
            el(k).setCustomValidity(message);
            el(k).reportValidity();
            el(k).setCustomValidity('');
        }
        if (!c.name || bytes(c.name) > 96 || /[\x00-\x1f]/.test(c.name)) return invalid('name','请输入 1 至 96 字节的名称');
        if (java && /[\uD800-\uDFFF]/.test(c.name)) return invalid('name','请使用 GB2312 支持的字符');
        for (const k of ['sipIp','mediaIp']) if (!local(c[k])) return invalid(k,'请输入其他设备的内网 IPv4 地址');
        for (const k of ids) if (!/^\d{20}$/.test(c[k])) return invalid(k,'20 位数字');
        if (java && !/^\d{10}$/.test(c.domain)) return invalid('domain','10 位数字');
        if (!/^[a-z0-9.-]{1,63}$/i.test(c.domain)) return invalid('domain','请使用字母、数字、点或短横线');
        if (!/^[ -~]{1,64}$/.test(c.realm) || /["\\:]/.test(c.realm)) return invalid('realm','请核对认证域');
        for (const k of numbers) {
            const n = c[k];
            if (k === 'lease') {
                if (!(n >= 60 && n <= 86400)) return invalid(k,'请输入 60 至 86400 秒');
            } else if (k === 'heartbeat') {
                if (!(n >= 5 && n < Math.floor(c.lease / 2))) return invalid(k,'至少 5 秒，且须小于注册有效期的一半（向下取整）');
            } else if (!(n >= 1 && n <= 65535)) return invalid(k,'请输入 1 至 65535');
        }
        if (c.sipPort === c.rtpPort) return invalid('rtpPort','不能与本机 SIP 端口相同');
        if (c.firstMediaPort > c.lastMediaPort) return invalid('lastMediaPort','不能小于起始端口');
        const password = el('password').value;
        if (!password && (c.video || s.saved.passwordConfigured && !el('clear').checked) &&
            (!s.saved.passwordConfigured || account.some(k => c[k] !== s.saved.config[k])))
            return invalid('password','请为当前平台填写密码');
        if (bytes(password) > 128 || password.includes('\0')) return invalid('password','密码最长 128 字节');
        return c;
    }

    function render(s) {
        const el = s.el, r = s.status, c = s.saved?.config;
        const working = s.busy || s.polling, dev = AppState.isDeveloperModeEnabled();
        const locked = !c || !dev || s.conflict;
        el('dev').textContent = dev ? '' : AppState.getDeveloperModeDisabledText();
        if (el('video').checked) el('clear').checked = false;
        reveal(el('clear-row'), s.saved?.passwordConfigured && !el('video').checked);
        el('password').disabled = el('clear').checked;
        if (!dev || el('clear').checked) el('password').value = '';
        el('editor').disabled = locked || s.busy;
        el('reset').disabled = working;
        el('refresh').disabled = working || !s.supported;
        el('save').disabled = locked || working || !s.dirty;
        el('disable').disabled = locked || working;
        el('unlink').disabled = locked || working || s.dirty;
        el('stop').disabled = !dev || working;
        el('features').disabled = s.busy;
        reveal(el('features'), r?.requested === false);
        reveal(el('disable'), c?.video === true);
        reveal(el('unlink'), c && !c.video && c.name);
        reveal(el('stop'), r?.streaming && typeof r.session === 'string' && /^[1-9]\d{0,19}$/.test(r.session) &&
            (r.session.length < 20 || r.session <= '18446744073709551615'));
        const pending = r && c && r.appliedRevision !== s.saved.revision;
        let headline = '状态未知，请刷新', detail = '';
        if (r) {
            if (r.streaming) headline = r.firstFrameSent ? '点播中，已发送首帧' : '正在准备点播';
            else if (r.cleanupPending) headline = '正在释放资源';
            else if (!r.available) headline = '保存未确认，请重载配置核对';
            else if (!r.requested) headline = '国标接入功能已关闭';
            else if (!c) headline = '请重载配置';
            else if (!c.video && !r.active) headline = '平台接入已停用';
            else if (pending) headline = '等待设备应用配置';
            else if (!r.active) headline = '信令服务未运行';
            else headline = r.registered ? '已注册，等待平台点播' : '等待平台注册';
            if (r.streaming) detail = '已发帧数' + ' ' + count(r.frames) + ' · ' + '丢帧数' + ' ' + count(r.dropped);
            else if (!r.requested) detail = '可先保存配置，再到功能配置中开启「国标接入」。';
            else if (r.registered && r.catalogSent) detail = '已发目录应答';
            else if (r.requested && c?.video && !r.registered) detail = '请检查网络、服务器地址和平台密码。';
            if (r.active && pending) detail = '运行版本与保存的配置不一致，请稍后刷新。';
            const reasons = {
                CAMERA_SETTINGS_UNAVAILABLE:'读取失败，请重载配置', CAMERA_AUTH_REJECTED:'平台拒绝注册，请核对编号、密码和认证方式。',
                CAMERA_MEMORY:'内存不足，释放内存后重试', CAMERA_WORKER_BUDGET:'任务资源不足，释放内存后重试',
                CAMERA_CAPTURE_FAILED:'采集未启动，请检查摄像头是否可用。', CAMERA_NETWORK:'请确认设备与服务器在同一可信局域网。',
                CAMERA_PROFILE:'请核对国标参数', CAMERA_BIND_REJECTED:'请核对网络和端口'
            };
            if (!r.streaming && r.requested && Object.hasOwn(reasons, r.reason)) detail = reasons[r.reason];
        }
        el('state').textContent = headline;
        el('detail').textContent = detail;
    }
    async function status(s) {
        try {
            const d = await get('status');
            if (!['requested','available','active','registered','streaming','cleanupPending','firstFrameSent'].every(k => typeof d[k] === 'boolean') ||
                typeof d.appliedRevision !== 'string' || d.streaming && !d.active)
                throw new Error();
            s.status = d;
        } catch (_) {
            s.status = null;
        }
    }
    function resume(s) {
        if (!current(s)) return;
        s.busy = s.polling = false;
        render(s);
        clearTimeout(s.timer);
        if (!document.hidden && s.supported) s.timer = setTimeout(() => refresh(s), 15000);
    }
    async function refresh(s) {
        if (!current(s) || !s.supported || s.busy || s.polling || document.hidden) return;
        s.polling = true;
        render(s);
        await status(s);
        resume(s);
    }
    async function reload(s) {
        if (!current(s) || s.busy || s.polling) return;
        const el = s.el;
        s.busy = true;
        render(s);
        try {
            if (s.dirty && !await discard() || !current(s)) return;
            s.dirty = s.supported = false;
            s.saved = s.status = null;
            for (const k of fields) el(k).value = '';
            el('password').value = el('password').placeholder = '';
            el('clear').checked = el('video').checked = false;
            el('message').textContent = '正在读取配置…';
            const caps = await get('capabilities');
            if (!current(s)) return;
            if (caps.jcGb !== true || caps.liveSettings !== true || caps.slotAvailable !== true || caps.person !== false) {
                el('message').textContent = '当前固件不支持此接入方式';
                return;
            }
            s.supported = true;
            const d = await get('config');
            if (!current(s)) return;
            if (!validRead(d)) throw new Error();
            fill(s, d);
            el('message').textContent = '';
        } catch (_) {
            if (current(s)) el('message').textContent = '读取失败，请重载配置';
        } finally {
            if (current(s) && s.supported && !s.dirty) await status(s);
            resume(s);
        }
    }
    async function commit(s, action) {
        const el = s.el;
        if (!writable(s) || s.busy || s.polling || !s.supported || el(action).disabled ||
            el(action).classList.contains('fb-hidden')) return;
        const stop = action === 'stop', unlink = action === 'unlink', save = action === 'save';
        const c = save ? draft(s) : action === 'disable' ? {...s.saved.config, video:false} : null;
        if (save && !c) return;
        const session = s.status?.session, revision = s.saved?.revision;
        const message = stop ? '只停止当前画面，平台仍可再次点播。' :
            unlink ? '清除本机的平台配置和密码？此操作无法撤销。' :
            c.video ? '设备将持续向所选平台注册，仅在平台点播时发送未加密画面。关闭网页后仍有效。' :
            save && el('clear').checked ? '停用平台接入并删除已保存的平台密码？' :
            s.saved.config.video ? '停止平台点播和注册，保留平台配置。' : '';
        let sent = false;
        s.busy = true;
        render(s);
        try {
            if (action === 'disable' && s.dirty && !await discard()) return;
            if (message && !await FBConfirm({title:el(action).textContent, message,
                requireCheck:!!c?.video, checkLabel:'我已确认平台和接收地址可信', danger:unlink})) return;
            if (!writable(s)) return;
            const body = stop ? {session} : unlink ? {revision, unlink:true} : {revision, config:c};
            if (save && el('clear').checked) body.clearPassword = true;
            else if (save && el('password').value) body.password = el('password').value;
            if (!stop) el('password').value = '';
            sent = true;
            el('message').textContent = '等待设备确认…';
            const result = await apiPostJson(base + (stop ? 'stop' : 'config'), body, 10000);
            if (!current(s)) return;
            if (!result?.success || result.degraded) throw new Error();
            if (stop) {
                if (result.data?.accepted !== true) throw new Error();
                await status(s);
                if (!current(s)) return;
                el('message').textContent = s.status?.streaming === false && !s.status.cleanupPending ?
                    '本次点播已停止' : '停止请求已受理，请刷新状态核对。';
            } else {
                const d = await get('config');
                if (!current(s)) return;
                if (!validRead(d) || d.revision !== result.data?.revision || d.revision !== String(Number(revision) + 1) ||
                    (unlink ? d.passwordConfigured || d.config.video || d.config.name || d.config.device || d.config.sipIp :
                        [...fields, 'video'].some(k => d.config[k] !== c[k]) ||
                        d.passwordConfigured !== (!body.clearPassword && !!(s.saved.passwordConfigured || body.password)))) throw new Error();
                fill(s, d);
                el('message').textContent = unlink ? '已解除绑定并回读' : '配置已保存并回读';
                await status(s);
            }
        } catch (_) {
            if (!current(s) || !sent) return;
            if (!stop) s.conflict = true;
            s.status = null;
            el('message').textContent = stop ? '停止未确认，请刷新状态' : '保存未确认，请重载配置核对';
        } finally {
            resume(s);
        }
    }
    function hide() {
        if (!state) return;
        const s = state;
        state = null;
        clearTimeout(s.timer);
        s.observer?.disconnect();
        s.el('password').value = '';
        s.el('editor').disabled = true;
    }
    function mount() {
        const page = document.getElementById('camera-page');
        if (!page || AppState.currentPage !== 'camera' || page === state?.page) return;
        hide();
        const el = k => page.querySelector('#gb-' + k);
        const app = document.getElementById('app-container');
        const s = state = {el, page, app};
        if (app) {
            s.observer = new MutationObserver(() => {
                if (state === s && app.classList.contains('fb-hidden')) hide();
            });
            s.observer.observe(app, {attributes:true, attributeFilter:['class']});
        }
        makeFields(s);
        el('editor').oninput = e => {
            if (!current(s) || s.busy) return;
            const k = e.target.id.slice(3);
            if (k === 'platform') platform(s);
            if (k === 'platform' || account.includes(k)) {
                el('password').value = '';
                el('password').placeholder = '请为当前平台填写密码';
            }
            s.dirty = true;
            el('message').textContent = '修改未保存';
            render(s);
        };
        for (const k of ['save','disable','stop','unlink']) el(k).onclick = () => commit(s, k);
        el('features').onclick = () => AppState.changePage('features');
        el('refresh').onclick = () => refresh(s);
        el('reset').onclick = () => reload(s);
        return reload(s);
    }
    window.addEventListener('pagehide', hide);
    window.addEventListener('pageshow', e => { if (e.persisted) mount(); });
    window.addEventListener('beforeunload', e => {
        if (state?.dirty) { e.preventDefault(); e.returnValue = ''; }
    });
    document.addEventListener('visibilitychange', () => {
        if (!state) return;
        if (document.hidden) clearTimeout(state.timer);
        else refresh(state);
    });
    AppState.onPageHide('camera', hide);
    AppState.registerModule('camera', {
        loadCameraPage: mount,
        updateCameraDeveloperMode() { if (state) render(state); },
        async confirmCameraLeave() {
            if (state?.busy && state?.saved) return false;
            return !state?.dirty || discard();
        }
    });
})();
