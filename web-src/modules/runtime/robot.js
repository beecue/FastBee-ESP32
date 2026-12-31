(function () {
    'use strict';

    let active;
    const invalid = '暂无有效数据';
    const unknown = '停车结果未知，请使用现场独立急停';
    const integer = value => Number.isSafeInteger(value) && value >= 0;
    const between = (value, min, max) => Number.isFinite(value) && value >= min && value <= max;
    const now = () => performance.now();
    const current = s => active === s && AppState.currentPage === 'robot' && s.page.isConnected;
    const live = s => current(s) && !document.hidden && !s.paused && !s.expired;
    const fresh = s => live(s) && !!s.status && now() - s.received < 2200;
    const valid = s => fresh(s) && s.status.feedbackValid === true && integer(s.status.ageMs) &&
        s.status.ageMs + now() - s.received < 2200;
    const stopped = s => valid(s) && s.status.stoppedConfirmed === true &&
        s.status.outputUnknown === false && s.status.targetActive === false && s.status.stopPending === false;
    const metric = (n, unit) => Number.isFinite(n) ? Number(n.toFixed(3)) + ' ' + unit : invalid;
    const output = (node, value) => {
        if (node.textContent !== value) node.textContent = value;
    };
    const reason = value => typeof value === 'string' ? value.slice(0, 96) : '';
    const developer = () => AppState.isDeveloperModeEnabled?.() !== false;
    function problem(d) {
        const code = d?.motionReason || d?.reason;
        const messages = {
            ROBOT_DISABLED: '请先在功能配置中启用机器人',
            ROBOT_NOT_ADMITTED: '运行资源不足，请检查功能配置',
            ROBOT_NOT_CONFIGURED: '请到管理页绑定外设',
            /* ext:chassis:start */
            MOTION_BOARD_REQUIRED: '尚无已核验的运动板卡，禁止驾驶',
            MOTION_FEEDBACK_REQUIRED: '缺少运动反馈能力',
            MOTION_FEEDBACK_STALE: '运动反馈已超时',
            /* ext:chassis:end */
        };
        return Object.hasOwn(messages, code) ? messages[code] : reason(code);
    }
    function failure(err) {
        if (err?.status === 401) return '登录已失效，请重新登录';
        if (err?.status === 403) return '没有操作权限';
        if (err?.status === 429) return '设备限流，请稍后再试';
        return reason(err?.reason) || '请求失败，请核对设备状态';
    }

    // Use the same authenticated origin. Do not enqueue, deduplicate, cache or retry
    // expiring commands. A navigation must not abort a stop that has just been sent.
    async function request(s, path, body, timeout = 3500, safety = false) {
        const controller = new AbortController();
        if (!safety) s.requests.add(controller);
        const timer = setTimeout(() => controller.abort(), timeout);
        try {
            const response = await fetch('/api/robot/' + path, {
                method: body ? 'POST' : 'GET', mode: 'same-origin', credentials: 'same-origin',
                redirect: 'error', cache: 'no-store', keepalive: safety, signal: controller.signal,
                headers: body ? {'Content-Type': 'application/json'} : {},
                body: body && JSON.stringify(body)
            });
            const result = await response.json().catch(() => null);
            if (controller.signal.aborted) throw new Error();
            if (!response.ok || result?.success !== true || result.degraded || result.data?.accepted === false) {
                const error = {status: response.status, reason: result?.data?.reason || result?.message || result?.error};
                if (current(s) && error.status === 401) {
                    s.expired = true;
                    suspend(s, failure(error));
                }
                if (current(s) && error.status === 403) {
                    s.denied = true;
                    s.motion.leave?.();
                    render(s);
                }
                throw error;
            }
            return result.data;
        } finally {
            clearTimeout(timer);
            s.requests.delete(controller);
        }
    }

    async function command(s, action, fields, timeout, safety) {
        const ack = await request(s, 'control', {action, ...fields}, timeout, safety);
        if (ack?.accepted !== true) throw {reason: ack?.reason};
        return ack;
    }

    function rows(element, entries) {
        const fragment = document.createDocumentFragment();
        for (const [name, value] of entries) {
            const term = document.createElement('dt'), item = document.createElement('dd');
            term.textContent = name;
            item.append(value);
            fragment.append(term, item);
        }
        element.replaceChildren(fragment);
    }

    const sources = {
        none: '无人控制', web: '其他浏览器控制', local: '本地控制',
        /* ext:microRos:start */
        ros: 'ROS 控制',
        /* ext:microRos:end */
    };
    function owner(s) {
        if (!fresh(s)) return '控制者未知';
        if (s.motion.mine?.()) return '我在控制';
        return Object.hasOwn(sources, s.status.owner) ? sources[s.status.owner] : '控制者未知';
    }

    function metrics(s) {
        const d = fresh(s) ? s.status : {}, caps = s.caps;
        const sample = (n, unit) => valid(s) ? metric(n, unit) : invalid;
        const data = [
            ['本机', s.name], ['连接', s.el('link').textContent],
            ['运行', !d.capabilities ? '未知' : d.available === true ? '运行就绪' :
                d.enabled === false ? '未启用' : '未就绪']
        ];
        if (s.actuator) data.push(['控制权', owner(s)],
            ['采样年龄', integer(d.ageMs) ? d.ageMs + ' ms' : invalid],
            ['反馈', valid(s) ? '✓ 有效' : invalid], ['急停', d.estop === true ? '已锁定' :
            d.estop === false ? '未锁定' : '未知']);
        if (caps.battery) data.push(['电池', sensorValid(s, 'battery') ? metric(d.batteryV, 'V') : invalid]);
        const imu = d.sensors?.imu, lidar = d.sensors?.lidar;
        const ranges = sensorValid(s, 'lidar') && Array.isArray(lidar?.minMm) ? lidar.minMm.slice(0, 64) : [];
        const points = ranges.filter(n => Number.isFinite(n) && n > 0);
        if (caps.lidar) data.push(['最近障碍', points.length ? metric(Math.min(...points), 'mm') : invalid]);
        if (caps.imu) {
            const axes = values => sensorValid(s, 'imu') && Array.isArray(values) &&
                values.length === 3 && values.every(Number.isFinite) ?
                values.map(n => Number(n.toFixed(3))).join(' / ') : invalid;
            data.push(['加速度 (m/s²)', axes(imu?.accelMps2)], ['角速度 (rad/s)', axes(imu?.gyroRadps)],
                ['姿态', sensorValid(s, 'imu') ? metric(d.yawRad, 'rad') : invalid]);
        }
        if (caps.odometry) data.push(['里程', sample(d.distanceM, 'm')]);
        s.motion.metrics?.(data, sample);
        rows(s.el('metrics'), data);
        const details = [['配置版本', integer(d.revision) ? d.revision : '未知'],
            ['设备诊断', reason(d.motionReason) || reason(d.reason) || reason(d.sensors?.reason) || invalid]];
        if (s.el('detail').parentElement.open) {
            s.motion.detail?.(details, sample);
            for (const key of Object.keys(sensorNames)) {
                if (!caps[key]) continue;
                const info = d.sensors?.[key];
                details.push([sensorNames[key], (sensorValid(s, key) ? '✓ 有效' : invalid) +
                    (integer(info?.ageMs) ? ' · ' + info.ageMs + ' ms' : '') + ' ' + reason(info?.fault)]);
            }
            if (ranges.length) {
                const chart = document.createElement('div');
                chart.className = 'rb-sectors';
                const max = Math.max(1, ...points);
                ranges.forEach((n, index) => {
                    const item = document.createElement('span');
                    const good = Number.isFinite(n) && n > 0;
                    item.textContent = '#' + (index + 1) + ' · ' + (good ? n : '—');
                    if (good) item.style.backgroundSize = (n / max * 100) + '% 3px';
                    chart.append(item);
                });
                details.push(['扇区 (mm)', chart]);
            }
            rows(s.el('detail'), details);
        }
    }

    function editable(s) {
        const d = s.status;
        return fresh(s) && !s.denied && !s.busy && !s.locking && !s.uncertain && !s.motion.busy?.() &&
            /* ext:chassis:start */
            d.aux?.busy !== true && d.aux?.cleanupPending !== true && d.aux?.jogLocked !== true &&
            /* ext:chassis:end */
            d.readOnly !== true && d.canConfigure !== false && d.owner === 'none' &&
            d.revision === s.config?.revision && integer(d.revision) &&
            d.estop !== true && !s.blocked &&
            d.targetActive !== true && d.stopPending !== true &&
            (!s.motion.bound?.() || d.available === false || stopped(s) ||
                ['MOTION_BOARD_REQUIRED', 'MOTION_FEEDBACK_REQUIRED'].includes(d.motionReason || d.reason));
    }

    function render(s) {
        if (!current(s)) return;
        const el = s.el, d = fresh(s) ? s.status : null;
        const changed = d && s.config && d.revision !== s.config.revision;
        const readOnly = s.denied || d?.readOnly === true;
        output(el('link'), d ? '● 在线' : s.error || '正在读取…');
        el('retry').hidden = !!d || !s.error || s.expired;
        el('retry').disabled = !!s.polling;
        el('battery').hidden = !s.caps.battery;
        output(el('battery'), sensorValid(s, 'battery') ? metric(d.batteryV, 'V') : '电池未知');
        /* ext:chassis:start */
        el('estop').hidden = !s.actuator;
        el('estop').disabled = !d || s.locking || s.expired || !(d.canEstop === true ||
            (d.canEstop === undefined && !readOnly && (d.aux?.jogLocked === false ||
                typeof d.estop === 'boolean' && d.motionReason !== 'MOTION_BOARD_REQUIRED' &&
                d.reason !== 'MOTION_BOARD_REQUIRED')));
        el('reset').hidden = !s.actuator || d?.estop !== true;
        el('reset').disabled = readOnly || s.locking || s.busy || d?.canReset === false ||
            !stopped(s) || d.owner !== 'none';
        s.geometry?.();
        /* ext:chassis:end */
        output(el('alert'), s.locking ? (s.resetRequest ? '复位请求已发出' : '急停请求已发出') : s.alert ||
            (d?.estop ? '急停已锁定，请核对现场反馈' : d?.sensors?.battery?.low ? '电池欠压，禁止驾驶' : ''));
        output(el('notice'), changed ? '配置版本已变化，请到管理页重读配置' :
            s.notice || problem(d) || (readOnly ? '只读' : ''));
        for (const button of s.page.querySelectorAll('[data-view]')) {
            const selected = s.view === button.dataset.view;
            button.setAttribute('aria-pressed', String(selected));
            el(button.dataset.view).hidden = !selected;
        }
        if (s.view === 'status') metrics(s);
        const edit = editable(s) && developer();
        el('form').hidden = !s.caps.chassis && !s.protocol.available?.();
        el('form').disabled = !edit;
        el('reload').disabled = !d || s.busy;
        el('check').disabled = !edit;
        el('save').disabled = !edit || !s.checked;
        output(el('edit'), !s.config ? '尚未读取配置' : edit ?
            (s.dirty ? '草案未保存' : '修改后先预检') :
            changed || s.uncertain ? '请重读配置再操作' : s.busy ? '正在处理…' :
                readOnly || !developer() || d?.canConfigure === false ? '配置只读' : '只读，请确认已停车并释放控制');
        s.sensors.render(edit);
        s.motion.render?.();
        s.protocol.render?.(d, editable(s));
    }

    function switchView(s, view) {
        if (view !== s.view) s.motion.leave?.();
        s.view = view;
        s.chosen = true;
        render(s);
    }

    // The server validates an entire draft under one revision. Preserve every
    // untouched branch and verify the actual persisted data before reporting it.
    function same(a, b) {
        if (a === b) return true;
        if (!a || !b || typeof a !== 'object' || typeof b !== 'object' || Array.isArray(a) !== Array.isArray(b)) return false;
        const keys = Object.keys(a);
        return keys.length === Object.keys(b).length && keys.every(k => Object.hasOwn(b, k) && same(a[k], b[k]));
    }

    function changed(s) {
        s.checked = null;
        s.dirty = true;
        s.discard = false;
        output(s.el('result'), '');
        render(s);
    }

    function install(s, config) {
        if (!integer(config?.revision)) throw new Error();
        s.motion.fill?.(config);
        s.protocol.fill?.(config);
        s.config = config;
        s.checked = null;
        s.discard = s.dirty = s.uncertain = false;
        if (!s.chosen && s.motion.bound?.()) s.view = 'drive';
    }

    async function configure(s, action) {
        const el = s.el, cycle = s.cycle;
        if (!fresh(s) || s.busy) return;
        const load = action === 'load', save = action === 'save';
        if (load && s.dirty && !s.discard) {
            s.discard = true;
            output(el('result'), '再次重读会放弃未保存的修改');
            return;
        }
        if (!load && (!developer() || !editable(s) || s.view !== 'manage')) return;
        let draft;
        try {
            if (!load) {
                draft = {...s.config};
                s.motion.read?.(draft);
                s.protocol.read?.(draft);
                if (same(draft, s.config)) throw {reason: '配置没有变化'};
                if (new TextEncoder().encode(JSON.stringify({...draft, dryRun: true})).length > 2048)
                    throw {reason: '配置超过 2048 B'};
                if (save && !same(s.checked, draft)) throw {reason: '请重新预检'};
            }
            s.busy = true;
            s.checked = null;
            render(s);
            output(el('result'), '正在处理…');
            if (!load) {
                if (save) s.uncertain = true;
                const payload = Object.fromEntries(Object.entries(draft)
                    .filter(([key, value]) => key === 'revision' || !same(s.config[key], value)));
                const reply = await request(s, 'config', save ? payload : {...payload, dryRun: true});
                if (!live(s) || s.cycle !== cycle) return;
                if (!save) {
                    if (reply?.dryRun !== true || reply.persisted !== false || reply.revision !== draft.revision)
                        throw {reason: '预检结果未知'};
                    if (s.status?.revision === draft.revision) s.checked = draft;
                    output(el('result'), s.checked ? '预检通过，尚未保存' : '版本已变化，请重读');
                    return;
                }
                if (reply?.persisted !== true || !integer(reply.revision)) throw {reason: '保存结果未知'};
                s.savedRevision = reply.revision;
            }
            const config = await request(s, 'config');
            if (!live(s) || s.cycle !== cycle) return;
            if (save && (config?.revision === draft.revision ||
                s.savedRevision !== undefined && s.savedRevision !== config?.revision ||
                !same({...draft, revision: config?.revision}, config))) throw {reason: '配置回读不一致'};
            install(s, config);
            output(el('result'), save ? '已保存并回读，请核对运行状态和重启要求' : '');
            s.notice = '';
        } catch (err) {
            if (!live(s) || s.cycle !== cycle) return;
            const text = failure(err);
            if (load && !s.config) s.notice = '无法加载配置，请到管理页重读';
            output(el('result'), text + (s.uncertain ? ' · 结果未知，请重读' : ''));
        } finally {
            if (current(s) && cycle === s.cycle) {
                s.busy = false;
                s.savedRevision = undefined;
                render(s);
            }
        }
    }

    function fields(node) {
        return Object.fromEntries([...node.querySelectorAll('[data-field]')].map(input =>
            [input.dataset.field, input.type === 'number' ? input.valueAsNumber : input.value.trim()]));
    }

    function row(s, parent, template, data) {
        const item = s.el(template).content.firstElementChild.cloneNode(true);
        for (const input of item.querySelectorAll('[data-field]')) {
            const value = data?.[input.dataset.field];
            if (value !== undefined) input.value = String(value);
        }
        parent.append(item);
        return item;
    }

    /* ext:microRos:start */
    function protocol(s) {
        const el = s.el, list = el('mappings');
        const odom = () => s.status?.agent?.odometryPublisher === true && s.caps.odometry === true;
        const scalar = () => s.status?.agent?.scalarPublisher !== false;
        const raw = {direction: 'pub', type: 'Odometry', topic: '/odom_raw', source: 'base', hz: 1};
        const supported = m => m?.direction === 'pub' && (odom() && same(m, raw) ||
            scalar() && m.type === 'Float32' && m.hz === 1 && m.source === 'uptimeSeconds' &&
            path.test(m.topic) && !/\/(?:odom|odom_raw|tf|tf_static)$/.test(m.topic));
        const path = /^([/][A-Za-z_]\w*)+$/;
        const transport = () => {
            const serial = el('transport').value === 'serial';
            for (const id of ['host', 'port']) el(id).parentNode.hidden = serial;
        };
        const ipv4 = value => {
            const parts = value.split('.');
            return parts.length === 4 && parts.every(p => /^(0|[1-9]\d{0,2})$/.test(p) && Number(p) <= 255) &&
                Number(parts[0]) > 0 && Number(parts[0]) < 224 && parts[0] !== '127' && parts[3] !== '255';
        };
        function mapping(data) {
            const item = row(s, list, 'mapping', data);
            if (odom()) {
                const field = name => item.querySelector('[data-field="' + name + '"]');
                const type = field('type');
                type.add(new Option('Odometry', 'Odometry'));
                type.options[0].disabled = !scalar();
                type.value = data.type || 'Float32';
                const sync = () => {
                    const pose = type.value === 'Odometry';
                    field('source').value = pose ? raw.source : 'uptimeSeconds';
                    field('topic').readOnly = field('source').readOnly = pose;
                    if (pose) field('topic').value = raw.topic;
                    else if (field('topic').value === raw.topic) field('topic').value = '';
                    field('hz').value = '1';
                };
                type.onchange = sync;
                sync();
            }
            item.querySelector('button').onclick = () => {
                item.remove();
                changed(s);
            };
        }
        el('transport').onchange = transport;
        el('add').onclick = () => {
            if (list.childElementCount || !editable(s)) return;
            mapping(odom() && !scalar() ? raw : {source: 'uptimeSeconds'});
            changed(s);
        };
        el('enable').onclick = () => AppState.changePage('features');
        el('template').onclick = () => {
            const box = el('diff');
            box.hidden = !box.hidden;
            if (box.hidden) return;
            const draft = list.firstElementChild && fields(list.firstElementChild);
            output(box, (draft ? draft.topic + ' · ' + draft.type : '无映射') +
                ' · 亚博模板仅供对照，本机未开放以下类型和订阅');
            const table = document.createElement('dl');
            rows(table, [['/cmd_vel', '↓ Twist (m/s, rad/s)'], ['/beep', '↓ UInt16'],
                ['/servo_s1, /servo_s2', '↓ Int32'], ['/imu', '↑ Imu'], ...(odom() ? [] : [['/odom_raw', '↑ Odometry']]),
                ['/scan', '↑ LaserScan']]);
            box.append(table);
        };
        for (const action of ['connect', 'disconnect', 'probe']) {
            el(action).onclick = async () => {
                if (!editable(s) || s.dirty || el(action).disabled || s.view !== 'manage') return;
                const cycle = s.cycle;
                s.busy = true;
                output(el('result'), '正在处理…');
                render(s);
                try {
                    await command(s, action);
                    if (live(s) && s.cycle === cycle)
                        output(el('result'), '请求已受理，请在状态页核对 Agent 反馈');
                } catch (err) {
                    if (live(s) && s.cycle === cycle) output(el('result'), failure(err));
                } finally {
                    if (s.cycle === cycle) {
                        s.busy = false;
                        render(s);
                    }
                }
            };
        }
        return {
            available: () => s.caps.microRos === true,
            fill({ros}) {
                if (!s.caps.microRos) return;
                if (!Array.isArray(ros?.mappings) || ros.mappings.length > 1 ||
                    ros.mappings.some(m => !supported(m)))
                    throw {reason: '映射超出本机能力'};
                for (const option of el('transport').options) option.disabled = s.caps[option.value] !== true;
                for (const id of ['transport', 'host', 'port', 'namespace', 'domain']) el(id).value = ros[id];
                el('rosName').value = ros.node;
                list.replaceChildren();
                ros.mappings.forEach(mapping);
                transport();
                el('diff').hidden = true;
            },
            read(draft) {
                if (!s.caps.microRos) return;
                const value = id => el(id).value.trim();
                const ros = {
                    transport: value('transport'), host: value('host'), port: el('port').valueAsNumber,
                    node: value('rosName'), namespace: value('namespace'), domain: el('domain').valueAsNumber,
                    mappings: [...list.children].map(fields)
                };
                if (s.caps[ros.transport] !== true || !integer(ros.port) || !between(ros.port, 1, 65535) ||
                    ros.host && !ipv4(ros.host) && (/^[\d.]+$/.test(ros.host) ||
                    !ros.host.split('.').every(p => /^[a-z0-9]([a-z0-9-]*[a-z0-9])?$/i.test(p))))
                    throw {reason: '请检查传输、地址和端口'};
                if (!/^[A-Za-z_]\w*$/.test(ros.node) || ros.namespace !== '/' && !path.test(ros.namespace) ||
                    !integer(ros.domain) || ros.domain > 101) throw {reason: '请检查节点、命名空间和域'};
                if (ros.mappings.some(m => !supported(m))) throw {reason: odom() ?
                    '映射超出本机能力' : '请使用绝对话题名和数据源 uptimeSeconds'};
                draft.ros = ros;
            },
            render(d, edit) {
                const visible = s.caps.microRos === true;
                for (const key of ['protocol', 'node', 'connection']) el(key).hidden = !visible;
                if (!visible) return;
                if (odom()) output(list.previousElementSibling,
                    (scalar() ? 'Float32 · 1 Hz / ' : '') + 'Odometry · /odom_raw · 1 Hz');
                const ros = s.config?.ros;
                const state = d?.rosEnabled === false ? '未启用' : reason(d?.agent?.state) || '未知';
                const counts = integer(d?.agent?.rx) && integer(d?.agent?.tx) ?
                    ' · Rx ' + d.agent.rx + ' / Tx ' + d.agent.tx : '';
                const telemetry = odom() && ros?.mappings?.[0]?.type === 'Odometry' && integer(d?.agent?.skipped)
                    ? ' · Skip ' + d.agent.skipped + ' · Sync ' + (d.agent.synchronized === true ? '✓' : '—') : '';
                output(el('agent'), 'Agent · ' + state + counts + telemetry + ' ' + reason(d?.agent?.reason));
                output(el('topics'), ros ? ros.node + ' · ' + (ros.mappings.map(m =>
                    m.topic + ' · ' + m.type + ' · ' + m.hz + ' Hz · ' + m.source).join(', ') || '无映射') : '');
                el('enable').hidden = d?.rosEnabled !== false || d.readOnly === true || s.denied;
                el('add').disabled = !!list.childElementCount;
                const ready = edit && !s.dirty && d.rosEnabled === true;
                el('disconnect').disabled = !ready;
                el('probe').disabled = el('connect').disabled = !ready || d.enabled !== true ||
                    ros?.transport !== 'udp' || !ipv4(ros.host || '') ||
                    !supported(ros.mappings[0]);
            }
        };
    }
    /* ext:microRos:end */

    /* ext:chassis:start */
    // Read-only geometry trial. Keep measurements out of the saved configuration
    // and out of the independent jog / drive permission paths.
    function geometryWizard(s, on) {
        const panel = document.createElement('details');
        panel.id = 'rb-calibration';
        panel.hidden = true;
        s.el('form').before(panel);
        s.listeners.signal.addEventListener('abort', () => panel.remove(), {once: true});
        function add(parent, tag, text) {
            const node = document.createElement(tag);
            if (text) node.textContent = text;
            parent.append(node);
            return node;
        }
        add(panel, 'summary', '轮径与轮距标定');
        add(panel, 'p', '先核对轮序和方向。使用独立量具，直行和原地转向各做两次往返，记录每段终点减起点的差值。前进和左转为正，后退和右转为负。');
        const reading = add(panel, 'p');
        function runs(title) {
            const group = add(panel, 'fieldset');
            add(group, 'legend', title);
            return ['正向 1', '反向 1', '正向 2', '反向 2'].map(direction => {
                const row = add(group, 'div');
                row.className = 'rb-row';
                return ['里程计', '独立测量'].map(source => {
                    const input = add(add(row, 'label', direction + ' · ' + source), 'input');
                    input.type = 'number';
                    input.step = 'any';
                    input.autocomplete = 'off';
                    return input;
                });
            });
        }
        const straight = runs('直行距离 (m)'), turns = runs('转向角度 (rad)');
        const actions = add(panel, 'div');
        actions.className = 'rb-line';
        const estimate = add(actions, 'button', '试算轮径和轮距');
        const apply = add(actions, 'button', '填入草案');
        estimate.type = apply.type = 'button';
        const result = add(panel, 'p');
        result.setAttribute('role', 'status');
        let revision, pending, proposal;
        const available = () => s.caps.odometry === true && s.motion.bound?.() && developer();
        function ready() {
            const d = s.status, frame = d?.odometry;
            return available() && panel.open && s.view === 'manage' && editable(s) && !s.dirty &&
                stopped(s) && d.enabled === true && d.available === true && d.estop === false &&
                revision > 0 && d.revision === revision && integer(frame?.ageMs) && frame.ageMs < 60 &&
                Number.isFinite(frame.signedDistanceM) && Number.isFinite(frame.turnRad);
        }
        function invalidate() {
            if (pending) pending.cancelled = true;
            proposal = null;
            apply.disabled = true;
            output(result, '');
        }
        function update() {
            panel.hidden = !available();
            if (revision !== s.config?.revision || s.status && s.status.revision !== revision) {
                revision = s.config?.revision;
                for (const field of [...straight, ...turns].flat()) field.value = '';
                invalidate();
            }
            const ok = ready();
            if (!ok) invalidate();
            const frame = s.status?.odometry;
            output(reading, ok ? '累计有向距离与转角 ' + metric(frame.signedDistanceM, 'm') + ' · ' +
                metric(frame.turnRad, 'rad') : '请用已保存的底盘配置，停车并释放控制，等待有效里程。');
            estimate.disabled = !ok || !!pending;
            apply.disabled = !ok || !proposal;
        }
        on(panel, 'toggle', update);
        on(panel, 'input', () => { invalidate(); update(); });
        function values(rows) {
            return rows.map((pair, i) => pair.map(field => {
                const n = field.valueAsNumber;
                if (!Number.isFinite(n) || Math.sign(n) !== (i % 2 ? -1 : 1)) {
                    field.focus();
                    throw {reason: '请逐段填写非零读数，核对正反方向'};
                }
                return n;
            }));
        }
        on(estimate, 'click', async () => {
            if (pending || !ready()) return;
            invalidate();
            const attempt = pending = {cancelled: false};
            update();
            try {
                const fields = {revision, straight: values(straight), turns: values(turns)};
                if (JSON.stringify({action: 'estimateGeometry', ...fields}).length > 256)
                    throw {reason: '记录过长，请减少小数位数'};
                const reply = await command(s, 'estimateGeometry', fields);
                if (attempt.cancelled || !ready()) return;
                if (reply.preview !== true || reply.revision !== revision ||
                    !between(reply.suggestedDiameterMm, 1, 1000) || !between(reply.suggestedTrackMm, 1, 5000) ||
                    !between(reply.worstDistanceErrorM, 0, Number.MAX_VALUE) ||
                    !between(reply.worstTurnErrorRad, 0, Number.MAX_VALUE)) throw new Error();
                proposal = reply;
                output(result, '建议轮径 ' + metric(reply.suggestedDiameterMm, 'mm') +
                    ' · 建议轮距 ' + metric(reply.suggestedTrackMm, 'mm') +
                    ' · 原始最大误差 ' + metric(reply.worstDistanceErrorM, 'm') + ' / ' +
                    metric(reply.worstTurnErrorRad, 'rad') + '。请在重新标定后独立复测。');
            } catch (error) {
                if (!attempt.cancelled && ready()) output(result, failure(error));
            } finally {
                if (attempt === pending && current(s)) {
                    pending = null;
                    update();
                }
            }
        });
        on(apply, 'click', () => {
            if (!proposal || !ready() || proposal.revision !== revision) return;
            s.el('diameterMm').value = String(proposal.suggestedDiameterMm);
            s.el('trackMm').value = String(proposal.suggestedTrackMm);
            invalidate();
            changed(s);
        });
        return update;
    }

    // Cross-origin viewer for a board-approved image module. Never copy
    // session credentials, follow redirects, or keep an old frame after failure.
    function videoSource(video) {
        if (!Array.isArray(video?.ip) || video.ip.length !== 4 ||
            !video.ip.every(n => integer(n) && n <= 255) || !integer(video.port) ||
            !between(video.port, 1, 65535) || typeof video.tls !== 'boolean' ||
            typeof video.path !== 'string' || video.path.length > 80 ||
            !/^(\/[A-Za-z0-9_-][A-Za-z0-9_.-]*)+$/.test(video.path) || video.path.includes('..')) return '';
        if (video.format !== undefined && (video.format !== 'mjpeg' ||
            video.tls || video.port !== 81 || video.path !== '/stream')) return '';
        const [a, b, , last] = video.ip;
        if (!last || last === 255 || !(a === 10 || a === 172 && between(b, 16, 31) ||
            a === 192 && b === 168) || location.protocol === 'https:' && !video.tls) return '';
        const ip = video.ip.join('.');
        if (ip === location.hostname) return '';
        return (video.tls ? 'https://' : 'http://') + ip + ':' + video.port + video.path;
    }

    // Bound the compressed body AND decoded dimensions before invoking the decoder.
    function jpegSize(bytes) {
        const word = i => bytes[i] * 256 + bytes[i + 1];
        if (word(0) !== 0xffd8 || word(bytes.length - 2) !== 0xffd9) throw new Error();
        let i = 2;
        while (i + 9 < bytes.length && bytes[i++] === 255) {
            const marker = bytes[i++], length = word(i);
            if (length < 2 || i + length > bytes.length) break;
            if (marker === 0xc0 || marker === 0xc2) {
                const h = word(i + 3), w = word(i + 5);
                if (length >= 11 && w && h && w <= 1280 && h <= 960) return [w, h];
                break;
            }
            if (marker === 0xda) break;
            i += length;
        }
        throw new Error();
    }

    // A single stream with backpressure. Only accept explicitly sized JPEG
    // parts. Neither HTTP chunks nor JPEG magic delimit MIME boundaries.
    async function multipart(item, type, draw) {
        const match = /^multipart\/x-mixed-replace\s*;\s*boundary=("?)([a-z0-9_.-]{1,70})\1$/i.exec(type);
        if (!match) throw new Error();
        const delimiter = '--' + match[2];
        let chunk, pos = 0;
        async function refill() {
            const {done, value} = await item.reader.read();
            if (item.abort.signal.aborted || done || !value?.length || value.length > 524288) throw new Error();
            chunk = value;
            pos = 0;
        }
        async function line() {
            let text = '';
            while (text.length < 160) {
                if (!chunk || pos === chunk.length) await refill();
                const code = chunk[pos++];
                if (code === 13) {
                    if (pos === chunk.length) await refill();
                    if (chunk[pos++] !== 10) throw new Error();
                    return text;
                }
                if (code < 32 || code > 126) throw new Error();
                text += String.fromCharCode(code);
            }
            throw new Error();
        }
        if ((await line() || await line()) !== delimiter) throw new Error();
        let windowStart = performance.now(), frames = 0;
        for (;;) {
            if (performance.now() - windowStart >= 1000) {
                windowStart = performance.now();
                frames = 0;
            }
            if (++frames > 60) throw new Error();
            let jpeg = false, size = 0;
            for (let i = 0; ; ++i) {
                const header = await line();
                if (!header) break;
                if (i >= 6) throw new Error();
                if (!jpeg && /^content-type: *image\/jpeg *$/i.test(header)) jpeg = true;
                else if (!size && /^content-length: *[1-9]\d{0,5} *$/i.test(header)) size = Number(header.split(':')[1]);
                else if (!/^x-timestamp: *\d+(\.\d+)? *$/i.test(header)) throw new Error();
            }
            if (!jpeg || !size || size > item.buffer.length) throw new Error();
            for (let offset = 0; offset < size;) {
                if (pos === chunk.length) await refill();
                const n = Math.min(size - offset, chunk.length - pos);
                item.buffer.set(chunk.subarray(pos, pos + n), offset);
                pos += n;
                offset += n;
            }
            if (await line() !== '' || await line() !== delimiter) throw new Error();
            await draw(item, item.buffer.subarray(0, size));
        }
    }

    function viewer(s) {
        const {el} = s, canvas = el('preview'), button = el('watch');
        let watch, pending;
        const source = () => s.view === 'drive' && fresh(s) && !s.uncertain && !s.denied && !s.status.auxReason &&
            s.caps.chassis === true && integer(s.config?.revision) && s.status.revision === s.config.revision &&
            s.status.aux?.revision === s.status.revision && s.status.available === true &&
            s.status.enabled === true && !s.blocked &&
            videoSource(s.status.aux?.video);
        const valid = item => watch === item && source() === item.url &&
            s.status.aux.video.format === item.format;
        function close(message = '') {
            if (!watch) return;
            const old = watch;
            watch = null;
            clearTimeout(old.timer);
            clearTimeout(old.timeout);
            old.abort.abort();
            old.reader?.cancel().catch(() => {});
            canvas.width = canvas.height = 1;
            canvas.hidden = true;
            output(button, '查看图传');
            output(el('videoStatus'), message);
        }
        function deadline(item) {
            clearTimeout(item.timeout);
            item.timeout = setTimeout(() => {
                if (watch === item) close('图传超时，已关闭');
            }, 1600);
        }
        async function draw(item, bytes) {
            if (!valid(item)) throw new Error();
            const [w, h] = jpegSize(bytes);
            if (item.format && performance.now() < item.next) return;
            const bitmap = await createImageBitmap(new Blob([bytes], {type: 'image/jpeg'}));
            try {
                if (!valid(item) || bitmap.width !== w || bitmap.height !== h) throw new Error();
                canvas.width = w;
                canvas.height = h;
                canvas.getContext('2d').drawImage(bitmap, 0, 0);
                canvas.hidden = false;
                output(el('videoStatus'), '已接收图片 ' + (++item.count) + ' · ' + w + ' × ' + h);
                item.next = performance.now() + 125;
                if (item.format) deadline(item);
            } finally {
                bitmap.close();
            }
        }
        async function frame(item) {
            if (watch !== item) return;
            if (!valid(item)) return close();
            pending = item;
            deadline(item);
            try {
                const response = await fetch(item.url, {
                    mode: 'cors', credentials: 'omit', redirect: 'error', cache: 'no-store',
                    referrerPolicy: 'no-referrer', signal: item.abort.signal
                });
                if (!valid(item) || response.status !== 200 || response.redirected) throw new Error();
                const type = response.headers.get('content-type')?.trim();
                item.reader = response.body.getReader();
                if (item.format) return await multipart(item, type, draw);
                const limit = item.buffer.length;
                if (type?.split(';')[0].trim().toLowerCase() !== 'image/jpeg' ||
                    Number(response.headers.get('content-length')) > limit) throw new Error();
                let offset = 0;
                for (;;) {
                    const {done, value} = await item.reader.read();
                    if (done) break;
                    if (watch !== item || offset + value.length > limit) throw new Error();
                    item.buffer.set(value, offset);
                    offset += value.length;
                }
                await draw(item, item.buffer.subarray(0, offset));
                if (watch === item) item.timer = setTimeout(() => frame(item), 500);
            } catch (_) {
                if (watch === item) close('图传不可用，请检查模块和授权');
            } finally {
                clearTimeout(item.timeout);
                item.reader?.releaseLock();
                item.reader = null;
                if (pending === item) pending = null;
            }
        }
        button.onclick = () => {
            if (watch) return close();
            const url = source();
            if (!url || pending) return;
            watch = {url, format: s.status.aux.video.format, next: 0, count: 0,
                abort: new AbortController(), buffer: new Uint8Array(256 * 1024)};
            output(button, '关闭图传');
            output(el('videoStatus'), '正在读取…');
            frame(watch);
        };
        return {
            close,
            update() {
                const url = source();
                if (watch && !valid(watch)) close();
                button.hidden = button.disabled = !url;
                return !!url;
            }
        };
    }

    // Calibration has its own grant and a hard deadline. Neither a drive grant
    // nor a pending reservation can start a wheel. Only a new physical press can.
    function calibration(s, on, aux, fieldsFor) {
        const {el} = s, panel = el('jog'), select = el('wheelId'), button = el('reserve');
        const buttons = [...panel.querySelectorAll('[data-sign]')], result = el('jogResult');
        let attempt, grant, held, ending;
        const busy = () => !!(attempt || grant || ending);
        const profile = () => {
            const data = aux()?.jog;
            if (!data || typeof data.reserved !== 'boolean' || !integer(data.count) ||
                data.count < 1 || data.count > 4 || data.count > s.caps.maxWheels ||
                data.count !== s.config?.drive?.wheels?.length || !integer(data.milliRpm) ||
                !between(data.milliRpm, 1, 5000) || !integer(data.leaseMs) || !integer(data.pulseMs) ||
                !between(data.pulseMs, 100, 200) || !between(data.leaseMs, data.pulseMs + 1, 3000)) return null;
            return data;
        };
        const allowed = () => !!profile() && s.view === 'manage' && developer() && !s.denied &&
            !s.uncertain && !s.dirty && !s.sensors.dirty() && !s.busy && !s.blocked && !s.locking &&
            aux().cleanupPending === false && aux().jogLocked === false && s.status.canEstop !== false &&
            (s.status.estop === false || s.status.estop === undefined) &&
            s.status.owner === 'none' && s.status.readOnly !== true &&
            s.status.stopPending !== true && s.status.targetActive !== true &&
            s.status.sensors?.battery?.low !== true && s.status.sensors?.battery?.motionAllowed !== false;
        const confirmed = () => grant && grant.before !== s.status && allowed() &&
            aux().busy === true && profile().reserved &&
            grant.revision === s.config.revision && grant.pulse === profile().pulseMs && grant.expires > now();
        const sendStop = lease => command(s, 'jogStop', fieldsFor(lease), 900, true);
        function stopJog() {
            if (attempt) {
                attempt = null;
                output(result, '已取消申请，未启动点动');
                render(s);
            }
            if (!grant) return;
            const lease = ending = grant, input = held;
            grant = held = null;
            clearTimeout(lease.timer);
            clearTimeout(input?.timer);
            if (input?.pointer !== undefined && input.node.hasPointerCapture(input.pointer))
                input.node.releasePointerCapture(input.pointer);
            output(result, '点动停止请求已发出');
            sendStop(lease).then(() => {
                if (live(s) && ending === lease) {
                    output(result, '已受理停机，请现场确认轮组已停稳');
                    s.epoch++;
                    poll(s, true);
                }
            }).catch(() => {
                if (live(s) && ending === lease && !s.blocked) s.alert = unknown;
            }).finally(() => {
                if (ending === lease) ending = null;
                render(s);
            });
            render(s);
        }
        button.onclick = async () => {
            if (grant || attempt) {
                stopJog();
                render(s);
                return;
            }
            if (!allowed() || busy() || !panel.open || aux().busy !== false || s.motion.busy()) return;
            if (profile().reserved || select.selectedIndex < 0 || select.selectedIndex >= profile().count) return;
            const request = attempt = {sent: now(), wheel: select.selectedIndex, revision: s.config.revision};
            output(result, '等待点动许可');
            render(s);
            try {
                const reply = await command(s, 'jogAcquire', {wheel: request.wheel}, 1000);
                if (!integer(reply.generation) || !reply.generation) throw new Error();
                const lease = {generation: reply.generation, sequence: 0, wheel: request.wheel,
                    revision: request.revision, before: s.status,
                    expires: request.sent + reply.leaseMs, pulse: reply.pulseMs};
                if (attempt !== request || !allowed() || !panel.open ||
                    s.config.revision !== request.revision ||
                    profile().leaseMs !== reply.leaseMs || profile().pulseMs !== reply.pulseMs ||
                    now() >= lease.expires || select.selectedIndex !== lease.wheel) {
                    sendStop(lease).catch(() => {});
                    return;
                }
                grant = lease;
                lease.timer = setTimeout(stopJog, lease.expires - now());
                s.epoch++;
                poll(s, true);
            } catch (err) {
                if (live(s) && attempt === request) output(result, failure(err));
            } finally {
                if (attempt === request) attempt = null;
                render(s);
            }
        };
        async function pulse(input) {
            if (held !== input || !grant) return;
            const lease = grant, sent = now();
            if (!confirmed() || sent >= lease.expires || document.activeElement !== input.node ||
                input.last && sent - input.last >= lease.pulse) return stopJog();
            input.last = sent;
            try {
                const ack = await command(s, 'jog', {...fieldsFor(lease), direction: input.direction}, lease.pulse - 10);
                if (held !== input || lease !== grant) return;
                if (ack.generation !== lease.generation || !confirmed()) return stopJog();
                output(result, '点动请求已受理，松开停止');
                input.timer = setTimeout(() => pulse(input), Math.max(0, lease.pulse / 2 - (now() - sent)));
            } catch (_) {
                if (held === input) stopJog();
            }
        }
        function press(node, pointer, key) {
            if (held || !confirmed() || !panel.open || select.selectedIndex !== grant.wheel) return;
            node.focus({preventScroll: true});
            if (pointer !== undefined) {
                try { node.setPointerCapture(pointer); } catch (_) { return stopJog(); }
            }
            held = {node, pointer, key, direction: Number(node.dataset.sign)};
            render(s);
            pulse(held);
        }
        on(window, 'pointerdown', e => {
            if (held) return stopJog();
            if (!buttons.includes(e.target) || !e.isPrimary || e.button !== 0 || !grant) return;
            e.preventDefault();
            press(e.target, e.pointerId);
        }, true);
        on(window, 'pointermove', e => {
            if (held && held.pointer === e.pointerId) {
                const rect = held.node.getBoundingClientRect();
                if (!e.buttons || e.clientX < rect.left || e.clientX > rect.right ||
                    e.clientY < rect.top || e.clientY > rect.bottom) stopJog();
            }
        });
        for (const type of ['pointerup', 'pointercancel', 'lostpointercapture']) {
            on(window, type, e => { if (held && held.pointer === e.pointerId) stopJog(); }, true);
        }
        on(panel, 'keydown', e => {
            if (e.key === 'Escape' && busy()) return stopJog();
            if (!buttons.includes(e.target) || e.isComposing || e.altKey || e.ctrlKey || e.metaKey ||
                ![' ', 'Enter'].includes(e.key)) return;
            e.preventDefault();
            e.stopPropagation();
            if (!e.repeat) held ? stopJog() : press(e.target, undefined, e.key);
        });
        on(window, 'keyup', e => { if (held && held.key === e.key) stopJog(); }, true);
        on(panel, 'focusout', () => { if (held) stopJog(); });
        on(window, 'compositionstart', () => { if (busy()) stopJog(); });
        on(panel, 'contextmenu', e => { if (buttons.includes(e.target)) e.preventDefault(); });
        on(panel, 'toggle', () => { if (!panel.open) stopJog(); });
        return {
            busy, stopJog,
            verify() {
                if (!grant || grant.before === s.status) return;
                if (!confirmed()) return stopJog();
                if (grant.before) {
                    grant.before = null;
                    output(result, '已获许可，按住点动');
                }
            },
            render() {
                const data = profile();
                panel.hidden = !data && !busy();
                if (data && select.dataset.rev !== String(s.config.revision)) {
                    select.dataset.rev = String(s.config.revision);
                    select.replaceChildren(...s.config.drive.wheels.map((w, i) => new Option(w.motor, String(i))));
                    output(el('jogLimit'), metric(data.milliRpm / 1000, 'rpm') + ' · ' + data.leaseMs + ' ms');
                }
                const can = allowed() && aux().busy === false && !data.reserved && !s.motion.busy();
                button.disabled = !(grant || attempt || can);
                output(button, grant || attempt ? '撤销点动许可' : '申请点动许可');
                select.disabled = !can;
                for (const node of buttons) {
                    node.disabled = !confirmed();
                    node.setAttribute('aria-pressed', String(held?.node === node));
                }
            }
        };
    }

    function chassis(s, on) {
        const {el, page} = s, pad = el('pad'), stick = el('stick'), button = el('acquire');
        const tab = page.querySelector('[data-view=drive]');
        const arrows = [...pad.querySelectorAll('[data-key]')], limits = [...page.querySelectorAll('[data-limit]')];
        const dimensions = ['diameterMm', 'trackMm', 'maxSpeedMps'];
        const count = model => model === 'diff2' ? 2 : model === 'diff4' ? 4 : 0;
        const compatible = model => s.caps.maxWheels === undefined || count(model) <= s.caps.maxWheels;
        const bound = () => s.caps.chassis === true && count(s.config?.drive?.model) > 0;
        const vectors = {ArrowUp: [0, 1], ArrowDown: [0, -1], ArrowLeft: [-1, 0], ArrowRight: [1, 0]};
        let permit, acquiring, held, stopping, confirmOwner, composing = false, scale = 0.25;
        const enabled = () => bound() && compatible(s.config.drive.model) && s.view === 'drive' &&
            valid(s) && !s.expired && !s.denied &&
            !s.locking && !s.blocked && !s.busy && !s.uncertain && !s.dirty && !s.sensors.dirty() &&
            s.status.readOnly !== true && s.status.outputUnknown !== true && s.status.stopPending !== true &&
            s.status.sensors?.battery?.low !== true && s.status.sensors?.battery?.motionAllowed !== false &&
            s.status.enabled === true && s.status.available === true && s.status.estop === false &&
            s.status.revision === s.config.revision && Number.isFinite(s.status.speedMps) &&
            Number.isFinite(s.status.yawRadps) && !composing;
        const mine = () => !!permit && permit.verified && enabled() && s.status.owner === 'web' &&
            (s.status.generation === undefined || s.status.generation === permit.generation);
        const allowed = () => enabled() && !s.status.aux?.busy && !s.status.aux?.cleanupPending &&
            s.status.canAcquire === true && Object.hasOwn(sources, s.status.owner);
        const busy = () => !!(permit || acquiring || stopping || sending || jog.busy());
        const fieldsFor = lease => ({generation: lease.generation, sequence: ++lease.sequence});
        const view = viewer(s);
        const aux = () => {
            const d = s.status;
            return fresh(s) && !d.auxReason && s.caps.chassis === true &&
                d.enabled === true && d.available === true && s.config &&
                d.revision === s.config.revision && d.aux?.revision === d.revision ? d.aux : null;
        };
        const jog = calibration(s, on, aux, fieldsFor);
        let sending, cooldown = 0;
        function canSend() {
            return mine() && !held && !sending && !stopping && !s.waitStop &&
                aux()?.busy === false && aux().cleanupPending === false;
        }
        const axis = a => Array.isArray(a) && a.length === 3 && a.every(Number.isSafeInteger) &&
            a[0] < a[1] && a[1] < a[2];
        const angles = g => axis(g?.pan) && axis(g?.tilt);
        function extras() {
            const data = aux(), g = data?.gimbal, video = view.update();
            const beep = integer(data?.beepMs) && between(data.beepMs, 1, 250);
            el('aux').hidden = s.view !== 'drive' || !(angles(g) || beep || video);
            el('beep').hidden = !beep;
            el('beep').disabled = !canSend() || now() < cooldown;
            if (beep) output(el('beep'), '短鸣 ' + data.beepMs + ' ms');
            el('gimbal').hidden = !angles(g);
            if (angles(g)) {
                for (const key of ['pan', 'tilt']) {
                    el(key).min = g[key][0];
                    el(key).max = g[key][2];
                }
                for (const key of ['pan', 'tilt', 'center', 'turn']) el(key).disabled = !canSend();
                output(el('limits'), '水平 ' + g.pan[0] + '…' + g.pan[2] + '° · 俯仰 ' +
                    g.tilt[0] + '…' + g.tilt[2] + '°');
            }
            jog.render();
        }

        el('center').onclick = () => {
            const g = aux()?.gimbal;
            if (!canSend() || !angles(g)) return;
            el('pan').value = g.pan[1];
            el('tilt').value = g.tilt[1];
        };
        async function issue(action) {
            if (!canSend()) return;
            const result = el('auxResult'), data = aux();
            const values = {};
            if (action === 'gimbal') {
                if (!angles(data.gimbal)) return;
                for (const key of ['pan', 'tilt']) {
                    const value = el(key).valueAsNumber, limits = data.gimbal[key];
                    if (!Number.isSafeInteger(value) || !between(value, limits[0], limits[2])) {
                        output(result, '请按限位填写整数角度');
                        return;
                    }
                    values[key + 'Deg'] = value;
                }
            } else {
                if (now() < cooldown || !integer(data.beepMs) || !between(data.beepMs, 1, 250)) return;
                cooldown = now() + 1000;
            }
            const lease = permit, attempt = sending = {};
            output(result, '正在处理…');
            render(s);
            try {
                const ack = await command(s, action, {...fieldsFor(lease), ...values}, 750);
                if (!live(s) || sending !== attempt || permit !== lease) return;
                if (ack.generation !== lease.generation) throw new Error();
                output(result, '请求已受理，请核对实物');
                s.epoch++;
                poll(s, true);
            } catch (err) {
                if (live(s) && sending === attempt && permit === lease) {
                    output(result, failure(err));
                    halt(true);
                }
            } finally {
                if (sending === attempt) sending = null;
                render(s);
            }
        }
        el('turn').onclick = () => issue('gimbal');
        el('beep').onclick = () => issue('beep');

        const target = () => output(el('target'), held ? '目标 ' + metric(held.speedMps, 'm/s') +
            ' · ' + metric(held.yawRadps, 'rad/s') : '目标 0 m/s');
        const release = lease => command(s, 'release', fieldsFor(lease), 1200, true).catch(() => {
            if (live(s) && !permit && !s.locking) {
                s.notice = '释放结果未知，请核对控制者';
                render(s);
            }
        });

        function clearInput() {
            const last = held;
            held = null;
            clearTimeout(last?.timer);
            if (last?.node?.hasPointerCapture(last.pointer)) last.node.releasePointerCapture(last.pointer);
            for (const arrow of arrows) arrow.setAttribute('aria-pressed', 'false');
            el('knob').style.transform = '';
            target();
        }

        function halt(leave = false) {
            const lease = permit;
            clearInput();
            confirmOwner = null;
            sending = null;
            if (leave) {
                acquiring = null;
                permit = null;
                scale = 0.25;
                jog.stopJog();
                view.close();
            }
            if (!lease) return;
            if (!stopping) {
                stopping = lease;
                s.notice = '停车请求已发出';
                command(s, 'stop', fieldsFor(lease), 900, true).then(() => {
                    if (!live(s) || stopping !== lease || s.locking || s.blocked) return;
                    s.notice = '正在停车，请核对反馈';
                    s.waitStop = true;
                    s.epoch++;
                    poll(s, true);
                }).catch(() => {
                    if (!live(s) || stopping !== lease || s.locking) return;
                    if (permit === lease) {
                        permit = null;
                        release(lease);
                    }
                    s.alert = unknown;
                }).finally(() => {
                    if (stopping === lease) stopping = null;
                    render(s);
                });
            }
            if (leave) release(lease);
            render(s);
        }

        function update() {
            const has = s.caps.chassis === true;
            el('geometry').hidden = !has;
            for (const option of el('model').options) option.disabled = !compatible(option.value);
            tab.hidden = !has;
            extras();
            if (s.view !== 'drive') return;
            output(el('owner'), owner(s));
            const can = allowed(), owned = mine();
            if (!can || confirmOwner !== s.status?.owner) confirmOwner = null;
            output(button, permit ? '释放控制' : acquiring ? '等待授权' : confirmOwner ? '确认接管' : '申请接管');
            button.disabled = !permit && (!can || busy());
            // Keep the keyboard target focused through a normal zero-command receipt.
            // press() independently blocks any new input while stopping.
            for (const arrow of [...arrows, stick]) {
                arrow.disabled = !owned;
                arrow.setAttribute('aria-disabled', String(!owned || !!stopping || !!s.waitStop));
            }
            el('stop').disabled = !permit || !!stopping;
            el('mode').disabled = !!held;
            for (const limit of limits) {
                limit.disabled = !owned || !!held || !!stopping;
                limit.setAttribute('aria-pressed', String(Number(limit.dataset.limit) === scale));
            }
            const speed = valid(s) ? metric(s.status.speedMps, 'm/s') : invalid;
            const front = s.caps.lidar ? ' · 前方 ' +
                (sensorValid(s, 'lidar') ? metric(s.status.frontM, 'm') : invalid) : '';
            output(el('motion'), !bound() ? '请到管理页绑定底盘' :
                !owned && !can && !busy() ? '只读 · 实速 ' + speed + front : '实速 ' + speed + front);
            target();
        }

        button.onclick = async () => {
            if (permit) return halt(true);
            if (busy() || !allowed()) return;
            if (s.status.owner !== 'none' && confirmOwner !== s.status.owner) {
                confirmOwner = s.status.owner;
                update();
                return;
            }
            const attempt = acquiring = {owner: s.status.owner};
            confirmOwner = null;
            s.notice = '';
            render(s);
            try {
                const ack = await command(s, 'acquire', {}, 1200);
                if (!integer(ack.generation) || !ack.generation || ack.owner !== 'web') throw new Error();
                const lease = {generation: ack.generation, sequence: 0, verified: false};
                if (acquiring !== attempt || !enabled()) return release(lease);
                permit = lease;
                s.waitStop = false;
                s.alert = '';
                s.epoch++;
                // A delayed status sampled before the grant cannot verify this owner.
                poll(s, true);
            } catch (err) {
                if (live(s) && acquiring === attempt) s.notice = failure(err);
            } finally {
                if (acquiring === attempt) acquiring = null;
                render(s);
            }
        };

        function aim(x, y) {
            const cfg = s.config.drive;
            // Keep both differential wheel speeds inside the selected linear limit.
            const v = cfg.maxSpeedMps * scale / Math.max(1, Math.abs(x) + Math.abs(y));
            held.speedMps = y * v;
            held.yawRadps = -x * v * 2000 / cfg.trackMm;
            target();
        }

        function steer(event) {
            const rect = stick.getBoundingClientRect(), radius = rect.width / 2;
            let x = (event.clientX - rect.left) / radius - 1, y = 1 - (event.clientY - rect.top) / radius;
            const distance = Math.hypot(x, y);
            if (!Number.isFinite(distance) || distance > 1.2) return halt();
            x /= Math.max(1, distance);
            y /= Math.max(1, distance);
            const travel = radius - 24;
            el('knob').style.transform = 'translate(' + x * travel + 'px,' + -y * travel + 'px)';
            if (distance < 0.14) x = y = 0;
            aim(x, y);
        }

        // Single in-flight velocity, never a backlog. Late receipts cannot restart
        // a released input. The firmware's independent expiry is still mandatory.
        async function send(input) {
            if (held !== input) return;
            if (!mine() || stopping || !pad.contains(document.activeElement) ||
                input.last && now() - input.last > 210) return halt(true);
            const lease = permit;
            input.last = now();
            try {
                const ack = await command(s, 'drive', {...fieldsFor(lease),
                    speedMps: input.speedMps, yawRadps: input.yawRadps}, 180);
                if (held !== input || permit !== lease) return;
                if (!mine() || ack.generation !== lease.generation || ack.owner !== 'web')
                    return halt(true);
                input.timer = setTimeout(() => send(input), Math.max(0, 100 - (now() - input.last)));
            } catch (_) {
                if (held === input && permit === lease) halt(true);
            }
        }

        function press(node, key, event) {
            if (!mine() || stopping || held || sending || s.waitStop) return;
            if (event) {
                event.preventDefault();
                node.focus({preventScroll: true});
                try { node.setPointerCapture(event.pointerId); } catch (_) { return; }
            }
            if (!pad.contains(document.activeElement)) return;
            const input = held = {node, key, pointer: event?.pointerId};
            s.waitStop = s.stopResult = false;
            s.notice = '';
            if (key) {
                aim(...vectors[key]);
                const arrow = arrows.find(item => item.dataset.key === key);
                arrow.setAttribute('aria-pressed', 'true');
            } else steer(event);
            if (held !== input) return;
            render(s);
            send(input);
        }

        on(window, 'pointerdown', e => {
            if (held) {
                halt();
                return;
            }
            const node = e.target.closest?.('button');
            if (!node || !pad.contains(node) || !e.isPrimary || e.button !== 0 || node.disabled) return;
            if (node === stick || node.dataset.key) press(node, node.dataset.key, e);
        }, true);
        on(window, 'pointermove', e => {
            if (held?.pointer !== e.pointerId) return;
            if (!e.buttons) return halt();
            if (held.node === stick) return steer(e);
            const rect = held.node.getBoundingClientRect();
            if (e.clientX < rect.left || e.clientX > rect.right ||
                e.clientY < rect.top || e.clientY > rect.bottom) halt();
        });
        for (const type of ['pointerup', 'pointercancel', 'lostpointercapture']) {
            on(window, type, e => {
                if (held && held.pointer === e.pointerId) halt();
            }, true);
        }
        on(pad, 'contextmenu', e => e.preventDefault());
        on(pad, 'focusout', () => { if (held) halt(); });
        on(window, 'compositionstart', () => {
            composing = true;
            if (held) halt();
        });
        on(window, 'compositionend', () => { composing = false; });
        on(pad, 'keydown', e => {
            if (e.isComposing || composing || e.ctrlKey || e.metaKey || e.altKey || e.shiftKey ||
                !pad.contains(document.activeElement) || e.target.closest('input,textarea,select,[contenteditable],[role=dialog]'))
                return;
            if (e.key !== ' ' && !Object.hasOwn(vectors, e.key)) return;
            e.preventDefault();
            e.stopPropagation();
            if (e.repeat) return;
            if (e.key === ' ' || held) halt();
            else press(null, e.key);
        });
        on(window, 'keyup', e => {
            if (held && held.key === e.key && held.pointer === undefined) halt();
        }, true);
        for (const limit of limits) limit.onclick = () => {
            if (!mine() || held) return;
            scale = Number(limit.dataset.limit);
            update();
        };
        el('mode').onclick = () => {
            if (held) return;
            stick.hidden = !stick.hidden;
            el('drive').toggleAttribute('data-stick', !stick.hidden);
            for (const arrow of arrows) arrow.hidden = !stick.hidden;
            output(el('mode'), stick.hidden ? '摇杆' : '方向键');
        };
        el('stop').onclick = () => halt();

        function wheels(data) {
            const n = count(el('model').value), list = el('wheels');
            el('dimensions').hidden = !n;
            list.replaceChildren();
            for (let i = 0; i < n; i++) {
                const item = row(s, list, 'wheel', data?.[i]);
                output(item.querySelector('legend'), '轮组 ' + (i + 1));
            }
        }
        el('model').onchange = () => wheels([...el('wheels').children].map(fields));

        function validate(drive) {
            if (!drive || !Array.isArray(drive.wheels) || !['diff2', 'diff4', 'none'].includes(drive.model) ||
                count(drive.model) !== drive.wheels.length) throw {reason: '请核对底盘和轮数'};
            if (drive.model === 'none') return;
            if (!between(drive.diameterMm, 1, 1000) || !between(drive.trackMm, 1, 5000) ||
                !between(drive.maxSpeedMps, 0.001, 10)) throw {reason: '轮径、轮距或限速无效'};
            const ids = new Set();
            for (const wheel of drive.wheels) {
                if (typeof wheel.reversed !== 'boolean') throw {reason: '请逐轮核对方向'};
                for (const id of [wheel.motor, wheel.encoder]) {
                    if (typeof id !== 'string' || !/^[A-Za-z0-9_.-]{1,31}$/.test(id) ||
                        id === '.' || id === '..' || ids.has(id)) throw {reason: '请核对电机和编码器 ID，不能重复绑定'};
                    ids.add(id);
                }
            }
        }

        return {
            mine, busy, bound, render: update, leave: () => halt(true),
            verify() {
                jog.verify();
                if (permit) {
                    permit.verified = true;
                    if (!mine()) halt(true);
                }
            },
            metrics(data, sample) {
                if (bound()) data.push(['实速', sample(s.status?.speedMps, 'm/s')],
                    ['角速度', sample(s.status?.yawRadps, 'rad/s')]);
            },
            detail(data, sample) {
                const fault = fresh(s) && s.status.auxReason;
                if (fault) data.push(['辅助操作',
                    typeof fault === 'string' && /^[A-Z][A-Z0-9_]{0,63}$/.test(fault) ? fault : invalid]);
                if (!bound()) return;
                s.config.drive.wheels.forEach((item, i) => data.push([item.motor,
                    sample(s.status?.wheelRpm?.[i], 'rpm')]));
            },
            fill({drive}) {
                if (!s.caps.chassis) return;
                validate(drive);
                el('model').value = drive.model;
                for (const key of dimensions) el(key).value = drive[key] || '';
                wheels(drive.wheels);
            },
            read(draft) {
                if (!s.caps.chassis) return;
                const model = el('model').value;
                if (!compatible(model)) throw {reason: '请核对底盘和轮数'};
                const drive = {model, wheels: [...el('wheels').children].map(item => {
                    const wheel = fields(item);
                    if (!wheel.reversed) throw {reason: '请逐轮核对方向'};
                    return {...wheel, reversed: wheel.reversed === 'true'};
                })};
                for (const key of dimensions) drive[key] = count(model) ? el(key).valueAsNumber : 0;
                validate(drive);
                draft.drive = drive;
            }
        };
    }
    /* ext:chassis:end */

    const sensorNames = {battery: '电池', imu: 'ICM42670P', lidar: 'MS200'};
    function sensorValid(s, key) {
        const reading = s.status?.sensors?.[key];
        if (!reading) return valid(s);
        return fresh(s) && reading.valid === true && integer(reading.ageMs) &&
            (reading.maxAgeMs === undefined || integer(reading.maxAgeMs) &&
                reading.ageMs + now() - s.received < reading.maxAgeMs);
    }

    function sensors(s) {
        const el = s.el, panel = el('bindings'), msg = el('senseResult');
        let saved, approved, dirty = false, discard = false, uncertain = false;
        const layout = {
            battery: {
                source: ['采样方式', ['adc', 'ina226']], peripheralId: ['外设 ID'], divider: ['分压比'],
                gain: ['增益'], offsetV: ['偏移 (V)'], alpha: ['滤波系数'], minV: ['最低 (V)'],
                tripV: ['欠压保护 (V)'], recoverV: ['恢复 (V)'], maxV: ['最高 (V)']
            },
            imu: {
                busId: ['I²C ID'], int1Id: ['中断 ID（可选）'], address: ['I²C 地址', [104, 105]],
                accelG: ['量程 (g)', [2, 4, 8, 16]], gyroDps: ['量程 (°/s)', [250, 500, 1000, 2000]]
            },
            lidar: {uartId: ['UART ID'], sectors: ['扇区数'], fullScan: ['整帧', [false, true]]}
        };
        const keys = () => Object.keys(layout).filter(key => s.caps[key] === true);
        function fill(data) {
            if (!integer(data?.revision) || Object.keys(data).some(k => k !== 'revision' && !keys().includes(k)))
                throw new Error();
            const form = document.createDocumentFragment();
            for (const key of keys()) {
                const entry = data[key], fieldset = document.createElement('fieldset');
                const label = document.createElement('label'), toggle = document.createElement('input');
                label.className = 'rb-line';
                toggle.type = 'checkbox';
                toggle.checked = !!entry;
                toggle.style.width = 'auto';
                label.append(toggle, sensorNames[key]);
                const grid = document.createElement('div');
                grid.className = 'rb-row';
                grid.hidden = !entry;
                toggle.onchange = () => { grid.hidden = !toggle.checked; };
                fieldset.dataset.sensor = key;
                fieldset.append(label, grid);
                const schema = {...layout[key], maxAgeMs: ['有效期 (ms)']};
                if (entry && (key !== 'battery' && entry.model !== sensorNames[key] ||
                    Object.keys(entry).some(k => k !== 'model' && !Object.hasOwn(schema, k)))) throw new Error();
                for (const [name, [title, options]] of Object.entries(schema)) {
                    const group = document.createElement('label');
                    const input = document.createElement(options ? 'select' : 'input');
                    if (options) {
                        input.add(new Option('请选择', ''));
                        for (const option of options) input.add(new Option(
                            typeof option === 'boolean' ? (option ? '是' : '否') : String(option), String(option)));
                    } else if (name.endsWith('Id')) input.maxLength = 31;
                    else {
                        input.type = 'number';
                        input.step = 'any';
                    }
                    input.dataset.field = name;
                    input.value = entry?.[name] ?? '';
                    group.append(title, input);
                    grid.append(group);
                }
                form.append(fieldset);
            }
            panel.replaceChildren(form);
            panel.hidden = false;
            saved = data;
            dirty = discard = uncertain = false;
        }
        function read() {
            const draft = {revision: saved.revision};
            for (const group of panel.children) {
                if (!group.querySelector('input').checked) continue;
                const key = group.dataset.sensor;
                const item = fields(group);
                if (key !== 'battery') item.model = sensorNames[key];
                if (key === 'imu' && !item.int1Id) delete item.int1Id;
                for (const [name, value] of Object.entries(item)) {
                    if (value === '' || typeof value === 'number' && !Number.isFinite(value))
                        throw {reason: '请完整填写绑定和标定参数'};
                    if (name === 'fullScan') item[name] = value === 'true';
                    else if (layout[key][name]?.[1] && name !== 'source') item[name] = Number(value);
                }
                draft[key] = item;
            }
            return draft;
        }

        async function run(action) {
            if (!fresh(s) || s.busy) return;
            const load = action === 'load', save = action === 'save', cycle = s.cycle;
            if (load && dirty && !discard) {
                discard = true;
                output(msg, '再次读取将放弃未保存的绑定');
                return;
            }
            if (!load && (!developer() || !editable(s) || !saved || uncertain || s.view !== 'manage')) return;
            try {
                const draft = load ? null : read();
                if (!load && same(draft, saved)) throw {reason: '配置没有变化'};
                if (save && !same(approved, draft)) throw {reason: '请重新预检'};
                approved = null;
                s.busy = true;
                output(msg, '正在处理…');
                render(s);
                if (draft) {
                    if (save) uncertain = true;
                    const reply = await request(s, 'sensors', save ? draft : {...draft, dryRun: true});
                    if (!live(s) || cycle !== s.cycle) return;
                    if (!save) {
                        if (reply?.dryRun !== true || reply.persisted !== false || reply.revision !== draft.revision)
                            throw {reason: '预检结果未知'};
                        approved = draft;
                        output(msg, '预检通过，尚未保存');
                        return;
                    }
                    if (reply?.persisted !== true || reply.readback !== true ||
                        reply.revision !== draft.revision + 1) throw {reason: '保存结果未知'};
                }
                const data = await request(s, 'sensors');
                if (!live(s) || cycle !== s.cycle) return;
                if (save && (data?.revision === draft.revision || !same({...draft, revision: data?.revision}, data)))
                    throw {reason: '绑定回读不一致'};
                fill(data);
                output(msg, save ? '绑定已保存并回读，请核对采样状态' : '');
            } catch (err) {
                if (live(s) && cycle === s.cycle) output(msg, failure(err) + (uncertain ? ' · 请重读绑定' : ''));
            } finally {
                if (cycle === s.cycle) {
                    s.busy = false;
                    render(s);
                }
            }
        }
        panel.oninput = panel.onchange = () => {
            dirty = true;
            discard = false;
            approved = null;
            output(msg, '绑定未保存');
            render(s);
        };
        el('readSensors').onclick = () => run('load');
        el('checkSensors').onclick = () => run('check');
        el('saveSensors').onclick = () => run('save');
        return {
            dirty: () => dirty || uncertain,
            render(edit) {
                el('sense').hidden = !keys().length;
                el('readSensors').disabled = s.busy || !fresh(s);
                panel.disabled = !edit || uncertain;
                el('checkSensors').disabled = panel.disabled || !saved;
                el('saveSensors').disabled = panel.disabled || !approved;
            }
        };
    }

    function lost(s, text) {
        s.error = text;
        if (s.motion.busy?.() || s.waitStop || s.locking || s.blocked || s.stopResult) s.alert = unknown;
        s.stopResult = false;
        s.notice = '';
        s.status = null;
        s.checked = null;
        s.motion.leave?.();
        render(s);
    }

    function suspend(s, text) {
        s.paused = true;
        ++s.cycle;
        clearTimeout(s.timer);
        clearTimeout(s.stale);
        clearTimeout(s.expiry);
        s.busy = false;
        s.polling = null;
        s.locking = false;
        s.refresh = false;
        for (const controller of s.requests) controller.abort();
        lost(s, text);
    }

    function expireReadings(s, data) {
        clearTimeout(s.expiry);
        const limits = Object.keys(sensorNames).map(key => data.sensors?.[key])
            .filter(info => info?.valid === true && integer(info.ageMs) && integer(info.maxAgeMs))
            .map(info => info.maxAgeMs - info.ageMs);
        if (integer(data.ageMs)) limits.push(2200 - data.ageMs);
        const elapsed = now() - s.received;
        const next = Math.min(...limits.filter(n => n > elapsed));
        if (next < 2200) s.expiry = setTimeout(() => {
            if (!live(s) || s.status !== data) return;
            if (!stopped(s) && s.stopResult) {
                s.stopResult = false;
                s.notice = unknown;
            }
            if (data.estop && !stopped(s)) s.alert = '急停已锁定 · ' + unknown;
            s.motion.verify?.();
            render(s);
            expireReadings(s, data);
        }, Math.ceil(next - elapsed));
    }

    function status(s, data, sent) {
        if (!data?.capabilities || typeof data.capabilities !== 'object' ||
            now() - sent >= 1800) throw new Error();
        const id = reason(data.deviceId);
        if (s.id && s.id !== id) {
            s.expired = true;
            suspend(s, '设备标识已变化，请核对后重新进入');
            return;
        }
        s.id = id;
        s.name = [reason(data.deviceName), id || location.host].filter(Boolean).join(' · ');
        output(s.el('name'), s.name);
        s.el('name').title = s.name;
        s.status = data;
        s.caps = data.capabilities;
        s.actuator = s.caps.chassis === true || s.caps.drive === true;
        s.received = sent;
        s.error = '';
        if (data.estop === true) {
            s.blocked = true;
            s.notice = '';
            s.alert = stopped(s) ? '急停已锁定 · 已确认停止' :
                '急停已锁定 · ' + unknown;
        /* ext:chassis:start */
        } else if (data.aux?.jogLocked === true) {
            s.blocked = s.jogLocked = true;
            s.notice = '';
            s.alert = '标定急停已锁定，请在现场确认停稳并复位';
        } else if (s.jogLocked && data.aux?.jogLocked === false &&
            (data.estop === false || data.estop === undefined)) {
            s.jogLocked = s.blocked = s.resetting = false;
            s.alert = '';
            s.notice = '已解除锁定，请重新申请接管';
        /* ext:chassis:end */
        } else if (s.resetting && data.estop === false) {
            s.blocked = s.resetting = false;
            s.alert = '';
            s.notice = '已解除锁定，请重新申请接管';
        } else if (s.waitStop) {
            s.stopResult = stopped(s);
            s.notice = s.stopResult ? '已确认停止' : data.stopPending ? '正在停车' : unknown;
            s.waitStop = data.stopPending === true;
            if (!s.stopResult && !s.waitStop && s.motion.mine?.()) s.motion.leave();
        } else if (s.stopResult && !stopped(s)) {
            s.stopResult = false;
            s.notice = '';
        }
        s.motion.verify?.();
        expireReadings(s, data);
        clearTimeout(s.stale);
        const remaining = 2200 - (now() - sent);
        s.stale = setTimeout(() => {
            if (live(s) && s.status === data) lost(s, '数据超时');
        }, remaining);
        render(s);
    }

    async function poll(s, immediate = false) {
        if (!live(s)) return;
        if (s.polling) {
            if (immediate) s.refresh = true;
            return;
        }
        clearTimeout(s.timer);
        const token = s.polling = {}, sent = now(), epoch = s.epoch;
        let interval = 1000;
        try {
            const data = await request(s, 'status', null, 1800);
            if (!live(s) || token !== s.polling || epoch !== s.epoch) return;
            status(s, data, sent);
            if (live(s) && !s.loaded && !s.busy) {
                s.loaded = true;
                void configure(s, 'load');
            }
        } catch (err) {
            if (!live(s) || token !== s.polling || epoch !== s.epoch) return;
            interval = err?.status === 429 ? 5000 : 2500;
            lost(s, failure(err));
        } finally {
            if (s.polling === token) {
                s.polling = null;
                if (live(s)) {
                    const delay = s.refresh ? 0 : Math.max(100, interval - (now() - sent));
                    s.refresh = false;
                    s.timer = setTimeout(() => poll(s), delay);
                    render(s);
                }
            }
        }
    }

    /* ext:chassis:start */
    async function emergency(s, reset) {
        if (!live(s) || !s.actuator || !fresh(s) || s.locking || s.el(reset ? 'reset' : 'estop').disabled) return;
        const cycle = s.cycle;
        s.locking = s.blocked = true;
        s.resetRequest = reset;
        s.resetting = false;
        s.waitStop = false;
        s.checked = null;
        ++s.epoch;
        // Independent of the drive request, the ordinary stop and config traffic.
        const pending = command(s, reset ? 'reset' : 'estop', {}, 1500, !reset);
        s.motion.leave?.();
        s.notice = '';
        render(s);
        try {
            await pending;
            if (!live(s) || cycle !== s.cycle) return;
            s.resetting = reset;
            s.alert = reset ? '复位已受理，等待回读' : '正在停车 · ' + unknown;
        } catch (err) {
            if (live(s) && cycle === s.cycle) s.alert = failure(err) + ' · ' + unknown;
        } finally {
            if (live(s) && cycle === s.cycle) {
                s.locking = false;
                ++s.epoch;
                render(s);
                poll(s, true);
            }
        }
    }

    /* ext:chassis:end */

    function hide() {
        const s = active;
        if (!s) return;
        active = null;
        s.listeners.abort();
        s.observer?.disconnect();
        suspend(s, '');
    }

    function mount() {
        const page = document.getElementById('robot-page');
        if (!page || AppState.currentPage !== 'robot' || active?.page === page) return;
        hide();
        const el = key => page.querySelector('#rb-' + key);
        const s = active = {
            page, el, view: 'status', requests: new Set(), listeners: new AbortController(),
            name: location.host, caps: {}, motion: {}, protocol: {}, cycle: 0, epoch: 0
        };
        const on = (target, type, fn, capture = false) =>
            target.addEventListener(type, fn, {capture, signal: s.listeners.signal});
        s.sensors = sensors(s);
        /* ext:chassis:start */
        s.motion = chassis(s, on);
        s.geometry = geometryWizard(s, on);
        /* ext:chassis:end */
        /* ext:microRos:start */
        s.protocol = protocol(s);
        /* ext:microRos:end */
        for (const button of page.querySelectorAll('[data-view]')) {
            button.onclick = () => switchView(s, button.dataset.view);
        }
        /* ext:chassis:start */
        el('estop').onclick = () => emergency(s, false);
        el('reset').onclick = () => emergency(s, true);
        /* ext:chassis:end */
        el('features').onclick = () => AppState.changePage('features');
        el('peripheral').onclick = () => AppState.changePage('peripheral');
        el('retry').onclick = () => poll(s, true);
        el('detail').parentElement.ontoggle = () => { if (current(s)) metrics(s); };
        el('reload').onclick = () => configure(s, 'load');
        el('check').onclick = () => configure(s, 'check');
        el('save').onclick = () => configure(s, 'save');
        el('form').oninput = el('form').onchange = () => changed(s);
        const resume = () => {
            if (s.expired || document.hidden || !current(s) || !navigator.onLine) return;
            s.paused = false;
            if (!s.config) s.loaded = false;
            poll(s);
        };
        on(window, 'offline', () => suspend(s, '设备失联'));
        on(window, 'online', resume);
        on(window, 'blur', () => s.motion.leave?.());
        on(window, 'orientationchange', () => s.motion.leave?.());
        on(document, 'visibilitychange', () => document.hidden ? suspend(s, '已暂停') : resume());
        const app = document.getElementById('app-container');
        if (app) {
            s.observer = new MutationObserver(() => {
                if (app.classList.contains('fb-hidden') || !current(s)) hide();
            });
            s.observer.observe(app, {attributes: true, attributeFilter: ['class']});
        }
        output(el('name'), s.name);
        render(s);
        if (!navigator.onLine) suspend(s, '设备失联');
        else resume();
    }

    window.addEventListener('pagehide', hide);
    window.addEventListener('pageshow', event => { if (event.persisted) mount(); });
    AppState.onPageHide('robot', hide);
    AppState.registerModule('robot', {loadRobotPage: mount});
})();
