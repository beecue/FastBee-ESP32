(function () {
    'use strict';
    const base = '/api/camera/';
    const groups = {
        basic: {peripheralId:'绑定外设', name:'通道名称'},
        account: {
            device:'设备编号', channel:'通道编号', server:'SIP 服务器编号', domain:'SIP 域',
            realm:'认证域 Realm', sipIp:'SIP 服务器 IPv4', mediaIp:'媒体服务器 IPv4', serverPort:'SIP 服务器端口'
        },
        network: {
            algorithm:'认证算法', sipPort:'本地 SIP 端口', rtpPort:'本地 RTP 端口',
            firstMediaPort:'媒体起始端口', lastMediaPort:'媒体结束端口',
            lease:'注册有效期（秒）', heartbeat:'心跳间隔（秒）'
        },
        limits: {hours:'统计周期（小时）', threshold:'达到次数'}
    };
    const labels = Object.assign({video:'国标视频', person:'人形检测'}, ...Object.values(groups));
    const codes = ['device', 'channel', 'server'];
    // Keep the bit order in sync with the device's event mask.
    const eventNames = {
        person_enter:'人形出现', person_leave:'人形离开', person_stay:'持续有人', person_absent:'持续无人',
        person_count_reached:'人形出现次数达标', init_failed:'初始化失败', capture_error:'采集异常', recovered:'恢复正常'
    };
    const eventBits = Object.keys(eventNames);
    const reasons = {
        CAMERA_SLOT_INVALID:'插槽不可用，请核对板型',
        OWNER_UNAVAILABLE:'暂时无法读取状态快照',
        CAMERA_DISABLE_NOT_SAVED:'停用未保存，重启后可能恢复',
        CAMERA_DETACH_RETRY:'已停用，请重试外设变更',
        CAMERA_CLEANUP_PENDING:'正在释放资源',
        CAMERA_WORKER_BUDGET:'任务资源不足，释放内存后重试', CAMERA_BIND_REJECTED:'绑定未通过',
        CAMERA_WORKER_UNAVAILABLE:'采集未启动，释放内存后重试',
        CAMERA_RESTART_REQUIRED:'重启后生效',
        CAMERA_SETTINGS_UNAVAILABLE:'通道异常，请刷新',
        CAMERA_CREDENTIAL_UNAVAILABLE:'请核对平台认证',
        CAMERA_PROFILE_INVALID:'请核对国标参数',
        CAMERA_RETRY_LIMIT:'重试已达上限，核对网络和平台后重启国标',
        CAMERA_SOCKET:'请核对网络和端口',
        CAMERA_CONCURRENCY_UNAVAILABLE:'未验证并发，请二选一',
        CAMERA_PERSON_UNAVAILABLE:'人形检测不可用，检查模型和内存',
        CAMERA_PERSON_CLEANUP:'正在释放检测资源',
        CAMERA_ENCODER_CLEANUP:'正在释放编码器',
        CAMERA_NETWORK_CHANGED:'联网后重新点播',
        CAMERA_NETWORK_UNAVAILABLE:'联网后检查注册',
        CAMERA_REGISTRATION_TIMEOUT:'注册超时，核对平台地址',
        CAMERA_RETRY_WAIT:'等待重连',
        CAMERA_STREAM_SUSPENDED:'上行暂停，检查网络',
        CAMERA_MEMORY:'内存不足，释放内存后重试',
        CAMERA_BUSY:'设备忙，请稍后重试',
        CAMERA_PERSON_MODEL_ERROR:'推理失败，检查模型',
        CAMERA_PERSON_TIMEOUT:'检测超时，稍后更新状态',
        CAMERA_RELEASE_STUCK:'资源释放超时，请重启'
    };
    const limit = 4294967295;
    const numbers = {serverPort:65535, sipPort:65535, rtpPort:65535, firstMediaPort:65535,
        lastMediaPort:65535, lease:86400, heartbeat:43200, hours:limit, threshold:limit};
    const algorithms = {sha256: 'SHA-256', md5: 'MD5', legacy: 'MD5（无 qop）'};
    const diagnostics = {requested:'已启用', active:'运行中', cleanupPending:'正在释放资源', registered:'平台注册', catalogSent:'已发目录应答',
        streaming:'视频上行', firstFrameSent:'已发送首帧', dropped:'丢帧数', freeInternal:'内部空闲（B）',
        largest:'最大连续块（B）', psram:'空闲 PSRAM（B）', detecting:'检测中',
        reason:'运行说明'};
    const keys = Object.keys(labels);
    const yes = value => value === true ? '是' : value === false ? '否' : '未知';
    const number = value => Number.isSafeInteger(value) && value >= 0 ? value : '未知';
    const get = async path => {
        const res = await apiGetSilentFresh(base + path);
        if (!res?.success || res.degraded || !res.data) throw res || new Error();
        return res.data;
    };
    async function post(path, body, timeout = 10000) {
        const res = await apiPostJson(path, body, timeout);
        if (!res?.success) throw res;
        return res.data;
    }
    function ipv4(ip) {
        const octets = ip.split('.');
        return octets.length === 4 && octets.every(v => /^(0|[1-9]\d{0,2})$/.test(v) && +v <= 255) &&
            +octets[0] > 0 && +octets[0] < 224 && +octets[0] !== 127;
    }
    function invalid(c) {
        if (!c.peripheralId) return 'peripheralId';
        if (!c.name.trim() || new TextEncoder().encode(c.name).length > 96) return 'name';
        for (const key in groups.limits) {
            if (!Number.isInteger(c[key]) || c[key] < 1 || c[key] > limit) return key;
        }
        if (!c.video) return '';
        for (const key of codes) if (!/^\d{20}$/.test(c[key])) return key;
        if (!/^[a-z0-9.-]{1,63}$/i.test(c.domain)) return 'domain';
        if (!/^[ -~]{1,64}$/.test(c.realm) || /["\\:]/.test(c.realm)) return 'realm';
        for (const key of ['sipIp', 'mediaIp']) if (!ipv4(c[key])) return key;
        for (const key in numbers) {
            if (!Number.isInteger(c[key]) || c[key] < 1 || c[key] > numbers[key]) return key;
        }
        if (c.sipPort === c.rtpPort) return 'rtpPort';
        if (c.lastMediaPort < c.firstMediaPort) return 'lastMediaPort';
        if (c.lease < 60) return 'lease';
        if (c.heartbeat < 5 || c.heartbeat >= Math.floor(c.lease / 2)) return 'heartbeat';
        return '';
    }
    let state;
    const current = s => state === s && s.page.isConnected && AppState.currentPage === 'camera';
    const writable = s => current(s) && AppState.isDeveloperModeEnabled();
    const frameBytes = 320 * 240 * 2;
    const waiting = '等待摄像头出图…';
    const expired = '登录已失效或权限不足，请重新登录后刷新';
    // Older concurrent firmware only advertises GB + detection. It cannot
    // switch settings in place or serve a local preview during GB standby.
    const bound = s => !!s.saved?.config.peripheralId && s.localIds?.includes(s.saved.config.peripheralId);
    const live = s => s.liveSettings === true && bound(s);
    const needsPlatform = s => !s.saved.passwordConfigured || !!invalid({...s.saved.config, video:true});
    const denied = e => e?.status === 401 || e?.status === 403;
    const explain = code => typeof code === 'string' && Object.prototype.hasOwnProperty.call(reasons, code) ? reasons[code] :
        code ? '请查看运行诊断' : '';
    function liveControls(s) {
        const el = s.el, enabled = live(s);
        el('live-controls').classList.toggle('fb-hidden', !enabled);
        el('save-hint').textContent = enabled && el('peripheralId').value === s.saved.config.peripheralId ?
            '修改平台或认证会重连。' : '修改前请停用，保存后重启生效。';
        if (!enabled) return;
        const config = s.saved.config, status = s.status || {};
        const selected = key => config[key] ? '已启用' : '未启用';
        const video = s.streaming ? '正在上行' : status.registered ? '已注册，等待平台点播' :
            config.video ? '未注册，检查平台和网络' : '等待启用';
        const person = s.detecting ? '检测中' : config.person ? '等待检测启动' : '等待启用';
        for (const key of ['video','person']) {
            const reason = explain(status[key + 'Reason']);
            const detail = !s.ready ? '运行状态未知' : key === 'video' ? video : person;
            el(key + '-state').textContent = [selected(key), detail, reason].filter(Boolean).join(' · ');
            el('toggle-' + key).disabled = !writable(s) || !s.requested || !s.ready || s.busy ||
                s.polling || s.dirty || s.conflict || !!s.pendingRevision;
        }
        el('toggle-video').textContent = config.video ? '停用国标' : needsPlatform(s) ? '配置国标' : '启用国标';
        el('toggle-person').textContent = config.person ? '停止检测' : '启用检测';
        el('status').disabled = s.busy || s.polling;
        const applied = !s.ready ? '运行版本待确认' : status.appliedRevision === s.saved.revision ?
            '当前版本已应用' : s.pendingRevision === s.saved.revision ? '已保存，等待应用' : '版本待核对';
        const guidance = s.conflict ? '请刷新配置' : s.dirty ? '修改未保存' :
            status.requested === false ? '请先启用摄像头功能' : '更新状态不影响预览';
        const reason = [status.personReason,status.videoReason].includes(status.reason) ? '' : explain(status.reason);
        el('application').textContent = [applied, reason, guidance].filter(Boolean).join(' · ');
    }
    function localControls(s) {
        const el = s.el;
        el('local').classList.toggle('fb-hidden', !s.local);
        const reason = !bound(s) ? '请先绑定摄像头并保存' :
            !s.requested ? '请先启用摄像头功能并刷新状态' :
            !s.ready ? '摄像头未就绪，请查看运行诊断' :
            live(s) ? '' :
            s.saved?.config.video && !s.streaming ? '国标待机，点播后更新状态' :
            s.saved?.config.person && !s.detecting ? '人形检测尚未运行，请查看运行诊断' : '';
        if (s.watch && reason && !(live(s) && s.snapshotUnavailable)) return endWatch(s);
        el('watch').disabled = !s.watch && (!s.local || !!reason || s.busy);
        el('watch').textContent = s.watch ? '停止预览' : s.notice ? '重试预览' : '开始预览';
        el('watch').classList.toggle('fb-btn-primary', !s.watch);
        el('watch').classList.toggle('fb-btn-secondary', !!s.watch);
        if (!s.watch) el('live-state').textContent = s.notice || reason || '可开始预览';
        else if (live(s)) showPreviewState(s, s.watch);
    }
    function showPreviewState(s, w) {
        const node = s.el('live-state');
        let text = w.count ? '正在预览' : live(s) && s.status?.previewPending === true ? '等待新帧…' : waiting;
        if (w.backoff) text = '设备繁忙，稍后重试';
        else if (live(s) && s.status?.previewLimited === true) text += ' · 资源不足，已降低取帧频率';
        if (node.textContent !== text) node.textContent = text;
    }
    function blank(s, caption) {
        const el = s.el;
        el('screen').width = 320;
        el('cover').style.display = 'grid';
        el('caption').textContent = caption;
        el('rate').textContent = '— 帧/秒';
    }
    function endWatch(s, notice = '') {
        const w = s.watch;
        s.watch = null;
        if (w) {
            clearTimeout(w.next);
            clearTimeout(w.deadline);
            clearTimeout(w.stale);
            w.controller?.abort();
            w.reader?.cancel().catch(() => {});
            w.image.data.fill(0);
            w.bytes.fill(0);
        }
        s.notice = notice;
        blank(s, notice ? '预览已中断' : '预览已关闭');
        localControls(s);
    }
    function viewing(s, w) {
        return s.watch === w && current(s) && !document.hidden && !w.app?.classList.contains('fb-hidden');
    }
    function toggleWatch(s) {
        if (s.watch) return endWatch(s);
        if (!current(s) || document.hidden || s.el('watch').disabled) return;
        const ctx = s.el('screen').getContext('2d');
        if (!ctx) return endWatch(s, '请更换浏览器');
        const app = document.getElementById('app-container');
        if (app?.classList.contains('fb-hidden')) return;
        const w = s.watch = {app, ctx, image:ctx.createImageData(320, 240), bytes:new Uint8Array(frameBytes),
            since:performance.now(), count:0};
        s.notice = '';
        localControls(s);
        blank(s, waiting);
        showPreviewState(s, w);
        nextFrame(s, w);
    }
    async function nextFrame(s, w) {
        if (!viewing(s, w)) return;
        const started = performance.now();
        const timeout = live(s) && s.status?.previewLimited === true ?
            '等待画面超时，释放内存后重试' : '等待画面超时，检查网络';
        const remaining = 10000 - (started - w.since);
        if (remaining <= 0) return endWatch(s, timeout);
        const controller = w.controller = new AbortController();
        w.deadline = setTimeout(() => {
            if (s.watch === w) endWatch(s, timeout);
        }, Math.min(4500, remaining));
        let delay = 500;
        try {
            const response = await fetch(base + 'preview', {
                method:'POST', mode:'same-origin', credentials:'same-origin', cache:'no-store', redirect:'error',
                headers:{'Content-Type':'application/json'}, body:'{"view":true}', signal:controller.signal
            });
            if (!viewing(s, w)) {
                controller.abort();
                return;
            }
            if (response.status === 202) {
                controller.abort();
                w.backoff = false;
                showPreviewState(s, w);
            } else if (live(s) && [429,503].includes(response.status) && (w.retries || 0) < 2) {
                controller.abort();
                w.retries = (w.retries || 0) + 1;
                w.backoff = true;
                delay = w.retries * 2000;
                showPreviewState(s, w);
            } else if (response.status !== 200) {
                const messages = {401:expired, 403:expired, 409:'当前无法预览，请查看运行诊断',
                    429:'请求受限，请稍后重试', 503:'设备繁忙，待内存释放后重试'};
                return endWatch(s, messages[response.status] || '读取画面失败，请重试');
            } else {
                const invalidFrame = '画面格式或长度异常，请重试';
                if (response.headers.get('Content-Type')?.split(';')[0].trim().toLowerCase() !== 'application/octet-stream' ||
                    !response.body) return endWatch(s, invalidFrame);
                const reader = w.reader = response.body.getReader();
                let size = 0;
                for (;;) {
                    const {value, done} = await reader.read();
                    if (!viewing(s, w)) return;
                    if (done) break;
                    if (size + value.length > frameBytes) return endWatch(s, invalidFrame);
                    w.bytes.set(value, size);
                    size += value.length;
                }
                w.reader = null;
                if (size !== frameBytes) return endWatch(s, invalidFrame);
                const rgba = w.image.data;
                for (let i = 0, j = 0; i < size; i += 2) {
                    const pixel = w.bytes[i] | (w.bytes[i + 1] << 8);
                    const r = pixel >> 11, g = (pixel >> 5) & 63, b = pixel & 31;
                    rgba[j++] = (r << 3) | (r >> 2);
                    rgba[j++] = (g << 2) | (g >> 4);
                    rgba[j++] = (b << 3) | (b >> 2);
                    rgba[j++] = 255;
                }
                w.ctx.putImageData(w.image, 0, 0);
                w.retries = 0;
                w.backoff = false;
                const now = w.since = performance.now();
                // A short 202 between frames should not flash the cover.
                // Clear a stalled picture even if the next fetch is pending.
                clearTimeout(w.stale);
                w.stale = setTimeout(() => {
                    if (!viewing(s, w)) return;
                    w.count = 0;
                    blank(s, waiting);
                    showPreviewState(s, w);
                }, 1800);
                if (!w.count) {
                    w.first = now;
                    s.el('cover').style.display = 'none';
                } else {
                    s.el('rate').textContent = (1000 * w.count / (now - w.first)).toFixed(1) + ' 帧/秒';
                }
                ++w.count;
                showPreviewState(s, w);
                delay = Math.min(1500, Math.max(350, (now - started) * 1.25));
            }
        } catch (_) {
            if (viewing(s, w)) endWatch(s, '连接中断，请检查网络后重试');
            return;
        } finally {
            clearTimeout(w.deadline);
        }
        if (viewing(s, w)) {
            const elapsed = performance.now() - started;
            if (live(s)) delay = Math.max(delay, s.status?.previewLimited === true ? 1000 : 500);
            const next = w.backoff ? delay : Math.max(100, delay - elapsed);
            w.next = setTimeout(() => nextFrame(s, w), Math.min(next, Math.max(0, 10000 - (performance.now() - w.since))));
        }
    }
    function begin(s) {
        s.busy = true;
        update(s);
    }
    function finish(s, refresh = false) {
        if (!current(s)) return;
        s.busy = false;
        update(s);
        return refresh ? poll(s) : schedule(s);
    }
    function hide() {
        if (!state) return;
        state.observer?.disconnect();
        endWatch(state);
        clearTimeout(state.timer);
        state.el('secret').value = '';
        state = null;
    }
    function tab(s, index) {
        s.tabs.forEach((button, i) => {
            const selected = i === index;
            button.setAttribute('aria-selected', String(selected));
            button.tabIndex = selected ? 0 : -1;
            button.classList.toggle('active', selected);
            document.getElementById(button.getAttribute('aria-controls')).classList.toggle('active', selected);
        });
        s.el('actions').classList.toggle('fb-hidden', index === 2);
    }
    function fields(s, group) {
        s.el(group).replaceChildren();
        for (const key in groups[group]) {
            const div = document.createElement('div');
            div.className = 'fb-form-group';
            const label = document.createElement('label');
            label.textContent = labels[key];
            const input = document.createElement(['peripheralId','algorithm'].includes(key) ? 'select' : 'input');
            input.id = label.htmlFor = 'cam-' + key;
            if (key in numbers) {
                input.type = 'number';
                input.max = numbers[key];
                input.min = key === 'lease' ? 60 : key === 'heartbeat' ? 5 : 1;
            } else if (codes.includes(key)) {
                input.inputMode = 'numeric';
                input.placeholder = '20 位数字，保留前导零';
            } else if (key === 'algorithm') {
                for (const value in algorithms) input.add(new Option(algorithms[value], value));
            } else if (key !== 'peripheralId') input.type = 'text';
            div.append(label, input);
            s.el(group).append(div);
        }
    }
    function update(s) {
        localControls(s);
        liveControls(s);
        const el = s.el, dev = writable(s), busy = s.busy || s.polling;
        const video = el('video').checked, person = el('person').checked;
        const locked = !dev || s.busy || !s.saved;
        for (const input of s.page.querySelectorAll('input,select')) input.disabled = locked;
        el('dev').textContent = dev ? '' : AppState.getDeveloperModeDisabledText();
        el('refresh').disabled = busy;
        el('stop').disabled = !dev || busy || !s.session;
        el('disable').disabled = !dev || busy || !s.requested;
        const block = locked || busy || s.dirty || s.conflict || !!s.pendingRevision || !s.saved?.config.peripheralId;
        el('unlink').disabled = el('sources').disabled = el('add').disabled = block;
        el('source').disabled = block || !s.catalog;
        el('target').disabled = el('source').disabled || s.existing;
        el('create').disabled = el('source').disabled || !s.canDraft;
        const dual = video && person && !s.concurrent;
        el('modes').textContent = dual ? reasons.CAMERA_CONCURRENCY_UNAVAILABLE :
            s.person && !s.concurrent ? '国标上行和人形检测二选一' : '';
        el('save').disabled = locked || busy || !s.dirty || s.conflict || !!s.pendingRevision || dual;
        el('clear').disabled = locked || !s.saved.passwordConfigured || video;
        el('secret').disabled = locked || el('clear').checked;
        // Keep an unsupported saved setting visible until the user explicitly clears it.
        el('person').disabled = locked || (!s.person && !person);
        const hideField = (key, hidden) => el(key).classList.toggle('fb-hidden', hidden);
        hideField('credentials', !video && !s.saved?.passwordConfigured);
        hideField('sip', !video);
        hideField('standby', video);
        hideField('counter', !person);
        hideField('person-options', !s.person && !s.saved?.config.person);
        hideField('no-person', !!s.person);
        el('no-person').textContent = s.saved ? '固件无人形检测' : '检测能力待确认';
    }
    function render(s, data, transient = false) {
        const el = s.el;
        s.status = data;
        s.snapshotUnavailable = transient || (data.available === false && data.requested === true &&
            !data.cleanupPending && data.reason === 'OWNER_UNAVAILABLE');
        s.requested = data.requested === true;
        // Idle channels can start preview without GB registration or detection.
        s.ready = data.available === true && !data.cleanupPending;
        s.streaming = data.streaming === true;
        s.detecting = data.detecting === true;
        if (s.ready && s.pendingRevision && data.appliedRevision === s.pendingRevision) {
            s.pendingRevision = null;
        }
        localControls(s);
        if (data.available === false) {
            // The route can still sample heap metrics without a camera owner.
            const {freeInternal, largest, psram, reason} = data;
            data = {available:false, freeInternal, largest, psram, reason, requested:data.requested};
        }
        const session = data.session;
        s.session = data.streaming === true && typeof session === 'string' && /^[1-9]\d{0,19}$/.test(session) ? session : null;
        el('link').textContent = '已注册 ' + yes(data.registered) + ' · 上行 ' +
            (data.streaming === true ? '1' : data.streaming === false ? '0' : '–') + '/1';
        el('count').textContent = '本期 ' + number(data.count) + ' 次 · 剩余秒数 ' + number(data.remaining);
        el('state').replaceChildren();
        function row(key, text) {
            const node = document.createElement('div');
            node.textContent = key + ' · ' + text;
            el('state').append(node);
        }
        row('接口已编译', s.saved ? '是' : '待确认');
        row('可读取状态快照', yes(data.available));
        if (s.person) row('人形状态', typeof data.presence === 'boolean' && data.detecting === true ?
            (data.presence ? '有人' : '无人') + '，持续 ' + number(data.presenceSeconds) + ' 秒' : '未知');
        row('回读版本', s.saved?.revision || '未知');
        if (live(s)) {
            row('运行版本', typeof data.appliedRevision === 'string' ? data.appliedRevision : '待确认');
            row('预览等帧', yes(data.previewPending));
            row('预览限速', yes(data.previewLimited));
            row('国标说明', explain(data.videoReason) || '—');
            row('检测说明', explain(data.personReason) || '—');
        }
        row('MQTT 事件发布', typeof data.published === 'boolean' && data.publishSource ?
            data.publishSource + (data.published ? '，本机调用成功，平台接收待核实' : '，本机调用失败') : '暂无有效记录');
        for (const key in diagnostics) {
            const v = data[key];
            row(diagnostics[key], key === 'reason' && typeof v === 'string' ? reasons[v] || v || '—' :
                typeof v === 'boolean' ? yes(v) : number(v));
        }
    }
    function schedule(s) {
        clearTimeout(s.timer);
        if (current(s) && !document.hidden && !s.busy && !s.polling) {
            s.timer = setTimeout(() => poll(s), 15000);
        }
    }
    async function poll(s) {
        if (!current(s) || document.hidden || s.busy || s.polling) return;
        s.polling = true;
        update(s);
        try {
            const data = await get('status');
            if (current(s) && !s.busy) render(s, data);
        } catch (e) {
            if (current(s)) {
                if (denied(e)) endWatch(s, expired);
                render(s, {reason:denied(e) ? expired : '状态读取失败'}, !denied(e));
            }
        } finally {
            if (current(s)) {
                s.polling = false;
                update(s);
                schedule(s);
            }
        }
    }
    function validRead(saved) {
        const c = saved?.config;
        return typeof saved?.revision === 'string' && saved.revision && typeof saved.passwordConfigured === 'boolean' &&
            c && Object.keys(c).length === keys.length && keys.every(k =>
                k in numbers ? Number.isSafeInteger(c[k]) :
                k === 'video' || k === 'person' ? typeof c[k] === 'boolean' : typeof c[k] === 'string') &&
            Object.prototype.hasOwnProperty.call(algorithms, c.algorithm);
    }
    function fill(s, saved) {
        const el = s.el, c = saved.config;
        for (const key of keys) {
            if (typeof c[key] === 'boolean') el(key).checked = c[key];
            else el(key).value = String(c[key]);
        }
        el('secret').value = '';
        el('secret-state').textContent = saved.passwordConfigured ? '已设置，留空不变' : '未设置';
        el('clear').checked = false;
        el('title').textContent = el('peripheralId').value ? el('peripheralId').selectedOptions[0].text : '未绑定外设';
        s.saved = saved;
        resetWizard(s);
        s.dirty = s.conflict = false;
    }
    function resetWizard(s) {
        s.catalog = s.canDraft = false;
        s.link = null;
        s.el('create').textContent = '填入禁用草稿';
        for (const key of ['source', 'target']) s.el(key).replaceChildren(new Option('请选择', ''));
        s.el('preview').textContent = '通道变更后请重读';
    }
    async function readEventSummary(s) {
        const caps = await get('capabilities');
        if (!current(s)) return;
        const p = caps.peripherals?.find(row => row.id === s.saved.config.peripheralId);
        s.bound = p?.enabled === true;
        const rules = p?.eventRules;
        const known = Array.isArray(rules) && rules.length <= eventBits.length &&
            rules.every(r => Number.isInteger(r?.index) && eventBits[r.index]) &&
            new Set(rules.map(r => r.index)).size === rules.length;
        s.eventRules = known ? rules : [];
        s.eventMask = known && Number.isInteger(p.eventMask) &&
            p.eventMask >= 0 && p.eventMask <= 255 ? p.eventMask : null;
        s.eventTopics = number(caps.eventTopicCount);
    }
    function previewDraft(s, selectTarget = false) {
        const el = s.el, source = el('source'), target = el('target');
        const suffix = source.value.split(':').pop(), bit = eventBits.indexOf(suffix);
        const rule = s.eventRules.find(r => r.index === bit);
        const marked = s.eventMask & (1 << bit);
        s.existing = !!(marked || rule);
        s.link = null;
        s.canDraft = false;
        el('create').textContent = '填入禁用草稿';
        if (s.existing || selectTarget) {
            target.value = s.existing ? rule?.targetPeriphId || '' :
                bit === 0 ? 'cam_person' : bit === 4 ? 'cam_count' : 'cam_' + suffix;
            if (!target.value) target.value = '';
        }
        let message;
        if (!source.value) message = '请选择摄像头事件';
        else if (bit < 0 || s.eventMask === null) message = '同源规则状态未知，请重读。';
        else if (s.existing) {
            message = '已有同源规则';
            if (rule?.name) message += ' · ' + rule.name + ' → ' + (rule.targetPeriphId || '自定义') +
                (rule.enabled ? '（已启用）' : '（已停用）');
            if (marked && !rule?.multiple && rule?.id === 'exec_camera_' + suffix &&
                typeof rule.revision === 'string' && /^[1-9]\d{0,19}$/.test(rule.revision) &&
                typeof rule.enabled === 'boolean' && typeof rule.reportAfterExec === 'boolean' && rule.targetPeriphId) {
                s.link = rule;
                el('create').textContent = rule.enabled ? '停用模板' : '启用模板并上报';
                message += '上报 ' + yes(rule.reportAfterExec) + '。';
                if (!target.value) message += '设备事件不可用。';
                s.canDraft = rule.enabled || (s.bound && s.sources.includes(source.value) && !!target.value && s.eventTopics === 1);
            } else message += '，请到自动化中核对。';
        } else if (!s.bound) message = '请启用摄像头外设。';
        else if (target.length < 2) message = '请添加并启用设备事件。';
        else if (!target.value) message = '未发现同源规则，请选目标。';
        else {
            s.canDraft = true;
            message = source.selectedOptions[0].text + ' → ' + target.selectedOptions[0].text +
                '。未发现同源规则，草稿不上报。';
        }
        el('preview').textContent = message + ' MQTT 事件主题数量为 ' + s.eventTopics +
            (s.eventTopics === 1 ? '，请上线后测试。' :
                '，仅允许禁用草稿或停用，请核对协议。');
    }
    async function readSources(s) {
        if (!writable(s) || s.el('sources').disabled) return;
        resetWizard(s);
        begin(s);
        const el = s.el, prefix = 'cam:' + s.saved.config.peripheralId + ':';
        el('preview').textContent = '正在读取事件…';
        try {
            const events = await apiGetSilentFresh('/api/periph-exec/events/dynamic');
            if (!current(s)) return;
            const targets = await apiGetSilentFresh('/api/peripherals', {compact:1, type:'DEVICE_EVENT', pageSize:50});
            if (!current(s)) return;
            if ([events, targets].some(r => !r?.success || r.degraded || !Array.isArray(r.data) ||
                r.total > r.data.length)) throw new Error();
            await readEventSummary(s);
            if (!current(s)) return;
            for (const row of events.data) {
                if (row.category === '摄像头' && typeof row.id === 'string' && row.id.startsWith(prefix) &&
                    eventBits.includes(row.id.slice(prefix.length))) el('source').add(new Option(row.name, row.id));
            }
            s.sources = [...el('source').options].map(o => o.value);
            // Keep a stop path for a disabled instance or an unavailable target.
            for (const rule of s.eventRules) {
                const id = prefix + eventBits[rule.index];
                if (rule.enabled && rule.revision && !s.sources.includes(id))
                    el('source').add(new Option(rule.name + '（来源不可用）', id));
            }
            for (const row of targets.data) {
                if (row.type === 60 && row.enabled === true && typeof row.id === 'string' && row.id &&
                    !/^(cam:|exec_|mc:|modbus:)/.test(row.id)) el('target').add(new Option(row.name + ' · ' + row.id, row.id));
            }
            s.catalog = el('source').length > 1;
            if (s.catalog) previewDraft(s);
            else el('preview').textContent = '无来源，请核对外设';
        } catch (_) {
            if (current(s)) el('preview').textContent = '读取失败，请重试';
        } finally {
            finish(s);
        }
    }
    function loadEditor(name) {
        return new Promise((resolve, reject) => {
            const timer = setTimeout(reject, 15000);
            ModuleLoader.loadModule(name, () => { clearTimeout(timer); resolve(); });
        });
    }
    async function addTarget(s) {
        if (!writable(s) || s.el('add').disabled) return;
        begin(s);
        try {
            await loadEditor('peripherals');
            if (!writable(s)) return;
            await AppState.changePage('peripheral');
            if (AppState.currentPage === 'peripheral' && document.getElementById('add-peripheral-btn'))
                await AppState.openPeripheralModal(false, null, 'camera');
        } catch (_) {
            if (current(s)) s.el('preview').textContent = '请手动添加设备事件';
        } finally {
            finish(s);
        }
    }
    async function createDraft(s) {
        const el = s.el;
        if (!writable(s) || el('create').disabled) return;
        const eventId = el('source').value;
        const draft = {eventId, targetPeriphId:el('target').value, name:eventNames[eventId.split(':').pop()]};
        const link = s.link;
        begin(s);
        try {
            if (!await FBConfirm({title:el('create').textContent, message:el('preview').textContent +
                (link ? link.enabled ? ' 确认停用？' : ' 确认触发时上报？' : ' 需手动保存。')})) return;
            if (!writable(s)) return;
            if (link) {
                const {id, revision, targetPeriphId} = link;
                const enabled = !link.enabled;
                const cameraLink = {id, revision, targetPeriphId, enabled, reportAfterExec:enabled, eventId};
                await post('/api/periph-exec/update', {cameraLink});
                if (!current(s)) return;
                await readEventSummary(s);
                if (!current(s)) return;
                previewDraft(s);
                if (s.link?.id !== id || s.link.revision === revision || s.link.targetPeriphId !== targetPeriphId ||
                    s.link.enabled !== enabled || s.link.reportAfterExec !== enabled) throw new Error();
                el('preview').textContent = '模板已保存并回读。' + el('preview').textContent;
                return;
            }
            await loadEditor('periph-exec');
            if (!writable(s)) return;
            if (typeof AppState.openCameraRuleDraft !== 'function') throw new Error();
            const topics = s.eventTopics;
            s.canDraft = false;
            try {
                await readEventSummary(s);
            } catch (_) {
                if (current(s)) {
                    s.eventMask = null;
                    s.eventTopics = '未知';
                    previewDraft(s);
                }
                return;
            }
            if (!writable(s)) return;
            previewDraft(s);
            if (!s.canDraft || s.existing) return;
            if (topics !== s.eventTopics) {
                el('preview').textContent = '主题已变化，请确认。' + el('preview').textContent;
                return;
            }
            await AppState.changePage('periph-exec');
            if (AppState.currentPage === 'periph-exec') await AppState.openCameraRuleDraft(draft);
        } catch (_) {
            if (current(s) && link) {
                resetWizard(s);
                el('preview').textContent = '变更未确认，请重读并核对规则和主题';
            }
            else if (current(s)) el('preview').textContent = '自动化页面不可用';
            else if (AppState.currentPage === 'periph-exec') Notification.error('草稿打开失败');
        } finally {
            finish(s);
        }
    }
    async function save(s, config, warning, single = false) {
        const el = s.el, revision = s.saved.revision;
        const body = config ? {revision, config} : {revision, unlink:true};
        begin(s);
        try {
            if (warning && !await FBConfirm({title:config ? '确认保存' : '管理员解除通道绑定',
                danger:true, message:warning})) return;
            if (!writable(s) || document.hidden) return;
            if (single && (!live(s) || s.conflict || s.dirty || revision !== s.saved.revision)) return;
            if (!config || config.peripheralId !== s.saved.config.peripheralId) endWatch(s);
            if (!config) s.conflict = true;
            else if (!single && el('clear').checked) body.clearPassword = true;
            else if (!single && el('secret').value) body.password = el('secret').value;
            el('message').textContent = '正在保存…';
            const data = await post(base + 'config', body);
            if (!current(s)) return;
            el('secret').value = '';
            s.conflict = true;
            const saved = await get('config');
            if (!current(s)) return;
            if (!validRead(saved) || saved.revision !== data?.revision || saved.revision === revision ||
                (config ? keys.some(k => saved.config[k] !== config[k]) ||
                    saved.passwordConfigured !== (!body.clearPassword && !!(s.saved.passwordConfigured || body.password)) :
                    saved.passwordConfigured || saved.config.peripheralId || saved.config.video || saved.config.person))
                throw new Error();
            fill(s, saved);
            s.pendingRevision = live(s) && data.restartRequired === false ? saved.revision : null;
            el('message').textContent = config ? '已保存并回读。' + (data.restartRequired ? '请重启核对' : '请查看诊断') :
                '解绑已回读。重启后核对规则再删外设';
        } catch (e) {
            if (!current(s)) return;
            if (denied(e)) {
                endWatch(s, expired);
                s.conflict = true;
                el('message').textContent = expired;
                return;
            }
            if (!config) {
                el('message').textContent = '解绑未确认，请刷新';
                return;
            }
            const codes = [e?.data?.error, e?.data?.message, e?.message, e?.code];
            if (codes.includes('CAMERA_CONCURRENCY_UNAVAILABLE')) {
                s.concurrent = false;
                s.liveSettings = false;
                el('message').textContent = reasons.CAMERA_CONCURRENCY_UNAVAILABLE;
                return;
            }
            if ((codes.includes('CAMERA_BUSY') || codes.includes('CONFIG_BUSY')) && !s.conflict) {
                el('message').textContent = live(s) || codes.includes('CONFIG_BUSY') ?
                    '设备忙，请稍后重试' : '请先停用摄像头';
                return;
            }
            if (!e?.status || e.status >= 500 || e.status === 409 || /revision|conflict/i.test(e?.message || e?.code || ''))
                s.conflict = true;
            el('message').textContent = codes.includes('CAMERA_MEMORY') ? '内存不足，保存未确认，请刷新' :
                s.conflict ? '版本或回读异常，请刷新' : '保存未确认，请核对配置';
        } finally {
            await finish(s, true);
        }
    }
    async function reload(s) {
        endWatch(s);
        if (s.busy || s.polling) return;
        const el = s.el;
        begin(s);
        try {
            if (s.dirty && !await FBConfirm({title:'刷新配置', message:'放弃未保存的修改？'})) return;
            if (!current(s)) return;
            s.liveSettings = false;
            s.concurrent = false;
            s.local = false;
            s.localIds = [];
            s.conflict = true;
            s.pendingRevision = null;
            s.status = null;
            const caps = await get('capabilities');
            if (!current(s)) return;
            s.local = caps.localPreview === true;
            s.ready = false;
            const saved = await get('config');
            if (!current(s)) return;
            if (!validRead(saved) || typeof caps.person !== 'boolean' || !Array.isArray(caps.peripherals)) throw new Error();
            const opts = [new Option('请选择外设', '')];
            for (const p of caps.peripherals) {
                if (!p.id || typeof p.id !== 'string' || typeof p.name !== 'string') throw new Error();
                opts.push(new Option((p.name || p.id) + (p.enabled === false ? '（已停用）' : ''), p.id));
            }
            const id = saved.config.peripheralId;
            if (id && !opts.some(o => o.value === id)) {
                const missing = new Option('原绑定不可用 · ' + id, id);
                missing.disabled = true;
                opts.push(missing);
            }
            el('peripheralId').replaceChildren(...opts);
            if (caps.slotAvailable !== false)
                s.localIds = caps.peripherals.filter(p => p.enabled === true).map(p => p.id);
            s.person = caps.person;
            s.concurrent = caps.person && caps.concurrent === true;
            s.liveSettings = s.concurrent && s.local && caps.slotAvailable === true && caps.liveSettings === true;
            for (const key of ['wizard','rules'])
                s.el(key).classList.toggle('fb-hidden', caps.rulesSupported !== true);
            fill(s, saved);
            el('message').textContent = caps.slotAvailable === false ? '插槽不可用' :
                !caps.peripherals.length ? '请先添加摄像头外设' :
                el('peripheralId').selectedOptions[0]?.disabled ? '原绑定不可用，请重选' : '';
        } catch (_) {
            if (current(s)) el('message').textContent = '读取失败，已保留输入';
        } finally {
            await finish(s, true);
        }
    }
    function focusError(s, key, text) {
        const input = s.el(key);
        tab(s, ['hours', 'threshold', 'person'].includes(key) ? 1 : 0);
        if (input.closest('details')) s.el('advanced').open = true;
        input.focus();
        input.setAttribute('aria-invalid', 'true');
        s.el('message').textContent = text || labels[key] + '填写有误';
    }
    function draft(s) {
        const el = s.el, old = s.saved.config;
        const c = {...old, video:el('video').checked, person:el('person').checked};
        for (const group in groups) {
            if (group === 'limits' ? !c.person : group !== 'basic' && !c.video) continue;
            for (const key in groups[group]) {
                const input = el(key);
                c[key] = key in numbers ? input.valueAsNumber : input.value;
            }
        }
        if (el('peripheralId').selectedOptions[0]?.disabled) c.peripheralId = '';
        return c;
    }
    async function commit(s) {
        const el = s.el;
        if (!writable(s) || s.busy || el('save').disabled) return;
        const config = draft(s), old = s.saved.config;
        const key = invalid(config);
        if (key) {
            const hints = {heartbeat:'5 秒 ≤ 心跳 < 有效期一半', lease:'有效期 60–86400 秒',
                lastMediaPort:'结束端口 ≥ 起始端口', rtpPort:'RTP 和 SIP 端口须不同（1–65535）',
                name:'通道名称 1–96 字节'};
            return focusError(s, key, hints[key]);
        }
        if (config.person && !s.person) {
            el('message').textContent = '固件无人形检测';
            return;
        }
        const clear = el('clear').checked;
        const changed = ['peripheralId','server','device','domain','realm','sipIp','serverPort','algorithm']
            .some(k => config[k] !== old[k]);
        if (!clear && ((s.saved.passwordConfigured && changed) || (config.video && !s.saved.passwordConfigured)) &&
            !el('secret').value) return focusError(s, 'secret', '请填写认证密码');
        if (!clear && new TextEncoder().encode(el('secret').value).length > 128)
            return focusError(s, 'secret', '密码最多 128 字节');
        const warnings = [];
        if (config.person && !old.person) warnings.push('布防后无人观看也采集。');
        if (live(s) && old.video && config.peripheralId === old.peripheralId) {
            if (!config.video) warnings.push('将停止当前国标服务。');
            else if (el('secret').value || ['name', ...Object.keys(groups.account), ...Object.keys(groups.network)]
                .some(k => config[k] !== old[k])) warnings.push('将重新连接国标平台，当前上行会中断。');
        }
        if (clear) warnings.push('将清除 SIP 密码。');
        if (config.video && config.algorithm !== 'sha256' && (!old.video || old.algorithm !== config.algorithm))
            warnings.push('仅按平台要求使用兼容认证。');
        return save(s, config, warnings.join(' '));
    }
    function toggleService(s, key) {
        if (!writable(s) || !live(s) || document.hidden || s.busy || s.polling ||
            s.dirty || s.conflict || s.el('toggle-' + key).disabled) return;
        const el = s.el, old = s.saved.config;
        if (el('clear').checked || el('secret').value) {
            el('message').textContent = '请先处理未保存的认证设置';
            return;
        }
        const config = {...old, [key]:!old[key]};
        if (key === 'video' && config.video && needsPlatform(s)) {
            tab(s, 0);
            el('video').checked = true;
            s.dirty = true;
            update(s);
            const missing = invalid(config);
            return focusError(s, missing || 'secret', '请填写平台和认证密码');
        }
        const issue = invalid(config);
        if (issue) return focusError(s, issue);
        const warning = key === 'person' ? (config.person ? '启用检测？无人观看也采集。' : '停止人形检测？') :
            !config.video ? '停用国标并结束点播？保留配置和密码。' :
            '注册国标？点播后才上行。' +
                (config.algorithm !== 'sha256' ? '已选兼容认证，请核对平台要求。' : '');
        return save(s, config, warning, true);
    }
    async function stop(s, disable = false) {
        if (!writable(s) || s.el(disable ? 'disable' : 'stop').disabled) return;
        const session = s.session;
        let read = false;
        begin(s);
        try {
            if (!await FBConfirm({title:disable ? '停用摄像头功能' : '停止当前上行', danger:true,
                message:disable ? '停止上行和检测，保留配置。' :
                    '停止上行，保留检测和配置。'}) ||
                !writable(s)) return;
            if (disable) {
                endWatch(s);
                const data = await post('/api/features/config', {features:{camera:{enabled:false}}});
                if (!current(s)) return;
                if (data?.camera?.requested !== false) throw new Error();
                const status = await get('status');
                if (!current(s)) return;
                if (status.requested !== false) throw new Error();
                render(s, status);
                read = true;
                s.el('message').textContent = '停用已回读。' + (data.requiresRestart ? '请重启。' :
                    status.cleanupPending === false && status.active === false ? '已停止运行。' : '请刷新核对资源释放。');
                return;
            }
            await post(base + 'stop', {session}, 8000);
            if (current(s)) s.el('message').textContent = '已受理，请核对上行状态';
        } catch (err) {
            if (current(s) && denied(err)) endWatch(s, expired);
            if (current(s)) s.el('message').textContent = disable ?
                reasons[err?.data?.error || err?.data?.message || err?.error || err?.message] || '停用未确认，请刷新' :
                '停止未确认，请核对会话';
        } finally {
            await finish(s, !read);
        }
    }
    function mount() {
        const page = document.getElementById('camera-page');
        if (!page || AppState.currentPage !== 'camera' || page === state?.page) return;
        hide();
        const el = key => page.querySelector('#cam-' + key);
        const s = state = {page, el, tabs:[...page.querySelectorAll('[role=tab]')], busy:false, polling:false};
        // Session expiry can hide the application without changing pages.
        const app = document.getElementById('app-container');
        if (app) {
            s.observer = new MutationObserver(() => {
                if (state === s && app.classList.contains('fb-hidden')) hide();
            });
            s.observer.observe(app, {attributes:true, attributeFilter:['class']});
        }
        for (const group in groups) fields(s, group);
        s.tabs.forEach((button, i) => {
            button.onclick = () => tab(s, i);
            button.onkeydown = e => {
                // The global config-tab handler also moves focus. Keep selection,
                // focus and the actions row in sync with this page's tab handler.
                if (e.key === 'Enter' || e.key === ' ') {
                    e.stopPropagation();
                    return;
                }
                const index = {ArrowLeft:(i + 2) % 3, ArrowRight:(i + 1) % 3, Home:0, End:2}[e.key];
                if (Number.isInteger(index)) {
                    e.stopPropagation();
                    e.preventDefault();
                    tab(s, index);
                    s.tabs[index].focus();
                }
            };
        });
        page.oninput = page.onchange = e => {
            if (!current(s) || s.busy) return;
            if (e.target.closest('#cam-wizard')) {
                previewDraft(s, e.target === el('source'));
                update(s);
                return;
            }
            s.dirty = true;
            e.target.removeAttribute('aria-invalid');
            if (el('video').checked) el('clear').checked = false;
            if (el('clear').checked) el('secret').value = '';
            if (!s.conflict) el('message').textContent = '修改未保存';
            update(s);
        };
        el('refresh').onclick = () => reload(s);
        el('watch').onclick = () => toggleWatch(s);
        el('status').onclick = () => live(s) && poll(s);
        el('toggle-video').onclick = () => toggleService(s, 'video');
        el('toggle-person').onclick = () => toggleService(s, 'person');
        el('save').onclick = () => commit(s);
        el('unlink').onclick = () => {
            if (writable(s) && !el('unlink').disabled)
                return save(s, null, '请先停用。清空通道和 SIP 密码，保留外设和规则？');
        };
        el('sources').onclick = () => readSources(s);
        el('create').onclick = () => createDraft(s);
        el('stop').onclick = () => stop(s);
        el('disable').onclick = () => stop(s, true);
        el('rules').onclick = () => AppState.changePage('periph-exec');
        el('add').onclick = () => addTarget(s);
        el('bind').onclick = () => AppState.changePage('peripheral');
        return reload(s);
    }
    document.addEventListener('visibilitychange', () => {
        if (!state) return;
        if (document.hidden) {
            endWatch(state);
            clearTimeout(state.timer);
        }
        else poll(state);
    });
    window.addEventListener('beforeunload', e => {
        if (state?.dirty) {
            e.preventDefault();
            e.returnValue = '';
        }
    });
    window.addEventListener('pagehide', hide);
    window.addEventListener('pageshow', e => { if (e.persisted) mount(); });
    AppState.onPageHide('camera', hide);
    AppState.registerModule('camera', {
        loadCameraPage: mount,
        updateCameraDeveloperMode() { if (state) update(state); },
        async confirmCameraLeave() {
            if (!state?.dirty) return true;
            if (state.busy) return false;
            return FBConfirm({title:'离开配置', message:'放弃未保存的修改？'});
        }
    });
})();
