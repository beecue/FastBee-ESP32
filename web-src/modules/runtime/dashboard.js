/**
 * 仪表板模块
 * 包含仪表板渲染、系统监控、网络状态
 */
(function() {
    AppState.registerModule('dashboard', {
        _dashboardMonitorLoadPromise: null,

        // ============ 事件绑定 ============
        setupDashboardEvents() {
            // 刷新监控按钮
            const monitorRefreshBtn = document.getElementById('monitor-refresh-btn');
            if (monitorRefreshBtn)
                monitorRefreshBtn.addEventListener(
                    'click',
                    () => this.loadSystemMonitor({ noCache: true })
                );

            document.getElementById('monitor-network-setup')?.addEventListener('click', () => this.changePage('network'));
        },

        bootDashboardPage() {
            this.loadSystemMonitor();
        },

        // ============ 仪表板（从 /api/system/status 加载实时数据）============
        renderDashboard() {
            apiBatchGet('/api/system/status')
                .then(res => {
                    if (!res || !res.success) return;
                    const d = res.data || {};
                    const freeHeap = d.freeHeap || 0;
                    // 使用 API 返回的实际堆大小，兜底 327680(ESP32 经典 320KB)；
                    // C3/C6/S3 等芯片堆大小不同，硬编码会导致内存百分比显示错误。
                    const heapTotal = d.heapTotal || 327680;
                    const memPct = d.memoryPercent !== undefined
                        ? d.memoryPercent
                        : Math.round((1 - freeHeap / heapTotal) * 100);

                    const set = (id, val) => { const el = document.getElementById(id); if (el) el.textContent = val; };
                    set('memory-usage', memPct + '%');
                    set('cpu-usage', d.uptime !== undefined ? '—' : '—');
                    set('storage-usage', '—');
                    set('temperature', '—°C');
                    
                    // 在线设备数
                    const tbody = document.getElementById('device-table-body');
                    if (tbody && typeof this.renderEmptyTableRow === 'function') {
                        this.renderEmptyTableRow(
                            tbody,
                            4,
                            d.networkConnected
                                ? '网络已连接 IP: ' + (d.ipAddress || '')
                                : '网络未连接'
                        );
                    }
                })
                .catch(() => {
                    // 无法获取状态时显示占位内容
                    ['cpu-usage', 'memory-usage', 'storage-usage', 'temperature'].forEach((id) => {
                        const el = document.getElementById(id);
                        if (el) el.textContent = '—';
                    });
                });
        },

        // ============ 系统信息（兼容保留）============
        // @deprecated monitor 独立页面已移除；请使用 dashboard + loadSystemMonitor()
        loadSystemInfo() {
            apiGet('/api/system/info')
                .then(res => {
                    if (!res || !res.success) return;
                    const d = res.data || {};
                    // 若页面有系统信息展示元素则填充
                    const set = (id, val) => { const el = document.getElementById(id); if (el) el.textContent = val; };
                    set('sys-chip-model', d.chipModel || '—');
                    set('sys-cpu-freq', d.cpuFreqMHz ? d.cpuFreqMHz + ' MHz' : '—');
                    set('sys-free-heap', d.freeHeap ? Math.round(d.freeHeap / 1024) + ' KB' : '—');
                    set('sys-uptime', d.uptime ? Math.round(d.uptime / 1000) + ' s' : '—');
                    set('sys-sdk-version', d.sdkVersion || '—');
                })
                .catch(() => {});
        },

        // ============ 系统监控 ============

        /**
         * 加载系统监控数据
         */
        loadSystemMonitor(options) {
            options = options || {};
            if (this._dashboardMonitorLoadPromise) return this._dashboardMonitorLoadPromise;
            var self = this;
            var monitorSourcePromise;
            if (typeof apiBatchGetMany === 'function') {
                var batchMany = (options.noCache === true && typeof apiBatchGetManyFresh === 'function')
                    ? apiBatchGetManyFresh
                    : apiBatchGetMany;
                monitorSourcePromise = batchMany([
                    { url: '/api/system/info' },
                    { url: '/api/network/status' }
                ]).then(function(results) {
                    return {
                        info: results && results[0],
                        network: results && results[1]
                    };
                });
            } else {
                var batchGetter = null;
                if (options.noCache === true && typeof apiBatchGetFresh === 'function') {
                    batchGetter = apiBatchGetFresh;
                } else if (typeof apiBatchGet === 'function') {
                    batchGetter = apiBatchGet;
                }
                var getter = batchGetter || (options.noCache === true && typeof apiGetFresh === 'function' ? apiGetFresh : apiGet);
                // Fallback keeps the older batch-window path for full profile builds.
                var infoPromise = getter('/api/system/info');
                var netPromise = getter('/api/network/status');
                monitorSourcePromise = infoPromise.then(function(res) {
                    return netPromise
                        .then((netRes) => {
                            return { info: res, network: netRes };
                        })
                        .catch((err) => {
                            if (
                                typeof window.isPageAbortError === 'function' &&
                                window.isPageAbortError(err)
                            ) {
                                return { info: res, network: null };
                            }
                            if (typeof window.apiNotifyError === 'function') {
                                window.apiNotifyError(
                                    err,
                                    '获取网络状态失败',
                                    '网络状态'
                                );
                            }
                            return { info: res, network: null };
                        });
                });
            }

            const refresh = document.getElementById('monitor-refresh-btn');
            if (refresh) {
                refresh.disabled = true;
                refresh.textContent = '刷新中…';
            }
            var monitorPromise = monitorSourcePromise
                .then(result => {
                    const res = result && result.info;
                    if (!res || !res.success) {
                        this._renderDashboardConnectionStatus('monitor-network-status');
                        this._setText('monitor-ip', '--');
                        Notification.error('加载系统监控数据失败', '系统监控');
                        return;
                    }
                    const data = res.data || {};

                    // Feed the device memory guard state back into the shared
                    // request governor. The compact batch response includes
                    // this field so no extra health request is needed; under
                    // pressure the governor stretches background polling and
                    // blocks silent work before the firmware returns 503.
                    if (typeof apiReportRuntimePressure === 'function') {
                        apiReportRuntimePressure(data, 'dashboard');
                    }

                    // 设备信息
                    const device = data.device || {};
                    this._setText('monitor-chip-model', device.chipModel || '--');
                    this._setText('monitor-cpu-freq', device.cpuFreqMHz || '--');
                    this._setText('monitor-sdk', device.sdkVersion || '--');

                    // 运行时间
                    const uptime = data.uptime || {};
                    this._setText('monitor-uptime', uptime.formatted || '--');

                    // 网络状态
                    const network = data.network || {};
                    this._renderDashboardConnectionStatus(
                        'monitor-network-status',
                        network.connected,
                        network.ssid
                    );
                    this._setText('monitor-ip', network.ipAddress || '--');

                    // 未返回的计数显示占位符，保留真实的零值。
                    const bytes = value => Number.isFinite(value) && value >= 0 ? self._formatBytes(value) : '--';
                    const resource = (name, stats) => {
                        const id = 'monitor-' + name + '-';
                        const pct = stats.usagePercent ?? stats.heapUsagePercent;
                        const known = Number.isFinite(pct) && pct >= 0 && pct <= 100;
                        self._setText(id + 'percent', known ? pct + '%' : '--');
                        self._setBar(id + 'bar', known ? pct : 0);
                        self._setText(id + 'used', bytes(stats.used ?? stats.heapUsed));
                        self._setText(id + 'free', bytes(stats.free ?? stats.heapFree));
                        self._setText(id + 'total', bytes(stats.total ?? stats.heapTotal));
                    };
                    resource('flash', data.flash || {});
                    resource('heap', data.memory || {});
                    resource('fs', data.filesystem || {});
                    self._setText('monitor-flash-sketch', bytes(data.flash?.sketchSize));
                    self._setText('monitor-heap-min', bytes(data.memory?.heapMinFree));

                    // Apply network status once the batched/fallback result is ready.
                    const netRes = result && result.network;
                    self._applyNetworkStatus(netRes?.success ? netRes : {});
                    if (netRes && !netRes.success) Notification.error('获取网络状态失败', '网络状态');
                })
                .catch((err) => {
                    if (
                        typeof window.isPageAbortError === 'function' &&
                        window.isPageAbortError(err)
                    )
                        return;
                    this._renderDashboardConnectionStatus('monitor-network-status');
                    this._setText('monitor-ip', '--');
                    if (typeof window.apiNotifyError === 'function') {
                        window.apiNotifyError(
                            err,
                            '加载系统监控数据失败',
                            '系统监控'
                        );
                    }
                });

            if (options.loadRuntime === true) {
                // Web Runtime module removed - loadRuntime kept in signature for
                // backwards compatibility with existing callers. No-op.
            }
            this._dashboardMonitorLoadPromise = monitorPromise.finally(function() {
                if (refresh) {
                    refresh.disabled = false;
                    refresh.textContent = '刷新全部';
                }
                self._dashboardMonitorLoadPromise = null;
            });
            return this._dashboardMonitorLoadPromise;
        },

        /**
         * 应用网络状态数据到 DOM
         */
        _renderDashboardConnectionStatus(id, connected, ssid) {
            const el = document.getElementById(id);
            if (!el) return;
            const setup = document.getElementById('monitor-network-setup');
            setup?.classList.toggle('fb-hidden', connected !== false);
            document.getElementById('monitor-ip')?.classList.toggle('fb-hidden', connected === false);
            if (typeof connected !== 'boolean') {
                el.textContent = '状态未知';
                return;
            }
            el.textContent = '';
            const dot = document.createElement('span');
            dot.className = connected ? 'u-text-success' : 'u-text-danger';
            dot.textContent = '●';
            el.appendChild(dot);
            el.appendChild(document.createTextNode(
                connected ? ' 已连接' + (ssid ? ' (' + String(ssid) + ')' : '') : ' 未连接'
            ));
        },

        _renderDashboardBadge(id, tone, text) {
            const el = document.getElementById(id);
            if (!el) return;
            el.textContent = '';
            const badge = document.createElement('span');
            badge.className = 'badge badge-' + tone;
            badge.textContent = String(text == null || text === '' ? '--' : text);
            el.appendChild(badge);
        },

        _applyNetworkStatus(res) {
            const d = res.data || {};
        
            const setText = (id, val) => {
                const el = document.getElementById(id);
                if (el)
                    el.textContent = val !== undefined && val !== null && val !== ''
                        ? val
                        : '--';
            };
            // 状态徽章
            const statusMap = {
                connected: { tone: 'success', text: '已连接' },
                disconnected: { tone: 'danger', text: '未连接' },
                connecting: { tone: 'warning', text: '连接中...' },
                ap_mode: { tone: 'primary', text: 'AP 模式' },
                failed: { tone: 'danger', text: '连接失败' },
            };
            const status = statusMap[d.status] || { tone: 'info', text: d.status || '--' };
            this._renderDashboardBadge('ns-status', status.tone, status.text);
        
            // STA 信息
            setText('ns-ssid', d.ssid);
            setText('ns-ip', d.ipAddress);
            setText('ns-gateway', d.gateway);
            setText('ns-subnet', d.subnet);
            setText('ns-dns', d.dnsServer);
            setText('ns-dns2', d.dnsServer2);
            setText('ns-mac', d.macAddress);
            // 连接时长
            if (d.connectedTime !== undefined && d.connectedTime > 0) {
                const sec = d.connectedTime;
                const h = Math.floor(sec / 3600);
                const m = Math.floor((sec % 3600) / 60);
                const s = sec % 60;
                setText('ns-conn-time', `${h}h ${m}m ${s}s`);
            } else {
                setText('ns-conn-time', '--');
            }
            // RSSI
            const rssi = d.rssi;
            if (d.connected !== false && Number.isInteger(rssi) && rssi < 0 && rssi >= -127) {
                const pct = Number.isFinite(d.signalStrength) ? d.signalStrength : null;
                const toneClass =
                    pct >= 70
                        ? 'u-text-success'
                        : pct >= 40
                        ? 'u-text-warning'
                        : 'u-text-danger';
                const rssiEl = document.getElementById('ns-rssi');
                if (rssiEl) {
                    rssiEl.className = pct === null ? '' : toneClass;
                    rssiEl.textContent = String(rssi) + ' dBm' + (pct === null ? '' : ' (' + String(pct) + '%)');
                }
            } else {
                const rssiEl = document.getElementById('ns-rssi');
                if (rssiEl) rssiEl.className = '';
                setText('ns-rssi', '--');
            }
        
            // AP 信息
            setText('ns-ap-ssid', d.apSSID);
            setText('ns-ap-ip', d.apIPAddress);
            setText('ns-ap-channel', d.apChannel !== undefined ? `CH ${d.apChannel}` : '--');
            setText('ns-ap-clients', d.apClientCount !== undefined ? `${d.apClientCount} 台` : '--');
        
            // 连接统计
            const modeLabel = {
                'STA': 'STA 模式',
                'AP': 'AP 模式'
            };
            setText('ns-mode', modeLabel[d.mode] || d.mode || '--');
            var actualDomain = d.mdnsDomain || d.customDomain;
            setText(
                'ns-mdns',
                d.enableMDNS == null ? '--' : d.enableMDNS
                    ? actualDomain
                        ? actualDomain + '.local'
                        : '已启用'
                    : '禁用'
            );
            setText(
                'ns-reconnect',
                d.reconnectAttempts !== undefined
                    ? d.reconnectAttempts + ' 次'
                    : '--'
            );
            setText('ns-tx-count', d.txCount !== undefined ? d.txCount + ' 条' : '--');
            setText('ns-rx-count', d.rxCount !== undefined ? d.rxCount + ' 条' : '--');
            this._renderDashboardBadge(
                'ns-internet',
                d.internetAvailable == null ? 'info' : d.internetAvailable ? 'success' : 'danger',
                d.internetAvailable == null ? '--' : d.internetAvailable ? '可访问' : '不可访问'
            );
            this._renderDashboardBadge(
                'ns-conflict',
                d.conflictDetected == null ? 'info' : d.conflictDetected ? 'danger' : 'success',
                d.conflictDetected == null ? '--' : d.conflictDetected ? '已检测到冲突' : '无冲突'
            );
            setText('ns-uptime', d.uptimeFormatted || '--');
        },

    });

    // 自动绑定事件
    if (typeof AppState.setupDashboardEvents === 'function') {
        AppState.setupDashboardEvents();
    }
})();
