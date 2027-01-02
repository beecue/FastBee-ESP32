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
        if (!Number.isFinite(bytes) || bytes < 0) return '--';
        if (!bytes) return '0KB';
        if (bytes < 1024) return bytes + 'B';
        return (bytes / 1024).toFixed(1) + 'KB';
    }

    const changed = f => typeof f.savedUserEnabled === 'boolean' && f.userEnabled !== f.savedUserEnabled;
    const limited = f => f.compiled && (f.runtimeDisabled || ((f.savedUserEnabled ?? f.userEnabled) && (f.budgetPassed === false || f.active === false)));
    const pendingRestart = f => f.requiresRestart === true && (f.pendingRestart === true ||
        (typeof f.bootEnabled === 'boolean' && (f.savedUserEnabled ?? f.userEnabled) !== f.bootEnabled));

    // Service observations describe the current boot, independent of unsaved intent.
    function observation(f) {
        if (f.instanceObserved !== true) return '';
        if (f.instanceScope === 'driver_initialization') {
            const n = f.initializedInstances;
            if (f.instanceState === 'initialized' && Number.isInteger(n) && n > 0 && n <= 65535)
                return '已初始化 ' + n + ' 个实例';
            return f.instanceState === 'not_initialized' && n === 0 ? '驱动未初始化' : '';
        }
        if (f.instanceScope !== 'service_lifecycle' || f.initializedInstances !== undefined) return '';
        switch (f.instanceState) {
            case 'running': return '服务运行中';
            case 'stopped': return '服务已停止';
            case 'retiring': return '服务退出中';
            case 'cleanup_pending': return '等待清理';
            case 'allocated': return '服务资源已分配';
            case 'idle': return '服务空闲';
            default: return '';
        }
    }

    /* feature-audio:start */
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
    /* feature-audio:end */
    let loadSequence = 0;
    /* ext:sdBackground:start */
    function sdBackgroundText(state) {
        const labels = {
            idle: '未加载背景图，请核对挂载和 /fastbee/bg.rgb', loading: '正在读取并校验背景图', ready: '背景图已加载',
            cleanup_pending: '正在等待读卡结束并释放资源，请暂缓换卡',
            SD_BACKGROUND_MEMORY: '内存不足，请检查可用 PSRAM 和图像尺寸',
            SD_BACKGROUND_FORMAT: '背景图格式或尺寸不符，请按屏幕旋转后的尺寸重新生成',
            SD_BACKGROUND_UNAVAILABLE: '请检查卡是否已挂载及 /fastbee/bg.rgb 是否存在',
            SD_BACKGROUND_CHANGED: '背景图已变更', SD_BACKGROUND_CHECKSUM: '图像校验失败',
            SD_BACKGROUND_TIMEOUT: '读卡超时，底层返回后释放资源', SD_BACKGROUND_BUSY: 'SD 卡或总线持续忙',
            SD_BACKGROUND_READ: '读取中断，请检查卡和挂载状态'
        };
        if (typeof state !== 'string' || !Object.prototype.hasOwnProperty.call(labels, state))
            return '背景图状态未知，请刷新';
        return state.startsWith('SD_BACKGROUND_') ?
            labels[state] + '。已回到原背景，恢复后请先关闭并保存，再重新启用。' : labels[state];
    }
    /* ext:sdBackground:end */
    /* ext:sdAudio:start */
    let sdRequest = 0, sdPage = -1, sdBusy = '', sdMismatch = false;
    const sdMessages = {
        idle:'待命', starting:'正在检查文件', playing:'播放中', stopping:'正在停止',
        cleaning:'正在释放资源', cleanup_pending:'释放未完成，请再次按停止', expired:'播放请求已过期',
        cancelled:'已取消', transmitted:'已完成音频发送，请核对扬声器',
        SD_AUDIO_MEMORY:'运行内存不足', SD_AUDIO_DMA:'DMA 内存不足', SD_AUDIO_FORMAT:'WAV 格式或长度不支持',
        SD_AUDIO_PIN_BUSY:'音频引脚被占用', SD_AUDIO_READ:'读取失败，请检查文件和挂载状态',
        SD_AUDIO_TX:'音频输出中断', SD_AUDIO_ALLOC:'音频通道分配失败', SD_AUDIO_INIT:'音频初始化失败',
        SD_AUDIO_CLEANUP:'通道清理未完成，请停止后刷新状态'
    };
    function sdKnown(f) {
        return typeof f.sdMediaState === 'string' && Object.prototype.hasOwnProperty.call(sdMessages, f.sdMediaState) &&
            f.sdPlaybackActive === ['starting','playing','stopping','cleaning','cleanup_pending'].includes(f.sdMediaState);
    }
    function sdAudioText(f) {
        if (!sdKnown(f)) return '播放状态未确认。请刷新状态，不要重复发起播放。';
        if (!f.sdPlaybackActive && f.sdMediaState === 'idle' && !f.active) return '播放服务未启用';
        return sdMessages[f.sdMediaState];
    }
    function sdCanPlay(ui, f) {
        return !sdBusy && !sdMismatch && !ui._featureSaving && !changed(f) && !pendingRestart(f) &&
            !limited(f) && !f.locked && f.userEnabled === true && f.active === true && sdKnown(f) &&
            !f.sdPlaybackActive && f.sdMediaState !== 'SD_AUDIO_CLEANUP';
    }
    function syncSdPanel(ui) {
        const panel = document.getElementById('feature-sd-play');
        if (!panel) return;
        const f = ui.findFeature('sdAudio');
        if (sdPage !== loadSequence || !f?.compiled || !AppState.isDeveloperModeEnabled()) {
            panel.classList.add('fb-hidden');
            return;
        }
        if (!panel.dataset.bound) {
            panel.dataset.bound = '1';
            panel.addEventListener('click', event => {
                const button = event.target.closest('button[data-sd-command]');
                if (button && !button.disabled) return sdCommand(ui, panel, button.dataset.sdCommand);
            });
        }
        panel.classList.remove('fb-hidden');
        panel.querySelector('[data-sd-command="sdplay"]').disabled = !sdCanPlay(ui, f);
        panel.querySelector('[data-sd-command="status"]').disabled = !!sdBusy;
        panel.querySelector('[data-sd-command="stop"]').disabled = sdBusy === 'stop';
        const text = panel.querySelector('[role="status"]');
        text.textContent = sdBusy ? '正在等待设备回复…' : sdAudioText(f) +
            (sdMismatch ? ' · 功能状态已变化，请刷新功能配置' : changed(f) ? ' · 请先保存开关变更' : '');
    }
    async function sdCommand(ui, panel, command) {
        const f = ui.findFeature('sdAudio');
        if (sdPage !== loadSequence || !f?.compiled || !AppState.isDeveloperModeEnabled() || !panel.isConnected ||
            !['sdplay','stop','status'].includes(command) || (sdBusy && (command !== 'stop' || sdBusy === 'stop')) ||
            (command === 'sdplay' && !sdCanPlay(ui, f))) return;
        const id = ++sdRequest, page = loadSequence;
        sdBusy = command;
        syncSdPanel(ui);
        let reply;
        try { reply = await apiPost('/api/features/audio', {command}); } catch (_) {}
        if (page !== loadSequence || id !== sdRequest || !panel.isConnected || ui.findFeature('sdAudio') !== f) return;
        sdBusy = '';
        const state = reply?.data;
        if (reply?.success === true && typeof state?.enabled === 'boolean' && typeof state.active === 'boolean' &&
            typeof state.state === 'string' && (command === 'status' || state.accepted === true)) {
            f.sdMediaState = state.state;
            f.sdPlaybackActive = state.active;
            sdMismatch = f.active !== state.enabled;
        } else {
            delete f.sdMediaState;
            delete f.sdPlaybackActive;
        }
        ui.renderFeatureList();
    }
    /* ext:sdAudio:end */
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
                document.getElementById('features-config-btn')?.addEventListener('click', () => this.applyFeatureConfig(false));
            }
            const filter = document.getElementById('features-filter');
            if (filter) filter.value = '';
            this.loadFeatureStatus();
            // 应用开发模式状态（按钮禁用/提示显示）
            this.applyDeveloperModeState(document.getElementById('features-page') || document);
        },

        loadFeatureStatus(readback, result) {
            const seq = ++loadSequence;
            /* ext:sdAudio:start */
            sdPage = seq;
            sdRequest++;
            sdBusy = '';
            sdMismatch = false;
            const music = document.getElementById('feature-sd-play');
            if (music) music.classList.add('fb-hidden');
            /* ext:sdAudio:end */
            /* feature-audio:start */
            const audioPanel = document.getElementById('feature-audio');
            if (audioPanel) audioPanel.classList.add('fb-hidden');
            /* feature-audio:end */
            this._featureState = null;
            this._featureDirty = false;
            const config = document.getElementById('features-config-btn');
            if (config) { config.disabled = true; config.textContent = '保存'; }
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
            const get = typeof apiGetFresh === 'function' ? apiGetFresh : apiGet;
            return get('/api/features/status', readback ? {readback: seq} : undefined)
                .then(function(res) {
                    if (seq !== loadSequence) return;
                    if (!res?.success || !Array.isArray(res.data?.features)) throw new Error('load failed');
                    self._featureState = res.data.features;
                    self._featureState.forEach(function(f) {
                        f.savedUserEnabled = !!f.userEnabled;
                    });
                    self.renderFeatureList();
                    self.updateRamMonitor(res.data.summary);
                    if (readback) {
                        const ok = Object.keys(readback).every(key =>
                            self.findFeature(key)?.userEnabled === readback[key].enabled);
                        if (!ok) Notification.warning('回读与所选不一致，已显示设备当前配置');
                        else if (result?.requiresRestart || self._featureState.some(pendingRestart))
                            Notification.warning('配置已回读，请重启后确认生效');
                        else if (result?.requiresRestart !== false || Object.values(result).some(v =>
                            v?.cleanupPending || v?.applied === false))
                            Notification.warning('配置已回读，部分功能状态待确认');
                        else Notification.success('配置已保存并回读，请核对运行状态');
                        AppState.applyFeatureMenuVisibility?.(res);
                    }
                    /* feature-audio:start */
                    if (audioPanel && self.findFeature('audio')?.compiled && AppState.isDeveloperModeEnabled()) {
                        bindLocalAudio(audioPanel);
                        audioPanel.classList.remove('fb-hidden');
                        audioCommand(audioPanel, 'status');
                    }
                    /* feature-audio:end */
                })
                .catch(function() {
                    if (seq === loadSequence && list) list.innerHTML = '<div class="message message-error">' +
                        (readback ? '设备返回保存成功，回读失败，请刷新确认' : '功能状态加载失败，请刷新重试') + '</div>';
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
            if (changes) {
                // Hidden bundle members are counted in their parent's ramB.
                const selected = this._featureState.filter(f => f.name && f.compiled && f.userEnabled);
                const bytes = selected.reduce((sum, f) => sum + (Number.isFinite(f.ramB) && f.ramB >= 0 ? f.ramB : NaN), 0);
                changes.textContent = this._featureDirty ? '待保存：' + this._featureState.filter(f => f.name && changed(f))
                    .map(f => (f.userEnabled ? '启用' : '停用') + f.name).join('、') +
                    ' · 所选 RAM 估算 ' + formatRam(bytes) : '';
            }
            this.applyFeatureDeveloperModeState(list);
        },

        // 按 group 分组渲染功能表格
        renderGroupTables(features) {
            var self = this;
            const filter = document.getElementById('features-filter')?.value;
            var groups = Object.create(null);
            features.forEach(function(f) {
                if (!f.name || (filter === 'enabled' && !f.userEnabled) ||
                    (filter === 'compiled' && !f.compiled) || (filter === 'excluded' && f.compiled) ||
                    (filter === 'restart' && !pendingRestart(f)) ||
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
            if (!f.name) return '';
            var attached = this.getAttachedFeatures(f.key);
            var bundleCompiled = attached.every(function(child) { return child.compiled; });
            var bundleEnabled = attached.every(function(child) { return child.userEnabled; });
            const parent = f.dependsOn && this.findFeature(f.dependsOn);
            const blocked = f.dependsOn && f.key !== 'voiceChat' && (!parent?.userEnabled || !parent.compiled);
            var locked = !!f.locked || !f.compiled || !bundleCompiled || !!blocked || attached.some(child => child.locked);
            var disabledAttr = locked ? ' disabled data-feature-locked="true"' : '';
            var checked = f.userEnabled && bundleEnabled ? ' checked' : '';
            var rowClass = locked ? ' class="feature-row-locked"' : '';
            if (blocked && parent && !document.getElementById('features-filter')?.value) rowClass = ' class="fb-hidden"';
            var dep = f.hwDep || '';
            if (f.dependsOn) dep += (dep ? ' / ' : '') + '依赖 ' + (parent?.name || f.dependsOn);
            /* feature-audio:start */
            if (f.key === 'audio' && f.compiled) {
                if (f.lastError) dep += ' · ' + f.lastError;
                if (Number.isInteger(f.busyDrops) && f.busyDrops > 0) dep += ' · 忙时忽略 ' + f.busyDrops + ' 次';
            }
            /* feature-audio:end */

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
            if (locked && !(blocked && pendingSave)) {
                statusText = !f.compiled ? '未编译入固件' : !bundleCompiled ? '附属能力未编译' :
                    blocked ? '依赖功能受限' : '已编译 · 已锁定';
                statusClass = 'status-badge status-badge-warning';
            /* feature-audio:start */
            } else if (f.key === 'audio' && f.instanceState === 'cleanup_pending') {
                statusText = '资源释放失败 · 自动重试中';
                statusClass = 'status-badge status-badge-warning';
            /* feature-audio:end */
            } else if (pendingSave) {
                statusText = selected ? '待保存 · 启用' : '待保存 · 停用';
                statusClass = 'status-badge status-badge-warning';
            /* feature-audio:start */
            } else if (f.key === 'audio' && (f.toneState === 'stopping' ||
                (!selected && f.instanceState === 'running'))) {
                statusText = '正在停止提示音';
            /* feature-audio:end */
            } else if (pendingRestart(f)) {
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
            /* feature-audio:start */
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
            /* feature-audio:end */
            } else if (selected && f.active === true) {
                statusText = f.onDemand ? '已准入 · 按需使用' : '已准入';
            } else if (selected) {
                statusText = '启用状态待确认';
                statusClass = 'status-badge status-badge-warning';
            } else if (f.active) {
                statusText = '停用状态待确认';
                statusClass = 'status-badge status-badge-warning';
            }

            const reason = locked && f.lockReason !== 'Not compiled into firmware' && f.lockReason ||
                f.runtimeDisableReason || limitedChild?.runtimeDisableReason;
            dep = [f.compiled && f.requiresRestart && '需重启', f.compiled && observation(f),
                reason, dep].filter(Boolean).join(' · ');
            /* ext:sdBackground:start */
            if (f.compiled && f.key === 'sdBackground') dep = [sdBackgroundText(f.sdMediaState), dep].filter(Boolean).join(' · ');
            /* ext:sdBackground:end */
            /* ext:sdAudio:start */
            if (f.compiled && f.key === 'sdAudio') dep = [sdAudioText(f), dep].filter(Boolean).join(' · ');
            /* ext:sdAudio:end */
            return '<tr' + rowClass + ' data-feature-key="' + escapeHtml(f.key) + '">' +
                '<td>' + escapeHtml(f.name) + '</td>'
                + '<td class="feature-state"><span class="' + statusClass + '" title="准入不代表实例已初始化。Flash/RAM 为估算，不是实测占用。">' + statusText + '</span></td>'
                + '<td class="feature-resource" data-feature-resource="flash">' + (f.compiled && Number.isFinite(f.flashKB) && f.flashKB >= 0 ? f.flashKB + 'KB' : '--') + '</td>'
                + '<td class="feature-resource" data-feature-resource="ram">' + (f.compiled ? formatRam(f.ramB) : '--') + '</td>'
                + '<td class="feature-dependency" data-feature-resource="dependency">' + escapeHtml(dep || '-') + '</td>'
                + '<td><label class="toggle-switch">'
                + '<input type="checkbox" aria-label="' + escapeHtml(f.name) + '" data-feature-toggle="' + escapeHtml(f.key) + '"' + checked + disabledAttr + '>'
                + '<span class="toggle-slider"></span></label></td>'
                + '</tr>';
        },

        async onFeatureToggle(key, enabled) {
            var f = this.findFeature(key);
            if (!f || f.locked || !f.compiled || this._featureSaving ||
                this.getAttachedFeatures(key).some(child => !child.compiled || child.locked)) return;
            /* feature-audio:start */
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
                if (!confirmed || seq !== loadSequence || this.findFeature(key) !== f || this._featureSaving ||
                    !AppState.isDeveloperModeEnabled()) return;
                if (needsAudio) audio.userEnabled = true;
                if (stopVoice) voice.userEnabled = false;
            }
            /* feature-audio:end */
            /* ext:microRos:start */
            if (key === 'microRos' && enabled) {
                const robot = this.findFeature('robot');
                if (!robot?.compiled || !robot.userEnabled) return;
            }
            if (key === 'robot' && !enabled) {
                const ros = this.findFeature('microRos');
                if (ros?.compiled && !ros.locked) ros.userEnabled = false;
            }
            /* ext:microRos:end */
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
            if (free8El) free8El.textContent = Number.isFinite(summary?.free8KB) && summary.free8KB >= 0 ? summary.free8KB + 'KB' : '--';
            if (largest8El) largest8El.textContent = Number.isFinite(summary?.largest8KB) && summary.largest8KB >= 0 ? summary.largest8KB + 'KB' : '--';
            if (activeEl) {
                activeEl.textContent = Number.isFinite(summary?.activeRamB) && summary.activeRamB >= 0 ? (summary.activeRamB / 1024).toFixed(1) + 'KB' : '--';
                activeEl.title = '已准入功能的静态 RAM 估算，不代表实例实际占用或关闭后的释放量';
            }
        },

        // 功能配置的备份/迁移统一走设备配置页（高级配置）的配置转移模块，
        // 本页不再提供重复的导入/导出入口

        async applyFeatureConfig(reboot = true) {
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
            if (seq !== loadSequence || this._featureSaving || !this._featureDirty || !AppState.guardDeveloperModeAction()) return;

            // A partial update preserves other clients' choices and avoids
            // reapplying untouched feature switches (including camera state).
            var body = { features: Object.create(null) };
            (this._featureState || []).forEach(function(f) {
                if (changed(f) && f.compiled && !f.locked) body.features[f.key] = { enabled: !!f.userEnabled };
            });
            var saveBtn = document.getElementById(reboot ? 'features-save-btn' : 'features-config-btn');
            this._featureSaving = true;
            this.applyFeatureDeveloperModeState();
            saveBtn.textContent = '保存中...';
            // 后端 features/* POST 通过 onData 回调累积原始 body 并 deserializeJson：
            // 必须用 JSON Content-Type（apiPostJson）；apiPost 的表单编码 body
            // 走参数解析路径不触发 onData，会得到空 body 返回 400 Missing JSON body
            const res = await (reboot ? apiPostJson('/api/features/apply', body) :
                apiPostJson('/api/features/config', body)).catch(() => null);
            if (seq !== loadSequence) return;
            saveBtn.textContent = reboot ? '保存并重启' : '保存';
            if (!res?.success) {
                this._featureSaving = false;
                this.applyFeatureDeveloperModeState();
                Notification.error(res?.error || res?.message || '保存结果未确认，请刷新核对');
                return;
            }
            if (!reboot) return this.loadFeatureStatus(body.features, res.data);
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
            for (const id of ['features-save-btn', 'features-config-btn']) {
                const saveBtn = document.getElementById(id);
                if (!saveBtn) continue;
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
            /* ext:sdAudio:start */
            syncSdPanel(this);
            /* ext:sdAudio:end */
            var devHint = document.getElementById('feature-dev-mode-hint');
            if (devHint) devHint.classList.toggle('fb-hidden', !disabled);
        }
    });
})();
