/**
 * 外设执行管理 - 表单模块
 * 规则编辑表单渲染、字段验证、表单提交处理
 * 依赖：periph-exec.js 与编辑器序列的 periph-exec-templates.js；传感器和灯效按需补充
 */
(function() {
    // These category values must match the event catalog and stored event IDs.
    var eventCategoryKeys = Object.freeze({ source: '数据源', modbus: 'Modbus子设备', button: '按键' });
    var categoryLabels = {
        'modbus-acquisition': '采集设备', 'local-sensor': '本地传感器', 'modbus-control': '控制设备',
        [eventCategoryKeys.source]: '数据源', [eventCategoryKeys.modbus]: 'Modbus子设备', [eventCategoryKeys.button]: '按键'
    };
    function eventCategoryLabel(name) {
        return escapeHtml(categoryLabels[name] || name);
    }

    // Existing catalog readers expect an empty list on an unsuccessful response.
    // The editor must distinguish that from a successful empty catalog.
    const unavailableCatalog = Object.freeze([]);

    function isAudioAction(type) {
        return type >= 41 && type <= 44;
    }

    // Scripts name their own peripherals. Preserve a legacy ID across trigger
    // rebuilds without treating it as a live GPIO or Modbus selection.
    function restoreScriptTarget(block) {
        block.querySelector('.pe-target-periph').replaceChildren(new Option('', block.dataset.scriptTarget || ''));
    }

    const localAudioChoices = {
        tone: '提示音', alert: '告警音', notice: '语音 · 请注意', warning: '语音 · 检测到异常',
        restored: '语音 · 已恢复正常', done: '语音 · 操作完成'
    };

    // The service has one board output. A previously selected GPIO/Modbus
    // target and a platform-supplied value must never follow a type change.
    function renderAudioFields(block, type, value) {
        const panel = block.querySelector('.pe-audio-fields');
        if (!panel) return;
        panel.classList.toggle('is-hidden', !isAudioAction(type));
        panel.innerHTML = '';
        if (!isAudioAction(type)) return;
        block.querySelector('.pe-target-periph').value = '';
        if (type === 41) {
            const options = Object.entries(localAudioChoices).map(([key, label]) =>
                '<option value="' + key + '">' + label + '</option>').join('');
            panel.innerHTML = '<label>播放内容</label><select class="pe-audio-value">' + options + '</select>' +
                '<small class="pe-help-text">请在功能配置启用音频。内置语音可离线播放，无需麦克风或配对。' +
                '静音或音量为零时无法播放。仅告警音会打断录放或对话。成功表示请求已入队。</small>';
        } else if (type === 42) {
            panel.innerHTML = '<small class="pe-help-text">取消待播放的音效或语音，并请求停止当前播放和录放测试。</small>';
        } else if (type === 43) {
            panel.innerHTML = '<label>音量（0–100）</label><input type="number" class="pe-audio-value" min="0" max="100" step="1" required>' +
                '<small class="pe-help-text">仅调整本次运行的音量。设为零会停止当前音频。</small>';
        } else {
            panel.innerHTML = '<label>静音</label><select class="pe-audio-value"><option value="on">开启静音</option><option value="off">取消静音</option></select>' +
                '<small class="pe-help-text">仅调整本次运行的静音状态。开启静音会停止当前音频。</small>';
        }
        const input = panel.querySelector('.pe-audio-value');
        if (input && value != null) input.value = value;
    }

    // A category change supersedes pending event requests for this trigger only.
    function beginEventLoad(block) {
        const seq = AppState._peEditLoadSeq;
        const token = block.eventLoad = {};
        return () => block.isConnected && token === block.eventLoad && seq === AppState._peEditLoadSeq;
    }

    function setEventOptions(select, html, id) {
        select.innerHTML = html;
        if (id) {
            select.value = id;
            // The dynamic catalog omits disabled source rules. Keep their exact IDs.
            if (select.value !== id) {
                const saved = new Option(id + '（来源未列出）', id, true, true);
                saved.disabled = true;
                select.add(saved);
            }
        }
        select.closest('.periph-exec-config-item').eventLoad = null;
    }

    // Preserve a saved code while loading keys, even if it has since been removed.
    function loadKeyOptions(block, kind, want) {
        const sel = block.querySelector('.pe-' + kind + '-key');
        if (!sel) return;
        const seq = AppState._peEditLoadSeq;
        const getter = typeof apiGetFresh === 'function' ? apiGetFresh : apiGet;
        const version = sel.keyRequest = (sel.keyRequest || 0) + 1;
        sel.options.length = 1;
        if (want) sel.add(new Option(want, want, true, true));
        getter('/api/' + kind + '/keys').then(res => {
            if (!sel.isConnected || version !== sel.keyRequest || seq !== AppState._peEditLoadSeq) return;
            if (!res?.success || !Array.isArray(res.data?.keys)) return;
            const current = sel.value;
            sel.options.length = 1;
            for (const k of res.data.keys) {
                if (k?.name) sel.add(new Option(k.name + (k.code ? ' (' + k.code + ')' : ''), 'key:' + k.name));
            }
            sel.value = current;
            if (sel.value !== current) sel.add(new Option(current, current, true, true));
        }).catch(() => {
            // The original option remains usable if the request fails.
        });
    }

    Object.assign(AppState, {
        // ============ Trigger/action element creation ============

        _createPeriphExecTriggerElement(data, index) {
            const container = document.getElementById('periph-exec-triggers');
            if (!container) return;
            const div = document.createElement('div');
            div.className = 'periph-exec-config-item';
            div.dataset.index = index;
            const triggerType = String(data.triggerType ?? 0);
            const showPlatform = triggerType === '0';
            const showTimer = triggerType === '1';
            const showEvent = triggerType === '4';
            const isDataSourceEvent = showEvent && data.eventId && String(data.eventId).indexOf('ds:') === 0;
            const isModbusCtrlEvent = showEvent && data.eventId && String(data.eventId).indexOf('mc:') === 0;
            const isButtonEvent = showEvent && data.eventId && String(data.eventId).indexOf('button_') === 0;
            const isIrEvent = showEvent && String(data.eventId) === 'ir_code_received';
            const isRfEvent = showEvent && String(data.eventId) === 'rf_code_received';
            const showPoll = triggerType === '5';
            const timerMode = String(data.timerMode ?? 0);
            const showInterval = timerMode === '0';
            const showDaily = timerMode === '1';
            const opVal = String(data.operatorType ?? 0);
            const mappedOp = (opVal === '0' || opVal === '1') ? opVal : '0';
            const showCompareValue = showPlatform && mappedOp !== '1';
            div.innerHTML = '<span class="mqtt-topic-index">' + (index + 1) + '</span>' +
                '<button type="button" class="mqtt-topic-delete">' + '删除' + '</button>' +
                '<div class="config-form-grid">' +
                    '<div class="fb-form-group"><label>' + '触发类型' + '</label>' +
                    '<select class="pe-trigger-type">' +
                        '<option value="0"' + (triggerType === '0' ? ' selected' : '') + '>' + '平台触发 (MQTT)' + '</option>' +
                        '<option value="4"' + (triggerType === '4' ? ' selected' : '') + '>' + '事件触发' + '</option>' +
                        '<option value="1"' + (triggerType === '1' ? ' selected' : '') + '>' + '定时触发' + '</option>' +
                        '<option value="5"' + (triggerType === '5' ? ' selected' : '') + '>' + '轮询触发 (本地数据)' + '</option>' +
                    '</select></div>' +
                    '<div class="fb-form-group pe-trigger-periph-group' + this._hiddenClass(showPlatform || isButtonEvent) + '">' +
                    '<label>' + '触发外设' + '</label>' +
                    '<select class="pe-trigger-periph"><option value="">' + '-- 选择外设 --' + '</option></select></div>' +
                '</div>' +
                '<div class="pe-platform-condition' + this._hiddenClass(showPlatform) + '">' +
                    '<div class="config-form-grid">' +
                    '<div class="fb-form-group"><label>' + '处理方式' + '</label>' +
                    '<select class="pe-operator">' +
                        '<option value="0"' + (mappedOp === '0' ? ' selected' : '') + '>' + '匹配' + '</option>' +
                        '<option value="1"' + (mappedOp === '1' ? ' selected' : '') + '>' + '设置' + '</option>' +
                    '</select></div>' +
                    '<div class="fb-form-group pe-compare-value-group' + this._hiddenClass(showCompareValue) + '">' +
                    '<label>' + '匹配值' + '</label>' +
                    '<input type="text" class="pe-compare-value" value="' + escapeHtml(data.compareValue) + '" placeholder="' + escapeHtml('如: 1 或 ON') + '"></div>' +
                    '</div></div>' +
                '<div class="pe-poll-params' + this._hiddenClass(showPoll) + '">' +
                    '<div class="config-form-grid">' +
                    '<div class="fb-form-group"><label>' + '轮询间隔 (秒)' + '</label><input type="number" class="pe-poll-interval" value="' + (data.intervalSec || 60) + '" min="5" max="86400"></div>' +
                    '<div class="fb-form-group"><label>' + '响应超时 (ms)' + '</label><input type="number" class="pe-poll-timeout" value="' + (data.pollResponseTimeout || 1000) + '" min="100" max="5000"></div>' +
                    '<div class="fb-form-group"><label>' + '最大重试次数' + '</label><input type="number" class="pe-poll-retries" value="' + (data.pollMaxRetries ?? 2) + '" min="0" max="3"></div>' +
                    '<div class="fb-form-group"><label>' + '请求间隔 (ms)' + '</label><input type="number" class="pe-poll-inter-delay" value="' + (data.pollInterPollDelay || 100) + '" min="20" max="1000"></div>' +
                    '</div></div>' +
                '<div class="pe-timer-config' + this._hiddenClass(showTimer) + '">' +
                    '<div class="config-form-grid">' +
                    '<div class="fb-form-group"><label>' + '定时模式' + '</label>' +
                    '<select class="pe-timer-mode">' +
                        '<option value="0"' + (timerMode === '0' ? ' selected' : '') + '>' + '间隔触发' + '</option>' +
                        '<option value="1"' + (timerMode === '1' ? ' selected' : '') + '>' + '每日时间点' + '</option>' +
                    '</select></div>' +
                    '<div class="fb-form-group pe-interval-fields' + this._hiddenClass(showInterval) + '"><label>' + '间隔 (秒)' + '</label><input type="number" class="pe-interval" value="' + (data.intervalSec || 60) + '" min="1" max="86400"></div>' +
                    '<div class="fb-form-group pe-daily-fields' + this._hiddenClass(showDaily) + '"><label>' + '执行时间 (HH:MM)' + '</label><input type="time" class="pe-timepoint" value="' + (data.timePoint || '08:00') + '"></div>' +
                    '</div></div>' +
                '<div class="pe-event-group' + this._hiddenClass(showEvent) + '">' +
                    '<div class="config-form-grid">' +
                    '<div class="fb-form-group"><label>' + '事件分类' + '</label>' +
                    '<select class="pe-event-category">' +
                    '<option value="">' + '-- 选择分类 --' + '</option></select></div>' +
                    '<div class="fb-form-group"><label>' + '触发事件' + '</label>' +
                    '<select class="pe-event"><option value="">' + '-- 选择事件 --' + '</option></select></div>' +
                    '<div class="fb-form-group pe-event-condition-group' + this._hiddenClass(isDataSourceEvent) + '"><label>' + '比较操作符' + '</label>' +
                    '<select class="pe-event-operator">' +
                    '<option value="0"' + (opVal === '0' ? ' selected' : '') + '>' + '等于 (=)' + '</option>' +
                    '<option value="1"' + (opVal === '1' ? ' selected' : '') + '>' + '不等于 (!=)' + '</option>' +
                    '<option value="2"' + (opVal === '2' ? ' selected' : '') + '>' + '大于 (>)' + '</option>' +
                    '<option value="3"' + (opVal === '3' ? ' selected' : '') + '>' + '小于 (<)' + '</option>' +
                    '<option value="4"' + (opVal === '4' ? ' selected' : '') + '>' + '大于等于 (>=)' + '</option>' +
                    '<option value="5"' + (opVal === '5' ? ' selected' : '') + '>' + '小于等于 (<=)' + '</option>' +
                    '<option value="6"' + (opVal === '6' ? ' selected' : '') + '>' + '区间内 (a,b)' + '</option>' +
                    '<option value="7"' + (opVal === '7' ? ' selected' : '') + '>' + '区间外' + '</option>' +
                    '<option value="8"' + (opVal === '8' ? ' selected' : '') + '>' + '包含' + '</option>' +
                    '<option value="9"' + (opVal === '9' ? ' selected' : '') + '>' + '不包含' + '</option>' +
                    '</select></div>' +
                    '<div class="fb-form-group pe-event-compare-group' + this._hiddenClass(isDataSourceEvent) + '"><label>' + '比较值' + '</label>' +
                    '<input type="text" class="pe-event-compare" value="' + escapeHtml(data.compareValue || '') + '" placeholder="' + escapeHtml('如: 25.5') + '"></div>' +
                    '<div class="fb-form-group pe-ir-key-group' + this._hiddenClass(isIrEvent) + '"><label>' + '红外按键' + '</label>' +
                    '<select class="pe-ir-key"><option value="">' + '-- 任意红外按键 --' + '</option></select>' +
                    '<small class="pe-help-text">' + '选择已学习的红外按键；留空表示任意红外编码均可触发' + '</small></div>' +
                    '<div class="fb-form-group pe-rf-key-group' + this._hiddenClass(isRfEvent) + '"><label>' + 'RF按键' + '</label>' +
                    '<select class="pe-rf-key"><option value="">' + '-- 任意RF按键 --' + '</option></select>' +
                    '<small class="pe-help-text">' + '选择已学习的RF按键；留空表示任意RF编码均可触发' + '</small></div>' +
                    '</div>' +
                    '<div class="pe-event-modbus-ctrl-panel' + this._hiddenClass(isModbusCtrlEvent) + '"></div>' +
                    '</div>';
            container.appendChild(div);
            // 合并后的触发外设下拉：平台触发列全部外设，按键事件仅列按键类型
            const periphSel = div.querySelector('.pe-trigger-periph');
            if (showPlatform) {
                this._populateTriggerPeriphSelect(periphSel, data.triggerPeriphId || data.sourcePeriphId || '');
            } else if (isButtonEvent) {
                this._populateButtonPeriphSelect(periphSel, data.triggerPeriphId || '');
            }
            if (showEvent) this._populateEventCategoriesInBlock(div, data.eventId, data.compareValue || '');
            /* camera-condition:start */
            if (showEvent && String(data.eventId).startsWith('cam:')) AppState.cameraCondition(div, data.eventId, data);
            /* camera-condition:end */
            this._updatePeriphExecAddButtons();
        },

        _buildPeriphExecModbusPanel() {
            return '<div class="fb-form-group pe-poll-tasks-group pe-span-all">' +
                '<label>选择子设备</label>' +
                '<div class="pe-poll-tasks-list"></div>' +
                '<small class="pe-help-text">选择要执行的 Modbus 子设备</small></div>';
        },

        _mountPeriphExecLazyActionPanel(block, actionType, data, forceMount) {
            if (!block?.querySelector('.pe-action-lazy-host')) return;
            return this._renderPeriphExecLazyActionPanel(block, actionType, data, forceMount);
        },

        _populateRemoteResourceSelect(selectEl, actionType, selectedValue) {
            if (!selectEl) return;
            var isChannel = Number(actionType) === 33;
            var items = isChannel ? (this._peRemoteChannels || []) : (this._peWeatherSources || []);
            var prefix = isChannel ? 'remote.' : 'weather.';
            var normalized = String(selectedValue || '');
            if (normalized.indexOf(prefix) === 0) normalized = normalized.substring(prefix.length);
            selectEl.innerHTML = '';
            var empty = document.createElement('option');
            empty.value = '';
            empty.textContent = isChannel ? '-- 选择远程通道 --' : '-- 选择天气来源 --';
            selectEl.appendChild(empty);
            items.forEach(function(item) {
                var option = document.createElement('option');
                option.value = String(item.id || '');
                option.textContent = (item.label || item.id) + ' (' + item.id + ')';
                selectEl.appendChild(option);
            });
            if (normalized && !items.some(function(item) { return String(item.id) === normalized; })) {
                var unavailable = document.createElement('option');
                unavailable.value = normalized;
                unavailable.textContent = normalized + ' [不可用]';
                selectEl.appendChild(unavailable);
            }
            selectEl.value = normalized;
        },

        _findPeriphExecRemoteChannel(channelId) {
            return (this._peRemoteChannels || []).find(function(item) {
                return item.id === channelId;
            });
        },

        _syncRemoteActionValueState(block) {
            if (!block) return;
            var isRemoteChannel = Number(block.querySelector('.pe-action-type')?.value) === 33;
            var channelId = block.querySelector('.pe-target-periph')?.value || '';
            var channel = this._findPeriphExecRemoteChannel(channelId);
            var isNumber = isRemoteChannel && channel?.type === 'number';
            var useReceivedValue = block.querySelector('.pe-use-received-value')?.checked === true;
            this._setSectionVisible(block.querySelector('.pe-remote-value-group'), isRemoteChannel && !isNumber);
            var valueGroup = block.querySelector('.pe-action-value-group');
            this._setSectionVisible(valueGroup, isNumber);
            var remoteValue = block.querySelector('.pe-remote-action-value');
            if (remoteValue) remoteValue.disabled = !isRemoteChannel || isNumber || useReceivedValue;
            if (isNumber && valueGroup) {
                var input = valueGroup.querySelector('.pe-action-value');
                input.readOnly = useReceivedValue;
            }
        },

        _populateRtcTargetSelect(select, selectedValue) {
            if (!select) return;
            var rtc = (this._pePeripherals || []).filter(p => p.type === 50);
            select.innerHTML = '<option value="">-- 选择 DS1302 RTC --</option>' + rtc.map(p =>
                '<option value="' + escapeHtml(p.id) + '">' + escapeHtml(p.name || p.id) +
                (p.enabled === false ? ' [未启用]' : '') + '</option>').join('') +
                (selectedValue && !rtc.some(p => p.id === selectedValue)
                    ? '<option value="' + escapeHtml(selectedValue) + '" disabled>目标不是可用的 DS1302 RTC</option>' : '');
            select.value = selectedValue || '';
        },

        _populateSdTargetSelect(select, selectedValue, enabledOnly) {
            if (!select) return;
            const cards = (this._pePeripherals || []).filter(p => p.type === 37 && (!enabledOnly || p.enabled === true));
            select.innerHTML = '<option value="">-- 选择 SD 外设 --</option>' + cards.map(p =>
                '<option value="' + escapeHtml(p.id) + '">' + escapeHtml(p.name || p.id) +
                (p.enabled === false ? ' [未启用]' : '') + '</option>').join('') +
                (selectedValue && !cards.some(p => p.id === selectedValue)
                    ? '<option value="' + escapeHtml(selectedValue) + '" disabled>SD 目标不可用</option>' : '');
            select.value = selectedValue || '';
        },

        _renderRtcCommandOptions(value) {
            return '<option value=""' + (!['start', 'stop'].includes(value) ? ' selected' : '') + '>-- 选择计时操作 --</option>' +
                '<option value="start"' + (value === 'start' ? ' selected' : '') + '>启动计时（不校时）</option>' +
                '<option value="stop"' + (value === 'stop' ? ' selected' : '') + '>暂停计时</option>';
        },

        _renderRtcSetOptions(value) {
            return '<option value=""' + (value !== 'system-local' ? ' selected' : '') + '>-- 选择校时来源 --</option>' +
                '<option value="system-local"' + (value === 'system-local' ? ' selected' : '') + '>系统本地时间（不发起 NTP）</option>';
        },

        _createPeriphExecActionElement(data, index) {
            const container = document.getElementById('periph-exec-actions');
            if (!container) return;
            const div = document.createElement('div');
            div.className = 'periph-exec-config-item';
            div.dataset.index = index;
            const isPollMode = this._isPollTriggerActive();
            // 仅在轮询模式且为新动作（无已有 actionType）时默认 Modbus 轮询(18)
            // 编辑已有规则时必须保留原始 actionType（如 19=传感器读取, 27=OLED显示）
            const hasExistingActionType = data.actionType !== undefined && data.actionType !== null && data.actionType !== '';
            let actionType = String((isPollMode && !hasExistingActionType) ? 18 : (data.actionType ?? 0));
            // Never silently replace a legacy system action with a GPIO output.
            const legacy = {7:'恢复出厂', 9:'OTA 升级', 20:'预留动作'}[actionType];
            const isAudio = isAudioAction(Number(actionType));
            const isModbusTarget = !legacy && !isAudio && !['15', '33', '35', '36', '37', '38', '39', '40'].includes(actionType) && data.targetPeriphId && data.targetPeriphId.indexOf('modbus:') === 0;
            if (isModbusTarget && !['16', '17', '18'].includes(actionType)) actionType = '18';
            const actionTypeInt = parseInt(actionType);
            const isModbusWrite = actionTypeInt === 16 || actionTypeInt === 17;
            const isModbusPoll = actionTypeInt === 18;
            const isSensorRead = actionTypeInt === 19;
            const isScriptAction = actionTypeInt === 15;
            const isTriggerEvent = actionTypeInt === 21;
            const isRuleCtrlAction = (actionTypeInt === 22 || actionTypeInt === 23);
            const isRemoteChannel = actionTypeInt === 33;
            const isRemoteRead = actionTypeInt === 34;
            const isRtcControl = actionTypeInt === 35;
            const isRtcRead = actionTypeInt === 36;
            const isRtcSet = actionTypeInt === 37;
            const isSdStatus = actionTypeInt === 38;
            const isRemoteAction = isRemoteChannel || isRemoteRead;
            const isDisplayAction = (actionTypeInt === 24 || actionTypeInt === 25 || actionTypeInt === 26);
            const isOledDisplay = (actionTypeInt === 27);
            const showPeriphGroup = !isAudio && !isScriptAction && (isRuleCtrlAction || isModbusTarget || !((actionTypeInt >= 6 && actionTypeInt <= 9) || isModbusPoll || isTriggerEvent));
            const needsValue = isModbusWrite || (!isModbusTarget && !isRuleCtrlAction && ((actionTypeInt >= 2 && actionTypeInt <= 5) || actionTypeInt === 10 || actionTypeInt === 11 || actionTypeInt === 12 || actionTypeInt === 24 || actionTypeInt === 25 || actionTypeInt === 28 || actionTypeInt === 29 || isOledDisplay || isScriptAction || isTriggerEvent || isRemoteChannel));
            const showRecv = (!isModbusTarget || isModbusWrite) && !isRuleCtrlAction && this._hasSetModeTrigger() && needsValue && !isOledDisplay && !isScriptAction && !isTriggerEvent;
            const showActionType = true;
            const receiveChecked = showRecv && (isModbusWrite ? data.useReceivedValue === true : data.useReceivedValue !== false);
            const showExecRow = true;
            const execMode = parseInt(data.execMode ?? 0);
            const sel = (v) => actionType === String(v) ? 'selected' : '';
            const audioOptions = this._peAudioRuleActions ? '<optgroup label="板载音频">' +
                '<option value="41" ' + sel(41) + '>播放音效或语音</option>' +
                '<option value="42" ' + sel(42) + '>停止音频</option>' +
                '<option value="43" ' + sel(43) + '>设置音量</option>' +
                '<option value="44" ' + sel(44) + '>设置静音</option></optgroup>' :
                (isAudio ? '<option value="' + actionTypeInt + '" selected disabled>未确认音频能力，请重新加载</option>' : '');
            const showScalarValue = needsValue && !isScriptAction && !isOledDisplay && !isTriggerEvent && !isRemoteChannel;
            const scalarActionValue = (isScriptAction || isOledDisplay || isTriggerEvent || isSensorRead || isModbusPoll) ? '' : (data.actionValue || '');
            const remoteValue = ['on', 'off', 'trigger'].indexOf(data.actionValue) >= 0 ? data.actionValue : 'on';
            const remoteOptions = (this._peRemoteResourcesAvailable || isRemoteAction) ?
                '<optgroup label="天气">' +
                (isRemoteChannel ? '<option value="33" selected disabled>远程通道已停用，请删除或替换此动作</option>' : '') +
                '<option value="34" ' + sel(34) + '>更新天气</option></optgroup>' : '';
            const targetLabel = isRuleCtrlAction ? '目标执行规则' :
                (isRemoteChannel ? '远程通道' :
                    (isRemoteRead ? '天气来源' : '执行外设'));
            const targetPlaceholder = isRuleCtrlAction ? '-- 选择执行规则 --' :
                (isRemoteChannel ? '-- 选择远程通道 --' :
                    (isRemoteRead ? '-- 选择天气来源 --' : '-- 选择外设 --'));
            div.innerHTML = '<span class="mqtt-topic-index">' + (index + 1) + '</span>' +
                '<button type="button" class="mqtt-topic-delete">' + '删除' + '</button>' +
                '<div class="pe-action-grid">' +
                    '<div class="pe-exec-row pe-span-all' + this._hiddenClass(showExecRow) + '">' +
                    '<div class="fb-form-group pe-exec-mode-group">' +
                    '<label>' + '执行模式' + '</label>' +
                    '<select class="pe-exec-mode">' +
                    '<option value="0"' + (execMode === 0 ? ' selected' : '') + '>' + '异步执行' + '</option>' +
                    '<option value="1"' + (execMode === 1 ? ' selected' : '') + '>' + '同步执行' + '</option>' +
                    '</select></div>' +
                    '<div class="fb-form-group pe-sync-delay-group">' +
                    '<label>' + '执行前延时(0-10000ms)' + '</label>' +
                    '<input type="number" class="pe-sync-delay" min="0" max="10000" step="100" value="' + (data.syncDelayMs || 0) + '" placeholder="0"></div></div>' +
                    '<div class="fb-form-group pe-action-type-group' + this._hiddenClass(showActionType) + '"><label>' + '执行动作' + '</label>' +
                    '<select class="pe-action-type">' +
                        '<optgroup label="Modbus">' +
                        '<option value="16" ' + sel(16) + '>写单个线圈/开关</option>' +
                        '<option value="17" ' + sel(17) + '>写单个寄存器 (FC06)</option>' +
                        '<option value="18" ' + sel(18) + '>采集任务 / 子设备动作</option></optgroup>' +
                        '<optgroup label="' + 'GPIO操作' + '">' +
                        '<option value="0" ' + sel(0) + '>' + '设置高电平' + '</option>' +
                        '<option value="1" ' + sel(1) + '>' + '设置低电平' + '</option>' +
                        '<option value="2" ' + sel(2) + '>' + '闪烁' + '</option>' +
                        '<option value="3" ' + sel(3) + '>' + '呼吸灯' + '</option>' +
                        '<option value="13" ' + sel(13) + '>' + '高电平反转' + '</option>' +
                        '<option value="14" ' + sel(14) + '>' + '低电平反转' + '</option>' +
                        '<option value="30" ' + sel(30) + '>' + '电平翻转' + '</option></optgroup>' +
                        '<optgroup label="' + '模拟输出' + '">' +
                        '<option value="4" ' + sel(4) + '>' + '设置PWM' + '</option>' +
                        '<option value="5" ' + sel(5) + '>' + '设置DAC' + '</option></optgroup>' +
                        '<optgroup label="' + '系统功能' + '">' +
                        '<option value="6" ' + sel(6) + '>' + '系统重启' + '</option>' +
                        (legacy ? '<option value="' + actionTypeInt + '" selected disabled>' + legacy + '（请删除或替换）</option>' : '') +
                        '<option value="8" ' + sel(8) + '>' + 'NTP同步' + '</option>' +
                        '<option value="31" ' + sel(31) + '>' + '启用功能(webServer/mdns)' + '</option>' +
                        '<option value="32" ' + sel(32) + '>' + '禁用功能(webServer/mdns)' + '</option></optgroup>' +
                        '<optgroup label="' + '高级功能' + '">' +
                        '<option value="11" ' + sel(11) + '>' + '灯效控制' + '</option>' +
                        '<option value="12" ' + sel(12) + '>' + '电机控制' + '</option>' +
                        '<option value="28" ' + sel(28) + '>' + '射频发送' + '</option>' +
                        '<option value="29" ' + sel(29) + '>' + '串口发送' + '</option>' +
                        '<option value="10" ' + sel(10) + '>' + '发送指令' + '</option>' +
                        '<option value="19" ' + sel(19) + '>' + '传感器数据读取' + '</option>' +
                        '<option value="21" ' + sel(21) + '>' + '触发设备事件' + '</option>' +
                        '<option value="15" ' + sel(15) + '>' + '命令脚本' + '</option></optgroup>' +
                        remoteOptions + audioOptions +
                        '<optgroup label="RTC"><option value="35" ' + sel(35) + '>RTC 计时启停</option>' +
                        '<option value="36" ' + sel(36) + '>RTC 日历读取（无时区）</option>' +
                        '<option value="37" ' + sel(37) + '>RTC 复制系统本地时间</option></optgroup>' +
                        '<optgroup label="存储"><option value="38" ' + sel(38) + '>SD 状态快照（只读）</option><option value="40" ' + sel(40) + '>SD 持续数值记录</option></optgroup>' +
                        '<optgroup label="持续控制"><option value="39" ' + sel(39) + '>温控继电器（低电平吸合）</option></optgroup>' +
                        '<optgroup label="' + '规则控制' + '">' +
                        '<option value="22" ' + sel(22) + '>' + '启用执行规则' + '</option>' +
                        '<option value="23" ' + sel(23) + '>' + '禁用执行规则' + '</option></optgroup>' +
                        '<optgroup label="' + '显示屏' + '">' +
                        '<option value="24" ' + sel(24) + '>' + '显示数字' + '</option>' +
                        '<option value="25" ' + sel(25) + '>' + '显示文本' + '</option>' +
                        '<option value="26" ' + sel(26) + '>' + '数码管清屏' + '</option>' +
                        '<option value="27" ' + sel(27) + '>' + 'OLED自定义显示' + '</option></optgroup>' +
                    '</select></div>' +
                    '<div class="fb-form-group pe-target-group' + this._hiddenClass(showPeriphGroup) + '">' +
                    '<label>' + targetLabel + '</label>' +
                    '<select class="pe-target-periph"><option value="">' + targetPlaceholder + '</option></select></div>' +
                    '<div class="fb-form-group pe-modbus-ctrl-panel' + this._hiddenClass(isModbusTarget && !isModbusWrite) + '"></div>' +
                    '<div class="fb-form-group pe-remote-value-group' + this._hiddenClass(isRemoteChannel) + '">' +
                    '<label>' + '远程命令' + '</label>' +
                    '<select class="pe-remote-action-value">' +
                    '<option value="on"' + (remoteValue === 'on' ? ' selected' : '') + '>' + '开启 (on)' + '</option>' +
                    '<option value="off"' + (remoteValue === 'off' ? ' selected' : '') + '>' + '关闭 (off)' + '</option>' +
                    '<option value="trigger"' + (remoteValue === 'trigger' ? ' selected' : '') + '>' + '触发 (trigger)' + '</option>' +
                    '</select></div>' +
                    '<div class="fb-form-group pe-sd-status-group' + this._hiddenClass(isSdStatus) + '"><label>SD 状态快照</label>' +
                    '<small class="pe-help-text">只读挂载与上次操作容量，含快照年龄和质量；不是实时插卡或健康检测。以外设 ID 上报 JSON 文本属性，不记录数值历史。忙碌或目标不匹配返回失败空值；不挂载、不读写文件。</small></div>' +
                    '<div class="fb-form-group pe-rtc-control-group' + this._hiddenClass(isRtcControl) + '"><label>RTC 操作</label>' +
                    '<select class="pe-rtc-command">' + this._renderRtcCommandOptions(isRtcControl ? data.actionValue : '') + '</select>' +
                    '<small class="pe-help-text">仅控制已配置 DS1302 的计时状态；暂停后时间停止推进。先在外设管理的诊断窗口中设置有效日期。不校时、不修改系统时间，不接受平台值替换；不记录历史或发布数值属性。</small></div>' +
                    '<div class="fb-form-group pe-rtc-read-group' + this._hiddenClass(isRtcRead) + '"><label>RTC 日历读取</label>' +
                    '<small class="pe-help-text">只读正在计时且有效的日历，格式 YYYY-MM-DD HH:MM:SS，不含时区，不等于 UTC 或准确校时证明。勾选上报时，以外设 ID 绑定平台文本属性；暂停/无效/忙碌返回失败及空值，不沿用旧值。不写 RTC，不记录数值历史。</small></div>' +
                    '<div class="fb-form-group pe-rtc-set-group' + this._hiddenClass(isRtcSet) + '"><label>RTC 校时来源（明确选择）</label>' +
                    '<select class="pe-rtc-set-source">' + this._renderRtcSetOptions(isRtcSet ? data.actionValue : '') + '</select>' +
                    '<small class="pe-help-text">仅复制24小时内有来源记录且未被另行改动的系统本地时间；未知、失鲜或来源变化时拒绝。请先确认时间和时区正确。本动作不请求 NTP，也不证明时间源准确；保留 RTC 暂停/运行状态，写入 24 小时制。不修改系统时间或充电，不接受平台值替换。无效 RTC 请先在外设管理的诊断窗口中初始化；写后核验失败可能已经改时，勿盲目重试。</small></div>' +
                    '<div class="fb-form-group pe-action-value-group' + this._hiddenClass(showScalarValue) + '">' +
                    '<label>' + '动作参数' + '</label>' +
                    '<input type="text" class="pe-action-value" value="' + escapeHtml(scalarActionValue) + '" placeholder="' + escapeHtml(actionTypeInt === 17 && receiveChecked ? '可选：地址:$value' : isDisplayAction ? '支持 ${periphId.field} 模板（例如 ${dht_01.temperature} / ${adc.voltage}），将从传感器缓存取最新值' : '如: PWM值、闪烁间隔ms') + '"' + (receiveChecked && actionTypeInt !== 17 ? ' readonly' : '') + '>' +
                    '<small class="pe-help-text">' + (actionTypeInt === 17 && receiveChecked ? 'FC06 可留空、填 $value 或固定寄存器地址:$value' : actionTypeInt === 10 ? '支持 JSON 格式或纯文本发送指令。支持 $value 占位符接收平台下发的值' : actionTypeInt === 11 ? '选择预设灯效或输入自定义颜色，支持 $value 占位符接收平台下发的值' : actionTypeInt === 12 ? '输入电机指令: forward(正转)、reverse(反转)、stop(停止)、数字(步数)' : actionTypeInt === 28 ? '输入射频编码，如十六进制编码字符串' : actionTypeInt === 29 ? '输入要发送的文本，支持 $value 占位符' : (isScriptAction ? '可用: GPIO pin HIGH/LOW, DELAY ms, PWM pin duty, DAC pin val, LOG msg, PERIPH id 动作' : (isOledDisplay ? '最多 6 行、可自动适配 OLED 显示。\n 换行。首行 # 开头为居中标题带分隔线。支持变量：${外设id.字段} 从传感器缓存取值，$value 取 MQTT/规则下发的原始值' : (isDisplayAction ? '支持 ${periphId.field} 模板（例如 ${dht_01.temperature} / ${adc.voltage}），将从传感器缓存取最新值' : '闪烁/呼吸灯填间隔ms, PWM填占空比, DAC填0-255')))) + '</small>' +
                    '</div>' +
                    '<div class="fb-form-group pe-span-all pe-audio-fields is-hidden"></div>' +
                    '<div class="pe-action-lazy-host pe-span-all"></div>' +
                    '<div class="fb-form-group pe-use-received-value-group' + this._hiddenClass(showRecv) + '">' +
                    '<label class="pe-checkbox-label pe-check-align"><input type="checkbox" class="pe-use-received-value"' + (receiveChecked ? ' checked' : '') + '>' +
                    '勾选后动作参数将使用平台下发或触发源的值' + '</label></div>' +
                    '</div>';
            container.appendChild(div);
            div.addEventListener('click', event => {
                if (event.target.closest('.pe-thermostat-setup')) this._setupThermostatRuleForm();
                if (event.target.closest('.pe-sd-record-setup')) this._setupSdRecorderRuleForm();
            });
            var initActType = parseInt(actionType, 10);
            if (initActType === 29 || (initActType === 10 && (this._pePeripherals || []).some(p => p.id === data.targetPeriphId && Number(p.type) === 1))) {
                const uartHelp = div.querySelector('.pe-action-value-group .pe-help-text');
                if (uartHelp) uartHelp.textContent = this._uartSendHelp();
            }
            // 先恢复目标，再挂载依赖目标类型的动态面板（如 NeoPixel 与传感器）。
            var effectivePollOnly = isPollMode && isModbusPoll && !isModbusTarget;
            if (isAudio) renderAudioFields(div, actionTypeInt, data.actionValue);
            else if (isScriptAction) div.dataset.scriptTarget = data.targetPeriphId || '';
            else if (isRtcControl || isRtcRead || isRtcSet) this._populateRtcTargetSelect(div.querySelector('.pe-target-periph'), data.targetPeriphId || '');
            else if (actionTypeInt === 39) this._populateThermostatTargetSelect(div.querySelector('.pe-target-periph'), data.targetPeriphId || '');
            else if (isSdStatus || actionTypeInt === 40) this._populateSdTargetSelect(div.querySelector('.pe-target-periph'), data.targetPeriphId || '', actionTypeInt === 40);
            else if (isRemoteAction) this._populateRemoteResourceSelect(div.querySelector('.pe-target-periph'), initActType, data.targetPeriphId || '');
            else this._populatePeriphSelect(div.querySelector('.pe-target-periph'), data.targetPeriphId || '', effectivePollOnly, initActType === 21, (initActType === 22 || initActType === 23));
            this._syncRemoteActionValueState(div);
            this._mountPeriphExecLazyActionPanel(div, isModbusTarget ? -1 : actionTypeInt, data);
            this._updateExpanderActionAvailability(div);
            if (isModbusTarget && !isModbusWrite) this._showModbusCtrlPanel(div.querySelector('.pe-modbus-ctrl-panel'), data.targetPeriphId, data.actionValue || '');
            if (typeof this._syncModbusActionOptions === 'function') this._syncModbusActionOptions(div);
            if (isModbusWrite && typeof this._updateModbusWriteHelp === 'function') this._updateModbusWriteHelp(div, actionTypeInt);
            // NeoPixel 预设灯效：初始化下拉框并同步显示状态
            if (this._isNeoPixelTarget(data.targetPeriphId) && (data.actionType ?? 0) == 10) {
                // 自动迁移：NeoPixel 目标的 actionType=10（旧格式）→ 11（灯效控制）
                var actSel = div.querySelector('.pe-action-type');
                if (actSel) actSel.value = '11';
                // 同步 UI 状态（帮助文本、显隐等）
                this.onPeriphExecActionTypeChangeInBlock('11', Array.from(container.children).indexOf(div));
                if (typeof this._initNeoPixelPresetFromData === 'function') {
                    this._initNeoPixelPresetFromData(div, data.actionValue, 11);
                }
            } else if (this._isSetPwmTarget(data.targetPeriphId) && (data.actionType ?? 0) == 10) {
                // 自动迁移：PWM 输出目标的 actionType=10（发送指令，旧格式）→ 4（设置PWM）
                // 覆盖两类目标：type=17 原生 PWM 输出（本项目无源蜂鸣器）、type=12+passive 无源蜂鸣器接数字口
                // 均由 PWM 占空比驱动（HIGH=50%占空比发声），将命令格式迁移为占空比
                var actSelBz = div.querySelector('.pe-action-type');
                if (actSelBz) actSelBz.value = '4';
                var valInputBz = div.querySelector('.pe-action-value');
                if (valInputBz) {
                    var bzVal = (valInputBz.value || '').trim().toLowerCase();
                    if (bzVal === 'on' || bzVal === 'high' || bzVal === '1' || bzVal === 'beep' || bzVal === 'toggle') valInputBz.value = '128';
                    else if (bzVal === 'off' || bzVal === 'low' || bzVal === '0' || bzVal === 'stop') valInputBz.value = '0';
                    // 数字占空比及其他值保持不变
                }
                this.onPeriphExecActionTypeChangeInBlock('4', Array.from(container.children).indexOf(div));
            } else if (this._isRfModuleTarget(data.targetPeriphId) && (data.actionType ?? 0) == 10) {
                // 自动迁移：RF 模块目标的 actionType=10（发送指令，旧格式）→ 28（射频发送）
                // 两者均由 executeCallPeripheralAction 执行，actionValue（RF 编码）保持不变
                var actSelRf = div.querySelector('.pe-action-type');
                if (actSelRf) actSelRf.value = '28';
                this.onPeriphExecActionTypeChangeInBlock('28', Array.from(container.children).indexOf(div));
            }
            if (typeof this._updateNeoPixelPresetVisibility === 'function') {
                this._updateNeoPixelPresetVisibility(div);
            }
            this._updatePeriphExecAddButtons();
            this._syncPca9685ActionFields(div);
            if (isScriptAction) restoreScriptTarget(div);
        },

        _getPeriphExecBlockLimit(kind) {
            return kind === 'trigger' ? 3 : 4;
        },

        _updatePeriphExecAddButtons() {
            var triggerContainer = document.getElementById('periph-exec-triggers');
            var actionContainer = document.getElementById('periph-exec-actions');
            var triggerBtn = document.querySelector('[data-action="addPeriphExecTrigger"]');
            var actionBtn = document.querySelector('[data-action="addPeriphExecAction"]');
            var triggerLimit = this._getPeriphExecBlockLimit('trigger');
            var actionLimit = this._getPeriphExecBlockLimit('action');
            if (triggerBtn && triggerContainer) {
                var triggerFull = triggerContainer.children.length >= triggerLimit;
                triggerBtn.disabled = triggerFull;
                triggerBtn.title = triggerFull ? ('每条规则最多' + ' ' + triggerLimit + ' ' + '个触发器') : '';
            }
            if (actionBtn && actionContainer) {
                var actionFull = actionContainer.children.length >= actionLimit;
                actionBtn.disabled = actionFull;
                actionBtn.title = actionFull ? ('每条规则最多' + ' ' + actionLimit + ' ' + '个动作') : '';
            }
        },

        _updatePeriphExecPanelOptions() {
            var history = document.getElementById('periph-exec-record-history');
            if (!history) return;
            var historyLink = document.getElementById('periph-exec-history-settings-link');
            var panelAvailable = !!this._featureActive && this._featureActive.screenPanel === true;
            if (historyLink) {
                historyLink.classList.toggle('fb-hidden', !panelAvailable);
                historyLink.hidden = !panelAvailable;
                historyLink.disabled = !panelAvailable;
            }
            var blocks = document.querySelectorAll('#periph-exec-actions .periph-exec-config-item');
            var hasRecordableAction = Array.from(blocks).some(function(block) {
                var actionType = Number(block.querySelector('.pe-action-type')?.value);
                return actionType === 18 || actionType === 19 || actionType === 34;
            });
            history.disabled = !hasRecordableAction;
            if (!hasRecordableAction) history.checked = false;
            history.closest('label')?.classList.toggle('is-disabled', !hasRecordableAction);
        },

        addPeriphExecTrigger() {
            const container = document.getElementById('periph-exec-triggers');
            if (!container) return;
            var limit = this._getPeriphExecBlockLimit('trigger');
            if (container.children.length >= limit) {
                Notification.warning('每条规则最多' + ' ' + limit + ' ' + '个触发器', '外设执行');
                this._updatePeriphExecAddButtons();
                return;
            }
            this._createPeriphExecTriggerElement({}, container.children.length);
            this._refreshPeriphExecRiskNotice({ allowFetch: true });
        },

        deletePeriphExecTrigger(index) {
            const container = document.getElementById('periph-exec-triggers');
            if (!container) return;
            const items = container.querySelectorAll('.periph-exec-config-item');
            if (items.length <= 1) return;
            if (items[index]) items[index].remove();
            this._reindexPeriphExecBlocks(container);
            this._updatePeriphExecAddButtons();
            this._refreshPeriphExecRiskNotice({ allowFetch: false });
        },

        addPeriphExecAction() {
            const container = document.getElementById('periph-exec-actions');
            if (!container) return;
            var limit = this._getPeriphExecBlockLimit('action');
            if (container.children.length >= limit) {
                Notification.warning('每条规则最多' + ' ' + limit + ' ' + '个动作', '外设执行');
                this._updatePeriphExecAddButtons();
                return;
            }
            this._createPeriphExecActionElement({}, container.children.length);
            this._updatePeriphExecPanelOptions();
            this._refreshPeriphExecRiskNotice({ allowFetch: true });
        },

        deletePeriphExecAction(index) {
            const container = document.getElementById('periph-exec-actions');
            if (!container) return;
            const items = container.querySelectorAll('.periph-exec-config-item');
            if (items.length <= 1) return;
            if (items[index]) items[index].remove();
            this._reindexPeriphExecBlocks(container);
            this._updatePeriphExecAddButtons();
            this._updatePeriphExecPanelOptions();
            this._refreshPeriphExecRiskNotice({ allowFetch: false });
        },

        _reindexPeriphExecBlocks(container) {
            const items = container.querySelectorAll('.periph-exec-config-item');
            items.forEach((item, idx) => {
                item.dataset.index = idx;
                const indexSpan = item.querySelector('.mqtt-topic-index');
                if (indexSpan) indexSpan.textContent = idx + 1;
            });
        },

        // ============ Change handlers ============

        onPeriphExecTriggerTypeChangeInBlock(val, index) {
            const block = this._getPeriphExecBlock('periph-exec-triggers', index);
            if (!block) return;
            const triggerPeriphGroup = block.querySelector('.pe-trigger-periph-group');
            const platformCondition = block.querySelector('.pe-platform-condition');
            const pollParams = block.querySelector('.pe-poll-params');
            const timerConfig = block.querySelector('.pe-timer-config');
            const eventGroup = block.querySelector('.pe-event-group');
            const periphSel = block.querySelector('.pe-trigger-periph');
            // 触发外设下拉：平台触发则展示并填充全部外设；事件触发则依据当前已选事件是否按键决定显示，其他类型隐藏
            if (val === '0') {
                this._setSectionVisible(triggerPeriphGroup, true);
                if (periphSel) this._populateTriggerPeriphSelect(periphSel, periphSel.value || '');
            } else if (val === '4') {
                const eventSel = block.querySelector('.pe-event');
                const curEv = eventSel ? eventSel.value : '';
                const isBtn = curEv && String(curEv).indexOf('button_') === 0;
                this._setSectionVisible(triggerPeriphGroup, !!isBtn);
                if (isBtn && periphSel) this._populateButtonPeriphSelect(periphSel, periphSel.value || '');
            } else {
                this._setSectionVisible(triggerPeriphGroup, false);
            }
            this._setSectionVisible(platformCondition, val === '0');
            this._setSectionVisible(pollParams, val === '5');
            this._setSectionVisible(timerConfig, val === '1');
            if (eventGroup) {
                this._setSectionVisible(eventGroup, val === '4');
                if (val === '4') {
                    this._populateEventCategoriesInBlock(block);
                }
            }
            if (val !== '0') {
                this._checkAndSyncSetMode();
            }
            // 触发类型变更时重建执行动作区域(轮询触发模式UI完全不同)
            this._rebuildActionBlocksForTriggerChange();
        },

        onPeriphExecOperatorChangeInBlock(val, index) {
            const block = this._getPeriphExecBlock('periph-exec-triggers', index);
            if (!block) return;
            const compareGroup = block.querySelector('.pe-compare-value-group');
            this._setSectionVisible(compareGroup, val !== '1');
            this._checkAndSyncSetMode();
        },

        onPeriphExecUseRecvChangeInBlock(checkbox, index) {
            const block = checkbox.closest('.periph-exec-config-item');
            if (!block) return;
            const valueInput = block.querySelector('.pe-action-value');
            const actionType = Number(block.querySelector('.pe-action-type')?.value);
            if (valueInput) {
                if (checkbox.checked && actionType !== 17) {
                    valueInput.setAttribute('readonly', '');
                } else {
                    valueInput.removeAttribute('readonly');
                }
            }
            this._syncRemoteActionValueState(block);
        },

        _checkAndSyncSetMode() {
            const hasSetMode = this._hasSetModeTrigger();
            this._syncSetModeToActions(hasSetMode);
        },

        _hasSetModeTrigger() {
            const container = document.getElementById('periph-exec-triggers');
            if (!container) return false;
            const items = container.querySelectorAll('.periph-exec-config-item');
            for (let i = 0; i < items.length; i++) {
                const triggerType = items[i].querySelector('.pe-trigger-type');
                const operator = items[i].querySelector('.pe-operator');
                if (triggerType && triggerType.value === '0' && operator && operator.value === '1') {
                    return true;
                }
            }
            return false;
        },

        _syncSetModeToActions(isSetMode) {
            const container = document.getElementById('periph-exec-actions');
            if (!container) return;
            var self = this;
            container.querySelectorAll('.periph-exec-config-item').forEach(function (item) {
                const checkbox = item.querySelector('.pe-use-received-value');
                const valueInput = item.querySelector('.pe-action-value');
                const recvGroup = item.querySelector('.pe-use-received-value-group');
                const actionType = parseInt(item.querySelector('.pe-action-type')?.value || '0');
                const needsValue = (actionType >= 2 && actionType <= 5) || actionType === 10 || actionType === 11 || actionType === 12 || actionType === 16 || actionType === 17 || actionType === 24 || actionType === 25 || actionType === 28 || actionType === 29 || actionType === 33;
                const showRecv = isSetMode && needsValue;
                if (recvGroup) {
                    if (showRecv) recvGroup.classList.remove('is-hidden');
                    else recvGroup.classList.add('is-hidden');
                }
                if (checkbox) checkbox.checked = showRecv;
                if (valueInput) {
                    if (showRecv && actionType !== 17) valueInput.setAttribute('readonly', '');
                    else valueInput.removeAttribute('readonly');
                }
                self._syncRemoteActionValueState(item);
                self._syncPca9685ActionFields(item);
            });
        },

        onPeriphExecTimerModeChangeInBlock(val, index) {
            const block = this._getPeriphExecBlock('periph-exec-triggers', index);
            if (!block) return;
            const intervalFields = block.querySelector('.pe-interval-fields');
            const dailyFields = block.querySelector('.pe-daily-fields');
            this._setSectionVisible(intervalFields, val === '0');
            this._setSectionVisible(dailyFields, val === '1');
        },

        onPeriphExecEventCategoryChangeInBlock(val, index) {
            const block = this._getPeriphExecBlock('periph-exec-triggers', index);
            if (!block) return;
            /* camera-condition:start */
            AppState.cameraCondition(block, '');
            /* camera-condition:end */
            this._populateEventSelectInBlock(block, val);
            // 切换分类时默认隐藏触发外设下拉，待选定具体按键事件后再显示
            this._setSectionVisible(block.querySelector('.pe-trigger-periph-group'), false);
        },

        onPeriphExecEventChangeInBlock(val, index) {
            const block = this._getPeriphExecBlock('periph-exec-triggers', index);
            if (!block) return;
            var isDataSource = val && val.indexOf('ds:') === 0;
            var isModbusCtrl = val && val.indexOf('mc:') === 0;
            var isButtonEvt = val && String(val).indexOf('button_') === 0;
            var isIrEvt = val === 'ir_code_received';
            var isRfEvt = val === 'rf_code_received';
            this._setSectionVisible(block.querySelector('.pe-event-condition-group'), isDataSource);
            this._setSectionVisible(block.querySelector('.pe-event-compare-group'), isDataSource);
            /* camera-condition:start */
            AppState.cameraCondition(block, val);
            /* camera-condition:end */
            // 红外编码接收事件：展示已学习按键下拉
            var irKeyGroup = block.querySelector('.pe-ir-key-group');
            if (irKeyGroup) {
                this._setSectionVisible(irKeyGroup, isIrEvt);
                if (isIrEvt) this._populateIrKeySelect(block, '');
            }
            // RF编码接收事件：展示已学习RF按键下拉
            var rfKeyGroup = block.querySelector('.pe-rf-key-group');
            if (rfKeyGroup) {
                this._setSectionVisible(rfKeyGroup, isRfEvt);
                if (isRfEvt) this._populateRfKeySelect(block, '');
            }
            // 按键事件时显示触发外设下拉并填充按键类型外设；否则隐藏
            var triggerPeriphGroup = block.querySelector('.pe-trigger-periph-group');
            if (triggerPeriphGroup) {
                this._setSectionVisible(triggerPeriphGroup, !!isButtonEvt);
                if (isButtonEvt) {
                    var btnSel = block.querySelector('.pe-trigger-periph');
                    if (btnSel) this._populateButtonPeriphSelect(btnSel, btnSel.value || '');
                }
            }
            var ctrlPanel = block.querySelector('.pe-event-modbus-ctrl-panel');
            if (ctrlPanel) {
                if (isModbusCtrl) {
                    var devIdx = parseInt(val.substring(3));
                    this._showModbusTriggerCtrlPanel(ctrlPanel, devIdx, '');
                }
                this._setSectionVisible(ctrlPanel, isModbusCtrl);
            }
        },

        _updateExpanderActionAvailability(block) {
            if (!block) return;
            var targetId = block.querySelector('.pe-target-periph')?.value;
            var target = (this._pePeripherals || []).find(function(item) { return item.id === targetId; });
            var params = target?.params || {};
            var logical = params.ioSource === 'expander' || Number(params.ioSource) === 1;
            var parentOnly = Number(target?.type) === 55;
            var allowed = [6, 8, 15, 21, 22, 23, 31, 32, 41, 42, 43, 44];
            if (logical) allowed = allowed.concat(Number(target.type) === 12 ? [0, 1, 2, 10, 13, 14, 30] : [19]);
            block.querySelectorAll('.pe-action-type option').forEach(function(option) {
                if (['7', '9', '20', '33'].includes(option.value)) return;
                if (option.dataset.ioUnsupported) { option.disabled = false; delete option.dataset.ioUnsupported; option.removeAttribute('title'); }
                if ((logical || parentOnly) && allowed.indexOf(Number(option.value)) < 0) {
                    option.disabled = true;
                    option.dataset.ioUnsupported = 'true';
                    option.title = parentOnly ? '请选择该扩展器的逻辑输入或输出外设' : '该 IO 扩展通道不支持此动作';
                }
            });
        },

        onPeriphExecActionTypeChangeInBlock(val, index) {
            const block = this._getPeriphExecBlock('periph-exec-actions', index);
            if (!block) return;
            const actionType = parseInt(val);
            if (actionType === 15 || block.dataset.peLazyActionType === '15') block.querySelector('.pe-target-periph').value = '';
            this._mountPeriphExecLazyActionPanel(block, actionType);
            const targetGroup = block.querySelector('.pe-target-group');
            const valueGroup = block.querySelector('.pe-action-value-group');
            const pollTasksGroup = block.querySelector('.pe-poll-tasks-group');
            const isModbusPoll = actionType === 18;
            const isModbusWrite = actionType === 16 || actionType === 17;
            const isSensorRead = actionType === 19;
            const isTriggerEvent = actionType === 21;
            const isRuleCtrlAction = (actionType === 22 || actionType === 23);
            const isRemoteChannel = actionType === 33;
            const isRemoteRead = actionType === 34;
            const isRtcControl = actionType === 35;
            const isRtcRead = actionType === 36;
            const isRtcSet = actionType === 37;
            const isSdStatus = actionType === 38;
            renderAudioFields(block, actionType);
            this._setSectionVisible(block.querySelector('.pe-sd-status-group'), isSdStatus);
            this._setSectionVisible(block.querySelector('.pe-rtc-control-group'), isRtcControl);
            this._setSectionVisible(block.querySelector('.pe-rtc-read-group'), isRtcRead);
            this._setSectionVisible(block.querySelector('.pe-rtc-set-group'), isRtcSet);
            const isRemoteAction = isRemoteChannel || isRemoteRead;
            // 检查当前目标是否为 Modbus 设备（与创建路径保持一致）
            const isModbusTarget = actionType !== 39 && actionType !== 40 && !isRtcControl && !isRtcRead && !isRtcSet && !isSdStatus && (block.querySelector('.pe-target-periph')?.value || '').indexOf('modbus:') === 0;
            const showTargetGroup = !isAudioAction(actionType) && actionType !== 15 && (isModbusTarget || isRuleCtrlAction || !((actionType >= 6 && actionType <= 9) || isModbusPoll || isTriggerEvent));
            this._setSectionVisible(targetGroup, showTargetGroup);
            // 切换目标分组的 label 和空选项提示（规则 vs 外设）
            if (targetGroup) {
                var labelEl = targetGroup.querySelector('label');
                if (labelEl) labelEl.textContent = isRuleCtrlAction ? '目标执行规则' :
                    (isRemoteChannel ? '远程通道' :
                        (isRemoteRead ? '天气来源' : '执行外设'));
            }
            const needsValue = isModbusWrite || (!isModbusTarget && !isRuleCtrlAction && ((actionType >= 2 && actionType <= 5) || actionType === 10 || actionType === 11 || actionType === 12 || actionType === 15 || actionType === 24 || actionType === 25 || actionType === 27 || actionType === 28 || actionType === 29 || isRemoteChannel));
            const showScalarValue = needsValue && actionType !== 15 && actionType !== 27 && !isRemoteChannel;
            this._setSectionVisible(valueGroup, showScalarValue);
            this._setSectionVisible(block.querySelector('.pe-remote-value-group'), isRemoteChannel);
            if (valueGroup) {
                const singleEl = valueGroup.querySelector('.pe-action-value');
                if (singleEl) singleEl.classList.remove('is-hidden');
                // 提示文案同步切换
                const helpEl = valueGroup.querySelector('.pe-help-text');
                if (helpEl) {
                    if (actionType === 10 && (this._pePeripherals || []).some(p => p.id === block.querySelector('.pe-target-periph')?.value && Number(p.type) === 57))
                        helpEl.textContent = '仅操作人工初始化后的会话。固定 JSON：{"action":"duty","channel":0,"value":10}；另支持 pulse/angle/enable/disable/stop。禁止 prepare/start、$value 和接收值替换；不是实际输出测量。';
                    else if (actionType === 10) helpEl.textContent = (this._pePeripherals || []).some(p => p.id === block.querySelector('.pe-target-periph')?.value && Number(p.type) === 1)
                        ? this._uartSendHelp() : '支持 JSON 格式或纯文本发送指令。支持 $value 占位符接收平台下发的值';
                    else if (actionType === 11) helpEl.textContent = '选择预设灯效或输入自定义颜色，支持 $value 占位符接收平台下发的值';
                    else if (actionType === 12) helpEl.textContent = '输入电机指令: forward(正转)、reverse(反转)、stop(停止)、数字(步数)';
                    else if (actionType === 28) helpEl.textContent = '输入射频编码，如十六进制编码字符串';
                    else if (actionType === 29) helpEl.textContent = this._uartSendHelp();
                    else if (actionType === 17 && block.querySelector('.pe-use-received-value')?.checked) helpEl.textContent = 'FC06 可留空、填 $value 或固定寄存器地址:$value';
                    else if (actionType === 24 || actionType === 25 || actionType === 26) helpEl.textContent = '支持 ${periphId.field} 模板（例如 ${dht_01.temperature} / ${adc.voltage}），将从传感器缓存取最新值';
                    else helpEl.textContent = '闪烁/呼吸灯填间隔ms, PWM填占空比, DAC填0-255';
                }
            }
            if (pollTasksGroup) {
                this._setSectionVisible(pollTasksGroup, isModbusPoll && !isModbusTarget);
                if (isModbusPoll && !isModbusTarget) {
                    this._populateModbusDevicePanel(block.querySelector('.pe-poll-tasks-list'), '');
                }
            }
            const sensorGroup = block.querySelector('.pe-sensor-group');
            this._setSectionVisible(sensorGroup, isSensorRead);
            // 切换动作类型时，隐藏 Modbus 控制面板（ctrlPanel 仅在选择 modbus:xxx 目标时由 _onTargetPeriphChange 管理）
            const ctrlPanel = block.querySelector('.pe-modbus-ctrl-panel');
            this._setSectionVisible(ctrlPanel, false);
            if (targetGroup && !targetGroup.classList.contains('is-hidden')) {
                var peSelect = block.querySelector('.pe-target-periph');
                // 仅 Modbus 轮询动作(18)限制为 Modbus 采集任务；其他本地动作显示全部外设
                var effectivePollOnly = this._isPollTriggerActive() && isModbusPoll && !isModbusTarget;
                if (isSensorRead && typeof this._populateSensorPeriphSelect === 'function') {
                    this._populateSensorPeriphSelect(block, block.querySelector('.pe-sensor-category')?.value || 'analog', peSelect?.value);
                } else if (isRtcControl || isRtcRead || isRtcSet) {
                    this._populateRtcTargetSelect(peSelect, peSelect ? peSelect.value : '');
                } else if (actionType === 39) {
                    this._populateThermostatTargetSelect(peSelect, peSelect ? peSelect.value : '');
                } else if (isSdStatus || actionType === 40) {
                    this._populateSdTargetSelect(peSelect, peSelect ? peSelect.value : '', actionType === 40);
                } else if (isRemoteAction) {
                    this._populateRemoteResourceSelect(peSelect, actionType, '');
                } else {
                    this._populatePeriphSelect(peSelect, peSelect ? peSelect.value : '', effectivePollOnly, isTriggerEvent, isRuleCtrlAction);
                }
            }
            this._updateExpanderActionAvailability(block);
            if (typeof this._syncModbusActionOptions === 'function') this._syncModbusActionOptions(block);
            if (isModbusTarget && isModbusPoll) this._showModbusCtrlPanel(ctrlPanel, block.querySelector('.pe-target-periph').value, '');
            if (isModbusWrite && typeof this._updateModbusWriteHelp === 'function') this._updateModbusWriteHelp(block, actionType);
            // 使用接收值: 仅在平台触发+设置+需要数值的动作类型时显示（OLED_DISPLAY 不需要整体替换，通过 $value 占位符嵌入）
            const recvGroup = block.querySelector('.pe-use-received-value-group');
            const isSetMode = this._hasSetModeTrigger();
            const showRecv = isSetMode && needsValue && actionType !== 15 && actionType !== 27;
            this._setSectionVisible(recvGroup, showRecv);
            const checkbox = block.querySelector('.pe-use-received-value');
            if (checkbox) checkbox.checked = showRecv && !isModbusWrite;
            const valueInput = block.querySelector('.pe-action-value');
            if (valueInput) {
                if (checkbox?.checked && actionType !== 17) valueInput.setAttribute('readonly', '');
                else valueInput.removeAttribute('readonly');
            }
            this._syncRemoteActionValueState(block);
            // NeoPixel 预设灯效：当 actionType=10 且目标是 NeoPixel 时显示下拉框
            if (typeof this._updateNeoPixelPresetVisibility === 'function') {
                this._updateNeoPixelPresetVisibility(block);
            }
            // 切换动作类型时，重新映射预设下拉框，确保旧 actionValue 正确迁移到新格式
            if (actionType === 11 || actionType === 10) {
                var oldVal = block.querySelector('.pe-action-value')?.value || '';
                if (oldVal && typeof this._initNeoPixelPresetFromData === 'function') {
                    this._initNeoPixelPresetFromData(block, oldVal, actionType);
                }
                // 重新同步显隐状态（_initNeoPixelPresetFromData 只设值，不控制显隐）
                var presetSel = block.querySelector('.pe-neopixel-preset');
                if (presetSel && typeof this._onNeoPixelPresetChange === 'function') {
                    this._onNeoPixelPresetChange(presetSel, index);
                }
            }
            this._updatePeriphExecPanelOptions();
            this._syncPca9685ActionFields(block);
            if (actionType === 15) restoreScriptTarget(block);
        },

        // ============ NeoPixel 预设灯效 ============

        // ============ Event population ============

        _clearPeriphExecEventCatalogCache() {
            for (const key of ['_peEventCategories', '_peStaticEvents', '_peDynamicEvents']) {
                this[key] = null;
                this[key + 'FetchedAt'] = 0;
                this[key + 'Promise'] = null;
            }
        },

        _getPeriphExecEventCatalog(key, endpoint, ttl, forceFresh) {
            var self = this;
            var fetchedAt = key + 'FetchedAt';
            var pending = key + 'Promise';
            if (!forceFresh && Array.isArray(this[key]) && (Date.now() - this[fetchedAt]) < ttl) {
                return Promise.resolve(this[key]);
            }
            if (!forceFresh && this[pending]) return this[pending];

            var getter = (forceFresh && typeof apiGetFresh === 'function') ? apiGetFresh : apiGet;
            const request = getter('/api/periph-exec/events/' + endpoint)
                .then(function(res) {
                    if (!res?.success || !Array.isArray(res.data)) return unavailableCatalog;
                    var list = res.data.slice();
                    if (self[pending] === request) {
                        self[key] = list;
                        self[fetchedAt] = Date.now();
                    }
                    return list;
                })
                .catch(function(err) {
                    if (Array.isArray(self[key]) && self[key].length > 0) return self[key];
                    throw err;
                })
                .finally(function() { if (self[pending] === request) self[pending] = null; });
            this[pending] = request;
            return request;
        },

        _getPeriphExecEventCategories(forceFresh) {
            return this._getPeriphExecEventCatalog('_peEventCategories', 'categories', 120000, forceFresh);
        },

        _getPeriphExecStaticEvents(forceFresh) {
            return this._getPeriphExecEventCatalog('_peStaticEvents', 'static', 120000, forceFresh);
        },

        _getPeriphExecDynamicEvents(forceFresh) {
            return this._getPeriphExecEventCatalog('_peDynamicEvents', 'dynamic', 15000, forceFresh);
        },

        _populateEventCategoriesInBlock(blockEl, eventIdToSet, compareValue) {
            const sel = blockEl.querySelector('.pe-event-category');
            if (!sel) return;
            const current = beginEventLoad(blockEl);
            var eventId = eventIdToSet ? String(eventIdToSet) : '';
            var isDs = eventId && eventId.indexOf('ds:') === 0;
            var isMc = eventId && eventId.indexOf('mc:') === 0;
            var isBtn = eventId && eventId.indexOf('button_') === 0;
            var self = this;
            var localSources = (typeof this._getPeriphExecLocalSensorSources === 'function')
                ? this._getPeriphExecLocalSensorSources() : (this._peSensorSources || []);
            var hasDataSources = localSources.length > 0 || ((this._peDataSources || []).length > 0);
            // 并行加载分类列表与事件列表，以便从 eventId 推导类别
            Promise.all([
                this._getPeriphExecEventCategories(false),
                (isDs || isMc || isBtn || !eventId) ? Promise.resolve([]) : this._getPeriphExecStaticEvents(false),
                (isDs || isMc || isBtn || !eventId) ? Promise.resolve([]) : this._getPeriphExecDynamicEvents(false)
            ]).then(function(results) {
                if (!current()) return;
                if (results.includes(unavailableCatalog)) throw new Error('事件目录加载失败');
                var categoryList = Array.isArray(results[0]) ? results[0] : [];
                var staticEvents = Array.isArray(results[1]) ? results[1] : [];
                var dynamicEvents = Array.isArray(results[2]) ? results[2] : [];
                var opts = '<option value="">' + '-- 选择分类 --' + '</option>';
                var seenCategories = {};
                function addCategoryOption(categoryName) {
                    if (!categoryName || seenCategories[categoryName]) return;
                    seenCategories[categoryName] = true;
                    opts += '<option value="' + escapeHtml(categoryName) + '">' + eventCategoryLabel(categoryName) + '</option>';
                }
                categoryList.forEach(function(cat) {
                    addCategoryOption(cat && cat.name ? cat.name : '');
                });
                if (hasDataSources) addCategoryOption(eventCategoryKeys.source);
                sel.innerHTML = opts;

                // 根据 eventId 推导 category
                var resolvedCategory = '';
                if (isDs) {
                    resolvedCategory = eventCategoryKeys.source;
                } else if (isMc) {
                    resolvedCategory = eventCategoryKeys.modbus;
                } else if (isBtn) {
                    resolvedCategory = eventCategoryKeys.button;
                } else if (eventId) {
                    // 先查静态事件表
                    if (staticEvents.length > 0) {
                        var found = staticEvents.find(function(e) { return e.id === eventId; });
                        if (found && found.category) resolvedCategory = found.category;
                    }
                    // 再查动态事件表（规则 ID / Modbus 控制事件等）
                    if (!resolvedCategory && dynamicEvents.length > 0) {
                        var foundD = dynamicEvents.find(function(e) { return e.id === eventId; });
                        if (foundD && foundD.category) resolvedCategory = foundD.category;
                    }
                }

                if (resolvedCategory) {
                    sel.value = resolvedCategory;
                    self._populateEventSelectInBlock(blockEl, resolvedCategory, eventId, compareValue);
                } else {
                    self._populateEventSelectInBlock(blockEl, '', eventId, compareValue);
                }
            }).catch(function(err) {
                if (!current()) return;
                console.warn('Failed to load periph exec event categories:', err);
                sel.innerHTML = '<option value="">' + '-- 选择分类 --' + '</option>';
                self._populateEventSelectInBlock(blockEl, '', eventId, compareValue);
            });
        },

        _populateEventSelectInBlock(blockEl, categoryFilter, eventIdToSet, compareValue) {
            const sel = blockEl.querySelector('.pe-event');
            if (!sel) return;
            const current = beginEventLoad(blockEl);
            var localSources = (typeof this._getPeriphExecLocalSensorSources === 'function')
                ? this._getPeriphExecLocalSensorSources() : (this._peSensorSources || []);
            var modbusSources = this._peDataSources || [];
            if (categoryFilter === eventCategoryKeys.source) {
                var dataOpts = '<option value="">' + '-- 选择事件 --' + '</option>';
                if (localSources.length > 0) {
                    dataOpts += '<optgroup label="' + escapeHtml('本地传感器') + '">';
                    localSources.forEach(function(ds) {
                        dataOpts += '<option value="ds:' + escapeHtml(ds.id) + '">' + escapeHtml(ds.label) + '</option>';
                    });
                    dataOpts += '</optgroup>';
                }
                if (modbusSources.length > 0) {
                    dataOpts += '<optgroup label="' + escapeHtml('采集设备') + '">';
                    modbusSources.forEach(function(ds) {
                        dataOpts += '<option value="ds:' + escapeHtml(ds.id) + '">' + escapeHtml(ds.label) + '</option>';
                    });
                    dataOpts += '</optgroup>';
                }
                setEventOptions(sel, dataOpts, eventIdToSet);
                var isDataSource = sel.value && sel.value.indexOf('ds:') === 0;
                this._setSectionVisible(blockEl.querySelector('.pe-event-condition-group'), isDataSource);
                this._setSectionVisible(blockEl.querySelector('.pe-event-compare-group'), isDataSource);
                var dataCtrlPanel = blockEl.querySelector('.pe-event-modbus-ctrl-panel');
                if (dataCtrlPanel) this._setSectionVisible(dataCtrlPanel, false);
                return;
            }
            // Modbus子设备类别：从协议配置中提取，不从API加载
            if (categoryFilter === eventCategoryKeys.modbus) {
                var sources = this._peDataSources || [];
                var ctrlDevices = this._modbusDevices || [];
                var opts = '<option value="">' + '-- 选择事件 --' + '</option>';
                if (sources.length > 0) {
                    var acqCatLabel = '采集设备';
                    opts += '<optgroup label="' + acqCatLabel + '">';
                    sources.forEach(function(ds) {
                        opts += '<option value="ds:' + ds.id + '">' + escapeHtml(ds.label) + '</option>';
                    });
                    opts += '</optgroup>';
                }
                if (ctrlDevices.length > 0) {
                    var ctrlCatLabel = '控制设备';
                    opts += '<optgroup label="' + ctrlCatLabel + '">';
                    ctrlDevices.forEach(function(dev, idx) {
                        if (dev.enabled === false) return;
                        var dt = dev.deviceType || 'relay';
                        if (dt === 'relay' || dt === 'pwm' || dt === 'pid' || dt === 'motor') {
                            opts += '<option value="mc:' + idx + '">' + escapeHtml(dev.name || dt) + '</option>';
                        }
                    });
                    opts += '</optgroup>';
                }
                setEventOptions(sel, opts, eventIdToSet);
                var isDs = sel.value && sel.value.indexOf('ds:') === 0;
                var isMc = sel.value && sel.value.indexOf('mc:') === 0;
                this._setSectionVisible(blockEl.querySelector('.pe-event-condition-group'), isDs);
                this._setSectionVisible(blockEl.querySelector('.pe-event-compare-group'), isDs);
                var ctrlPanel = blockEl.querySelector('.pe-event-modbus-ctrl-panel');
                if (ctrlPanel) {
                    if (isMc) {
                        var devIdx = parseInt(sel.value.substring(3));
                        this._showModbusTriggerCtrlPanel(ctrlPanel, devIdx, compareValue || '');
                    }
                    this._setSectionVisible(ctrlPanel, isMc);
                }
                return;
            }
            // 顺序加载：先静态事件，再动态事件（避免 ESP32 并发连接限制）
            Promise.all([
                this._getPeriphExecStaticEvents(false),
                this._getPeriphExecDynamicEvents(false)
            ]).then(([staticEvents, dynamicEvents]) => {
                    if (!current()) return;
                    if (staticEvents === unavailableCatalog || dynamicEvents === unavailableCatalog) throw new Error('事件目录加载失败');
                    let allEvents = [];
                    if (Array.isArray(staticEvents)) allEvents = allEvents.concat(staticEvents);
                    if (Array.isArray(dynamicEvents)) allEvents = allEvents.concat(dynamicEvents);
                    if (categoryFilter) allEvents = allEvents.filter(e => e.category === categoryFilter);
                    const categories = {};
                    allEvents.forEach(e => {
                        if (!e || !e.id || !e.category) return;
                        if (!categories[e.category]) categories[e.category] = [];
                        categories[e.category].push(e);
                    });
                    let opts = '<option value="">' + '-- 选择事件 --' + '</option>';
                    for (const cat in categories) {
                        opts += '<optgroup label="' + eventCategoryLabel(cat) + '">';
                        categories[cat].forEach(e => {
                            opts += '<option value="' + escapeHtml(e.id) + '">' + escapeHtml(e.name || e.id) + '</option>';
                        });
                        opts += '</optgroup>';
                    }
                    // 未选分类时，追加Modbus子设备选项
                    if (!categoryFilter && localSources.length > 0) {
                        opts += '<optgroup label="' + escapeHtml('本地传感器') + '">';
                        localSources.forEach(function(ds) {
                            opts += '<option value="ds:' + escapeHtml(ds.id) + '">' + escapeHtml(ds.label) + '</option>';
                        });
                        opts += '</optgroup>';
                    }
                    if (!categoryFilter) {
                        var sources = this._peDataSources || [];
                        var ctrlDevices = this._modbusDevices || [];
                        if (sources.length > 0 || ctrlDevices.length > 0) {
                            opts += '<optgroup label="' + eventCategoryLabel(eventCategoryKeys.modbus) + '">';
                            sources.forEach(function(ds) {
                                opts += '<option value="ds:' + ds.id + '">' + escapeHtml(ds.label) + '</option>';
                            });
                            ctrlDevices.forEach(function(dev, idx) {
                                if (dev.enabled === false) return;
                                var dt = dev.deviceType || 'relay';
                                if (dt === 'relay' || dt === 'pwm' || dt === 'pid' || dt === 'motor') {
                                    opts += '<option value="mc:' + idx + '">' + escapeHtml(dev.name || dt) + '</option>';
                                }
                            });
                            opts += '</optgroup>';
                        }
                    }
                    setEventOptions(sel, opts, eventIdToSet);
                    var isDs = sel.value && sel.value.indexOf('ds:') === 0;
                    var isMc = sel.value && sel.value.indexOf('mc:') === 0;
                    var isIr = sel.value === 'ir_code_received';
                    var isRf = sel.value === 'rf_code_received';
                    this._setSectionVisible(blockEl.querySelector('.pe-event-condition-group'), isDs);
                    this._setSectionVisible(blockEl.querySelector('.pe-event-compare-group'), isDs);
                    /* camera-condition:start */
                    AppState.cameraCondition(blockEl, sel.value);
                    /* camera-condition:end */
                    // 红外编码接收事件：回填/展示已学习按键下拉
                    var irKeyGroup = blockEl.querySelector('.pe-ir-key-group');
                    if (irKeyGroup) {
                        this._setSectionVisible(irKeyGroup, isIr);
                        if (isIr) this._populateIrKeySelect(blockEl, compareValue || '');
                    }
                    // RF编码接收事件：回填/展示已学习RF按键下拉
                    var rfKeyGroup = blockEl.querySelector('.pe-rf-key-group');
                    if (rfKeyGroup) {
                        this._setSectionVisible(rfKeyGroup, isRf);
                        if (isRf) this._populateRfKeySelect(blockEl, compareValue || '');
                    }
                    var ctrlPanel = blockEl.querySelector('.pe-event-modbus-ctrl-panel');
                    if (ctrlPanel) {
                        if (isMc) {
                            var devIdx = parseInt(sel.value.substring(3));
                            this._showModbusTriggerCtrlPanel(ctrlPanel, devIdx, compareValue || '');
                        }
                        this._setSectionVisible(ctrlPanel, isMc);
                    }
            }).catch((err) => {
                if (!current()) return;
                console.warn('Failed to load periph exec events:', err);
                sel.replaceChildren(new Option((eventIdToSet || '') + '（事件加载失败，请重试）', eventIdToSet || ''));
            });
        },

        _populateIrKeySelect(block, value) {
            loadKeyOptions(block, 'ir', value);
        },

        _populateRfKeySelect(block, value) {
            loadKeyOptions(block, 'rf', value);
        },

        // ============ Data collection ============

        _collectPeriphExecTriggers() {
            const container = document.getElementById('periph-exec-triggers');
            if (!container) return [];
            const triggers = [];
            container.querySelectorAll('.periph-exec-config-item').forEach(item => {
                const triggerType = item.querySelector('.pe-trigger-type')?.value || '0';
                const trigger = { triggerType: parseInt(triggerType, 10) || 0 };
                if (triggerType === '0') {
                    trigger.triggerPeriphId = item.querySelector('.pe-trigger-periph')?.value || '';
                    trigger.operatorType = parseInt(item.querySelector('.pe-operator')?.value || '0', 10);
                    trigger.compareValue = item.querySelector('.pe-compare-value')?.value?.trim() || '';
                } else if (triggerType === '1') {
                    trigger.timerMode = parseInt(item.querySelector('.pe-timer-mode')?.value || '0', 10);
                    trigger.intervalSec = parseInt(item.querySelector('.pe-interval')?.value || '60', 10);
                    trigger.timePoint = item.querySelector('.pe-timepoint')?.value || '08:00';
                } else if (triggerType === '4') {
                    trigger.eventId = item.querySelector('.pe-event')?.value || '';
                    /* camera-condition:start */
                    if (trigger.eventId.startsWith('cam:')) {
                        const field = item.querySelector('.pe-camera-field')?.value;
                        if (field) {
                            trigger.operatorType = Number(item.querySelector('.pe-event-operator').value);
                            trigger.compareValue = field + ':' + item.querySelector('.pe-event-compare').value;
                        }
                    }
                    /* camera-condition:end */
                    if (trigger.eventId.indexOf('ds:') === 0) {
                        trigger.operatorType = parseInt(item.querySelector('.pe-event-operator')?.value || '0', 10);
                        trigger.compareValue = item.querySelector('.pe-event-compare')?.value?.trim() || '';
                    } else if (trigger.eventId === 'ir_code_received') {
                        // 红外编码接收：按键下拉值形如 "key:名称"，留空表示任意编码
                        trigger.compareValue = item.querySelector('.pe-ir-key')?.value?.trim() || '';
                    } else if (trigger.eventId === 'rf_code_received') {
                        // RF编码接收：按键下拉值形如 "key:名称"，留空表示任意编码
                        trigger.compareValue = item.querySelector('.pe-rf-key')?.value?.trim() || '';
                    } else if (trigger.eventId.indexOf('button_') === 0) {
                        // 按键事件：读取统一后的触发外设下拉（留空表示任意按键外设均可触发）
                        trigger.triggerPeriphId = item.querySelector('.pe-trigger-periph')?.value || '';
                    } else if (trigger.eventId.indexOf('mc:') === 0) {
                        // Modbus控制设备触发器：从控制面板读取通道/动作配置
                        var ctrlPanel = item.querySelector('.pe-event-modbus-ctrl-panel');
                        if (ctrlPanel) {
                            var devIdx = parseInt(trigger.eventId.substring(3));
                            var ctrl = {d: devIdx};
                            var chSel = ctrlPanel.querySelector('.pe-modbus-channel-select');
                            if (chSel) ctrl.c = parseInt(chSel.value || '0');
                            var actSel = ctrlPanel.querySelector('.pe-modbus-action-select');
                            if (actSel) {
                                ctrl.a = actSel.value || 'on';
                            } else {
                                var paramSel = ctrlPanel.querySelector('.pe-modbus-action-param');
                                if (paramSel) {
                                    ctrl.a = 'pid';
                                    ctrl.p = paramSel.value || 'P';
                                } else {
                                    ctrl.a = 'pwm';
                                }
                            }
                            var valInput = ctrlPanel.querySelector('.pe-modbus-action-value');
                            if (valInput) ctrl.v = parseInt(valInput.value || '0');
                            trigger.compareValue = JSON.stringify({ctrl: [ctrl]});
                        }
                    }
                } else if (triggerType === '5') {
                    trigger.intervalSec = parseInt(item.querySelector('.pe-poll-interval')?.value || '60', 10);
                    trigger.pollResponseTimeout = parseInt(item.querySelector('.pe-poll-timeout')?.value || '1000', 10);
                    trigger.pollMaxRetries = parseInt(item.querySelector('.pe-poll-retries')?.value || '2', 10);
                    trigger.pollInterPollDelay = parseInt(item.querySelector('.pe-poll-inter-delay')?.value || '100', 10);
                }
                triggers.push(trigger);
            });
            return triggers;
        },

        _audioRuleActionError(action, allowPanelControl) {
            if (!this._peAudioRuleActions) return '未确认当前固件支持板载音频动作，请重新加载或替换动作';
            if (allowPanelControl) return '含音频动作的规则不支持屏幕直接控制，请取消该选项';
            if (action.targetPeriphId || action.useReceivedValue) return '板载音频无需目标外设或平台下发值';
            const value = action.actionValue;
            switch (action.actionType) {
                case 41: return Object.keys(localAudioChoices).includes(value) ? '' : '请选择内置音效或语音';
                case 42: return value === '' ? '' : '停止音频不接受参数';
                case 43: return /^[0-9]+$/.test(value) && Number(value) <= 100 ? '' : '音量须为 0 到 100 的整数';
                case 44: return ['on', 'off'].includes(value) ? '' : '请选择静音状态';
                default: return '未知音频动作';
            }
        },

        _collectPeriphExecActions() {
            const container = document.getElementById('periph-exec-actions');
            if (!container) return [];
            this._peSensorExtraJsonError = false;
            this._peConfiguredSensorError = '';
            this._peLazyModuleError = '';
            const actions = [];
            const isPollMode = this._isPollTriggerActive();
            container.querySelectorAll('.periph-exec-config-item').forEach(item => {
                // 新动作的默认类型在创建时确定。0 是明确选择的 GPIO 高电平。
                var curActType = parseInt(item.querySelector('.pe-action-type')?.value || '0');
                if (isPollMode && curActType === 18 &&
                    !(item.querySelector('.pe-target-periph')?.value || '').startsWith('modbus:')) {
                    var periphVal = item.querySelector('.pe-target-periph')?.value || '';
                    var jsonObj = {};
                    if (periphVal.indexOf('modbus-task:') === 0) {
                        var taskIdx = parseInt(periphVal.substring(12));
                        if (!isNaN(taskIdx)) jsonObj.poll = [taskIdx];
                    }
                    actions.push({
                        targetPeriphId: periphVal,
                        actionType: 18,
                        actionValue: JSON.stringify(jsonObj),
                        useReceivedValue: false,
                        syncDelayMs: parseInt(item.querySelector('.pe-sync-delay')?.value || '0'),
                        execMode: parseInt(item.querySelector('.pe-exec-mode')?.value || '0')
                    });
                    return;
                }
                // 非 Modbus 轮询动作：继续正常采集流程
                const targetPeriphId = item.querySelector('.pe-target-periph')?.value || '';
                const isModbusTarget = ![35, 36, 37, 38, 39, 40].includes(curActType) && targetPeriphId && targetPeriphId.indexOf('modbus:') === 0;
                const actionType = item.querySelector('.pe-action-type')?.value || '0';
                const action = {
                    targetPeriphId: targetPeriphId,
                    actionType: parseInt(actionType, 10) || 0
                };
                const useReceivedValue = item.querySelector('.pe-use-received-value')?.checked === true;
                if (isAudioAction(curActType)) {
                    action.targetPeriphId = '';
                    action.actionValue = item.querySelector('.pe-audio-value')?.value || '';
                } else if (isModbusTarget && actionType === '18') {
                    var dIdx = parseInt(targetPeriphId.substring(7));
                    var ctrl = {d: dIdx};
                    var chSel = item.querySelector('.pe-modbus-channel-select');
                    if (chSel) ctrl.c = parseInt(chSel.value || '0');
                    var actSel = item.querySelector('.pe-modbus-action-select');
                    if (actSel) {
                        ctrl.a = actSel.value || 'on';
                    } else {
                        var paramSel = item.querySelector('.pe-modbus-action-param');
                        if (paramSel) {
                            ctrl.a = 'pid';
                            ctrl.p = paramSel.value || 'P';
                        } else {
                            ctrl.a = 'pwm';
                        }
                    }
                    var valInput = item.querySelector('.pe-modbus-action-value');
                    if (valInput) ctrl.v = parseInt(valInput.value || '0');
                    action.actionType = 18;
                    action.actionValue = JSON.stringify({ctrl: [ctrl]});
                } else if (actionType === '18') {
                    // Modbus轮询采集：仅支持采集任务，控制设备通过 modbus:xxx 目标外设 + ctrlPanel 配置
                    var devSel = item.querySelector('.pe-modbus-device-select');
                    var devVal = devSel ? devSel.value : '';
                    var jsonObj = {};
                    if (devVal.indexOf('sensor-') === 0) {
                        jsonObj.poll = [parseInt(devVal.split('-')[1])];
                    }
                    action.actionValue = JSON.stringify(jsonObj);
                } else if (actionType === '19') {
                    if (typeof this._collectPeriphExecSensorAction === 'function') {
                        this._collectPeriphExecSensorAction(item, action);
                    } else {
                        this._peLazyModuleError = 'periph-exec-sensor';
                        action.actionValue = '';
                    }
                } else if (action.actionType === 27 || action.actionType === 11) {
                    if (typeof this._collectPeriphExecEffectsAction === 'function') {
                        this._collectPeriphExecEffectsAction(item, action);
                    } else {
                        this._peLazyModuleError = 'periph-exec-effects';
                        action.actionValue = '';
                    }
                } else if (action.actionType === 15) {
                    action.actionValue = item.querySelector('.pe-action-value-script')?.value || '';
                } else if (action.actionType === 21) {
                    var eventSelect = item.querySelector('.pe-trigger-event-select');
                    action.actionValue = eventSelect ? (eventSelect.value || '') : '';
                } else if (action.actionType === 33) {
                    var remoteChannel = this._findPeriphExecRemoteChannel(targetPeriphId);
                    action.actionValue = useReceivedValue ? '' :
                        (remoteChannel?.type === 'number'
                            ? (item.querySelector('.pe-action-value')?.value || '')
                            : (item.querySelector('.pe-remote-action-value')?.value || ''));
                } else if (action.actionType === 34) {
                    action.actionValue = '';
                } else if (action.actionType === 35) {
                    action.actionValue = item.querySelector('.pe-rtc-command')?.value || '';
                } else if (action.actionType === 36 || action.actionType === 38) {
                    action.actionValue = '';
                } else if (action.actionType === 39) {
                    if (item.querySelector('.pe-thermostat-sourceRef') && typeof this._collectThermostatConfig === 'function') {
                        action.actionValue = JSON.stringify(this._collectThermostatConfig(item));
                    } else {
                        this._peLazyModuleError = 'periph-exec-sensor';
                        action.actionValue = item._peThermostatData?.actionValue || '';
                    }
                } else if (action.actionType === 37) {
                    action.actionValue = item.querySelector('.pe-rtc-set-source')?.value || '';
                } else if (action.actionType === 40) {
                    if (item.querySelector('.pe-sd-record-sourceRef') && typeof this._collectSdRecorderConfig === 'function') {
                        action.actionValue = JSON.stringify(this._collectSdRecorderConfig(item));
                    } else {
                        this._peLazyModuleError = 'periph-exec-sensor';
                        action.actionValue = item._peSdRecorderData?.actionValue || '';
                    }
                } else {
                    var hasEffectsPanel = !!item.querySelector('.pe-neopixel-preset');
                    if (hasEffectsPanel && typeof this._collectPeriphExecEffectsAction === 'function') {
                        this._collectPeriphExecEffectsAction(item, action);
                    } else {
                        const rawValue = item.querySelector('.pe-action-value')?.value || '';
                        const target = (this._pePeripherals || []).find(p => p.id === action.targetPeriphId);
                        action.actionValue = action.actionType === 29 || (action.actionType === 10 && target && Number(target.type) === 1)
                            ? rawValue : rawValue.trim();
                    }
                }
                action.useReceivedValue = isAudioAction(action.actionType) || [34, 35, 36, 37, 38, 39, 40].includes(action.actionType) ? false : useReceivedValue;
                action.syncDelayMs = parseInt(item.querySelector('.pe-sync-delay')?.value || '0', 10) || 0;
                action.execMode = parseInt(item.querySelector('.pe-exec-mode')?.value || '0', 10) || 0;
                actions.push(action);
            });
            return actions;
        },

        // ============ Save (form validation + API call) ============

        _highlightFieldError(field, msg, errEl) {
            if (!field) return;
            field.style.borderColor = '#e74c3c';
            field.style.boxShadow = '0 0 0 2px rgba(231,76,60,0.2)';
            this.showInlineError(errEl, msg);
            field.addEventListener('change', function _clr() {
                this.style.borderColor = '';
                this.style.boxShadow = '';
                this.removeEventListener('change', _clr);
            }, {once: false});
        },

        _clearAllFieldErrors() {
            document.querySelectorAll('.periph-exec-config-item .pe-field-error').forEach(function(el) {
                el.style.borderColor = '';
                el.style.boxShadow = '';
                el.classList.remove('pe-field-error');
            });
        },

        savePeriphExecRule() {
            if (!this.guardDeveloperModeAction() || this._peSavePending) return;
            if (this._peEditorDataReady !== true) {
                this.showInlineError('periph-exec-error', '配置数据尚未加载成功，请关闭后重试');
                return;
            }
            const errEl = document.getElementById('periph-exec-error');
            this.clearInlineError(errEl);
            const originalId = document.getElementById('periph-exec-original-id').value;
            const isEdit = originalId !== '' && originalId !== 'null' && originalId !== 'undefined';

            const ruleData = {
                name: document.getElementById('periph-exec-name').value.trim(),
                enabled: document.getElementById('periph-exec-enabled').checked,
                reportAfterExec: document.getElementById('periph-exec-report').checked,
                allowPanelControl: document.getElementById('periph-exec-panel-control')?.checked === true,
                recordHistory: document.getElementById('periph-exec-record-history')?.checked === true
            };

            if (!ruleData.name) {
                this.showInlineError(errEl, '请输入规则名称');
                return;
            }

            const triggers = this._collectPeriphExecTriggers();
            if (triggers.length > this._getPeriphExecBlockLimit('trigger')) {
                this.showInlineError(errEl, '每条规则最多' + ' ' + this._getPeriphExecBlockLimit('trigger') + ' ' + '个触发器');
                return;
            }
            ruleData.triggers = triggers;

            const actions = this._collectPeriphExecActions();
            if (actions.length > this._getPeriphExecBlockLimit('action')) {
                this.showInlineError(errEl, '每条规则最多' + ' ' + this._getPeriphExecBlockLimit('action') + ' ' + '个动作');
                return;
            }
            if (this._peLazyModuleError) {
                this.showInlineError(errEl, '配置模块仍在加载，请稍后再保存');
                return;
            }
            if (this._peConfiguredSensorError) {
                this.showInlineError(errEl, this._peConfiguredSensorError);
                return;
            }
            if (this._peSensorExtraJsonError) {
                this.showInlineError(errEl, '传感器高级参数必须是 JSON 对象');
                return;
            }
            ruleData.actions = actions;
            if (actions.some(action => action.actionType === 40)) {
                // Editing otherwise inherits an old, hidden rule-level script.
                ruleData.scriptContent = '';
                let cfg;
                try { cfg = JSON.parse(actions.find(action => action.actionType === 40).actionValue); } catch (_) {}
                const error = this._validateSdRecorderForm(ruleData, cfg);
                if (error) { this.showInlineError(errEl, error); return; }
            }
            if (actions.some(action => action.actionType === 39)) {
                let cfg = {};
                try { cfg = JSON.parse(actions.find(action => action.actionType === 39).actionValue); } catch (_) {}
                const thermostatError = this._validateThermostatForm(ruleData, cfg);
                if (thermostatError) { this.showInlineError(errEl, thermostatError); return; }
            }
            if (actions.some(action => action.actionType === 38 &&
                !(this._pePeripherals || []).some(p => p.id === action.targetPeriphId && p.type === 37))) {
                this.showInlineError(errEl, 'SD 快照动作需要选择已配置的 SD 外设');
                return;
            }
            if (actions.some(action => [35, 36, 37].includes(action.actionType) &&
                ((action.actionType === 35 && !['start', 'stop'].includes(action.actionValue)) ||
                 (action.actionType === 37 && action.actionValue !== 'system-local') ||
                 !(this._pePeripherals || []).some(p => p.id === action.targetPeriphId && p.type === 50)))) {
                this.showInlineError(errEl, 'RTC 动作需要选择 DS1302 外设，并明确选择启停操作或校时来源');
                return;
            }
            if (ruleData.recordHistory && !actions.some(function(action) {
                return action.actionType === 18 || action.actionType === 19 || action.actionType === 34;
            })) {
                this.showInlineError(errEl, '记录历史仅适用于 Modbus 采集、传感器读取或远程读取动作');
                return;
            }
            this._clearAllFieldErrors();

            // Keep browser validation aligned with the persisted firmware
            // contract. Scheduler never applies a hidden runtime-only interval.
            var triggerBlocks = document.getElementById('periph-exec-triggers')?.querySelectorAll('.periph-exec-config-item') || [];
            for (let i = 0; i < triggers.length; i++) {
                var trigger = triggers[i];
                var triggerBlock = triggerBlocks[i];
                if (trigger.triggerType === 4 && (triggerBlock?.eventLoad || !trigger.eventId)) {
                    this._highlightFieldError(triggerBlock?.querySelector('.pe-event'),
                        triggerBlock?.eventLoad ? '事件尚未加载成功，请稍后重试' : '请选择事件', errEl);
                    return;
                }
                /* camera-condition:start */
                if (trigger.triggerType === 4 && trigger.eventId.startsWith('cam:')) {
                    const error = AppState.cameraConditionError(triggerBlock);
                    if (error) {
                        this._highlightFieldError(error[0], error[1], errEl);
                        return;
                    }
                }
                /* camera-condition:end */
                if (trigger.triggerType === 1 && trigger.timerMode === 0 &&
                    (!Number.isInteger(trigger.intervalSec) || trigger.intervalSec < 1 || trigger.intervalSec > 86400)) {
                    this._highlightFieldError(
                        triggerBlock?.querySelector('.pe-interval'),
                        '定时间隔必须为 1 到 86400 秒',
                        errEl);
                    return;
                }
                if (trigger.triggerType === 5 &&
                    (!Number.isInteger(trigger.intervalSec) || trigger.intervalSec < 5 || trigger.intervalSec > 86400)) {
                    this._highlightFieldError(
                        triggerBlock?.querySelector('.pe-poll-interval'),
                        '轮询间隔必须为 5 到 86400 秒',
                        errEl);
                    return;
                }
            }

            // 获取动作块 DOM 引用，用于字段级高亮
            var actionBlocks = document.getElementById('periph-exec-actions')?.querySelectorAll('.periph-exec-config-item') || [];
            for (let i = 0; i < actions.length; i++) {
                var at = actions[i].actionType;
                var blk = actionBlocks[i];
                if (isAudioAction(at)) {
                    const audioError = this._audioRuleActionError(actions[i], ruleData.allowPanelControl);
                    if (audioError) {
                        this._highlightFieldError(blk?.querySelector('.pe-audio-value') || blk?.querySelector('.pe-action-type'), audioError, errEl);
                        return;
                    }
                    continue;
                }
                if (at === 7 || at === 9 || at === 20) {
                    this._highlightFieldError(blk?.querySelector('.pe-action-type'), '当前编辑器不支持此动作，请删除或替换后保存', errEl);
                    return;
                }
                const pcaError = this._pca9685CommandError(actions[i]);
                if (pcaError) {
                    this._highlightFieldError(blk?.querySelector('.pe-pca-command') || blk?.querySelector('.pe-action-value'), pcaError, errEl);
                    return;
                }
                if (blk?.querySelector('.pe-action-type')?.selectedOptions[0]?.dataset.ioUnsupported) {
                    this._highlightFieldError(blk.querySelector('.pe-action-type'), '该 IO 扩展通道不支持此动作，请选择兼容的数字 IO 操作', errEl);
                    return;
                }
                if (at === 19) {
                    var sv = {};
                    try { sv = JSON.parse(actions[i].actionValue); } catch(e) {}
                    if (!sv.periphId) {
                        this._highlightFieldError(blk?.querySelector('.pe-target-periph'), '请选择传感器外设', errEl);
                        return;
                    }
                } else if (at === 15) {
                    var scriptValue = actions[i].actionValue || '';
                    if (!scriptValue.trim()) {
                        this._highlightFieldError(blk?.querySelector('.pe-action-value-script'), '脚本内容不能为空', errEl);
                        return;
                    }
                    if (scriptValue.length > 1024) {
                        this.showInlineError(errEl, '脚本超过最大长度限制(1024字节)');
                        return;
                    }
                } else if (at === 27) {
                    var oledValue = actions[i].actionValue || '';
                    if (!oledValue.trim()) {
                        this._highlightFieldError(blk?.querySelector('.pe-action-value-oled'), 'OLED 显示内容不能为空', errEl);
                        return;
                    }
                } else if (at === 24 || at === 25) {
                    var dispValue = actions[i].actionValue || '';
                    if (!dispValue.trim()) {
                        this._highlightFieldError(blk?.querySelector('.pe-action-value'), at === 24 ? '显示数字的值不能为空' : '显示文本的内容不能为空', errEl);
                        return;
                    }
                } else if (at === 16 || at === 17) {
                    if (!(actions[i].targetPeriphId || '').startsWith('modbus:')) {
                        this._highlightFieldError(blk?.querySelector('.pe-target-periph'), '请选择 Modbus 子设备', errEl);
                        return;
                    }
                    if (actions[i].useReceivedValue) {
                        var template = String(actions[i].actionValue || '');
                        var validTemplate = at === 17 && (template === '' || template === '$value' || /^(?:0|[1-9]\d{0,4}):\$value$/.test(template) && Number(template.split(':')[0]) <= 65535);
                        if (!validTemplate) {
                            this._highlightFieldError(blk?.querySelector('.pe-action-value'), at === 17 ? 'FC06 接收值模板仅支持空、$value 或 地址:$value' : 'FC05 不支持面板数值输入', errEl);
                            return;
                        }
                    } else {
                        var writeParts = String(actions[i].actionValue || '').split(':');
                        var validWrite = writeParts.length <= 2 && writeParts.every(function(part) {
                            return /^\d+$/.test(part) && Number(part) <= 65535;
                        });
                        if (at === 16 && Number(writeParts[writeParts.length - 1]) > 1) validWrite = false;
                        if (!validWrite) {
                            this._highlightFieldError(blk?.querySelector('.pe-action-value'),
                                at === 17 ? '请输入十进制 地址:数值，范围 0-65535' : '请输入十进制 通道偏移:状态，状态为 0 或 1', errEl);
                            return;
                        }
                    }
                } else if (at === 18) {
                    // Modbus 轮询: 检查采集任务是否配置有效
                    var pollPeriph = actions[i].targetPeriphId || '';
                    if (!pollPeriph) {
                        this._highlightFieldError(blk?.querySelector('.pe-poll-task-select'), 'Modbus 轮询需选择至少一个采集任务', errEl);
                        return;
                    }
                } else if (at === 33) {
                    this._highlightFieldError(blk?.querySelector('.pe-action-type'), '远程通道已停用，请删除或替换此动作后保存', errEl);
                    return;
                } else if (at === 34) {
                    var weatherSource = (this._peWeatherSources || []).find(function(item) {
                        return String(item.id) === String(actions[i].targetPeriphId);
                    });
                    if (!weatherSource) {
                        this._highlightFieldError(blk?.querySelector('.pe-target-periph'), '请选择已启用的天气来源', errEl);
                        return;
                    }
                }
                // 通用：非系统/规则控制动作必须有目标外设
                var needsTarget = !(at >= 6 && at <= 9) && at !== 15 && at !== 18 && at !== 21 && at !== 22 && at !== 23;
                if (needsTarget && !actions[i].targetPeriphId) {
                    this._highlightFieldError(blk?.querySelector('.pe-target-periph'), '请选择执行外设', errEl);
                    return;
                }
            }

            if (isEdit) ruleData.id = originalId;
            /* camera-condition:start */
            const draft = !isEdit && this.cameraDraft;
            if (draft) {
                if (ruleData.enabled || ruleData.reportAfterExec || ruleData.allowPanelControl || ruleData.recordHistory ||
                    ruleData.name !== draft.name || triggers.length !== 1 || triggers[0].triggerType !== 4 ||
                    triggers[0].eventId !== draft.eventId || triggers[0].compareValue || actions.length !== 1 ||
                    actions[0].actionType !== 21 || actions[0].targetPeriphId !== draft.targetPeriphId ||
                    actions[0].useReceivedValue || actions[0].actionValue || actions[0].syncDelayMs || actions[0].execMode) {
                    this.showInlineError(errEl, '请原样保存禁用草稿。自定义联动请另建规则。');
                    return;
                }
                ruleData.id = 'exec_camera_' + draft.eventId.split(':').pop();
            }
            /* camera-condition:end */
            const url = isEdit ? '/api/periph-exec/update' : '/api/periph-exec';
            const seq = this._peEditLoadSeq;
            const generation = this._getPeriphExecPageGeneration();
            const active = () => this._isPeriphExecEditLoadActive(seq, generation);
            const formFingerprint = this._periphExecFormFingerprint();
            const unchanged = () => {
                if (!active()) return false;
                /* camera-condition:start */
                if (draft && (draft !== this.cameraDraft || !this.guardDeveloperModeAction())) return false;
                /* camera-condition:end */
                if (formFingerprint === null || formFingerprint !== this._periphExecFormFingerprint()) {
                    this._pePreflightReview = null;
                    document.getElementById('periph-exec-preflight')?.remove();
                    throw new Error('检查期间配置已变化，请再次保存以重新检查');
                }
                return true;
            };
            const button = document.getElementById('save-periph-exec-btn');
            this._peSavePending = true;
            if (button) button.disabled = true;
            return this._preflightPeriphExecSave(ruleData, isEdit, seq, generation, unchanged)
                .then(allowed => allowed && unchanged() ? apiPostJson(url, ruleData) : null)
                /* camera-condition:start */
                .then(async res => {
                    if (draft && res?.success && active()) await this.verifyCameraDraft(ruleData, active);
                    return res;
                })
                /* camera-condition:end */
                .then(res => {
                    if (!res) return;
                    if (!active()) {
                        if (res && res.success && this._invalidatePeriphExecRuntimeCaches) this._invalidatePeriphExecRuntimeCaches();
                        return;
                    }
                    if (res && res.success) {
                        if (typeof this._invalidatePeriphExecRuntimeCaches === 'function') {
                            this._invalidatePeriphExecRuntimeCaches();
                        }
                        Notification.success(isEdit ? '规则更新成功' : '规则添加成功', '外设执行');
                        this.closePeriphExecModal();
                        if (this.currentPage === 'periph-exec') this.loadPeriphExecPage();
                    } else {
                        this.showInlineError(errEl, res?.error || '保存失败');
                    }
                })
                .catch(err => {
                    if (!active()) return;
                    console.error('Save periph exec rule failed:', err);
                    if (err?.data?.error || err?.data?.message) {
                        this.showInlineError(errEl, err.data.error || err.data.message);
                        return;
                    }
                    const isNetworkError = err && (
                        err.name === 'TypeError' ||
                        (err.message && (
                            err.message.includes('Failed to fetch') ||
                            err.message.includes('fetch') ||
                            err.message.includes('network')
                        ))
                    );
                    this.showInlineError(errEl, isNetworkError ? '设备离线或不可达，请检查网络连接' : (err?.message || '保存失败'));
                }).finally(() => {
                    this._peSavePending = false;
                    const currentButton = document.getElementById('save-periph-exec-btn');
                    if (currentButton) currentButton.disabled = this._peEditorDataReady !== true;
                });
        }

    });
})();
