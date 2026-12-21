// ============================================================
// 功能配置模块 (feature-config)
// 运行时功能开关管理：调用 /api/features/* 端点
// ============================================================
(function() {
    var GROUP_NAMES = {
        peripheral: '外设',
        protocol: '通信协议',
        network: '网络',
        system: '系统'
    };

    function formatRam(bytes) {
        if (!bytes) return '0KB';
        if (bytes < 1024) return bytes + 'B';
        return (bytes / 1024).toFixed(1) + 'KB';
    }

    const changed = f => typeof f.savedUserEnabled === 'boolean' && f.userEnabled !== f.savedUserEnabled;
    const limited = f => f.compiled && (f.runtimeDisabled || ((f.savedUserEnabled ?? f.userEnabled) && (f.budgetPassed === false || f.active === false)));
    let audioSequence = 0;
    function bindLocalAudio(panel) {
        if (!panel || panel.dataset.bound) return;
        panel.dataset.bound = '1';
        const volume = panel.querySelector('#audio-volume');
        const level = panel.querySelector('#audio-level');
        volume.addEventListener('input', () => { level.textContent = volume.value + '%'; });
        volume.addEventListener('change', () => audioCommand(panel, 'volume=' + volume.value));
        panel.addEventListener('click', event => {
            const button = event.target.closest('button[data-audio]');
            if (button && !button.disabled) audioCommand(panel, button.dataset.audio);
        });
    }
    async function audioCommand(panel, command) {
        if (!AppState.isDeveloperModeEnabled()) return;
        const id = ++audioSequence;
        const page = loadSequence;
        const message = panel.querySelector('#audio-message');
        const volume = panel.querySelector('#audio-volume');
        const mute = panel.querySelector('[data-audio="mute"],[data-audio="unmute"]');
        const controls = panel.querySelectorAll('input,button:not([data-audio="stop"])');
        controls.forEach(control => { control.disabled = true; });
        message.textContent = '正在读取设备状态…';
        let response;
        try { response = await apiPost('/api/features/audio', {command}); } catch (_) {}
        if (page !== loadSequence || id !== audioSequence || !panel.isConnected) return;
        const data = response?.data;
        panel.querySelector('[data-audio="status"]').disabled = false;
        if (!response?.success || !data || !Number.isInteger(data.volume)) {
            message.textContent = '未确认操作结果，请刷新状态。请检查音频启用状态、静音或设备忙。';
            return;
        }
        controls.forEach(control => { control.disabled = !data.enabled && control.dataset.audio !== 'status'; });
        volume.value = data.volume;
        panel.querySelector('#audio-level').textContent = data.volume + '%';
        mute.dataset.audio = data.muted ? 'unmute' : 'mute';
        mute.textContent = data.muted ? '取消静音' : '静音';
        const names = {idle:'待命', starting:'正在启动', queued:'已排队', recording:'录音中', replaying:'本地回放中',
            playing:'播放中', stopping:'停止中', transmitted:'已完成音频发送', expired:'已过期', cancelled:'已取消',
            failed:'音频失败', cleanup_pending:'等待清理'};
        message.textContent = (data.enabled ? names[data.state] || '请刷新' : '未启用') +
            (data.lastError ? ' · ' + data.lastError : '') +
            (data.micPermitMs > 0 ? ' · 本地许可剩余约 ' + Math.ceil(data.micPermitMs / 1000) + ' 秒（刷新时）' : '');
    }
    let loadSequence = 0;
    if (AppState.onPageHide) AppState.onPageHide('features', () => { loadSequence++; });

    AppState.registerModule('feature-config', {
        _featureState: null,   // 服务端返回的 features 数组（含本地修改）
        _featureDirty: false,

        loadFeaturesPage() {
            if (!this._featuresEventsBound) {
                this._featuresEventsBound = true;
                var refreshBtn = document.getElementById('features-refresh-btn');
                if (refreshBtn) refreshBtn.addEventListener('click', async () => {
                    const seq = loadSequence;
                    if (this._featureDirty && !await FBConfirm({ title: '刷新功能配置', message: '放弃未保存的修改并刷新？' })) return;
                    if (seq === loadSequence) this.loadFeatureStatus();
                });
                document.getElementById('features-filter')?.addEventListener('change', () => this.renderFeatureList());
                document.getElementById('features-list').addEventListener('change', ({target}) => {
                    if (target.dataset.featureToggle) this.onFeatureToggle(target.dataset.featureToggle, target.checked);
                });
                var saveBtn = document.getElementById('features-save-btn');
                if (saveBtn) saveBtn.addEventListener('click', () => this.applyFeatureConfig());
            }
            const filter = document.getElementById('features-filter');
            if (filter) filter.value = '';
            this.loadFeatureStatus();
            // 应用开发模式状态（按钮禁用/提示显示）
            this.applyDeveloperModeState(document.getElementById('features-page') || document);
        },

        loadFeatureStatus() {
            const seq = ++loadSequence;
            const audioPanel = document.getElementById('feature-audio');
            if (audioPanel) audioPanel.classList.add('fb-hidden');
            this._featureState = null;
            this._featureDirty = false;
            const save = document.getElementById('features-save-btn');
            if (save) { save.disabled = true; save.textContent = '保存并重启'; }
            this._featureSaving = false;
            this.updateRamMonitor();
            const refresh = document.getElementById('features-refresh-btn');
            if (refresh) refresh.disabled = false;
            const changes = document.getElementById('features-changes');
            if (changes) changes.textContent = '';
            var list = document.getElementById('features-list');
            if (list) list.innerHTML = '<div class="u-fs-13 u-text-secondary">加载中...</div>';
            var self = this;
            return apiGet('/api/features/status')
                .then(function(res) {
                    if (seq !== loadSequence) return;
                    if (!res?.success || !Array.isArray(res.data?.features)) throw new Error('load failed');
                    self._featureState = res.data.features;
                    self._featureState.forEach(function(f) {
                        f.savedUserEnabled = !!f.userEnabled;
                    });
                    self.renderFeatureList();
                    self.updateRamMonitor(res.data.summary);
                    if (audioPanel && self.findFeature('audio')?.compiled && AppState.isDeveloperModeEnabled()) {
                        bindLocalAudio(audioPanel);
                        audioPanel.classList.remove('fb-hidden');
                        audioCommand(audioPanel, 'status');
                    }
                })
                .catch(function() {
                    if (seq === loadSequence && list) list.innerHTML = '<div class="message message-error">功能状态加载失败，请刷新重试</div>';
                });
        },

        renderFeatureList() {
            var list = document.getElementById('features-list');
            if (!list || !this._featureState) return;
            list.innerHTML = this.renderGroupTables(this._featureState) || '<div class="u-empty-cell">没有符合条件的功能</div>';
            if (window.FB && window.FB.ui && typeof window.FB.ui.enhanceResponsiveTables === 'function') {
                window.FB.ui.enhanceResponsiveTables(list);
            }

            const changes = document.getElementById('features-changes');
            if (changes) changes.textContent = this._featureDirty ? '待保存：' + this._featureState.filter(f => f.name && changed(f))
                .map(f => (f.userEnabled ? '启用' : '停用') + f.name).join('、') : '';
            this.applyFeatureDeveloperModeState(list);
        },

        // 按 group 分组渲染功能表格
        renderGroupTables(features) {
            var self = this;
            const filter = document.getElementById('features-filter')?.value;
            var groups = Object.create(null);
            features.forEach(function(f) {
                if (!f.name || (filter === 'enabled' && !f.userEnabled) ||
                    (filter === 'pending' && !changed(f)) ||
                    (filter === 'limited' && !limited(f) && !self.getAttachedFeatures(f.key).some(limited))) return;
                var g = f.group || 'system';
                if (!groups[g]) groups[g] = [];
                groups[g].push(f);
            });
            var html = '';
            Object.keys(groups).sort().forEach(function(g) {
                html += '<h3 class="feature-group-title">' + escapeHtml(GROUP_NAMES[g] || g) + '</h3>';
                html += '<table class="fb-table fb-table-bordered fb-table-mobile"><thead><tr>'
                    + '<th>功能</th><th>状态</th><th>Flash 估算</th><th>RAM 估算</th><th>依赖</th><th>启用</th>'
                    + '</tr></thead><tbody>';
                groups[g].forEach(function(f) {
                    html += self.buildFeatureRow(f);
                });
                html += '</tbody></table>';
            });
            return html;
        },

        // 渲染单个功能行（支持子功能隐藏）
        buildFeatureRow(f) {
            var attached = this.getAttachedFeatures(f.key);
            var bundleCompiled = attached.every(function(child) { return child.compiled; });
            var bundleEnabled = attached.every(function(child) { return child.userEnabled; });
            var locked = !!f.locked || !f.compiled || !bundleCompiled;
            var disabledAttr = locked ? ' disabled data-feature-locked="true"' : '';
            var checked = f.userEnabled && bundleEnabled ? ' checked' : '';
            var rowClass = locked ? ' class="feature-row-locked"' : '';
            var lockLabel = (!f.lockReason || f.lockReason === 'Not compiled into firmware')
                ? '未编译入固件'
                : '未编译入固件 · ' + f.lockReason;

            // 子功能无独立显示名称，不渲染为独立行
            if (!f.name) {
                return '';
            }

            const parent = f.dependsOn && this.findFeature(f.dependsOn);
            if (parent && f.key !== 'voiceChat' && (!parent.userEnabled || !parent.compiled)) rowClass = ' class="fb-hidden"';
            var dep = f.hwDep || '';
            if (f.dependsOn) dep += (dep ? ' / ' : '') + '依赖 ' + (parent?.name || f.dependsOn);
            if (f.key === 'audio' && f.compiled) {
                if (f.lastError) dep += ' · ' + f.lastError;
                if (Number.isInteger(f.busyDrops) && f.busyDrops > 0) dep += ' · 忙时忽略 ' + f.busyDrops + ' 次';
            }

            var selected = f.userEnabled && bundleEnabled;
            var pendingSave = changed(f);
            var limitedChild = attached.find(limited);
            var admissionLabels = {
                waiting_for_network: '等待网络就绪',
                dependency_blocked: '依赖功能受限',
                dependency_missing: '依赖功能缺失',
                dependency_cycle: '依赖关系异常',
                budget_denied: '内存预算不足',
                runtime_disabled: '运行受限',
                restart_required: '重启后启用',
                user_disabled: '未获准启用'
            };
            var statusText = '用户未启用';
            var statusClass = 'status-badge status-badge-neutral';
            if (locked) {
                statusText = '未编译';
                statusClass = 'status-badge status-badge-warning';
            } else if (f.key === 'audio' && f.instanceState === 'cleanup_pending') {
                statusText = '资源释放失败 · 自动重试中';
                statusClass = 'status-badge status-badge-warning';
            } else if (pendingSave) {
                statusText = selected ? '待保存 · 启用' : '待保存 · 停用';
                statusClass = 'status-badge status-badge-warning';
            } else if (f.key === 'audio' && (f.toneState === 'stopping' ||
                (!selected && f.instanceState === 'running'))) {
                statusText = '正在停止提示音';
            } else if (f.requiresRestart && selected !== !!f.bootEnabled) {
                statusText = selected ? '重启后启用' : '重启后停用';
                statusClass = 'status-badge status-badge-warning';
            } else if (f.runtimeDisabled || (selected && f.budgetPassed === false)) {
                statusText = f.budgetPassed === false ? '内存预算不足' : '运行受限';
                statusClass = 'status-badge status-badge-warning';
            } else if (selected && Object.prototype.hasOwnProperty.call(admissionLabels, f.admissionState)) {
                statusText = admissionLabels[f.admissionState];
                statusClass = 'status-badge status-badge-warning';
            } else if (selected && limitedChild) {
                statusText = '附属能力受限';
                statusClass = 'status-badge status-badge-warning';
            } else if (selected && f.key === 'audio' && f.toneState === 'queued') {
                statusText = '提示音等待播放';
            } else if (selected && f.key === 'audio' && (f.lastError || f.toneState === 'failed')) {
                statusText = '最近播放失败';
                statusClass = 'status-badge status-badge-warning';
            } else if (selected && f.key === 'audio' && f.toneState === 'playing') {
                statusText = '正在发送提示音';
            } else if (selected && f.key === 'audio' && ['recording', 'replaying'].includes(f.toneState)) {
                statusText = f.toneState === 'recording' ? '正在录音' : '正在本地回放';
            } else if (selected && f.key === 'audio' && f.toneState === 'transmitted') {
                statusText = '上次音频数据已发送';
            } else if (selected && f.key === 'audio' && f.toneState === 'expired') {
                statusText = '提示音超时 · 已丢弃';
                statusClass = 'status-badge status-badge-warning';
            } else if (selected && f.key === 'audio' && f.toneState === 'cancelled') {
                statusText = '上次提示音已取消';
            } else if (selected && f.key === 'audio' && f.instanceState === 'running') {
                statusText = '提示音任务运行中';
            } else if (selected && f.active !== false) {
                statusText = f.onDemand ? '已准入 · 按需使用' : '已准入';
            } else if (selected) {
                statusText = '启用状态待确认';
                statusClass = 'status-badge status-badge-warning';
            } else if (f.active) {
                statusText = '停用状态待确认';
                statusClass = 'status-badge status-badge-warning';
            }

            var stateReason = f.runtimeDisableReason || f.lastError || (limitedChild && limitedChild.runtimeDisableReason);
            var statusTitle = ' title="' + escapeHtml(locked ? lockLabel :
                (stateReason ? stateReason + '；' : '') +
                '准入不代表实例已初始化；Flash/RAM 为静态估算，不是实测占用。') + '"';

            if (f.instanceObserved === true && f.instanceScope === 'driver_initialization' &&
                f.instanceState === 'initialized' && Number.isInteger(f.initializedInstances) &&
                f.initializedInstances > 0 && f.initializedInstances <= 65535 && selected && f.active === true &&
                !pendingSave && !locked && !limited(f) && !limitedChild && !f.pendingRestart) {
                dep += (dep ? ' · ' : '') + '已初始化 ' + f.initializedInstances + ' 个实例';
            }
            return '<tr' + rowClass + ' data-feature-key="' + escapeHtml(f.key) + '">' +
                '<td>' + escapeHtml(f.name) + '</td>'
                + '<td class="feature-state"><span class="' + statusClass + '"' + statusTitle + '>' + statusText + '</span></td>'
                + '<td class="feature-resource" data-feature-resource="flash">' + (f.flashKB || 0) + 'KB</td>'
                + '<td class="feature-resource" data-feature-resource="ram">' + formatRam(f.ramB) + '</td>'
                + '<td class="feature-dependency" data-feature-resource="dependency">' + escapeHtml(dep || '-') + '</td>'
                + '<td><label class="toggle-switch">'
                + '<input type="checkbox" aria-label="' + escapeHtml(f.name) + '" data-feature-toggle="' + escapeHtml(f.key) + '"' + checked + disabledAttr + '>'
                + '<span class="toggle-slider"></span></label></td>'
                + '</tr>';
        },

        async onFeatureToggle(key, enabled) {
            var f = this.findFeature(key);
            if (!f || f.locked || !f.compiled || this._featureSaving) return;
            const audio = this.findFeature('audio');
            const voice = this.findFeature('voiceChat');
            const needsAudio = key === 'voiceChat' && enabled && !audio?.userEnabled;
            const stopVoice = key === 'audio' && !enabled && voice?.userEnabled;
            if (needsAudio || stopVoice) {
                const seq = loadSequence;
                this.renderFeatureList();
                if (needsAudio && (audio?.locked || !audio?.compiled)) return;
                const confirmed = await FBConfirm({
                    title: '调整音频功能',
                    message: needsAudio ? 'AI 语音助手需要音频功能，是否一并开启？'
                        : '关闭音频将同时关闭 AI 语音助手。重新启用音频时，语音助手会保持关闭。是否继续？'
                });
                if (!confirmed || seq !== loadSequence || this.findFeature(key) !== f ||
                    !AppState.isDeveloperModeEnabled()) return;
                if (needsAudio) audio.userEnabled = true;
                if (stopVoice) voice.userEnabled = false;
            }
            // apply() disables the optional font when LCD is off. Preview
            // that effect and restore the draft if the user undoes the toggle.
            const font = key === 'lcd' && this.findFeature('lcdGb2312');
            if (font?.compiled && font.dependsOn === key && !font.locked) {
                if (!enabled && font.userEnabled) {
                    font.resumeWithLcd = true;
                    font.userEnabled = false;
                } else if (enabled && font.resumeWithLcd) {
                    font.userEnabled = true;
                    delete font.resumeWithLcd;
                }
            }
            f.userEnabled = enabled;
            this.getAttachedFeatures(key).forEach(function(child) {
                child.userEnabled = enabled;
            });
            this._featureDirty = this._featureState.some(changed);
            this.renderFeatureList();
            document.getElementById('features-list')?.querySelector?.('[data-feature-toggle="' + key + '"]')?.focus({preventScroll:true});
        },

        findFeature(key) {
            return this._featureState?.find(f => f.key === key);
        },

        // Only required bundle members lock/toggle the parent. Older API
        // payloads without this field retain their existing bundle behavior.
        getAttachedFeatures(key) {
            return (this._featureState || []).filter(function(f) {
                return !f.name && f.dependsOn === key && f.bundleRequired !== false;
            });
        },

        updateRamMonitor(summary) {
            var free8El = document.getElementById('ram-free8');
            var largest8El = document.getElementById('ram-largest8');
            var activeEl = document.getElementById('ram-active');
            if (free8El) free8El.textContent = Number.isFinite(summary?.free8KB) ? summary.free8KB + 'KB' : '--';
            if (largest8El) largest8El.textContent = Number.isFinite(summary?.largest8KB) ? summary.largest8KB + 'KB' : '--';
            if (activeEl) {
                activeEl.textContent = Number.isFinite(summary?.activeRamB) ? (summary.activeRamB / 1024).toFixed(1) + 'KB' : '--';
                activeEl.title = '已准入功能的静态 RAM 估算，不代表实例实际占用或关闭后的释放量';
            }
        },

        // 功能配置的备份/迁移统一走设备配置页（高级配置）的配置转移模块，
        // 本页不再提供重复的导入/导出入口

        async applyFeatureConfig() {
            if (!this._featureDirty || this._featureSaving) return;
            const seq = loadSequence;
            
            // WP-91: Web 控制面自锁保护 - 检查是否关闭了 webServer
            const willDisableWebServer = (this._featureState || []).some(f => 
                f.key === 'webServer' && !f.userEnabled
            );
            
            if (willDisableWebServer) {
                const confirmMsg = '关闭 Web 服务并重启后，设备正常联网时将无法通过浏览器管理。请先确认能进入 AP 配置模式，或已配置重新启用 Web 服务的规则。确定关闭吗？';
                
                if (!await FBConfirm({ title: '应用功能配置', message: confirmMsg, danger: true })) return;
            }
            
            // 前置 guardDeveloperModeAction 验证 - 防止普通用户误修改核心功能配置
            if (seq !== loadSequence || this._featureSaving || !AppState.guardDeveloperModeAction()) return;
            
            var body = { features: {} };
            (this._featureState || []).forEach(function(f) {
                if (f.compiled) body.features[f.key] = { enabled: !!f.userEnabled };
            });
            var saveBtn = document.getElementById('features-save-btn');
            this._featureSaving = true;
            this.applyFeatureDeveloperModeState();
            saveBtn.textContent = '保存中...';
            // 后端 features/* POST 通过 onData 回调累积原始 body 并 deserializeJson：
            // 必须用 JSON Content-Type（apiPostJson）；apiPost 的表单编码 body
            // 走参数解析路径不触发 onData，会得到空 body 返回 400 Missing JSON body
            const res = await apiPostJson('/api/features/apply', body).catch(() => null);
            if (seq !== loadSequence) return;
            if (!res?.success) {
                this._featureSaving = false;
                this.applyFeatureDeveloperModeState();
                saveBtn.textContent = '保存并重启';
                Notification.error(res?.error || res?.message || '保存失败，请重试');
                return;
            }
            const secs = Number(res.data?.rebootIn) || 3;
            saveBtn.textContent = '等待重启';
            Notification.success('配置已保存，设备将在 ' + secs + ' 秒后重启生效');
            setTimeout(() => { if (seq === loadSequence) location.reload(); }, (secs + 5) * 1000);
        },

        // ========== 开发模式保护 ==========

        applyFeatureDeveloperModeState(scope) {
            var disabled = !AppState.isDeveloperModeEnabled();
            const saving = this._featureSaving;
            const refresh = document.getElementById('features-refresh-btn');
            if (refresh) refresh.disabled = saving;
            var tip = AppState.getDeveloperModeDisabledText();
            var root = scope && scope.querySelectorAll ? scope : document;
            
            // 控制保存按钮
            var saveBtn = document.getElementById('features-save-btn');
            if (saveBtn) {
                var isDirty = this._featureDirty || false;
                saveBtn.disabled = disabled || saving || !isDirty;
                saveBtn.classList.toggle('dev-mode-locked', disabled);
                if (disabled) saveBtn.title = tip;
                else saveBtn.removeAttribute('title');
            }
            
            // 控制功能开关复选框
            root.querySelectorAll('[data-feature-toggle]').forEach(function(input) {
                var featureLocked = input.getAttribute('data-feature-locked') === 'true';
                input.disabled = disabled || featureLocked || saving;
                if (input.parentElement) input.parentElement.classList.toggle('dev-mode-locked', disabled);
                if (disabled) input.title = tip;
                else if (!featureLocked) input.removeAttribute('title');
            });
            
            // 显示/隐藏开发模式提示条
            var devHint = document.getElementById('feature-dev-mode-hint');
            if (devHint) devHint.classList.toggle('fb-hidden', !disabled);
        }
    });
})();
