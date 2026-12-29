/**
 * 外设执行管理 - Modbus 专用模块
 * Modbus 设备选择、寄存器配置、轮询设置、风险提示等
 * 依赖: periph-exec.js (核心模块) 先加载
 */
(function() {
    function option(value, label, selected) {
        return '<option value="' + escapeHtml(value) + '"' + (selected ? ' selected' : '') + '>' + escapeHtml(label) + '</option>';
    }

    function group(label, options) {
        return options ? '<optgroup label="' + escapeHtml(label) + '">' + options + '</optgroup>' : '';
    }

    // Both selectors use the original master-task index, including gaps left by disabled tasks.
    function taskOptions(tasks, prefix, selected) {
        const codes = {1: 'FC01', 2: 'FC02', 3: 'FC03', 4: 'FC04'};
        let html = '';
        for (let i = 0; i < tasks.length; i++) {
            const t = tasks[i];
            if (t.enabled === false) continue;
            const name = t.name || t.label || ('Slave ' + (t.slaveAddress || 1));
            const desc = (codes[t.functionCode] || 'FC03') + ' @' + (t.startAddress || 0) + ' x' + (t.quantity || 10);
            const id = prefix + i;
            html += option(id, name + ' (' + desc + ')', id === selected);
        }
        return html;
    }

    function field(label, control) {
        return '<div class="fb-form-group pe-field-stack-compact"><label class="pe-field-label-compact">' +
            label + '</label>' + control + '</div>';
    }

    function select(name, options) {
        return '<select class="pe-modbus-' + name + '">' + options + '</select>';
    }

    function renderModbusControl(app, container, dev, actionValue, trigger) {
        if (!dev) {
            container.innerHTML = '<span class="pe-empty-inline">未找到对应子设备</span>';
            app._setSectionVisible(container, true);
            return;
        }
        var selChannel = ''; var selAction = ''; var selValue = ''; var selParam = '';
        if (actionValue) {
            try {
                var parsed = JSON.parse(actionValue);
                if (parsed.ctrl && parsed.ctrl.length > 0) {
                    var c = parsed.ctrl[0];
                    selChannel = String(c.c || 0); selAction = c.a || ''; selValue = escapeHtml(String(c.v || 0)); selParam = c.p || '';
                }
            } catch(e) {}
        }
        let html = '<div class="pe-modbus-select-grid">';
        const dt = dev.deviceType || 'relay';
        if (dt !== 'motor') {
            let channels = '';
            for (let ch = 0; ch < (dev.channelCount || 2); ch++) {
                channels += option(String(ch), 'CH' + ch, String(ch) === selChannel);
            }
            html += field(trigger ? '匹配通道' : '选择通道', select('channel-select', channels));
        }
        if (dt === 'relay' || dt === 'motor') {
            const actions = dt === 'relay'
                ? option('on', '打开', selAction !== 'off') + option('off', '关闭', selAction === 'off')
                : option('forward', '正转', selAction === 'forward') + option('reverse', '反转', selAction === 'reverse') +
                    option('stop', '停止', selAction === 'stop');
            html += field(trigger ? '匹配动作' : '子设备动作', select('action-select', actions));
        } else if (dt === 'pwm') {
            const maxPwm = dev.pwmResolution === 10 ? 1023 : (dev.pwmResolution === 16 ? 65535 : 255);
            html += field('占空比', '<input type="number" class="pe-modbus-action-value" min="0" max="' + maxPwm +
                '" value="' + (selValue || 0) + '">');
        } else if (dt === 'pid') {
            const param = selParam === 'I' || selParam === 'D' ? selParam : 'P';
            html += '<div class="pe-pid-fields">' +
                field('参数', select('action-param', ['P', 'I', 'D'].map(p => option(p, p, p === param)).join(''))) +
                field('值', '<input type="number" class="pe-modbus-action-value" value="' + (selValue || 0) + '">') +
                '</div>';
        }
        html += '</div>';
        container.innerHTML = html;
        if (!trigger) {
            if (dt === 'motor') container.classList.add('pe-ctrl-single');
            else container.classList.remove('pe-ctrl-single');
        }
        app._setSectionVisible(container, true);
    }

    Object.assign(AppState, {

        // ============ Risk notice / Modbus health ============

        _clearPeriphExecRiskNotice() {
            var noteEl = document.getElementById('periph-exec-risk-note');
            if (!noteEl) return;
            noteEl.classList.add('is-hidden');
            noteEl.innerHTML = '';
        },

        _getPeriphExecCachedHealth() {
            if (this._peModbusHealth) return this._peModbusHealth;
            return this._modbusStatus && this._modbusStatus.health ? this._modbusStatus.health : null;
        },

        _ensurePeriphExecModbusHealth(forceRefresh) {
            var cached = this._getPeriphExecCachedHealth();
            var now = Date.now();
            if (!forceRefresh && cached && this._peModbusHealthFetchedAt > 0 && (now - this._peModbusHealthFetchedAt) < 15000) {
                return Promise.resolve(cached);
            }
            if (!forceRefresh && this._peModbusHealthPromise) {
                return this._peModbusHealthPromise;
            }
            this._peModbusHealthPromise = apiGetSilent('/api/modbus/status?compact=1')
                .then((res) => {
                    var health = res && res.success && res.data ? (res.data.health || null) : null;
                    this._peModbusHealth = health;
                    this._peModbusHealthFetchedAt = health ? Date.now() : 0;
                    return health;
                })
                .catch(() => {
                    this._peModbusHealth = null;
                    this._peModbusHealthFetchedAt = 0;
                    return null;
                })
                .finally(() => {
                    this._peModbusHealthPromise = null;
                    this._refreshPeriphExecRiskNotice({ allowFetch: false });
                });
            return this._peModbusHealthPromise;
        },

        _getPeriphExecRiskMeta(level) {
            const risk = String(level || 'medium').toLowerCase();
            const key = risk === 'high' || risk === 'low' ? risk : 'medium';
            return {text: key === 'high' ? '高' : key === 'low' ? '低' : '中', className: 'modbus-risk-' + key};
        },

        _formatPeriphExecAge(ageSec) {
            var age = Number(ageSec || 0);
            if (!age) return '--';
            if (age < 60) return age + 's';
            if (age < 3600) return Math.floor(age / 60) + 'm';
            return Math.floor(age / 3600) + 'h';
        },

        _formatPeriphExecPercent(value) {
            var num = Number(value || 0);
            if (!isFinite(num)) num = 0;
            return (Math.round(num * 10) / 10) + '%';
        },

        _buildPeriphExecFormWarnings(triggers) {
            const warnings = new Set();
            (triggers || []).forEach(trigger => {
                if (trigger?.triggerType !== 5) return;
                const interval = Number(trigger.intervalSec || 0);
                const timeout = Number(trigger.pollResponseTimeout || 0);
                const retries = Number(trigger.pollMaxRetries || 0);
                const delay = Number(trigger.pollInterPollDelay || 0);
                if (interval > 0 && interval < 5) warnings.add('轮询间隔 (秒) < 5s');
                if (timeout > 3000) warnings.add('响应超时 (ms) > 3000ms');
                if (retries > 2) warnings.add('最大重试次数 > 2');
                if (delay > 0 && delay < 100) warnings.add('请求间隔 (ms) < 100ms');
            });
            return Array.from(warnings);
        },

        _resolvePeriphExecRiskLevel(formWarningCount, health) {
            const current = health?.riskLevel ? String(health.riskLevel).toLowerCase() : 'low';
            if (formWarningCount >= 2) return 'high';
            return current === 'low' ? 'medium' : current;
        },

        _refreshPeriphExecRiskNotice(options) {
            var noteEl = document.getElementById('periph-exec-risk-note');
            if (!noteEl) return;

            var triggers = this._collectPeriphExecTriggers();
            var actions = this._collectPeriphExecActions();
            const hasPollTrigger = triggers.some(trigger => trigger?.triggerType === 5);
            const hasModbusPollAction = actions.some(action => action?.actionType === 18);

            if (!(hasPollTrigger && hasModbusPollAction)) {
                noteEl.classList.add('is-hidden');
                noteEl.innerHTML = '';
                return;
            }

            var health = this._getPeriphExecCachedHealth();
            if (!health && (!options || options.allowFetch !== false)) {
                this._ensurePeriphExecModbusHealth(false);
            }

            var formWarnings = this._buildPeriphExecFormWarnings(triggers);
            var runtimeWarnings = health && Array.isArray(health.warnings) ? health.warnings.slice(0, 2) : [];
            var warnings = formWarnings.concat(runtimeWarnings).filter(function(msg, idx, list) {
                return msg && list.indexOf(msg) === idx;
            }).slice(0, 4);
            var riskMeta = this._getPeriphExecRiskMeta(this._resolvePeriphExecRiskLevel(formWarnings.length, health));

            var html = '<div class="u-header-between-wrap u-mb-12">' +
                '<h4 class="u-note-title u-note-title-warning u-mb-0">' +
                escapeHtml('当前组合会放大轮询和总线负载') + '</h4>' +
                '<span class="modbus-risk-badge ' + riskMeta.className + '">' + escapeHtml(riskMeta.text) + '</span>' +
                '</div>' +
                '<p class="u-text-secondary u-mb-0">' + escapeHtml('轮询触发搭配 Modbus 采集动作时，规则执行、串口总线和 Web 服务会同时承压，频率过高时容易出现响应变慢。') + '</p>';

            if (health) {
                const metric = (label, value) => '<span class="modbus-health-metric"><span class="u-text-muted u-fs-12">' +
                    escapeHtml(label) + '</span><strong>' + escapeHtml(value) + '</strong></span>';
                html += '<div class="modbus-health-metrics u-mb-12">' +
                    metric('启用任务', String(health.enabledTaskCount ?? 0)) +
                    metric('最小间隔', health.minPollInterval ? health.minPollInterval + 's' : '--') +
                    metric('最近轮询', this._formatPeriphExecAge(health.lastPollAgeSec)) +
                    metric('超时率', this._formatPeriphExecPercent(health.timeoutRate)) + '</div>';
            }

            if (warnings.length > 0) {
                html += '<div class="modbus-health-warnings">' + warnings.map(function(msg) {
                    return '<div class="modbus-health-warning"><span>' +
                        escapeHtml(msg || '') + '</span></div>';
                }).join('') + '</div>';
            }

            html += '<p class="u-note-tip">' + escapeHtml('服务端已启用节流、自触发保护和参数钗制；建议轮询间隔保持在 5 秒及以上，超时不超过 3000ms，重试不超过 2 次，请求间隔不少于 100ms。') + '</p>';
            noteEl.innerHTML = html;
            noteEl.classList.remove('is-hidden');
        },

        // ============ Periph select with Modbus groups ============

        _populatePeriphSelect(selectEl, selectedValue, pollOnly, eventOnly, execRuleOnly) {
            if (!selectEl) return;
            var html = '<option value="">' + (execRuleOnly ? '-- 选择执行规则 --' : '-- 选择外设 --') + '</option>';
            if (execRuleOnly) {
                let rules = '';
                (this._peExecRules || []).forEach(r => {
                    rules += option(r.id, (r.name || r.id) + ' [' + (r.enabled !== false ? '启用' : '禁用') + ']');
                });
                html += group('执行规则', rules);
            } else if (pollOnly && !eventOnly) {
                html += group('采集设备', taskOptions(this._masterTasks || [], 'modbus-task:'));
            } else {
                let peripherals = '';
                (this._pePeripherals || []).forEach(p => {
                    if (eventOnly ? p.type === 60 : p.type !== 51) peripherals += option(p.id, p.name + ' (' + p.id + ')');
                });
                html += group(eventOnly ? '设备事件' : '硬件外设', peripherals);
                if (!eventOnly) {
                    const devices = this._modbusDevices || [];
                    const labels = {relay: '继电器', pwm: 'PWM', pid: 'PID', motor: '步进电机'};
                    let options = '';
                    for (let i = 0; i < devices.length; i++) {
                        const d = devices[i];
                        if (d.enabled === false) continue;
                        const type = labels[d.deviceType] || d.deviceType || '';
                        const name = d.name || ('Device ' + (i + 1));
                        options += option('modbus:' + i, name + ' (' + type + ', Addr ' + (d.slaveAddress || 1) + ')');
                    }
                    html += group('Modbus 子设备', options);
                }
            }
            selectEl.innerHTML = html;
            if (selectedValue) selectEl.value = selectedValue;
        },

        // ============ Poll tasks / Modbus device panel ============

        // 轮询触发专用: 仅显示采集传感器任务(无控制设备)

        _populateModbusDevicePanel(container, actionValue) {
            if (!container) return;
            var tasks = this._masterTasks || [];
            if (tasks.length === 0) {
                container.innerHTML = '<span class="pe-empty-inline">暂无子设备</span>';
                return;
            }
            var selTaskIdx = '';
            if (actionValue) {
                if (actionValue.charAt(0) === '{') {
                    try {
                        var parsed = JSON.parse(actionValue);
                        if (parsed.poll && parsed.poll.length > 0) selTaskIdx = parsed.poll[0];
                    } catch(e) {}
                } else {
                    var parts = actionValue.split(',');
                    if (parts.length > 0 && parts[0].trim()) selTaskIdx = parseInt(parts[0].trim());
                }
            }
            const options = '<option value="">--</option>' + taskOptions(tasks, 'sensor-', 'sensor-' + selTaskIdx);
            container.innerHTML = '<div class="pe-modbus-select-grid">' +
                field('选择采集任务', select('device-select', options)) + '</div>';
        },

        _onPeriphDeviceSelect(selectEl) {
            // _populateModbusDevicePanel 已精简为仅采集任务选择器，无需动态切换通道/动作面板
        },

        _onPeriphChannelSelect(selectEl) { },

        // ============ Target periph change (Modbus routing) ============

        _syncModbusActionOptions(block) {
            var isRtc = [35, 36, 37, 38].includes(Number(block.querySelector('.pe-action-type')?.value));
            var isModbus = !isRtc && (block.querySelector('.pe-target-periph')?.value || '').indexOf('modbus:') === 0;
            block.querySelectorAll('.pe-action-type option').forEach(function(option) {
                if (['7', '9', '20', '33'].includes(option.value)) return;
                var restricted = isModbus && ['16', '17', '18'].indexOf(option.value) < 0;
                if (restricted) {
                    option.dataset.modbusRestricted = '1';
                    option.hidden = true;
                    option.disabled = true;
                } else if (option.dataset.modbusRestricted) {
                    delete option.dataset.modbusRestricted;
                    option.hidden = false;
                    option.disabled = !!option.dataset.ioUnsupported;
                }
            });
        },

        _updateModbusWriteHelp(block, actionType) {
            var input = block.querySelector('.pe-action-value');
            var help = block.querySelector('.pe-action-value-group .pe-help-text');
            var text = actionType === 17
                ? '十进制 寄存器地址:数值，例如 5:255；地址和值均为 0-65535。仅填数值时使用设备基地址。'
                : '十进制 通道偏移:状态，例如 0:1；偏移叠加设备基地址，状态为 0 或 1。功能码遵循设备线圈/寄存器模式。';
            if (input) input.placeholder = actionType === 17 ? '5:255' : '0:1';
            if (help) help.textContent = text;
        },

        _onTargetPeriphChange(selectEl, index) {
            var block = this._getPeriphExecBlock('periph-exec-actions', index);
            if (!block) return;
            // Remote targets use their own resource catalogue. Re-entering the
            // local action-type handler clears the just-selected resource.
            var selectedAction = Number(block.querySelector('.pe-action-type')?.value);
            if ([33, 34, 35, 36, 37, 38, 39].includes(selectedAction)) return;
            var periphId = selectEl.value;
            var isModbus = periphId && periphId.indexOf('modbus:') === 0;
            var isModbusTask = periphId && periphId.indexOf('modbus-task:') === 0;
            var actionTypeGroup = block.querySelector('.pe-action-type-group');
            const controls = ['.pe-action-value-group', '.pe-use-received-value-group', '.pe-poll-tasks-group',
                '.pe-sensor-group'].map(selector => block.querySelector(selector));
            const ctrlPanel = block.querySelector('.pe-modbus-ctrl-panel');
            if (isModbusTask) {
                // 采集任务只轮询，不显示控制配置。
                this._mountPeriphExecLazyActionPanel(block, -1);
                this._setSectionVisible(actionTypeGroup, false);
                controls.forEach(group => this._setSectionVisible(group, false));
                this._setSectionVisible(ctrlPanel, false);
            } else if (isModbus) {
                if (selectedAction === 16 || selectedAction === 17) {
                    this._setSectionVisible(actionTypeGroup, true);
                    this.onPeriphExecActionTypeChangeInBlock(selectedAction, index);
                    return;
                }
                this._mountPeriphExecLazyActionPanel(block, -1);
                const actionSelect = block.querySelector('.pe-action-type');
                if (actionSelect) actionSelect.value = '18';
                this._setSectionVisible(actionTypeGroup, true);
                controls.forEach(group => this._setSectionVisible(group, false));
                this._showModbusCtrlPanel(ctrlPanel, periphId, '');
            } else {
                this._setSectionVisible(ctrlPanel, false);
                this._setSectionVisible(actionTypeGroup, true);
                const actionType = block.querySelector('.pe-action-type');
                if (actionType) this.onPeriphExecActionTypeChangeInBlock(actionType.value, index);
            }
            this._syncModbusActionOptions(block);
        },

        // ============ Modbus device / control panels ============

        _getModbusDeviceByPeriphId(periphId) {
            if (!periphId || periphId.indexOf('modbus:') !== 0) return null;
            var idx = parseInt(periphId.substring(7));
            var devices = this._modbusDevices || [];
            return (idx >= 0 && idx < devices.length) ? devices[idx] : null;
        },

        _showModbusCtrlPanel(container, periphId, actionValue) {
            if (container) renderModbusControl(this, container, this._getModbusDeviceByPeriphId(periphId), actionValue, false);
        },

        _showModbusTriggerCtrlPanel(container, deviceIndex, actionValue) {
            if (container) renderModbusControl(this, container, (this._modbusDevices || [])[deviceIndex], actionValue, true);
        },

        _onCtrlDeviceToggle(checkbox) {
            var panel = checkbox.closest('.pe-ctrl-device-item').querySelector('.pe-ctrl-options');
            this._setSectionVisible(panel, checkbox.checked);
        }

    });
})();
