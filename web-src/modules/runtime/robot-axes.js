// Shared S3 configuration bundle. The peripheral editor and robot console
// register independently of mounting, fetching or activating any hardware.
(function () {
    'use strict';
    const methods = {};
    const groups = {
        /* ext:dcMotor:start */
        motors: ['直流电机', {
            id: ['实例 ID', 'text'], slot: ['电机通道', 'number'], bridge: ['驱动方式', ['phaseEnable', 'inIn']],
            startPermille: ['起动千分比', 'number'], maxPermille: ['最大千分比', 'number'],
            slewPermillePerSec: ['每秒变化量（千分比）', 'number'], deadTimeUs: ['换向间隔（μs）', 'number'],
            reversed: ['反向', 'checkbox']
        }],
        /* ext:dcMotor:end */
        /* ext:pcnt:start */
        encoders: ['脉冲计数', {
            id: ['实例 ID', 'text'], slot: ['计数单元', 'number'], mode: ['计数模式', ['single1', 'single2', 'quad2', 'quad4']],
            pulsesPerRev: ['每转脉冲数', 'number'], gearRatio: ['减速比', 'number'],
            maxCountsPerSec: ['每秒最大计数', 'number'], glitchNs: ['毛刺过滤（ns）', 'number'],
            reversed: ['反向', 'checkbox']
        }],
        /* ext:pcnt:end */
        /* ext:pidControl:start */
        pids: ['PID 控制器', {
            id: ['实例 ID', 'text'], unit: ['输入单位', ['adc', 'rpm']], source: ['反馈 ID', 'text'], output: ['输出 ID', 'text'],
            periodMs: ['周期（ms）', 'number'], maxAgeMs: ['反馈有效期（ms）', 'number'],
            kp: ['Kp', 'number'], ki: ['Ki', 'number'], kd: ['Kd', 'number'],
            minimum: ['输出下限', 'number'], maximum: ['输出上限', 'number'], integralLimit: ['积分限幅', 'number']
        }]
        /* ext:pidControl:end */
    };
    function add(parent, tag, text) {
        const node = document.createElement(tag);
        if (text) node.textContent = text;
        parent.append(node);
        return node;
    }
    /* ext:robotAxes:start */
    let live;
    function close() {
        if (live) live.abort();
        live = null;
    }
    function button(parent, label, click) {
        const node = add(parent, 'button', label);
        node.type = 'button';
        node.className = 'fb-btn';
        node.onclick = click;
        return node;
    }
    function openRobotAxes(root) {
        close();
        const view = root.querySelector('#robot-axes-form');
        const message = root.querySelector('#robot-axes-result');
        const scope = live = new AbortController();
        const active = () => root.isConnected && live === scope && !scope.signal.aborted;
        let pending = false;
        let maxAxes = 0, closedLoop = false;
        let draft;
        async function request(body) {
            const controller = new AbortController();
            const abort = () => controller.abort();
            const timer = setTimeout(abort, 5000);
            scope.signal.addEventListener('abort', abort, {once: true});
            try {
                const response = await fetch('/api/robot/axes', {
                    method: body ? 'POST' : 'GET', credentials: 'same-origin', mode: 'same-origin',
                    redirect: 'error', cache: 'no-store', signal: controller.signal,
                    headers: body ? {'Content-Type': 'application/json'} : {},
                    body: body ? JSON.stringify(body) : undefined
                });
                const result = await response.json();
                if (!response.ok || result.success !== true || result.degraded || !result.data) {
                    throw new Error(response.status === 403 ? '请先开启开发者模式' : '设备拒绝当前绑定，请核对参数、版本和资源占用');
                }
                return result.data;
            } finally {
                clearTimeout(timer);
                scope.signal.removeEventListener('abort', abort);
            }
        }
        function render() {
            view.replaceChildren();
            for (const [group, [label, schema]] of Object.entries(groups)) {
                const rows = draft[group];
                if (!Array.isArray(rows)) continue;
                const section = add(view, 'section');
                add(section, 'h4', label);
                for (const row of rows) {
                    const box = add(section, 'div');
                    box.style.cssText = 'display:grid;grid-template-columns:repeat(auto-fit,minmax(min(100%,9rem),1fr));gap:10px;margin:12px 0';
                    for (const [key, [name, type]] of Object.entries(schema)) {
                        const field = add(box, 'label', name);
                        const select = Array.isArray(type);
                        const input = add(field, select ? 'select' : 'input');
                        if (select) {
                            add(input, 'option', '请选择').value = '';
                            for (const value of type) {
                                if (value !== 'rpm' || closedLoop) add(input, 'option', value).value = value;
                            }
                        } else input.type = type;
                        if (type === 'checkbox') {
                            input.checked = row[key] === true;
                            row[key] = input.checked;
                        } else {
                            input.style.cssText = 'display:block;max-width:100%;width:100%;box-sizing:border-box';
                            input.value = row[key] ?? '';
                            input.required = true;
                            if (type === 'number') input.step = 'any';
                            if (type === 'text') input.maxLength = 31;
                        }
                        input.oninput = () => {
                            row[key] = type === 'checkbox' ? input.checked :
                                type === 'number' ? input.valueAsNumber : input.value.trim();
                            message.textContent = '有未保存的修改';
                        };
                    }
                    button(box, '移除此项', () => { rows.splice(rows.indexOf(row), 1); render(); });
                }
                button(section, '添加', () => { rows.push({}); render(); }).disabled = rows.length >= maxAxes;
            }
            const actions = add(view, 'div');
            actions.style.cssText = 'display:flex;gap:8px;flex-wrap:wrap;margin-top:12px';
            button(actions, '重新读取', () => run('read'));
            button(actions, '预检', () => run('check'));
            button(actions, '保存并回读', () => run('save'));
        }
        function same(a, b) {
            if (a === b) return true;
            if (!a || !b || typeof a !== 'object' || typeof b !== 'object' || Array.isArray(a) !== Array.isArray(b))
                return false;
            const keys = Object.keys(a);
            return keys.length === Object.keys(b).length && keys.every(k => Object.hasOwn(b, k) && same(a[k], b[k]));
        }
        async function run(action) {
            if (!active() || pending) return;
            if (action !== 'read') {
                const bad = Array.from(view.querySelectorAll('input,select')).find(input => !input.checkValidity());
                if (bad) { bad.reportValidity(); return; }
            }
            pending = true;
            view.inert = true;
            message.textContent = '正在核对外设绑定';
            let submitted = false;
            try {
                if (action !== 'read') {
                    await request({...draft, dryRun: true});
                    if (!active()) return;
                    if (action === 'check') { message.textContent = '预检通过，尚未保存'; return; }
                    submitted = true;
                    const written = await request(draft);
                    if (!active()) return;
                    if (!Number.isSafeInteger(written.revision)) throw new Error();
                    draft.revision = written.revision;
                }
                const {maxAxes: limit, closedLoop: hasLoop, ...loaded} = await request();
                if (!active()) return;
                if (![2, 4].includes(limit) || loaded.version !== 1 || !Number.isSafeInteger(loaded.revision) ||
                    Object.keys(groups).some(key => !Array.isArray(loaded[key]) || loaded[key].length > limit) ||
                    (submitted && !same(draft, loaded))) throw new Error();
                maxAxes = limit;
                closedLoop = hasLoop === true;
                draft = loaded;
                render();
                message.textContent = submitted ? '已保存，回读一致。未运行外设。' : '已读取绑定';
            } catch (error) {
                if (!active()) return;
                if (submitted) {
                    draft = null;
                    view.replaceChildren();
                }
                if (!draft) {
                    view.replaceChildren();
                    button(view, '重新读取', () => run('read'));
                }
                message.textContent = submitted ? '保存结果未知，请先重新读取' :
                    error.message?.startsWith('请先') || error.message?.startsWith('设备拒绝') ?
                        error.message : '外设绑定读取或预检失败';
            } finally {
                pending = false;
                view.inert = false;
            }
        }
        run('read');
    }
    AppState.onPageHide('robot-axes', close);
    methods.openRobotAxes = openRobotAxes;
    /* ext:robotAxes:end */

    /* ext:chassis:start */
    // Keep the extra measurement fields out of the initial page and the saved axis settings.
    methods.createRobotCalibrationForm = function(form, signal) {
        const panel = document.createElement('details');
        panel.id = 'rb-calibration';
        panel.hidden = true;
        form.before(panel);
        signal.addEventListener('abort', () => panel.remove(), {once: true});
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
        function clear() {
            for (const field of [...straight, ...turns].flat()) field.value = '';
        }
        function measurements() {
            return {straight: values(straight), turns: values(turns)};
        }
        return {panel, reading, estimate, apply, result, clear, measurements};
    };
    /* ext:chassis:end */

    /* ext:robotBoard:start */
    // Only the operator's worksheet can supply a binding. Never infer a
    // direction, ID, pin or dimension from the unverified board reference.
    methods.robotBoard = function (s, {rows, fields, fresh, output, reason, same, canUndo, undo, changed, canDraft}) {
        const box = s.el('board');
        const sheet = add(box, 'details');
        add(sheet, 'summary', '整车向导 · 两轮 / 四轮差速');
        add(sheet, 'p', '① 在外设页配置电机和编码器。首行填轮径、轮距（mm）和限速（m/s），空格分隔。' +
            '每轮一行，填电机 ID、编码器 ID 和方向（+ 或 -）。两轮按左、右，四轮按左前、左后、右前、右后。');
        const text = add(add(sheet, 'label', '底盘清单'), 'textarea');
        text.rows = 5;
        text.maxLength = 384;
        text.cols = 15;
        const bar = add(sheet, 'div');
        bar.className = 'rb-line';
        const copy = add(bar, 'button', '从表单提取');
        const use = add(bar, 'button', '填入底盘草案');
        copy.type = use.type = 'button';
        copy.className = use.className = 'fb-btn fb-btn-sm';
        const hint = add(sheet, 'p');
        hint.role = 'status';
        text.oninput = () => output(hint, '');
        add(sheet, 'p', '② 核对轮序、方向和 PCNT。③ 单独预检感知外设。④ 按需配置 Agent 和话题。' +
            '⑤ 在表单预检，再核对差异并保存回读。清单不含接线、标定和授权。');
        let base;
        copy.onclick = () => {
            if (!fresh(s) || s.view !== 'manage' || !s.config) return;
            if (text.value.trim()) return output(hint, '请先清空清单');
            try {
                const draft = {};
                s.motion.read(draft);
                const d = draft.drive;
                if (!d.wheels.length) throw {reason: '请核对底盘和轮数'};
                text.value = [[d.diameterMm, d.trackMm, d.maxSpeedMps].join(' '),
                    ...d.wheels.map(w => [w.motor, w.encoder, w.reversed ? '-' : '+'].join(' '))].join('\n');
                output(hint, '仅含当前表单，未验证实物');
            } catch (e) { output(hint, e.reason || '请重新预检'); }
        };
        use.onclick = () => {
            if (base !== s.config || !canDraft() || !fresh(s) || !box.open || !sheet.open) return;
            try {
                const bad = {reason: '请核对清单行数、参数和每轮方向'};
                if (text.value.length > text.maxLength) throw bad;
                const [dims, ...entries] = text.value.trim().split('\n').map(line => line.trim().split(/\s+/));
                if (![2, 4].includes(entries.length) || ![2, 4].includes(s.caps.maxWheels) ||
                    entries.length > s.caps.maxWheels ||
                    dims.length !== 3 || dims.some(v => !/^\d+(?:\.\d+)?$/.test(v))) throw bad;
                const [diameterMm, trackMm, maxSpeedMps] = dims.map(Number);
                const drive = {model: 'diff' + entries.length, diameterMm, trackMm, maxSpeedMps,
                    wheels: entries.map(entry => {
                        const [motor, encoder, dir] = entry;
                        if (entry.length !== 3 || !['+', '-'].includes(dir)) throw bad;
                        return {motor, encoder, reversed: dir === '-'};
                    })};
                if (same(s.config.drive, drive)) throw {reason: '配置没有变化'};
                s.motion.fill({drive});
                changed(s);
                output(hint, '草案未保存，请逐轮核对方向');
            } catch (e) { output(hint, e.reason || '请重新预检'); }
        };
        const note = add(box, 'p'), list = add(box, 'dl');
        const guide = add(box, 'div');
        guide.className = 'rb-line';
        // These steps only reveal the existing controls. In particular they
        // never click a read, preview, permit, save or connection button.
        function step(label, id) {
            const target = s.page.querySelector('#rb-' + id);
            if (!target) return;
            const link = add(guide, 'button', label);
            link.type = 'button';
            link.onclick = () => {
                if (target.hidden) return;
                if (target.tagName === 'DETAILS') target.open = true;
                target.scrollIntoView({block: 'center'});
                target.querySelector('summary,select,input')?.focus({preventScroll: true});
            };
            return link;
        }
        step('差速底盘', 'geometry');
        const sense = step('感知外设绑定', 'sense');
        step('话题映射', 'protocol');
        const back = add(guide, 'button', '撤销修改');
        back.type = 'button';
        back.onclick = undo;
        const summary = add(box, 'dl');
        const motors = ['M1 · 左前', 'M2 · 左后', 'M3 · 右前', 'M4 · 右后'];
        const pins = ['m1', 'm2', 'm3', 'm4', 'imu', 'lidar', 'servo', 'battery', 'beep', 'consoleOrAgent',
            'expansion', 'boot', 'key', 'led'];
        const labels = [...motors, 'IMU', 'MS200', 'S1 / S2', '电池', '蜂鸣器', 'UART', '扩展口', 'BOOT', 'KEY', 'LED'];
        const update = () => {
            const b = fresh(s) && s.status.board, ref = b?.yahboom;
            box.hidden = !s.caps.chassis;
            if (base !== s.config || !fresh(s) || s.view !== 'manage' || box.hidden) {
                text.value = '';
                output(hint, '');
                base = s.config;
            }
            if (!box.open || s.view !== 'manage' || box.hidden) return;
            use.disabled = !canDraft();
            sense.hidden = !(s.caps.battery || s.caps.imu || s.caps.lidar);
            back.hidden = !s.previous;
            back.disabled = !canUndo();
            const wheels = [...s.el('wheels').children].map(fields);
            const ids = wheels.flatMap(w => [w.motor, w.encoder]).filter(Boolean);
            const plan = s.checked || (!s.dirty && s.config);
            const maps = plan?.ros?.mappings || [];
            const diff = [];
            if (s.checked) for (const [label, k] of [['差速底盘', 'drive'], ['话题映射', 'ros']]) {
                for (const [key, value] of Object.entries(plan[k] || {})) {
                    const old = s.config[k]?.[key];
                    if (!same(old, value)) diff.push([label + ' · ' + key, Array.isArray(value) ?
                        old?.length + ' → ' + value.length : old + ' → ' + value]);
                }
            }
            rows(summary, [
                ['PCNT', wheels.length + ' / ' + (s.caps.maxWheels ?? '—') + ' · ' +
                    (wheels.length && ids.length === 2 * wheels.length && new Set(ids).size === ids.length ?
                        '✓' : '请核对')],
                ['ROS', !plan?.ros ? '—' : maps.length + ' · ' + maps.reduce((hz, m) => hz + m.hz, 0) + ' Hz'],
                ...diff
            ]);
            if (ref?.id !== 'yahboom-microros-robot' || ref.verified !== false || !ref.pins) {
                output(note, '无可用的参考板档');
                list.replaceChildren();
                return;
            }
            output(note, '亚博原版四轮仅供对照。先核实板卡修订、独立断能和复位反馈，再逐轮核对驱动、编码器和方向。' +
                ' ' + reason(ref.reason));
            const data = [
                [reason(ref.module), ref.capacityMatch === true ? '容量匹配，实物待核验' : '容量未匹配'],
                ['本机板档', b.registered === true ? '已登记' : reason(b.reason) || '未登记'],
                ['四轮差速', s.caps.maxWheels !== 4 ? '本机不支持' : s.el('model').value === 'diff4' ?
                    '请核对轮序' : '草案未选用'],
                ['草案尺寸与限速', s.el('model').value === 'diff4' ?
                    ['diameterMm', 'trackMm', 'maxSpeedMps'].map((key, i) =>
                        (s.el(key).value || '—') + (i < 2 ? ' mm' : ' m/s')).join(' / ') : '—']
            ];
            for (const [i, key] of pins.entries()) {
                const nums = ref.pins[key];
                let text = Array.isArray(nums) && nums.length > 0 && nums.length <= 4 &&
                    nums.every(n => Number.isInteger(n) && n >= 0 && n <= 48) ? 'GPIO ' + nums.join(' / ') : '未知';
                if (i < 4 && wheels.length === 4) {
                    const wheel = wheels[i];
                    text += ' · ' + (wheel.motor || '—') + ' / ' + (wheel.encoder || '—') + ' · ' +
                        (wheel.reversed === 'true' ? '反向' : wheel.reversed === 'false' ? '正向' : '请核对');
                }
                data.push([labels[i], text]);
            }
            rows(list, data);
        };
        box.ontoggle = update;
        return update;
    };
    /* ext:robotBoard:end */

    /* ext:robotMulti:start */
    // Match the bounded firmware table. The runtime still verifies cache
    // ownership, session generation, interlocks and the physical lease.
    methods.robotTopicPlan = function (agent, caps) {
        const choices = {};
        if (agent.scalarPublisher === true) {
            choices.uptimeSeconds = ['pub', 10, 'Float32'];
            choices['cache.'] = ['pub', 10, 'Float32', 'Bool', 'Int32', 'UInt16'];
        }
        if (agent.batteryPublisher === true && agent.scalarPublisher === true && caps.battery === true)
            choices.battery = ['pub', 10, 'Float32'];
        if (agent.odometryPublisher === true && caps.odometry === true) choices.base = ['pub', 20, 'Odometry'];
        if (agent.imuPublisher === true && caps.imu === true) choices.imu = ['pub', 20, 'Imu'];
        if (agent.scanPublisher === true && caps.lidar === true && caps.fullScan === true && caps.udp === true)
            choices.scan = ['pub', 10, 'LaserScan'];
        if (agent.controlSubscriber === true && caps.chassis === true) {
            choices.cmd_vel = ['sub', 20, 'Twist'];
            if (agent.scalarPublisher === true) {
                choices.servo_s1 = choices.servo_s2 = ['sub', 10, 'Int32'];
                choices.beep = ['sub', 10, 'UInt16'];
            }
        }
        const reserved = {odom_raw: 'base', scan: 'scan', imu: 'imu', battery: 'battery'};
        const limit = maps => maps.some(m => m?.type === 'LaserScan') ? [4, 4, 60] :
            maps.some(m => ['Imu', 'Odometry', 'Twist'].includes(m?.type)) ? [3, 4, 50] : [2, 2, 10];
        const key = source => typeof source === 'string' && /^cache\.(?!\.{1,2}$)[\w.-]{1,31}$/.test(source) ?
            'cache.' : source;
        function error(mappings) {
            let pub = 0, hz = 0, bytes = 0;
            const topics = new Set(), sources = new Set();
            for (const m of mappings) {
                const name = key(m?.source);
                if (!Object.hasOwn(choices, name) || typeof name !== 'string' || m.source === 'cache.' ||
                    typeof m.topic !== 'string' || m.topic.length > 63 || !/^(\/[A-Za-z_]\w*)+$/.test(m.topic))
                    return '请核对绝对话题名和数据源';
                const [direction, max, ...types] = choices[name];
                const leaf = m.topic.split('/').pop();
                if (direction !== m.direction || !types.includes(m.type) || !Number.isInteger(m.hz) ||
                    m.hz < 1 || m.hz > max || ['odom', 'tf', 'tf_static'].includes(leaf) ||
                    (direction === 'sub' ? name !== leaf : ['cmd_vel', 'servo_s1', 'servo_s2', 'beep'].includes(leaf)) ||
                    (Object.hasOwn(reserved, leaf) && reserved[leaf] !== name)) return '请核对话题用途、类型和频率';
                if (topics.has(m.topic) || sources.has(m.source)) return '话题或数据源重复';
                topics.add(m.topic);
                sources.add(m.source);
                if (direction === 'pub') {
                    pub++;
                    hz += m.hz;
                    bytes += (({Imu: 352, Odometry: 800, LaserScan: 3072}[m.type] || 4) + 48) * m.hz;
                }
            }
            const [maxPub, maxSub, maxHz] = limit(mappings);
            return pub > maxPub || mappings.length - pub > maxSub || hz > maxHz || bytes > 60000 ?
                '已超出映射数量或总发布频率' : '';
        }
        return {choices, key, error, limit};
    };
    /* ext:robotMulti:end */

    // This constant also removes the cache editor, control indicators and
    // subscription draft actions from production single-publisher bundles.
    const expanded =
    /* ext:robotMulti:start */
        true ||
    /* ext:robotMulti:end */
        false;
    /* ext:microRos:start */
    methods.robotProtocol = function (s, {editable, integer, between, live, render, output, reason,
        rows, fields, row, changed, command, failure}) {
        const el = s.el, list = el('mappings'), box = el('diff');
        const path = /^(\/[A-Za-z_]\w*)+$/;
        const odom = () => s.status?.agent?.odometryPublisher === true && s.caps.odometry === true;
        const scalar = () => s.status?.agent?.scalarPublisher !== false;
        const multi = () => s.status?.agent?.multiMapping === true;
        const legacy = () => ({
            choices: {
                ...(scalar() && {uptimeSeconds: ['pub', 1, 'Float32']}),
                ...(odom() && {base: ['pub', 1, 'Odometry']})
            },
            key: name => name,
            error: maps => maps.length > 1 || maps.some(m => m?.direction !== 'pub' || m.hz !== 1 ||
                !(odom() && m.source === 'base' && m.type === 'Odometry' && m.topic === '/odom_raw' ||
                  scalar() && m.source === 'uptimeSeconds' && m.type === 'Float32' && typeof m.topic === 'string' &&
                  path.test(m.topic) && !/\/(?:odom|odom_raw|tf|tf_static)$/.test(m.topic))) ? '映射超出本机能力' : ''
        });
        const plan = () => expanded && multi() ? methods.robotTopicPlan?.(s.status.agent, s.caps) : legacy();
        const transport = () => {
            const serial = el('transport').value === 'serial';
            for (const id of ['host', 'port']) el(id).parentNode.hidden = serial;
        };
        const ipv4 = value => {
            const parts = value.split('.');
            return parts.length === 4 && parts.every(p => /^(0|[1-9]\d{0,2})$/.test(p) && Number(p) <= 255) &&
                Number(parts[0]) > 0 && Number(parts[0]) < 224 && parts[0] !== '127' && parts[3] !== '255';
        };
        const draftRows = () => [...list.children].map(node => {
            const item = fields(node);
            if (expanded && item.source === 'cache.') item.source += node.querySelector('[data-cache]').value.trim();
            return item;
        });
        const topic = source => {
            const space = el('namespace').value.trim();
            return (space === '/' ? '' : space) + '/' + (source === 'base' ? 'odom_raw' : source);
        };
        function mapping(data = {}) {
            const {choices, key} = plan();
            const item = row(s, list, 'mapping', data);
            const field = name => item.querySelector('[data-field="' + name + '"]');
            const direction = field('direction'), type = field('type'), source = field('source');
            const hz = field('hz'), name = field('topic');
            if (expanded) {
                if (Object.values(choices).some(c => c[0] === 'sub')) direction.add(new Option('订阅', 'sub'));
                direction.options[0].hidden = direction.options[0].disabled = !Object.values(choices).some(c => c[0] === 'pub');
            }
            direction.value = data.direction || (expanded && direction.options[0].disabled ? 'sub' : 'pub');
            let cache;
            if (expanded && choices['cache.']) {
                const label = add(source.parentElement.parentElement, 'label', '缓存键');
                cache = add(label, 'input');
                cache.dataset.cache = '';
                cache.maxLength = 31;
                cache.autocomplete = 'off';
            }
            const sync = () => {
                const id = source.value, [, max, ...types] = choices[id];
                type.replaceChildren(...types.map(t => new Option(t, t)));
                hz.max = max;
                hz.value = '1';
                if (expanded && cache) {
                    cache.parentElement.hidden = id !== 'cache.';
                    cache.value = '';
                }
                const fixed = !(expanded && multi()) && id === 'base';
                name.readOnly = fixed;
                name.value = fixed ? '/odom_raw' : !id || (expanded && id === 'cache.') ? '' : topic(id);
            };
            const sources = initial => {
                const ids = Object.keys(choices).filter(id => choices[id][0] === direction.value);
                source.replaceChildren(...ids.map(id => new Option(id, id)));
                if (initial) source.value = key(initial);
                sync();
            };
            sources(data.source);
            if (data.source) {
                name.value = data.topic;
                type.value = data.type;
                hz.value = data.hz;
                if (expanded && source.value === 'cache.') cache.value = data.source.slice(6);
            }
            direction.onchange = () => sources();
            source.onchange = sync;
            item.querySelector('button').onclick = () => {
                item.remove();
                changed(s);
            };
        }
        el('transport').onchange = transport;
        el('add').onclick = () => {
            if (el('add').disabled || !editable(s)) return;
            mapping();
            changed(s);
        };
        el('enable').onclick = () => AppState.changePage('features');

        // Suggestions compare against the live draft and do not overwrite
        // existing topics. Even an explicitly added row requires validation.
        const template = [
            ['imu', 'Imu'], ['base', 'Odometry'], ['scan', 'LaserScan'],
            ['cmd_vel', 'Twist'], ['beep', 'UInt16'], ['servo_s1', 'Int32'], ['servo_s2', 'Int32']
        ];
        let previous, undo;
        function compare() {
            if (!expanded) {
                output(box, '· 亚博模板仅供对照，本机未开放以下类型和订阅');
                rows(add(box, 'dl'), template.filter(([source]) => source !== 'base' || !odom())
                    .map(([source, type]) => [topic(source), type]));
                return;
            }
            const policy = plan(), draft = draftRows();
            const signature = JSON.stringify([draft, el('namespace').value, policy?.choices, el('form').disabled]);
            if (signature === previous) return;
            previous = signature;
            output(box, '对照当前草案。添加只修改本页，订阅仍需现场授权。');
            /* ext:microRos:end */
            /* ext:robotMulti:start */
            if (multi() && policy && !el('form').disabled) {
                const action = (label, kind, run) => {
                    const b = add(box, 'button', label);
                    b.dataset.batch = kind;
                    b.type = 'button';
                    b.onclick = () => {
                        if (!b.isConnected || !editable(s) || s.view !== 'manage' || el('form').disabled ||
                            !multi() || !plan() || JSON.stringify([draftRows(), el('namespace').value,
                                plan().choices, false]) !== signature) return;
                        run();
                        changed(s);
                    };
                };
                // Append one direction at a time. No inferred outputs, no
                // replacement of existing bindings and no automatic save.
                for (const direction of ['pub', 'sub']) {
                    const extra = [];
                    let conflict = false;
                    template.forEach(([source, type], i) => {
                        if ((i < 3 ? 'pub' : 'sub') !== direction || !policy.choices[source]) return;
                        const name = topic(source);
                        const found = draft.find(m => m.source === source || m.topic === name);
                        if (found) conflict ||= found.source !== source || found.topic !== name;
                        else extra.push({source, direction, topic: name, type,
                            hz: source === 'beep' ? 1 : policy.choices[source][1]});
                    });
                    const space = el('namespace').value.trim();
                    if (conflict || !extra.length || space !== '/' && !path.test(space) ||
                        policy.error([...draft, ...extra])) continue;
                    action((direction === 'pub' ? '发布' : '订阅') + ' · ' + '填入草案', direction, () => {
                        extra.forEach(mapping);
                        undo = {size: draft.length, after: JSON.stringify(draftRows())};
                    });
                }
                if (undo && JSON.stringify(draft) === undo.after) action('撤销', 'undo', () => {
                    while (list.childElementCount > undo.size) list.lastElementChild.remove();
                    undo = null;
                });
            }
            /* ext:robotMulti:end */
            /* ext:microRos:start */
            const table = add(box, 'dl');
            rows(table, template.map(([source, type], i) => {
                const direction = i < 3 ? 'pub' : 'sub';
                const expected = topic(source);
                const entry = draft.find(m => m.source === source || m.topic === expected);
                const part = document.createElement('div');
                const unit = {cmd_vel: ' (m/s, rad/s)', beep: ' (1)', servo_s1: ' (°)', servo_s2: ' (°)'};
                add(part, 'span', (i < 3 ? '↑ ' : '↓ ') + type + (unit[source] || '') + ' · ');
                if (!policy?.choices[source]) part.append('本机不支持');
                else if (entry) part.append(entry.source === source && entry.topic === expected &&
                    entry.type === type && entry.direction === direction ?
                    '✓ ' + entry.hz + ' Hz' : '请核对' + ' ' + entry.topic + ' · ' + entry.source);
                else if (el('form').disabled || !multi()) part.append('—');
                else {
                    const proposal = {topic: expected, direction, source, type, hz: 1};
                    const issue = policy.error([...draft, proposal]);
                    if (issue) part.append(issue);
                    else {
                        const apply = add(part, 'button', '填入草案');
                        apply.type = 'button';
                        apply.dataset.suggest = source;
                        apply.onclick = () => {
                            const next = [...draftRows(), proposal];
                            if (!editable(s) || s.view !== 'manage' || el('form').disabled || !apply.isConnected ||
                                !plan() || plan().error(next) || topic(source) !== expected) return;
                            mapping(proposal);
                            changed(s);
                        };
                    }
                }
                return [expected, part];
            }));
        }
        el('template').onclick = () => {
            box.hidden = !box.hidden;
            if (!box.hidden) compare();
        };
        for (const action of ['connect', 'disconnect', 'probe']) {
            el(action).onclick = async () => {
                if (el(action).disabled || !live(s) || s.view !== 'manage' ||
                    action !== 'disconnect' && (!editable(s) || s.dirty || s.sensors.dirty())) return;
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
            busy: () => s.caps.microRos === true && (s.status?.agent?.controlArmed === true ||
                (s.status?.agent?.busy ?? !['stopped', 'reachable', 'unreachable'].includes(s.status?.agent?.state))),
            maxBytes: () => expanded && multi() ? 3072 : 2048,
            fill({ros}) {
                if (!s.caps.microRos) return;
                previous = undo = null;
                if (!Array.isArray(ros?.mappings) || !plan() || plan().error(ros.mappings) ||
                    ros.mappings.some(m => Object.keys(m).length !== 5))
                    throw {reason: '映射超出本机能力'};
                for (const option of el('transport').options) option.hidden = option.disabled = s.caps[option.value] !== true;
                for (const id of ['transport', 'host', 'port', 'namespace', 'domain']) el(id).value = ros[id];
                el('rosName').value = ros.node;
                list.replaceChildren();
                ros.mappings.forEach(mapping);
                transport();
                box.hidden = true;
            },
            read(draft) {
                if (!s.caps.microRos) return;
                const value = id => el(id).value.trim();
                const ros = {
                    transport: value('transport'), host: value('host'), port: el('port').valueAsNumber,
                    node: value('rosName'), namespace: value('namespace'), domain: el('domain').valueAsNumber,
                    mappings: draftRows()
                };
                if (s.caps[ros.transport] !== true || !integer(ros.port) || !between(ros.port, 1, 65535) ||
                    (ros.transport === 'serial' ? !!ros.host : ros.host && !ipv4(ros.host) &&
                    (/^[\d.]+$/.test(ros.host) || !ros.host.split('.').every(p => /^[a-z0-9]([a-z0-9-]*[a-z0-9])?$/i.test(p)))))
                    throw {reason: '请检查传输、地址和端口'};
                if (!/^[A-Za-z_]\w*$/.test(ros.node) || ros.namespace !== '/' && !path.test(ros.namespace) ||
                    !integer(ros.domain) || ros.domain > 101) throw {reason: '请检查节点、命名空间和域'};
                const error = plan()?.error(ros.mappings);
                if (error || !plan()) throw {reason: error || '映射超出本机能力'};
                draft.ros = ros;
            },
            render(d, edit) {
                const visible = s.caps.microRos === true;
                for (const key of ['protocol', 'node', 'connection']) el(key).hidden = !visible;
                if (!visible) return;
                const policy = plan(), agent = d?.agent, ros = s.config?.ros;
                if (expanded && multi()) {
                    const [pub, sub, hz] = policy?.limit(draftRows()) || [0, 0, 0];
                    output(list.previousElementSibling, '↑ ' + pub + ' / ↓ ' + sub + ' · Σ ↑ ' + hz + ' Hz');
                } else if (odom()) output(list.previousElementSibling,
                    (scalar() ? 'Float32 · 1 Hz / ' : '') + 'Odometry · /odom_raw · 1 Hz');
                const state = d?.rosEnabled === false ? '未启用' : reason(agent?.state) || '未知';
                const counts = integer(agent?.rx) && integer(agent?.tx) ? ' · Rx ' + agent.rx + ' / Tx ' + agent.tx : '';
                const telemetry = integer(agent?.skipped) ?
                    ' · Skip ' + agent.skipped + ' · Sync ' + (agent.synchronized === true ? '✓' : '—') : '';
                const auth = expanded && agent?.controlSubscriber === true ? ' · ' +
                    (agent.controlArmed === true && agent.busy === true && state === 'running' &&
                        integer(agent.generation) && agent.generation > 0 ? '现场已授权' : '未授权控制') +
                    ' · ' + reason(agent.controlReason) +
                    ' · 拒绝次数 ' + (integer(agent.rejected) ? agent.rejected : '—') +
                    ' · Gen ' + (integer(agent.generation) ? agent.generation : '—') : '';
                output(el('agent'), 'Agent · ' + state + counts + telemetry + ' ' + reason(agent?.reason) + auth);
                if (agent?.busy === true) output(el('edit'), '请先断开 Agent 再修改配置');
                output(el('topics'), ros ? ros.node + ' · ' + (ros.mappings.map(m =>
                    (m.direction === 'pub' ? '↑ ' : '↓ ') + m.topic + ' · ' + m.type + ' · ' +
                    m.hz + ' Hz · ' + m.source).join(', ') || '无映射') : '');
                el('template').hidden = !d || !ros;
                if (el('template').hidden) box.hidden = true;
                if (!box.hidden && s.view === 'manage') compare();
                el('enable').hidden = d?.rosEnabled !== false || d.readOnly === true || s.denied;
                el('add').disabled = list.childElementCount >= (expanded && multi() ? 8 : 1) || !Object.keys(policy?.choices || {}).length;
                el('disconnect').disabled = !d || s.expired || s.denied || d.readOnly === true ||
                    s.busy || s.locking || d.rosEnabled !== true;
                const reachable = ros?.transport === 'serial' ? agent?.serialBound === true && !ros.host :
                    ros?.transport === 'udp' && ipv4(ros.host || '');
                el('probe').disabled = el('connect').disabled = !edit || s.dirty || s.sensors.dirty() ||
                    d?.rosEnabled !== true || d.enabled !== true || !reachable || !ros.mappings.length ||
                    !policy || !!policy.error(ros.mappings);
            }
        };
    };
    /* ext:microRos:end */

    AppState.registerModule('robot-axes', methods);
})();
