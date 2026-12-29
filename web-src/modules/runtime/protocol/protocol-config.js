/**
 * protocol/protocol-config.js — 协议配置加载/保存、Master 状态刷新
 */
(function() {
    Object.assign(AppState, {

        // ============ 协议配置 ============

        // Tab ID → 分片文件名和容器 ID 的映射
        _protocolFragmentMap: {
            'mqtt': { container: 'mqtt-fragment-container', fragment: 'protocol-mqtt' },
            'modbus-rtu': { container: 'modbus-rtu-fragment-container', fragment: 'protocol-modbus-rtu' },
        },

        loadProtocolConfig(tabId, options) {
            var self = this;
            this._stopMqttStatusPolling?.();
            if (tabId === 'modbus-rtu') this._stopMasterStatusRefresh();
            const load = this._protocolLoad = {};
            if (tabId === 'mqtt') this._mqttLoad = load;
            if (tabId === 'remote-resources') {
                this.changePage('screen-panel');
                return Promise.resolve();
            }
            if (tabId === 'modbus-rtu' &&
                typeof ModuleLoader !== 'undefined' &&
                ModuleLoader &&
                typeof ModuleLoader.isLoaded === 'function' &&
                !ModuleLoader.isLoaded('protocol-modbus-rtu')) {
                if (typeof this._setProtocolFragmentLoading === 'function') {
                    this._setProtocolFragmentLoading(tabId);
                }
                return new Promise(function(resolve, reject) {
                    var timer = setTimeout(function() {
                        if (typeof self._setProtocolFragmentError === 'function') {
                            self._setProtocolFragmentError(tabId);
                        }
                        reject(new Error('Modbus RTU module load timeout'));
                    }, 30000);
                    ModuleLoader.loadModule('protocol-modbus-rtu', function() {
                        clearTimeout(timer);
                        if (self._protocolLoad !== load) return resolve();
                        Promise.resolve(self.loadProtocolConfig(tabId, options)).then(resolve, reject);
                    });
                });
            }

            // 确保页面 DOM 加载后绑定事件
            if (!this._protocolEventsBound) {
                this.setupProtocolEvents();
            }
            if (tabId !== 'modbus-rtu') {
                this._stopMasterStatusRefresh();
                if (this._coilAutoRefreshTimer) {
                    clearInterval(this._coilAutoRefreshTimer);
                    this._coilAutoRefreshTimer = null;
                }
            }
            if (tabId === 'modbus-rtu' && typeof this._updateDelayChannelSelect === 'function') {
                this._updateDelayChannelSelect();
            }

            // 按需加载分片 HTML，加载完成后再填充表单
            var fragInfo = this._protocolFragmentMap[tabId];
            if (fragInfo) {
                if (typeof this._setProtocolFragmentLoading === 'function') {
                    this._setProtocolFragmentLoading(tabId);
                }
                return PageLoader.loadFragment(fragInfo.container, fragInfo.fragment).then(function() {
                    if (tabId === 'mqtt' && self._mqttLoad !== load) return null;
                    if (tabId === 'modbus-rtu' && self._protocolLoad !== load) return;
                    // 分片加载完成后重新尝试绑定事件（新 DOM 元素可能需要）
                    self.setupProtocolEvents();
                    self.applyDeveloperModeState();
                    return self._loadProtocolConfigData(tabId, options);
                });
            }
            return this._loadProtocolConfigData(tabId, options);
        },

        _hasProtocolConfigSection(tabId, config) {
            if (!config) return false;
            if (tabId === 'mqtt') return !!config.mqtt;
            if (tabId === 'modbus-rtu') return !!config.modbusRtu && config.compact !== true && config.degraded !== true;
            return true;
        },

        _loadProtocolConfigData(tabId, options) {
            if (options && options.noCache === true) {
                this._protocolConfig = null;
            }
            if (this._hasProtocolConfigSection(tabId, this._protocolConfig)) {
                this._fillProtocolForm(tabId, this._protocolConfig, options);
                return Promise.resolve(this._protocolConfig);
            }
            var getter = (options && options.noCache === true && typeof apiGetFresh === 'function') ? apiGetFresh : apiGet;
            var params = undefined;
            if (tabId === 'mqtt') {
                params = { compact: 1, section: 'mqtt' };
            } else if (tabId === 'modbus-rtu') {
                // The editable form needs persisted fields omitted by runtime summaries.
                params = { section: 'runtime' };
            }
            const load = this._protocolLoad;
            const mqttLoad = this._mqttLoad;
            return getter('/api/protocol/config', params)
                .then(res => {
                    if (tabId === 'mqtt' && mqttLoad !== this._mqttLoad) return null;
                    if (tabId === 'modbus-rtu' && this._protocolLoad !== load) return null;
                    if (tabId === 'modbus-rtu' && (!res?.success || !res.data?.modbusRtu)) {
                        this._updateModbusStatusUI(null);
                        return null;
                    }
                    if (!res || !res.success) return null;
                    this._protocolConfig = res.data || {};
                    this._fillProtocolForm(tabId, this._protocolConfig, options);
                    return this._protocolConfig;
                })
                .catch(err => {
                    if (tabId === 'mqtt' && mqttLoad !== this._mqttLoad) return null;
                    if (tabId === 'modbus-rtu' && this._protocolLoad !== load) return null;
                    if (typeof window.isPageAbortError === 'function' && window.isPageAbortError(err)) {
                        return null;
                    }
                    if (tabId === 'modbus-rtu') this._updateModbusStatusUI(null);
                    console.error('加载协议配置失败:', err);
                    throw err;
                });
        },

        /* ext:modbusSlave:start */
        _syncRtuRole() {
            const el = id => document.getElementById(id);
            const slave = el('rtu-role')?.value === 'slave';
            const fields = el('rtu-slave-fields');
            // 首次使用才挂载从站说明和控件。移动原输入框，保留回填值和切换角色前的草稿。
            if (slave && fields && !el('rtu-slave-status')) {
                const hint = text => {
                    const p = document.createElement('p');
                    p.className = 'field-hint';
                    p.textContent = text;
                    return p;
                };
                const grid = document.createElement('div');
                grid.className = 'config-form-grid';
                for (const [id, title] of [
                    ['rtu-slave-address', '本机站号（1 至 247）'],
                    ['rtu-slave-source', '数值观察键 sourceRef']
                ]) {
                    const group = document.createElement('div');
                    group.className = 'fb-form-group';
                    const label = document.createElement('label');
                    label.htmlFor = id;
                    label.textContent = title;
                    group.append(label, el(id));
                    grid.append(group);
                }
                fields.prepend(
                    hint('只应答外部主站。原主站任务保留并暂停，请先停用关联控制规则。选用 ID 以 modbus 或 rs485 开头的独占 UART，8N1、9600 至 115200 波特，RS485 自动收发。'),
                    grid,
                    hint('03 或 04 读取地址 0 为质量，1 至 2 为年龄（毫秒），3 至 4 为浮点值，高字在前。数值无效时读数返回异常 04。01 或 02 从地址 0 依次读有效、过期、离线、故障。')
                );
                const status = document.createElement('p');
                status.id = 'rtu-slave-status';
                status.setAttribute('role', 'status');
                const refresh = document.createElement('button');
                refresh.type = 'button';
                refresh.className = 'fb-btn fb-btn-sm fb-btn-refresh';
                refresh.dataset.action = 'refreshMasterStatusFresh';
                refresh.textContent = '刷新从站状态';
                fields.append(status, refresh);
            }
            fields?.classList.toggle('fb-hidden', !slave);
            for (const key of ['master-status-section', 'master-config-section']) {
                el(key)?.classList.toggle('fb-hidden', slave);
            }
            for (const key of ['rtu-slave-address', 'rtu-slave-source']) {
                if (el(key)) el(key).disabled = !slave;
            }
            const transfer = el('rtu-transfer-type');
            if (transfer) transfer.disabled = slave;
            transfer?.closest('.fb-form-group')?.classList.toggle('fb-hidden', slave);
            const pin = el('rtu-de-pin');
            if (pin) pin.disabled = slave;
            pin?.closest('.fb-form-group')?.classList.toggle('fb-hidden', slave);
        },
        /* ext:modbusSlave:end */
        _fillProtocolForm(tabId, config, options) {
            if (tabId === 'modbus-rtu' && config.modbusRtu) {
                const rtu = config.modbusRtu;
                this._motorTravelDraftSupported = rtu.motorTravelDraftSupported === true;
                this._setCheckbox('modbus-rtu-enabled', rtu.enabled ?? true);
                this._loadUartPeripherals(rtu.peripheralId || '', options);
                this._setValue('rtu-de-pin', rtu.dePin === 255 ? -1 : (rtu.dePin ?? -1));
                this._setValue('rtu-transfer-type', rtu.transferType ?? 0);
                // Master 高级参数
                if (rtu.master) {
                    this._setValue('rtu-response-timeout', rtu.master.responseTimeout ?? 1000);
                    this._setValue('rtu-max-retries', rtu.master.maxRetries ?? 2);
                    this._setValue('rtu-inter-poll-delay', rtu.master.interPollDelay ?? 100);
                }
                this.onModbusModeChange('master');
                if (rtu.master) {
                    this._masterTasks = JSON.parse(JSON.stringify(rtu.master.tasks || []));
                    this._modbusDevices = rtu.master.devices || [];
                } else {
                    this._masterTasks = [];
                    this._modbusDevices = [];
                }
                this._modbusRtuLoaded = true;
                // 先加载设备列表（内部会调用 _renderAllDevices），再启动状态刷新
                this._loadModbusDevices();
                this._onTransferTypeChange();  // 根据传输类型联动 UI
                /* ext:modbusSlave:start */
                const roleFields = document.getElementById('rtu-role-fields');
                if (roleFields) {
                    let role = document.getElementById('rtu-role');
                    if (!role) {
                        role = document.createElement('select');
                        role.id = 'rtu-role';
                        role.dataset.changeAction = '_syncRtuRole';
                        role.append(new Option('主站', 'master'), new Option('只读从站', 'slave'));
                        const label = document.createElement('label');
                        label.htmlFor = role.id;
                        label.textContent = '本机角色';
                        roleFields.prepend(label, role);
                    }
                    this._rtuLoadedRole = rtu.mode || 'master';
                    role.value = this._rtuLoadedRole;
                    role.disabled = rtu.slaveCompiled !== true;
                    roleFields.classList.toggle('fb-hidden', role.disabled && role.value !== 'slave');
                    this._setValue('rtu-slave-address', rtu.slaveAddress ?? 1);
                    this._setValue('rtu-slave-source', rtu.slaveSourceRef || '');
                    this._setText('rtu-slave-gate', role.disabled ? '固件未编入只读从站' :
                        (rtu.slaveAdmitted ? '功能已准入，运行状态见下方' : '请先在功能配置启用 Modbus 和只读从站，并检查资源准入'));
                    this._syncRtuRole();
                }
                /* ext:modbusSlave:end */
                this._startMasterStatusRefresh(options);
                if (typeof this._updateDelayChannelSelect === 'function') {
                    this._updateDelayChannelSelect();
                }
                this.applyDeveloperModeState();
            }
            if (tabId === 'mqtt' && config.mqtt) {
                const mqtt = config.mqtt;
                this._setCheckbox('mqtt-enabled', mqtt.enabled ?? true);
                this._setValue('mqtt-scheme', mqtt.scheme || 'mqtt');
                this._mqttTlsSupported = mqtt.tlsSupported;
                this._setValue('mqtt-broker', mqtt.server ?? '');
                this._setValue('mqtt-port', mqtt.port || 1883);
                this._setValue('mqtt-client-id', mqtt.clientId ?? '');
                this._setValue('mqtt-username', mqtt.username || '');
                this._setValue('mqtt-password', mqtt.password || '');
                this._setValue('mqtt-alive', mqtt.keepAlive || 60);
                this._setCheckbox('mqtt-auto-reconnect', mqtt.autoReconnect ?? true);
                this._setValue('mqtt-will-topic', mqtt.willTopic || '');
                this._setValue('mqtt-will-payload', mqtt.willPayload || '');
                this._setValue('mqtt-will-qos', mqtt.willQos ?? 0);
                this._setCheckbox('mqtt-will-retain', mqtt.willRetain ?? false);
                this._setValue('mqtt-longitude', mqtt.longitude ?? 0);
                this._setValue('mqtt-latitude', mqtt.latitude ?? 0);
                this._setValue('mqtt-iccid', mqtt.iccid || '');
                this._setValue('mqtt-card-platform-id', mqtt.cardPlatformId ?? 0);
                this._setValue('mqtt-summary', mqtt.summary ?? '{"name":"fastbee","chip":"ESP32"}');
                this._setValue('mqtt-auth-type', mqtt.authType ?? 0);
                this._setValue('mqtt-secret', mqtt.mqttSecret ?? '');
                this._setValue('mqtt-auth-code', mqtt.authCode || '');
                this._loadMqttPublishTopics(mqtt.publishTopics || []);
                this._loadMqttSubscribeTopics(mqtt.subscribeTopics || []);
                // 重置自动重连标志，确保切换页面后首次状态检测能正确触发
                this._mqttAutoReconnectTriggered = false;
                // MQTT 启用时自动开始状态轮询，确保顶部状态指示器反映实际连接状态
                if (mqtt.enabled) {
                    if (typeof this._setMqttStatusLoading === 'function') {
                        this._setMqttStatusLoading();
                    }
                    this._startMqttStatusPolling({ initialDelayMs: 1500 });
                } else {
                    // 配置禁用不等于运行状态；读取一次状态后再显示禁用或内存保护原因。
                    this._stopMqttStatusPolling();
                    if (typeof this._setMqttStatusLoading === 'function') {
                        this._setMqttStatusLoading();
                    }
                    if (typeof this._loadMqttStatus === 'function') {
                        var fullSelf = this;
                        this._mqttStatusTimer = setTimeout(function() {
                            fullSelf._mqttStatusTimer = null;
                            fullSelf._loadMqttStatus();
                        }, 3000);
                    }
                }
            }
        },


        _getProtocolSaveEndpoint(formId) {
            if (formId === 'mqtt-form') return '/api/protocol/mqtt/config';
            if (formId === 'modbus-rtu-form') return '/api/protocol/modbus-rtu/config';
            return '/api/protocol/config';
        },

        saveProtocolConfig(formId) {
            const data = {};
            const isModbusForm = formId === 'modbus-rtu-form' || (!formId && document.getElementById('modbus-rtu-enabled'));
            const isMqttForm = formId === 'mqtt-form' || (!formId && document.getElementById('mqtt-enabled'));
            if (isModbusForm && !this.guardDeveloperModeAction()) return;
            if (isModbusForm) {
                data.modbusRtu_enabled = document.getElementById('modbus-rtu-enabled')?.checked ? 'true' : 'false';
                data.modbusRtu_peripheralId = document.getElementById('rtu-peripheral-id')?.value || '';
                data.modbusRtu_mode = 'master';
                data.modbusRtu_dePin = document.getElementById('rtu-de-pin')?.value || '-1';
                data.modbusRtu_transferType = document.getElementById('rtu-transfer-type')?.value || '0';
                // Master 高级参数
                data.modbusRtu_responseTimeout = document.getElementById('rtu-response-timeout')?.value || '1000';
                data.modbusRtu_maxRetries = document.getElementById('rtu-max-retries')?.value || '2';
                data.modbusRtu_interPollDelay = document.getElementById('rtu-inter-poll-delay')?.value || '100';
                if (data.modbusRtu_enabled === 'true' && !data.modbusRtu_peripheralId) {
                    Notification.warning('未找到已启用的UART外设，请先在外设管理中配置');
                    return;
                }
                data.modbusRtu_master_tasks = JSON.stringify(this._masterTasks || []);
                data.modbusRtu_master_devices = JSON.stringify(this._modbusDevices || []);
                /* ext:modbusSlave:start */
                const role = document.getElementById('rtu-role');
                if (role?.value === 'slave') {
                    const address = document.getElementById('rtu-slave-address')?.value || '';
                    const source = document.getElementById('rtu-slave-source')?.value.trim() || '';
                    if (role.disabled || !/^[0-9]{1,3}$/.test(address) || +address < 1 || +address > 247 ||
                        !/^[a-zA-Z0-9_.:-]{1,80}$/.test(source) ||
                        !/^(modbus|rs485)/i.test(data.modbusRtu_peripheralId)) {
                        Notification.warning('请核对从站编译能力、站号、观察键和独占串口 ID');
                        return false;
                    }
                    data.modbusRtu_mode = 'slave';
                    data.modbusRtu_dePin = '-1';
                    data.modbusRtu_slaveAddress = address;
                    data.modbusRtu_slaveSourceRef = source;
                    delete data.modbusRtu_transferType;
                    delete data.modbusRtu_master_devices;
                    delete data.modbusRtu_master_tasks;
                } else if (this._rtuLoadedRole === 'slave') {
                    if (role?.value !== 'master' || role.disabled) return false;
                    data.modbusRtu_roleConfirmed = 'master';
                }
                /* ext:modbusSlave:end */
            }
            if (isMqttForm) {
                data.mqtt_enabled = document.getElementById('mqtt-enabled')?.checked ? 'true' : 'false';
                data.mqtt_scheme = document.getElementById('mqtt-scheme')?.value || 'mqtt';
                data.mqtt_server = document.getElementById('mqtt-broker')?.value ?? '';
                data.mqtt_port = document.getElementById('mqtt-port')?.value || '1883';
                data.mqtt_clientId = document.getElementById('mqtt-client-id')?.value || '';
                data.mqtt_username = document.getElementById('mqtt-username')?.value || '';
                data.mqtt_password = document.getElementById('mqtt-password')?.value || '';
                data.mqtt_keepAlive = document.getElementById('mqtt-alive')?.value || '60';
                data.mqtt_autoReconnect = document.getElementById('mqtt-auto-reconnect')?.checked ?? true;
                data.mqtt_authType = document.getElementById('mqtt-auth-type')?.value || '0';
                data.mqtt_mqttSecret = document.getElementById('mqtt-secret')?.value || '';
                data.mqtt_authCode = document.getElementById('mqtt-auth-code')?.value || '';
                data.mqtt_willTopic = document.getElementById('mqtt-will-topic')?.value || '';
                data.mqtt_willPayload = document.getElementById('mqtt-will-payload')?.value || '';
                data.mqtt_willQos = document.getElementById('mqtt-will-qos')?.value || '0';
                data.mqtt_willRetain = document.getElementById('mqtt-will-retain')?.checked ? 'true' : 'false';
                data.mqtt_longitude = document.getElementById('mqtt-longitude')?.value || '0';
                data.mqtt_latitude = document.getElementById('mqtt-latitude')?.value || '0';
                data.mqtt_iccid = document.getElementById('mqtt-iccid')?.value || '';
                data.mqtt_cardPlatformId = document.getElementById('mqtt-card-platform-id')?.value || '0';
                data.mqtt_summary = document.getElementById('mqtt-summary')?.value || '';
                data.mqtt_publishTopics = JSON.stringify(this._collectMqttPublishTopics());
                data.mqtt_subscribeTopics = JSON.stringify(this._collectMqttSubscribeTopics());
            }
            const mqttSave = isMqttForm && (this._mqttSave = {});
            const protocolName = this._getProtocolName(formId);
            return apiPost(this._getProtocolSaveEndpoint(formId), data, 30000)
                .then(async res => {
                    if (mqttSave && this._mqttSave !== mqttSave) return false;
                    if (res && res.success) {
                        if (isModbusForm) {
                            /* ext:modbusSlave:start */
                            if (data.modbusRtu_mode === 'slave') {
                                const owner = document.getElementById('rtu-role');
                                this._protocolConfig = null;
                                if (typeof window.apiInvalidateCache === 'function') window.apiInvalidateCache('/api/protocol/config');
                                const get = typeof apiGetFresh === 'function' ? apiGetFresh : apiGet;
                                const read = await get('/api/protocol/config', { section: 'runtime' });
                                if (!owner || document.getElementById('rtu-role') !== owner || owner.value !== 'slave') return false;
                                const actual = read?.success && read.data?.modbusRtu;
                                if (!actual || actual.mode !== 'slave' || actual.slaveAddress !== +data.modbusRtu_slaveAddress ||
                                    actual.slaveSourceRef !== data.modbusRtu_slaveSourceRef || actual.dePin !== -1 ||
                                    actual.peripheralId !== data.modbusRtu_peripheralId ||
                                    actual.enabled !== (data.modbusRtu_enabled === 'true')) {
                                    Notification.error('只读从站配置读回不一致，请重新加载核对');
                                    return false;
                                }
                                this._rtuLoadedRole = 'slave';
                                Notification.success('从站配置已读回，请刷新状态确认运行结果');
                                this.refreshMasterStatusFresh();
                                return true;
                            }
                            /* ext:modbusSlave:end */
                            var expectedMotors = JSON.parse(data.modbusRtu_master_devices).filter(device => device.deviceType === 'motor');
                            if (expectedMotors.length) {
                                if (typeof window.apiInvalidateCache === 'function') window.apiInvalidateCache('/api/protocol/config');
                                var getter = typeof apiGetFresh === 'function' ? apiGetFresh : apiGet;
                                var saved = await getter('/api/protocol/config', { section: 'runtime' });
                                var devices = saved && saved.success && saved.data && saved.data.modbusRtu &&
                                    saved.data.modbusRtu.master && saved.data.modbusRtu.master.devices;
                                if (!Array.isArray(devices) || expectedMotors.some(expected => {
                                    var actual = devices.find(device => device.deviceType === 'motor' && device.slaveAddress === expected.slaveAddress);
                                    return !actual || actual.motorMinPosition !== expected.motorMinPosition ||
                                        actual.motorMaxPosition !== expected.motorMaxPosition;
                                })) {
                                    Notification.error('设备行程配置读回不一致，尚未确认保存成功');
                                    return false;
                                }
                            }
                        }
                        this._protocolConfig = null;
                        if (isMqttForm && res.data && res.data.mqttHotRestart) {
                            Notification.success('配置已应用，MQTT 正在重新连接', '通信协议');
                        } else {
                            Notification.success(`${protocolName} 配置保存成功！`, '通信协议');
                            if (isMqttForm && res.data?.mqttStopPending) {
                                Notification.warning(res.data.mqttStatusReason || 'MQTT 停止已排队，等待在途操作结束', '通信协议');
                            } else if (isMqttForm && res.data && res.data.mqttDisconnected) {
                                Notification.success('MQTT已断开连接', '通信协议');
                            } else if (isMqttForm && res.data && res.data.mqttReconnected === false &&
                                data.mqtt_enabled === 'true' && !res.data.mqttDeferred) {
                                Notification.warning(res.data.mqttLastErrorMessage || 'MQTT重连失败', '通信协议');
                            }
                        }
                        // 如果后端自动生成了 clientId，更新输入框显示
                        if (res.data && res.data.mqttClientId) {
                            const clientIdInput = document.getElementById('mqtt-client-id');
                            if (clientIdInput) {
                                clientIdInput.value = res.data.mqttClientId;
                            }
                        }
                        const form = document.getElementById(formId);
                        const ok = form?.querySelector('.message-success');
                        if (ok) {
                            AppState.showElement(ok);
                            setTimeout(() => { AppState.hideElement(ok); }, 3000);
                        }
                        if (typeof window.apiInvalidateCache === 'function') {
                            window.apiInvalidateCache('/api/protocol/config');
                        }
                        if (isMqttForm && this.currentPage === 'protocol' &&
                            document.getElementById('mqtt-tab')?.classList.contains('active')) {
                            const status = res.data || {};
                            this._setMqttStatusLoading();
                            if (data.mqtt_enabled === 'true') {
                                this._startMqttStatusPolling({ initialDelayMs: status.mqttHotRestart ? 1500 : 2000 });
                            } else {
                                this._stopMqttStatusPolling();
                                // 仅设备确认断开才显示离线，仍需查询一次是否因内存保护停用。
                                if (status.mqttDisconnected && !status.mqttStopPending) {
                                    const badge = document.getElementById('mqtt-status-badge');
                                    if (badge) {
                                        badge.className = 'mqtt-status-badge mqtt-status-offline';
                                        badge.textContent = '未连接';
                                    }
                                }
                                this._mqttStatusTimer = setTimeout(() => {
                                    this._mqttStatusTimer = null;
                                    this._loadMqttStatus();
                                }, 2000);
                            }
                            if (status.mqttStopPending) this._setMqttPendingStatus(status.mqttStatusReason);
                            this._beginMqttRefresh(status.mqttLastErrorMessage || status.mqttStatusReason ||
                                (status.mqttError && this._mqttErrorCodeToText(status.mqttError)) || '配置已保存，正在确认状态');
                        }
                        return true;
                    } else {
                        Notification.error(res?.message || '保存失败', '通信协议配置');
                        return false;
                    }
                })
                .catch(err => {
                    if (mqttSave && this._mqttSave !== mqttSave) return false;
                    console.error('saveProtocolConfig error:', err);
                    if (typeof window.apiNotifyError === 'function') {
                        window.apiNotifyError(err, '保存失败', '通信协议配置');
                        return false;
                    }
                    if (err && err.name === 'AbortError') {
                        Notification.error('保存超时，设备可能正忙，请稍后重试', '通信协议配置');
                    } else if (err && err._pageAborted) {
                        // 页面切换导致取消，静默忽略
                    } else if (err instanceof TypeError && /fetch/i.test(err.message)) {
                        Notification.error('设备连接失败，请检查网络后重试', '通信协议配置');
                    } else if (err && err.status === 504) {
                        Notification.error('设备响应超时(504)，请稍后重试', '通信协议配置');
                    } else {
                        Notification.error('保存失败', '通信协议配置');
                    }
                    return false;
                });
        },

        // ============ Master 状态刷新 ============

        _getMasterRiskMeta(level) {
            switch (level) {
                case 'high':
                    return { text: '高', className: 'modbus-risk-high' };
                case 'medium':
                    return { text: '中', className: 'modbus-risk-medium' };
                case 'low':
                    return { text: '低', className: 'modbus-risk-low' };
                default:
                    return { text: '未知', className: '' };
            }
        },

        _getMasterTaskStatusMeta(status) {
            switch ((status || 'pending').toLowerCase()) {
                case 'ok':
                    return { text: 'OK', className: 'is-ok', cardClass: '' };
                case 'stale':
                    return { text: '过时', className: 'is-stale', cardClass: 'is-stale' };
                case 'error':
                    return { text: '错误', className: 'is-error', cardClass: 'is-error' };
                case 'disabled':
                    return { text: '禁用', className: 'is-pending', cardClass: 'is-pending' };
                default:
                    return { text: '等待中', className: 'is-pending', cardClass: 'is-pending' };
            }
        },

        _formatMasterAge(ageSec) {
            var age = Number(ageSec || 0);
            if (!age) return '--';
            if (age < 60) return age + 's';
            if (age < 3600) return Math.floor(age / 60) + 'm';
            return Math.floor(age / 3600) + 'h';
        },

        _formatMasterPercent(rate) {
            return Number.isFinite(rate) && rate >= 0 && rate <= 100 ? Math.round(rate * 10) / 10 + '%' : '--';
        },

        _renderMasterHealth(health, state) {
            var warningsEl = document.getElementById('master-health-warnings');
            var riskBadge = document.getElementById('master-risk-badge');
            if (!warningsEl || !riskBadge) return;

            var risk = this._getMasterRiskMeta(health?.riskLevel);
            riskBadge.className = 'modbus-risk-badge ' + (state ? '' : risk.className);
            riskBadge.textContent = state || risk.text;
            this._setText('master-enabled-task-count', health?.enabledTaskCount ?? '--');
            this._setText('master-min-interval', health?.minPollInterval ? health.minPollInterval + 's' : '--');
            this._setText('master-last-poll-age', this._formatMasterAge(health?.lastPollAgeSec));
            this._setText('master-timeout-rate', state ? '--' : this._formatMasterPercent(health?.timeoutRate));

            var warnings = Array.isArray(health?.warnings) ? health.warnings : [];
            if (!health && !['未运行', '未启用', '加载中'].includes(state)) {
                warnings = [(this._masterLastGood ? '上次获取于 ' + this._masterLastGood + '，' : '') +
                    '当前状态未确认，请刷新后核对。'];
            }
            warningsEl.innerHTML = warnings.map(function(msg) {
                return '<div class="modbus-health-warning"><span>' +
                    escapeHtml(msg || '') + '</span></div>';
            }).join('');

            warningsEl.classList.toggle('is-hidden', warnings.length === 0);
        },

        _buildMasterDataCard(name, value, task) {
            var statusMeta = this._getMasterTaskStatusMeta(task.status);
            var metaText = task.cacheAgeSec ? this._formatMasterAge(task.cacheAgeSec) :
                (task.pollInterval ? (task.pollInterval + 's') : '--');
            if (task.status === 'error' && task.lastError) {
                metaText = 'E' + task.lastError + ' / ' + metaText;
            }

            return '<div class="master-data-item ' + statusMeta.cardClass + '">' +
                '<span class="master-data-name">' + escapeHtml(name) + '</span>' +
                '<span class="master-data-val">' + escapeHtml(value) + '</span>' +
                '<span class="master-data-status ' + statusMeta.className + '">' + statusMeta.text + '</span>' +
                '<span class="master-data-meta">' + escapeHtml(metaText) + '</span>' +
                '</div>';
        },

        refreshMasterStatusFresh() {
            return this.refreshMasterStatus({ noCache: true });
        },

        refreshMasterStatus(options) {
            const request = {};
            this._masterStatusRequest = request;
            var getter = (options && options.noCache === true && typeof apiGetFresh === 'function') ? apiGetFresh : apiGet;
            return getter('/api/modbus/status?full=1')
                .then(res => {
                    if (this._masterStatusRequest !== request) return;
                    this._updateModbusStatusUI(res?.success === true ? res.data : null);
                    if (request.summary && request.summary.totalPolls > this._masterPolls) {
                        this._updateModbusStatusUI(request.summary, true);
                    }
                })
                .catch(() => {
                    if (this._masterStatusRequest === request) this._updateModbusStatusUI(null);
                })
                .finally(() => {
                    if (this._masterStatusRequest === request) this._masterStatusRequest = null;
                });
        },

        _clearMasterSnapshot(state) {
            this._renderMasterHealth(null, state);
            this._renderMasterDataGrid([]);
            for (const key of ['total', 'success', 'failed', 'timeout']) this._setText('master-stat-' + key, '--');
        },

        _updateModbusStatusUI(data, summary = false, state = '获取失败') {
            const d = data || {}, h = d.health;
            const count = n => Number.isInteger(n) && n >= 0;
            const valid = count(d.totalPolls) && [d.successPolls, d.failedPolls, d.timeoutPolls]
                .every(n => count(n) && n <= d.totalPolls);
            /* ext:modbusSlave:start */
            const switching = { busy: '串口状态查询忙，请刷新', pending: '正在切换，请稍后刷新',
                blocked: '切换失败，新操作已阻止，请检查配置与资源' }[d.status];
            if (!summary && switching) state = switching;
            if (document.getElementById('rtu-role')?.value === 'slave') {
                if (summary) return;
                clearTimeout(this._masterStatusTimer);
                this._masterStatusTimer = null;
                const server = d.mode === 'slave' && d.slave;
                const quality = ['未知', '有效', '过期', '离线', '故障'];
                const label = quality[server?.quality] || '未知';
                const age = count(server?.ageMs) ? server.ageMs + ' ms' : '未知';
                const value = server?.quality === 1 && Number.isFinite(server.value) ? server.value : '--';
                const transport = { ready: '串口已就绪', 'tx-unknown': '发送结果未知，已停止应答',
                    'rx-failed': '接收失败，已停止应答', unavailable: '串口不可用' }[server?.transport] ||
                    '串口状态未知';
                this._setText('rtu-slave-status', server?.readOnly === true ?
                    transport + ' · 站号 ' + server.address + ' · ' + server.sourceRef +
                    ' · ' + label + ' · 采样年龄 ' + age + ' · 值 ' + value :
                    (switching || (d.mode === 'master' ? '当前仍为主站，请先核对配置和运行角色' :
                        (data ? '只读从站未运行' : state))));
                if (server) this._masterStatusTimer = setTimeout(() =>
                    this._setText('rtu-slave-status', '快照已过期，请刷新'), 30000);
                return;
            }
            /* ext:modbusSlave:end */
            const stopped = d.status === 'stopped' || d.status === 'Not initialized';
            // modbus-status 只推送计数，不能当作完整响应，也不能用它解除失败状态。
            if (summary && !stopped) {
                if (!valid) return;
                const request = this._masterStatusRequest;
                // 计数回退后，回退前发出的完整查询也已失效。
                if (d.totalPolls < (request?.summary?.totalPolls ?? this._masterPolls ?? 0)) {
                    this._masterStatusRequest = null;
                    return this._updateModbusStatusUI(null, false, '已过期');
                }
                if (request) request.summary = d;
                if (this._masterPolls == null) return;
                if (!this._masterPolls && d.totalPolls) this._renderMasterHealth(null, '待刷新');
                this._setText('master-last-poll-age', this._formatMasterAge(d.lastPollAgeSec));
                this._setText('master-timeout-rate', this._formatMasterPercent(100 * d.timeoutPolls / d.totalPolls));
            } else {
                if (summary && stopped) this._masterStatusRequest = null;
                clearTimeout(this._masterStatusTimer);
                this._masterStatusTimer = null;
                const usable = !stopped && valid && h && count(h.enabledTaskCount) &&
                    (!d.totalPolls || this._formatMasterPercent(h.timeoutRate) !== '--') &&
                    Array.isArray(d.tasks) && d.mode === 'master' && !d.compact;
                if (!usable) {
                    this._masterPolls = null;
                    if (stopped) state = this._protocolConfig?.modbusRtu?.enabled === false ? '未启用' : '未运行';
                    this._clearMasterSnapshot(state);
                    return;
                }
                this._renderMasterDataGrid(d.totalPolls ? d.tasks : []);
                this._renderMasterHealth(h, !d.totalPolls ? '暂无样本' : '');
                this._masterLastGood = new Date().toLocaleTimeString();
                // 沿用固件轮询过期阈值，仅撤下过时快照，不增加网络请求。
                this._masterStatusTimer = setTimeout(() => this._clearMasterSnapshot('已过期'),
                    Math.max(30, (h.minPollInterval || 0) * 3) * 1000);
            }
            this._masterPolls = d.totalPolls;
            this._setText('master-stat-total', d.totalPolls);
            this._setText('master-stat-success', d.successPolls);
            this._setText('master-stat-failed', d.failedPolls);
            this._setText('master-stat-timeout', d.timeoutPolls);
        },

        _startMasterStatusRefresh(options) {
            this._stopMasterStatusRefresh();
            this._updateModbusStatusUI(null, false, '加载中');

            // 使用全局 SSE 监听 modbus-status 事件
            AppState.connectSSE();
            var self = this;
            this._modbusStatusSSEHandler = function statusEvent(e) {
                if (self._modbusStatusSSEHandler !== statusEvent) return;
                try {
                    var data = JSON.parse(e.data);
                    self._updateModbusStatusUI(data, true);
                } catch (err) {
                    console.warn('[SSE] Modbus 状态解析失败:', err);
                }
            };
            AppState.onSSEEvent('modbus-status', this._modbusStatusSSEHandler);

            // 初始加载一次
            this.refreshMasterStatus(options);
        },

        _stopMasterStatusRefresh() {
            this._protocolLoad = null;
            this._masterStatusRequest = null;
            this._masterLastGood = null;
            this._masterPolls = null;
            clearTimeout(this._masterStatusTimer);
            this._masterStatusTimer = null;
            if (this._modbusStatusSSEHandler) {
                AppState.offSSEEvent('modbus-status', this._modbusStatusSSEHandler);
                this._modbusStatusSSEHandler = null;
            }
        },

        _renderMasterDataGrid(tasks) {
            var grid = document.getElementById('master-data-grid');
            if (!grid) return;
            var html = '';
            for (var i = 0; i < (tasks || []).length; i++) {
                var t = tasks[i];
                if (!t.enabled) continue;
                var cache = t.cachedData;
                var values = cache && cache.valid !== false && (!t.status || t.status === 'ok') &&
                    Number(t.lastError || cache.lastError || 0) === 0 && cache.values;
                if (t.mappings && t.mappings.length > 0) {
                    // 按 regOffset 排序 mappings，确保显示顺序正确
                    var sortedMappings = t.mappings.slice().sort(function(a, b) {
                        return (a.regOffset || 0) - (b.regOffset || 0);
                    });
                    for (var j = 0; j < sortedMappings.length; j++) {
                        var m = sortedMappings[j];
                        var displayVal = values ? window.formatModbusMapping(values, m) : '--';
                        html += this._buildMasterDataCard(
                            m.sensorId || ('R' + (t.startAddress + m.regOffset)),
                            String(displayVal),
                            t
                        );
                    }
                } else if (values && values.length) {
                    for (var k = 0; k < values.length; k++) {
                        html += this._buildMasterDataCard(
                            'R' + (t.startAddress + k),
                            Number.isInteger(values[k]) ? String(values[k]) : '--',
                            t
                        );
                    }
                } else {
                    html += this._buildMasterDataCard(t.name || t.label || ('Task ' + (i + 1)), '--', t);
                }
            }
            grid.innerHTML = html;
            grid.classList.toggle('is-hidden', !html);
        },

    });
})();
