/**
 * protocol/mqtt-config.js — MQTT 主题配置管理 + 连接测试/状态/断开/NTP
 */
(function() {
    Object.assign(AppState, {

        // ============ MQTT 发布主题配置 ============

        _mqttTopicTypeOptions(selected) {
            return ['数据上报', '数据下发', '设备信息', '实时监测', '设备事件', 'OTA升级', 'OTA二进制', 'NTP时间同步']
                .map((label, value) => `<option value="${value}" ${Number(selected) === value ? 'selected' : ''}>${label}</option>`)
                .join('');
        },

        _loadMqttPublishTopics(topics) {
            const container = document.getElementById('mqtt-publish-topics');
            if (!container) return;
            this._bindMqttBinaryOtaTopicGuard(container);
            container.innerHTML = '';
            if (!topics || topics.length === 0) {
                topics = [{ topic: '', qos: 0, retain: false, enabled: true, autoPrefix: false, topicType: 0 }];
            }
            topics.forEach((topic, index) => {
                this._createMqttPublishTopicElement(topic, index);
            });
        },

        _buildMqttTopicItemHtml(index, topicData, options) {
            const topicType = topicData.topicType ?? options.defaultTopicType;
            const qos = topicData.qos ?? 0;
            const toggleHtml = options.toggles.map((toggle) => {
                const checked = toggle.checked ? ' checked' : '';
                const disabled = toggle.disabled ? ' disabled title="OTA二进制暂不支持"' : '';
                return '<label class="fb-checkbox">' +
                    '<input type="checkbox" class="' + toggle.inputClass + '"' + checked + disabled + '> ' + toggle.label +
                    '</label>';
            }).join('');

            return `
                <span class="${options.indexClass}">${index + 1}</span>
                <button type="button" class="mqtt-topic-delete">删除</button>
                <div class="config-form-grid">
                    <div class="fb-form-group">
                        <label>${options.topicLabel}</label>
                        <input type="text" class="${options.topicInputClass}" value="${topicData.topic || ''}" placeholder="/topic/path">
                    </div>
                    <div class="fb-form-group">
                        <label>${options.topicTypeLabel}</label>
                        <select class="${options.topicTypeInputClass}">
                            ${this._mqttTopicTypeOptions(topicType)}
                        </select>
                    </div>
                    <div class="fb-form-group">
                        <label>${options.qosLabel}</label>
                        <select class="${options.qosInputClass}">
                            ${this._renderMqttQosOptions(qos, options.defaultTopicType === 0)}
                        </select>
                    </div>
                    <div class="fb-form-group mqtt-topic-toggle-row">
                        ${toggleHtml}
                    </div>
                </div>
            `;
        },

        _createMqttTopicElement(containerId, topicData, index, options) {
            const container = document.getElementById(containerId);
            if (!container) return;
            const div = document.createElement('div');
            div.className = options.itemClass;
            div.dataset.index = index;
            div.innerHTML = this._buildMqttTopicItemHtml(index, topicData, options);
            container.appendChild(div);
            this._syncMqttBinaryOtaTopicState(div, options);
        },

        _bindMqttBinaryOtaTopicGuard(container) {
            if (!container || container._mqttBinaryOtaGuardBound) return;
            container.addEventListener('change', (event) => {
                const target = event.target;
                if (!target || (!target.classList.contains('mqtt-topic-type-input') &&
                    !target.classList.contains('mqtt-sub-topic-type-input'))) return;
                const item = target.closest('.mqtt-topic-item');
                if (!item) return;
                const options = target.classList.contains('mqtt-sub-topic-type-input')
                    ? this._getMqttSubscribeTopicOptions({})
                    : this._getMqttPublishTopicOptions({});
                const topicType = Number(target.value);
                if (topicType === 5 || topicType === 6) {
                    const topicInput = item.querySelector('.' + options.topicInputClass);
                    const autoPrefixInput = item.querySelector('.' + options.autoPrefixInputClass);
                    if (topicInput) topicInput.value = topicType === 6
                        ? options.fastBeeBinaryOtaTopic : options.fastBeeOtaTopic;
                    if (autoPrefixInput) autoPrefixInput.checked = topicType === 6;
                }
                this._syncMqttBinaryOtaTopicState(item, options);
            });
            container._mqttBinaryOtaGuardBound = true;
        },

        _syncMqttBinaryOtaTopicState(item, options) {
            const enabledInput = item?.querySelector('.' + options.enabledInputClass);
            if (!enabledInput) return;
            enabledInput.disabled = false;
            enabledInput.title = '';
        },

        _reindexMqttTopicItems(container) {
            const remainingItems = container.querySelectorAll('.mqtt-topic-item');
            remainingItems.forEach((item, idx) => {
                item.dataset.index = idx;
                const indexSpan = item.querySelector('.mqtt-topic-index');
                if (indexSpan) indexSpan.textContent = idx + 1;
            });
            return remainingItems.length;
        },

        _collectMqttTopics(containerId, options) {
            const container = document.getElementById(containerId);
            if (!container) return [];
            const topics = [];
            const items = container.querySelectorAll('.mqtt-topic-item');
            items.forEach((item) => {
                const topicInput = item.querySelector('.' + options.topicInputClass);
                const qosInput = item.querySelector('.' + options.qosInputClass);
                const enabledInput = item.querySelector('.' + options.enabledInputClass);
                const autoPrefixInput = item.querySelector('.' + options.autoPrefixInputClass);
                const topicTypeInput = item.querySelector('.' + options.topicTypeInputClass);
                if (!topicInput) return;
                const topic = {
                    topic: topicInput.value || '',
                    qos: parseInt(qosInput?.value || '0'),
                    enabled: enabledInput?.checked !== false,
                    autoPrefix: autoPrefixInput?.checked || false,
                    topicType: parseInt(topicTypeInput?.value || String(options.defaultTopicType))
                };
                if (options.retainInputClass) {
                    topic.retain = item.querySelector('.' + options.retainInputClass)?.checked || false;
                }
                topics.push(topic);
            });
            return topics;
        },

        _getMqttPublishTopicOptions(topicData) {
            return {
                itemClass: 'mqtt-topic-item',
                indexClass: 'mqtt-topic-index',
                topicLabel: '发布主题',
                topicInputClass: 'mqtt-topic-input',
                topicTypeLabel: '主题类型',
                topicTypeInputClass: 'mqtt-topic-type-input',
                qosLabel: '发布QoS',
                qosInputClass: 'mqtt-qos-input',
                enabledInputClass: 'mqtt-enabled-input',
                autoPrefixInputClass: 'mqtt-autoprefix-input',
                retainInputClass: 'mqtt-retain-input',
                defaultTopicType: 0,
                fastBeeOtaTopic: '/{deviceNum}/http/upgrade/reply',
                fastBeeBinaryOtaTopic: '/{deviceNum}/fetch/upgrade/reply',
                toggles: [
                    { inputClass: 'mqtt-retain-input', checked: topicData.retain === true, label: '保留消息' },
                    { inputClass: 'mqtt-enabled-input', checked: topicData.enabled !== false, disabled: false, label: '启用' },
                    { inputClass: 'mqtt-autoprefix-input', checked: topicData.autoPrefix === true, label: '自动前缀' }
                ]
            };
        },

        _getMqttSubscribeTopicOptions(topicData) {
            return {
                itemClass: 'mqtt-topic-item mqtt-topic-item-sub',
                indexClass: 'mqtt-topic-index mqtt-topic-index-sub',
                topicLabel: '订阅主题',
                topicInputClass: 'mqtt-sub-topic-input',
                topicTypeLabel: '主题类型',
                topicTypeInputClass: 'mqtt-sub-topic-type-input',
                qosLabel: '订阅QoS',
                qosInputClass: 'mqtt-sub-qos-input',
                enabledInputClass: 'mqtt-sub-enabled-input',
                autoPrefixInputClass: 'mqtt-sub-autoprefix-input',
                defaultTopicType: 1,
                fastBeeOtaTopic: '/{deviceNum}/http/upgrade/set',
                fastBeeBinaryOtaTopic: '/{deviceNum}/fetch/upgrade/set',
                toggles: [
                    { inputClass: 'mqtt-sub-enabled-input', checked: topicData.enabled !== false, disabled: false, label: '启用' },
                    { inputClass: 'mqtt-sub-autoprefix-input', checked: topicData.autoPrefix === true, label: '自动前缀' }
                ]
            };
        },

        _createMqttPublishTopicElement(topicData, index) {
            this._createMqttTopicElement('mqtt-publish-topics', topicData, index, this._getMqttPublishTopicOptions(topicData));
        },

        addMqttPublishTopic() {
            const container = document.getElementById('mqtt-publish-topics');
            if (!container) return;
            const index = container.children.length;
            this._createMqttPublishTopicElement({ topic: '', qos: 0, retain: false, enabled: true, autoPrefix: false, topicType: 0 }, index);
        },

        deleteMqttPublishTopic(index) {
            const container = document.getElementById('mqtt-publish-topics');
            if (!container) return;
            const items = container.querySelectorAll('.mqtt-topic-item');
            if (items[index]) { items[index].remove(); }
            if (this._reindexMqttTopicItems(container) === 0) {
                this._createMqttPublishTopicElement({ topic: '', qos: 0, retain: false, enabled: true, autoPrefix: false, topicType: 0 }, 0);
            }
        },

        _collectMqttPublishTopics() {
            return this._collectMqttTopics('mqtt-publish-topics', this._getMqttPublishTopicOptions({}));
        },

        // ========== MQTT 订阅主题配置管理 ==========

        _loadMqttSubscribeTopics(topics) {
            const container = document.getElementById('mqtt-subscribe-topics');
            if (!container) return;
            this._bindMqttBinaryOtaTopicGuard(container);
            container.innerHTML = '';
            if (!topics || topics.length === 0) {
                topics = [{ topic: '', qos: 0, enabled: true, autoPrefix: false, topicType: 1 }];
            }
            topics.forEach((topic, index) => {
                this._createMqttSubscribeTopicElement(topic, index);
            });
        },

        _createMqttSubscribeTopicElement(topicData, index) {
            this._createMqttTopicElement('mqtt-subscribe-topics', topicData, index, this._getMqttSubscribeTopicOptions(topicData));
        },

        addMqttSubscribeTopic() {
            const container = document.getElementById('mqtt-subscribe-topics');
            if (!container) return;
            const index = container.children.length;
            this._createMqttSubscribeTopicElement({ topic: '', qos: 0, enabled: true, autoPrefix: false, topicType: 1 }, index);
        },

        deleteMqttSubscribeTopic(index) {
            const container = document.getElementById('mqtt-subscribe-topics');
            if (!container) return;
            const items = container.querySelectorAll('.mqtt-topic-item');
            if (items[index]) { items[index].remove(); }
            if (this._reindexMqttTopicItems(container) === 0) {
                this._createMqttSubscribeTopicElement({ topic: '', qos: 0, enabled: true, autoPrefix: false, topicType: 1 }, 0);
            }
        },

        _collectMqttSubscribeTopics() {
            return this._collectMqttTopics('mqtt-subscribe-topics', this._getMqttSubscribeTopicOptions({}));
        },

        // ========== MQTT 刷新状态 ==========

        refreshMqttStatus() {
            const enabledCheckbox = document.getElementById('mqtt-enabled');
            this._setMqttStatusLoading();
            if (enabledCheckbox && !enabledCheckbox.checked) {
                this._stopMqttStatusPolling();
                this._beginMqttRefresh();
                this._loadMqttStatus();
                return;
            }
            this._startMqttStatusPolling({ initialDelayMs: 1500 });
            this._beginMqttRefresh();
            this._loadMqttStatus();
        },

        _beginMqttRefresh(saved) {
            const btn = !saved && document.querySelector('#mqtt-form [data-action="refreshMqttStatus"]');
            if (btn) { btn.disabled = true; btn.textContent = '刷新中...'; }
            this._mqttFeedback = { btn, saved };
            const el = document.getElementById('mqtt-test-result');
            if (el) {
                el.textContent = saved || '正在刷新状态...';
                el.style.color = '#909399';
            }
        },

        // 保存确认与运行状态独立，保护信息由本次读取更新，不使用延时猜测。
        _finishMqttRefresh(state) {
            const op = this._mqttFeedback;
            if (!op || (state && op.ntp)) return;
            clearTimeout(op.timer);
            if (op.btn) { op.btn.disabled = false; op.btn.textContent = op.ntp ? 'MQTT时间同步' : '刷新状态'; }
            this._mqttFeedback = null;
            const el = document.getElementById('mqtt-test-result');
            if (!el) return;
            el.textContent = !state ? '' : (state.protection || state.unknown || state.cancelled || state.blocked)
                ? state.reason : op.saved ? '配置已保存' : '状态已刷新';
            el.style.color = state?.online ? '#67c23a' : state?.protection ? '#e6a23c' : '#909399';
        },

        async mqttNtpSync() {
            const btn = document.querySelector('#mqtt-form .mqtt-ntp-sync-btn');
            const resultEl = document.getElementById('mqtt-test-result');
            this._finishMqttRefresh();
            const op = this._mqttFeedback = { btn, ntp: true };
            if (btn) { btn.disabled = true; btn.textContent = '同步中...'; }
            if (resultEl) resultEl.textContent = '';
            let res;
            try {
                res = await apiPost('/api/mqtt/ntp-sync', {});
            } catch (err) {
                if (err?._pageAborted) return;
            } finally {
                if (op === this._mqttFeedback && btn) { btn.disabled = false; btn.textContent = 'MQTT时间同步'; }
            }
            if (op !== this._mqttFeedback) return;
            const message = res?.success ? 'MQTT时间同步请求已发送' : res?.error || 'MQTT时间同步失败';
            if (res?.success) Notification.success(message, 'MQTT');
            else Notification.error(message, 'MQTT');
            if (resultEl) {
                resultEl.textContent = message;
                resultEl.style.color = res?.success ? '#67c23a' : '#f56c6c';
            }
            op.timer = setTimeout(() => {
                if (op === this._mqttFeedback) this._finishMqttRefresh();
            }, 3000);
        },

        _mqttErrorCodeToText(code) {
            const map = {
                '-5': 'MQTTS 功能未启用（请到功能配置页启用）',
                '-11': 'MQTT_CLIENT_INIT_FAILED（可能是内存不足或配置无效）',
                '-12': 'MQTT 配置未加载或格式无效，请检查网络配置',
                '-13': '设备内存紧张，MQTT 已自动禁用，请恢复内存后重新启用',
                '-14': '设备内存紧张，MQTT 已暂时停止，内存恢复后将自动重连',
                '-4': '连接 MQTT Broker 超时，请检查地址和端口',
                '-3': 'MQTT 连接已断开，设备正在重连',
                '-2': '无法连接 MQTT Broker，请检查 DNS、网络和端口',
                '-1': 'MQTT 客户端当前未连接',
                '1': 'Broker 拒绝：协议版本不支持',
                '2': 'Broker 拒绝：客户端 ID 无效或重复',
                '3': 'Broker 当前不可用，请稍后重试',
                '4': 'Broker 拒绝：用户名或密码错误',
                '5': 'Broker 拒绝：客户端未授权'
            };
            return map[String(code)] || ('Error ' + code);
        },

        _setMqttStatusReason(reason) {
            const el = document.getElementById('mqtt-status-reason');
            if (!el) return;
            if (el.classList) el.classList.remove('fb-skeleton-text');
            if (el.removeAttribute) el.removeAttribute('aria-label');
            const text = reason === undefined || reason === null || String(reason).trim() === ''
                ? '--' : String(reason);
            el.textContent = text;
            el.title = text === '--' ? '' : text;
        },

        _setMqttPendingStatus(reason) {
            const text = reason || 'MQTT 实例切换中，运行状态暂未确认';
            this._setMqttStatusReason(text);
            const badge = document.getElementById('mqtt-status-badge');
            if (badge) {
                badge.className = 'mqtt-status-badge mqtt-status-detecting';
                badge.textContent = '状态未确认';
                badge.title = text;
            }
            this._mqttConnectingStartTime = 0;
        },

        _setMqttFailureStatus(reason, badgeText) {
            const text = reason === undefined || reason === null || String(reason).trim() === ''
                ? 'MQTT 重连失败，请稍后重试' : String(reason);
            this._setMqttStatusReason(text);
            const badge = document.getElementById('mqtt-status-badge');
            if (badge) {
                badge.className = 'mqtt-status-badge mqtt-status-offline';
                badge.textContent = badgeText || '连接失败';
                badge.title = text;
            }
            ['mqtt-status-server', 'mqtt-status-clientid', 'mqtt-status-reconnects'].forEach(function(id) {
                const el = document.getElementById(id);
                if (!el) return;
                if (el.classList) el.classList.remove('fb-skeleton-text');
                if (el.removeAttribute) el.removeAttribute('aria-label');
                if (!el.textContent) el.textContent = id === 'mqtt-status-reconnects' ? '0' : '--';
            });
        },

        _setMqttStatusLoading() {
            const badge = document.getElementById('mqtt-status-badge');
            if (badge) {
                badge.className = 'mqtt-status-badge mqtt-status-detecting';
                badge.textContent = '检测中';
                badge.removeAttribute('title');
            }
            ['mqtt-status-server', 'mqtt-status-clientid', 'mqtt-status-reconnects', 'mqtt-status-reason'].forEach(function(id) {
                const el = document.getElementById(id);
                if (!el) return;
                el.textContent = '';
                if (el.classList) el.classList.add('fb-skeleton-text');
                if (el.setAttribute) el.setAttribute('aria-label', '检测中');
                if (el.removeAttribute) el.removeAttribute('title');
            });
        },

        _getMqttStatusFailureReason(data) {
            const sources = [];
            const addSource = (value, depth) => {
                if (!value || typeof value !== 'object' || depth > 2 || sources.indexOf(value) !== -1) return;
                sources.push(value);
                // HTTP failures from request-governor are shaped as
                // {status, data: {message/error/...}}; API envelopes may nest
                // an error object one level further. Keep the traversal bounded.
                addSource(value.data, depth + 1);
                addSource(value.error, depth + 1);
            };
            addSource(data, 0);
            if (sources.some(source => source.reconnectStopPending === true))
                return '重连取消已请求，等待后台任务退出；原连接资源暂时保留';
            if (sources.some(source => source.reconnectCancellationRequested === true))
                return '重连已取消；需要时请手动重新连接';

            const findText = (fields) => {
                for (let i = 0; i < sources.length; i++) {
                    const source = sources[i];
                    for (let j = 0; j < fields.length; j++) {
                        const value = source[fields[j]];
                        if (typeof value === 'string' && value.trim() !== '') return value;
                    }
                }
                return '';
            };
            const httpStatus = data && Number(data.status);
            // Prefer structured backend diagnostics even when an Error wrapper
            // also carries a generic top-level message.
            const structured = findText(['statusReason', 'lastErrorMessage', 'errorMessage']);
            if (structured) return structured;

            // Fetch and AbortController errors otherwise leak browser-specific
            // English strings ("Failed to fetch", "signal is aborted...")
            // into the device UI.  Keep page-navigation aborts silent in the
            // caller, but make genuine timeout/network failures actionable.
            const errorName = data && String(data.name || '');
            const errorText = data && typeof data.message === 'string' ? data.message : '';
            if (errorName === 'AbortError' && data && data._requestTimeout) {
                return '状态接口请求超时，请检查设备响应或稍后重试';
            }
            if (errorName === 'TypeError' || /failed to fetch|networkerror|connection reset|网络错误|网络连接/i.test(errorText)) {
                return '无法连接设备，请检查网络连接';
            }

            // The firmware deliberately keeps the 401/503 response body small
            // (`error: "Unauthorized"`, or a short memory-guard message).  Do
            // not expose those implementation strings directly in the MQTT
            // panel; turn them into an actionable explanation instead.
            if (httpStatus === 401) return '登录已过期，请重新登录';
            if (httpStatus === 403) return '请求被拒绝，请检查当前用户权限';
            if (httpStatus === 503) {
                const httpText = findText(['message', 'error', 'reason']).toLowerCase();
                if (/low\s+memory|critical\s+memory|memory\s+pressure|insufficient\s+memory|内存紧张|内存压力|低内存|资源紧张/.test(httpText)) {
                    return '设备当前内存紧张，已暂时拒绝此操作，请稍后重试';
                }
            }
            const explicitError = findText(['error']);
            if (explicitError) return explicitError;
            const message = findText(['message', 'reason']);
            if (message) return message;
            for (let i = 0; i < sources.length; i++) {
                const source = sources[i];
                const code = source.lastErrorCode ?? source.lastError;
                if (code != null && Number(code) !== 0) return this._mqttErrorCodeToText(code);
            }
            if (httpStatus === 503) return '服务暂时不可用，请稍后重试';
            // Preserve an otherwise useful HTTP diagnostic when the server did
            // not provide a body, while leaving ordinary status payloads quiet.
            if (httpStatus >= 400) return 'HTTP ' + httpStatus;
            return '';
        },

        _clearMqttDeferredTestTimer() {
            if (this._mqttDeferredTestTimer) {
                clearTimeout(this._mqttDeferredTestTimer);
                this._mqttDeferredTestTimer = null;
            }
        },

        _getMqttDeferredPollIntervalMs() {
            if (typeof apiGetPressureAwareInterval === 'function') {
                return apiGetPressureAwareInterval('mqttDeferred', 2000);
            }
            return 2000;
        },

        _scheduleMqttDeferredStatusPoll(pollCount, btn, resultEl) {
            // 只观察已发起的测试。新操作使原有轮询及其在途结果一起失效。
            this._stopMqttStatusPolling();
            const test = this._mqttTest = {};
            if (resultEl) resultEl.textContent = '';
            const schedule = () => {
                this._mqttDeferredTestTimer = setTimeout(async () => {
                    if (this._mqttTest !== test) return;
                    this._mqttDeferredTestTimer = null;
                    const state = await this._loadMqttStatus();
                    if (this._mqttTest !== test || !state) return;
                    const success = state.tested || state.online;
                    let message = state.tested ? '测试连接成功！' : state.online ? '业务已连接' : '';
                    if (!success) {
                        if (state.blocked || state.protection || state.cancelled || state.denied) {
                            message = state.reason;
                        } else if (++pollCount < 15) {
                            schedule();
                            return;
                        } else {
                            message = '异步连接超时，请检查配置或查看日志';
                        }
                    }
                    this._mqttTest = null;
                    if (resultEl) {
                        resultEl.textContent = message;
                        resultEl.style.color = success ? '#67c23a' : '#f56c6c';
                    }
                    if (btn) {
                        btn.classList.remove('mqtt-test-success', 'mqtt-test-fail');
                        btn.classList.add(success ? 'mqtt-test-success' : 'mqtt-test-fail');
                    }
                }, this._getMqttDeferredPollIntervalMs());
            };
            schedule();
        },

        _startMqttStatusPolling(options) {
            options = options || {};
            this._stopMqttStatusPolling();
            this._mqttLitePollStopped = false;
            var self = this;

            // 纯 REST 轮询模式：不再创建 SSE 持久连接
            // SSE 会永久占用 1 个 TCP 槽位，在 ESP32 classic（MAX_CONNECTIONS=6）上
            // 导致其他页面请求无法建立连接。MQTT 状态变化不频繁，5s 轮询即可。
            var delayMs = options.initialDelayMs || 1500;
            this._mqttStatusTimer = setTimeout(function() {
                self._mqttStatusTimer = null;
                self._loadMqttStatus();
                // 定期轮询备份，确保状态更新
                self._mqttPollInterval = setInterval(function() {
                    self._loadMqttStatus();
                }, 5000);
            }, delayMs);
        },

        _stopMqttStatusPolling() {
            // Timer cancellation cannot stop an already received Promise from
            // resolving. Advance the generation so stale callbacks cannot
            // overwrite a newly mounted page or a newer manual refresh.
            this._mqttStatusRequestSeq = (this._mqttStatusRequestSeq || 0) + 1;
            this._mqttStatusRequest = null;
            this._mqttStatus = null;
            this._mqttTest = null;
            this._mqttSave = null;
            this._mqttLoad = null;
            this._mqttConnectingStartTime = 0;
            this._finishMqttRefresh();
            // 清理 lite 路径的递归轮询定时器
            this._mqttLitePollStopped = true;
            if (this._mqttLitePollTimer) {
                clearTimeout(this._mqttLitePollTimer);
                this._mqttLitePollTimer = null;
            }
            this._clearMqttDeferredTestTimer();
            if (this._mqttStatusTimer) {
                clearTimeout(this._mqttStatusTimer);
                this._mqttStatusTimer = null;
            }
            if (this._mqttPollInterval) {
                clearInterval(this._mqttPollInterval);
                this._mqttPollInterval = null;
            }
            if (this._mqttRetryTimer) {
                clearTimeout(this._mqttRetryTimer);
                this._mqttRetryTimer = null;
            }
            // 清理自动重连轮询定时器
            if (this._mqttAutoReconnPollTimer) {
                clearTimeout(this._mqttAutoReconnPollTimer);
                this._mqttAutoReconnPollTimer = null;
            }
        },

        _loadMqttStatus() {
            if (this._mqttStatusRequest) return this._mqttStatusRequest;
            const self = this;
            self._mqttApiFailCount = self._mqttApiFailCount || 0;
            clearTimeout(self._mqttRetryTimer);
            self._mqttRetryTimer = null;
            const requestSeq = self._mqttStatusRequestSeq = (self._mqttStatusRequestSeq || 0) + 1;
            // 同页切换操作后，Governor 仍可能按 URL 合并旧请求。
            // 只等上一笔实际读取释放，期间已取消的轮次不再发请求。
            const read = () => {
                if (requestSeq !== self._mqttStatusRequestSeq) return;
                return self._mqttStatusRead = apiGetSilent('/api/mqtt/status')
                    .finally(() => { self._mqttStatusRead = null; });
            };
            self._mqttStatusRequest = (self._mqttStatusRead ? self._mqttStatusRead.then(read, read) : read())
                .then(function(res) {
                    if (requestSeq !== self._mqttStatusRequestSeq) return;
                    if (!res?.success || !res.data || typeof res.data !== 'object') {
                        return self._handleMqttApiFail(res);
                    }
                    self._mqttApiFailCount = 0;
                    return self._updateMqttStatusUI(res.data);
                }, function(err) {
                    if (requestSeq !== self._mqttStatusRequestSeq || err?._pageAborted ||
                        (typeof window.isPageAbortError === 'function' && window.isPageAbortError(err))) return;
                    return self._handleMqttApiFail(err);
                }).finally(function() {
                    if (requestSeq === self._mqttStatusRequestSeq) self._mqttStatusRequest = null;
                });
            return self._mqttStatusRequest;
        },

        _handleMqttApiFail(err) {
            const status = Number(err?.status);
            const reason = this._getMqttStatusFailureReason(err) || '状态接口不可用，请检查设备连接';
            const denied = status === 401 || status === 403;
            const state = this._mqttStatus = { unknown: true, denied, reason };
            this._updateMqttReportQueueUI(null);
            this._mqttConnectingStartTime = 0;
            this._mqttApiFailCount++;
            if (err?._handled || denied || status === 503) {
                this._setMqttFailureStatus(reason, status === 401 ? '登录已过期'
                    : status === 403 ? '访问受限' : '状态不可用');
            } else if (this._mqttApiFailCount < 2 && !this._mqttTest) {
                // 清除已有在线状态。一次性读取不另启重试。
                if (this._mqttLitePollStopped && (this._mqttFeedback || !document.getElementById('mqtt-enabled')?.checked)) {
                    this._setMqttPendingStatus(reason);
                }
                else this._setMqttStatusLoading();
                if (!this._mqttLitePollStopped) {
                    this._mqttRetryTimer = setTimeout(() => {
                        this._mqttRetryTimer = null;
                        this._loadMqttStatus();
                    }, 3000);
                }
            } else {
                this._setMqttFailureStatus(reason, '状态获取失败');
            }
            this._finishMqttRefresh(state);
            return state;
        },

        _formatMqttReportRetirementStatus: function(history) {
            const unknown = '销毁历史未确认';
            const names = {unspecified: '未分类', configuration_disabled: '配置禁用',
                rebuild: '实例重建', network_switch: '网络切换', shutdown: '系统关闭',
                initialization_failed: '初始化失败'};
            const count = value => Number.isInteger(value) && value >= 0 && value <= 4294967295;
            if (!history || history.scope !== 'boot' || history.persisted !== false ||
                history.payloadRetained !== false || typeof history.saturated !== 'boolean' ||
                typeof history.lastLossPendingReport !== 'boolean' ||
                !['instances', 'instancesWithLoss', 'discardedReports', 'unconfirmedInstances',
                    'lastLossRingDepth'].every(key => count(history[key])) ||
                !Object.prototype.hasOwnProperty.call(names, history.lastLossReason) ||
                history.lastLossRingDepth > 8 || !history.byReason ||
                !Object.keys(names).every(key => count(history.byReason[key]))) return unknown;
            const lastDepth = history.lastLossRingDepth + (history.lastLossPendingReport ? 1 : 0);
            const sum = Object.keys(names).reduce((total, key) => total + history.byReason[key], 0);
            if (!history.saturated && (sum !== history.discardedReports ||
                history.instancesWithLoss + history.unconfirmedInstances > history.instances ||
                history.discardedReports < history.instancesWithLoss ||
                history.discardedReports > history.instancesWithLoss * 9 ||
                (history.discardedReports === 0) !== (lastDepth === 0))) return unknown;
            const reasons = Object.keys(names).filter(key => history.byReason[key] > 0)
                .map(key => names[key] + history.byReason[key]).join('，');
            return '本次启动销毁丢弃' + (history.saturated ? '至少' : '') + history.discardedReports +
                (reasons ? '（' + reasons + '）' : '') +
                (lastDepth ? '；最近' + names[history.lastLossReason] + '丢弃' + lastDepth +
                    (history.lastLossPendingReport ? '，含失败保留报告' : '') : '') +
                (history.unconfirmedInstances ? '；另有' + history.unconfirmedInstances + '次销毁数量未确认' : '') +
                '；不保留载荷，重启清零';
        },

        _formatMqttReportQueueStatus: function(queue, connected) {
            const retirement = ' · ' + this._formatMqttReportRetirementStatus(queue && queue.retirement);
            const unknown = '未确认（固件未提供完整队列状态或请求失败）' + retirement;
            if (!queue || queue.available !== true || queue.deliveryVerified !== false) return unknown;
            const fields = ['capacity', 'ringCapacity', 'depth', 'ringDepth', 'pendingAttempts',
                'retryDelayMs', 'accepted', 'publishedLocally', 'evictedOldest', 'rejectedInvalid',
                'rejectedThrottle', 'publishRejected', 'allocationDeferred', 'rejectedTestMode'];
            if (!fields.every(function(key) {
                return Number.isInteger(queue[key]) && queue[key] >= 0 && queue[key] <= 4294967295;
            }) || typeof queue.pendingReport !== 'boolean' || typeof queue.consumerActive !== 'boolean' ||
                queue.capacity !== 9 || queue.ringCapacity !== 8 || queue.ringDepth > queue.ringCapacity ||
                queue.depth !== queue.ringDepth + (queue.pendingReport ? 1 : 0) ||
                queue.retryDelayMs > 1000 || (!queue.pendingReport && queue.pendingAttempts !== 0) ||
                ((!queue.depth || queue.consumerActive) && queue.retryDelayMs !== 0)) return unknown;
            const state = queue.consumerActive ? '处理中' : (!queue.depth ? '空' :
                (connected !== true ? '等待连接' : (queue.retryDelayMs ?
                    '等待至少' + Math.ceil(queue.retryDelayMs / 1000) + '秒' : '等待调度')));
            const configured = Number.isInteger(queue.configuredTopicAccepted) && queue.configuredTopicAccepted >= 0 &&
                queue.configuredTopicAccepted <= queue.accepted
                ? ' · 指定主题累计入队' + queue.configuredTopicAccepted : ' · 指定主题入队数未确认';
            return queue.depth + '/' + queue.capacity + ' · ' + state +
                (queue.pendingReport ? ' · 保留报告尝试' + queue.pendingAttempts + '次' : '') +
                ' · 淘汰' + queue.evictedOldest + '，格式拒绝' + queue.rejectedInvalid +
                '，限流拒绝' + queue.rejectedThrottle + '，发布失败' + queue.publishRejected +
                '，内存推迟' + queue.allocationDeferred + '，测试隔离拒绝' + queue.rejectedTestMode +
                ' · 本地发布' + queue.publishedLocally +
                '（平台收件未验证）' + configured + retirement;
        },

        _updateMqttReportQueueUI: function(data) {
            const element = document.getElementById('mqtt-status-report-queue');
            if (!element) return;
            const text = this._formatMqttReportQueueStatus(data && data.reportQueue, data && data.connected);
            element.textContent = text;
            element.title = text;
            const summary = document.getElementById('mqtt-queue-summary');
            if (summary) summary.textContent = text.split(' · ', 2).join(' · ');
        },

        _updateMqttStatusUI: function(data) {
            const d = data || {};
            const errorCode = d.lastErrorCode ?? d.lastError;
            const cancelled = d.reconnectCancellationRequested === true;
            const unknown = d.stateAvailable === false || d.lifecycleBusy === true ||
                d.lifecyclePending === true || d.reconnectStopPending === true ||
                typeof d.enabled !== 'boolean' || typeof d.connected !== 'boolean';
            const protection = d.disabledByMemory === true || Number(errorCode) === -13 ? -13 :
                d.stoppedByMemory === true || Number(errorCode) === -14 ? -14 : 0;
            const blocked = d.testRestoreBlocked === true;
            const restoring = d.testRestorePending === true;
            const testOnly = d.connectionTestOnly === true;
            const ready = !unknown && !cancelled && !protection && !blocked && !restoring && !testOnly;
            const tested = ready && d.testConnected === true;
            const online = ready && d.enabled && d.connected && !d.stopped && d.initialized !== false;
            const reason = protection ? this._mqttErrorCodeToText(protection)
                : blocked ? '恢复记录已保留；存储失败或配置冲突，尚未确认恢复'
                : this._getMqttStatusFailureReason(d) || (unknown ? 'MQTT 实例切换中，运行状态暂未确认' : '');
            const state = this._mqttStatus = { unknown, protection, blocked, restoring, testOnly,
                cancelled, online, tested, reason, errorCode, autoStarted: d.autoStartStarted === true };
            this._finishMqttRefresh(state);
            this._updateMqttReportQueueUI({ reportQueue: d.reportQueue, connected: online });
            const badge = document.getElementById('mqtt-status-badge');
            const serverEl = document.getElementById('mqtt-status-server');
            const clientEl = document.getElementById('mqtt-status-clientid');
            const reconnEl = document.getElementById('mqtt-status-reconnects');
            const reasonEl = document.getElementById('mqtt-status-reason');
            [serverEl, clientEl, reconnEl, reasonEl].forEach(function(el) {
                if (!el) return;
                if (el.classList) el.classList.remove('fb-skeleton-text');
                if (el.removeAttribute) el.removeAttribute('aria-label');
            });
            this._setMqttStatusReason(reason);
            if (badge) {
                badge.title = '';
                const connecting = d.connecting === true;
                const errorClass = String(d.lastErrorClass || '');
                const hasError = (errorCode !== undefined && errorCode !== null && Number(errorCode) !== 0)
                    || (errorClass && errorClass !== 'none' && errorClass !== 'config')
                    || d.tlsMemoryFailure === true;

                // 自动重连：首次检测到 MQTT 已启用且 autoReconnect 为 true 但未连接时，触发非阻塞 deferred 重连
                // ⚠️ 绝对不能加 !connecting 条件！autoStartStarted/connecting=true 仅表示
                // 后端做了 deferred restart（初始化 MQTTClient + begin()），实际连接由
                // loop 异步完成且不可靠。必须调用 /api/mqtt/reconnect 让后端重置并重新启动
                // ⚠️ 必须检查 d.autoReconnect！用户取消勾选自动重连后不应触发重连
                if (ready && !tested && !this._mqttLitePollStopped && !this._mqttTest &&
                    d.enabled && typeof d.autoReconnect === 'boolean' &&
                    !this._mqttAutoReconnectTriggered && d.autoReconnect !== false) {
                    this._mqttAutoReconnectTriggered = true;
                    if (!d.connected) {
                        var self = this;
                        var reconnectRequestSeq = this._mqttStatusRequestSeq;
                        if (typeof apiPostSilent === 'function') {
                            apiPostSilent('/api/mqtt/reconnect', {}).then(function(reconnectRes) {
                                if (self._mqttLitePollStopped || reconnectRequestSeq !== self._mqttStatusRequestSeq) return;
                                const reconnectData = reconnectRes && reconnectRes.data
                                    ? reconnectRes.data : {};
                                if (reconnectData.lifecyclePending === true || reconnectData.lifecycleBusy === true ||
                                    reconnectData.stateAvailable === false) {
                                    self._setMqttPendingStatus(self._getMqttStatusFailureReason(reconnectRes));
                                    return; // Existing status polling observes completion; never repost here.
                                }
                                // The firmware reports some local guard failures
                                // as HTTP 200 with `reconnecting:false` so the
                                // caller can remain non-blocking.  Handle that
                                // envelope explicitly; otherwise the UI would
                                // keep polling and claim it is still connecting.
                                if (!reconnectRes || reconnectRes.success === false) {
                                    self._setMqttFailureStatus(
                                        self._getMqttStatusFailureReason(reconnectRes) || 'MQTT 重连请求失败，请稍后重试'
                                    );
                                    return;
                                }
                                if (reconnectData.mqttDisabled) {
                                    self._setMqttFailureStatus('MQTT 已禁用', '未连接');
                                    return;
                                }
                                if (reconnectData.autoReconnectDisabled) {
                                    self._setMqttFailureStatus('自动重连已关闭', '未连接');
                                    return;
                                }
                                if (reconnectData.rebooting) {
                                    self._setMqttStatusReason('设备将重启以重新连接 MQTTS');
                                    return;
                                }
                                if (reconnectData.reconnecting === false && reconnectData.connected !== true) {
                                    var immediateReason = self._getMqttStatusFailureReason(reconnectRes);
                                    if (/insufficient\s+memory|low\s+memory|内存紧张|内存压力|低内存/i.test(immediateReason)) {
                                        immediateReason = '内存不足，已跳过 MQTT 重连，请稍后重试';
                                    }
                                    self._setMqttFailureStatus(immediateReason || 'MQTT 重连失败，请稍后重试');
                                    return;
                                }
                                // deferred 重连已启动，用跟踪的定时器轮询状态
                                var pollCount = 0;
                                var maxPolls = 6; // 最多 6 次，覆盖 30s
                                function pollStatus() {
                                    // 检查是否被 _stopMqttStatusPolling 取消
                                    if (self._mqttLitePollStopped) return;
                                    pollCount++;
                                    self._loadMqttStatus();
                                    if (pollCount < maxPolls && !self._mqttLitePollStopped) {
                                        self._mqttAutoReconnPollTimer = setTimeout(function() {
                                            self._mqttAutoReconnPollTimer = null;
                                            if (self._mqttStatus?.online) return;
                                            pollStatus();
                                        }, 5000);
                                    }
                                }
                                self._mqttAutoReconnPollTimer = setTimeout(pollStatus, 3000);
                            }).catch(function(err) {
                                if (self._mqttLitePollStopped || reconnectRequestSeq !== self._mqttStatusRequestSeq) return;
                                // Reconnect is intentionally silent at the
                                // notification layer, but its failure still
                                // belongs in the MQTT status panel.  Otherwise
                                // a 401/503/low-memory response is swallowed
                                // until (or unless) the next status poll.
                                if (err && (
                                    err._pageAborted ||
                                    (typeof window.isPageAbortError === 'function' && window.isPageAbortError(err))
                                )) return;
                                var diagnostic = self._getMqttStatusFailureReason(err);
                                self._setMqttFailureStatus(diagnostic || 'MQTT 重连请求失败，请稍后重试');
                            });
                        }
                    }
                }

                this._mqttConnectingStartTime = connecting ? this._mqttConnectingStartTime : 0;
                if (protection) {
                    this._setMqttFailureStatus(reason, '内存保护');
                    this._mqttConnectingStartTime = 0;
                } else if (blocked) {
                    this._setMqttFailureStatus(reason, '配置恢复待处理');
                    this._mqttConnectingStartTime = 0;
                } else if (unknown) {
                    this._setMqttPendingStatus(reason);
                } else if (cancelled) {
                    this._setMqttFailureStatus(reason, '重连已取消');
                    this._mqttConnectingStartTime = 0;
                } else if (restoring || testOnly) {
                    badge.className = 'mqtt-status-badge mqtt-status-connecting';
                    badge.textContent = d.connected ? '测试已连接，待恢复' : '仅连接测试中';
                    this._setMqttStatusReason('测试期间隔离业务上报、订阅和规则；连接不代表平台收件');
                    this._mqttConnectingStartTime = 0;
                } else if (tested) {
                    badge.className = 'mqtt-status-badge mqtt-status-detecting';
                    badge.textContent = '测试成功';
                    this._mqttConnectingStartTime = 0;
                } else if (!d.enabled) {
                    // MQTT 已禁用：优先显示“未连接”，不检查 connected 字段
                    // 即使后端客户端仍在运行（重启前窗口期），前端也必须显示禁用状态
                    badge.className = 'mqtt-status-badge mqtt-status-offline';
                    badge.textContent = '未连接';
                    this._mqttConnectingStartTime = 0;
                } else if (d.connected && !online) {
                    this._setMqttPendingStatus(reason);
                } else if (d.connected) {
                    badge.className = 'mqtt-status-badge mqtt-status-online';
                    badge.textContent = '已连接';
                    this._mqttConnectingStartTime = 0; // 重置超时计时
                } else if (d.networkConnected === false ||
                           (d.networkConnected === undefined && d.internetAvailable === false)) {
                    // 只有底层 STA/以太网确实断开时才显示“网络未连接”。
                    // internetAvailable 可能只是 DNS/外网探测滞后；若 STA
                    // 仍在线，MQTT 可能正在连接 Broker，不能误导用户。
                    badge.className = 'mqtt-status-badge mqtt-status-offline';
                    badge.textContent = '网络未连接';
                    this._mqttConnectingStartTime = 0;
                } else if (connecting && !hasError) {
                    // 跟踪“连接中”状态持续时间
                    if (!this._mqttConnectingStartTime) {
                        this._mqttConnectingStartTime = Date.now();
                    }
                    var connectingDuration = Date.now() - this._mqttConnectingStartTime;
                    if (connectingDuration > 60000 && (d.reconnectCount === 0 || d.reconnectCount === undefined)) {
                        badge.className = 'mqtt-status-badge mqtt-status-offline';
                        badge.textContent = '连接超时';
                    } else {
                        badge.className = 'mqtt-status-badge mqtt-status-connecting';
                        state.connecting = true;
                        badge.textContent = '连接中';
                    }
                } else if (connecting && hasError) {
                    badge.className = 'mqtt-status-badge mqtt-status-offline';
                    if (Number(errorCode) === -5) {
                        // MQTTS 功能门控拒绝：明确告知原因与解决路径
                        badge.textContent = 'MQTTS 功能未启用';
                        badge.title = '请先在功能配置页启用 MQTTS 加密传输';
                    } else {
                        badge.textContent = '连接失败';
                        badge.title = this._getMqttStatusFailureReason(d) || '';
                    }
                    this._mqttConnectingStartTime = 0;
                } else if (hasError) {
                    // autoReconnect may be disabled, or the runtime may have
                    // stopped after a memory/TLS failure.  Keep the reason
                    // visible instead of reducing a known failure to "未连接".
                    badge.className = 'mqtt-status-badge mqtt-status-offline';
                    badge.textContent = Number(errorCode) === -5 ? 'MQTTS 功能未启用' : '连接失败';
                    badge.title = this._getMqttStatusFailureReason(d) || '';
                    this._mqttConnectingStartTime = 0;
                } else if (!d.initialized) {
                    badge.className = 'mqtt-status-badge mqtt-status-connecting';
                    state.connecting = true;
                    badge.textContent = '初始化中';
                } else {
                    badge.className = 'mqtt-status-badge mqtt-status-offline';
                    badge.textContent = '未连接';
                    this._mqttConnectingStartTime = 0;
                }

                if (this._mqttTlsSupported === false && d.scheme === 'mqtts') {
                    badge.textContent += '（未编译 TLS）';
                }
            }
            if (serverEl) serverEl.textContent = d.server ? (d.server + ':' + d.port) : '--';
            if (clientEl) clientEl.textContent = d.clientId || '--';
            if (reconnEl) reconnEl.textContent = unknown ? '--' : (d.reconnectCount ?? 0);
            return state;
        },

    });
})();
