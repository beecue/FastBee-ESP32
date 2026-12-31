// Only available on S3 builds that include one or more local control functions.
(function () {
    'use strict';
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
    let live;
    function close() {
        if (live) live.abort();
        live = null;
    }
    function add(parent, tag, text) {
        const node = document.createElement(tag);
        if (text) node.textContent = text;
        parent.append(node);
        return node;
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
    AppState.registerModule('robot-axes', {openRobotAxes});
})();
