(function () {
    'use strict';

    var leaving = false;
    var latestConfig = { runtimeReason: 'not_loaded' };
    var lifecycleGeneration = 0;
    var pagehideHandler = null;
    var visibilityHandler = null;
    var connectorStatusHandler = null;
    var PAIRING_CODE_TTL_MS = 5 * 60 * 1000;
    var STATUS_REFRESH_MS = 30000;
    var statusRefreshTimer = null;
    var ONBOARDING_QUERY_PARAM = 'onboarding';
    var PAIRING_MESSAGE_TYPE = 'fastbee.device-ai.pairing.v1';
    var pairingCode = '';
    var pairingDeadline = 0;
    var registeredExpiry = 0;
    var pairingBusy = false;
    var pairingGeneration = 0;
    var pairingTickTimer = null;
    var pairingExpireTimer = null;
    var handoffQueryId = '';
    var pairingHandoff = null;
    var voiceRequest = null;
    /* mcp-voice:start */
    var voiceAvailable = false;
    var binding = null;
    var voiceQuery = 0;
    var voiceTimer = null;
    /* mcp-voice:end */
    var DEFAULT_MCP_CLOUD_URL = 'https://ca.fastbee.cn';
    var DEFAULT_ONLINE_URL = 'https://www.fastbee.cn/doc/ai-assistant.html';

    function byId(id) { return document.getElementById(id); }
    function errorMessage(error) {
        var data = error && error.data;
        return (error && error.message) || (data && (data.error || data.message)) ||
            (error && error.error) || 'AI_REQUEST_FAILED';
    }
    function unwrap(response) {
        if (!response || response.success !== true) {
            var error = new Error((response && (response.error || response.code)) || 'AI_REQUEST_FAILED');
            error.data = response;
            throw error;
        }
        return response.data === undefined ? response : response.data;
    }
    function setStatus(id, text, error) {
        var element = byId(id);
        if (!element) return;
        element.textContent = text || '';
        element.classList.toggle('u-text-danger', !!error);
    }
    function connectorStatusSnapshot() {
        if (!window.FastBeeAiMcpConnector || typeof FastBeeAiMcpConnector.status !== 'function') return {};
        return FastBeeAiMcpConnector.status() || {};
    }
    function trimUrl(value) { return String(value || '').replace(/\/+$/, ''); }
    function setMcpState(state, detail) {
        var labels = {
            MCP_UNAVAILABLE: 'MCP 配置不可用', MCP_UNPAIRED: '未配对',
            CONNECTING: '配对中', MCP_READY: '已配对',
            DEGRADED: '连接异常', SESSION_EXPIRED: '会话已过期'
        };
        var failed = state === 'DEGRADED' || state === 'SESSION_EXPIRED' || state === 'MCP_UNAVAILABLE';
        setStatus('ai-mcp-state', labels[state] || state, failed);
        setStatus('ai-mcp-state-detail', detail || '', failed);
        var badge = byId('ai-mcp-state');
        if (badge) {
            badge.classList.toggle('badge-success', state === 'MCP_READY');
            badge.classList.toggle('badge-warning', state !== 'MCP_READY');
        }
    }
    function onlineDeploymentMismatch() {
        var online = trimUrl(latestConfig.onlineAssistantUrl);
        if (!online) return 'missing';
        var mcp = trimUrl(latestConfig.mcpBaseUrl);
        if (mcp && mcp !== DEFAULT_MCP_CLOUD_URL && online === DEFAULT_ONLINE_URL) return 'mismatch';
        return '';
    }
    function connectorServiceChanged(status) {
        return status.paired === true && !!status.cloudBase &&
            trimUrl(status.cloudBase) !== trimUrl(latestConfig.mcpBaseUrl);
    }
    function syncCustomService() {
        var details = byId('ai-custom-service');
        if (!details) return;
        var cloud = trimUrl(latestConfig.mcpBaseUrl);
        if ((cloud && cloud !== DEFAULT_MCP_CLOUD_URL) || onlineDeploymentMismatch()) details.open = true;
    }
    function startStatusRefresh() {
        if (statusRefreshTimer) clearInterval(statusRefreshTimer);
        statusRefreshTimer = window.setInterval(function () {
            if (!leaving) syncOnlineEntry();
        }, STATUS_REFRESH_MS);
    }
    function stopStatusRefresh() {
        if (!statusRefreshTimer) return;
        clearInterval(statusRefreshTimer);
        statusRefreshTimer = null;
    }
    /* mcp-voice:start */
    function voiceOrigin() {
        if (!voiceAvailable || !latestConfig.mcpConfigBridge || leaving) return '';
        var base = trimUrl(latestConfig.mcpBaseUrl);
        try { return base.startsWith('https://') && new URL(base).origin === base ? base : ''; }
        catch (_) { return ''; }
    }
    /* mcp-voice:end */
    function clearEnterpriseFields() {
        for (var id of ['ai-voice-code', 'ai-voice-license']) {
            var field = byId(id);
            if (field) field.value = '';
        }
        setStatus('ai-voice-pair-status', '');
    }
    function cancelVoiceHandoff() {
        /* mcp-voice:start */
        voiceQuery++;
        clearTimeout(voiceTimer);
        voiceRequest = null;
        /* mcp-voice:end */
        var read = byId('ai-voice-read-status');
        if (read) read.checked = false;
        setStatus('ai-voice-status', '');
        var connector = window.FastBeeAiMcpConnector;
        if (connector && connector.cancelEnterprisePair) connector.cancelEnterprisePair();
        if (connector && connector.cancelVoiceTrial) connector.cancelVoiceTrial();
        clearEnterpriseFields();
    }
    function showVoice(element, show) {
        if (!element) return;
        element.hidden = !show;
        element.classList.toggle('is-hidden', !show);
        element.disabled = !show || !!voiceRequest;
    }
    /* mcp-voice:start */
    // Poll a pending write only. An unknown result never resubmits the authorization.
    var wakeWord = /^[\u4e00-\u9fff]{3,6}$/;
    async function refreshVoice(command, attempts, word, enabled) {
        if (!latestConfig.voiceBinding || leaving || document.hidden) return;
        clearTimeout(voiceTimer);
        var query = ++voiceQuery;
        var data;
        try {
            data = unwrap(await apiPost('/api/features/voice', enabled != null ? {command, enabled: enabled ? '1' : '0'} :
                word ? {command, word} : {command}, 4000));
        } catch (_) {}
        if (query !== voiceQuery) return;
        var wake = data?.wake, state = byId('ai-wake-state');
        if (state && (wake || word || command === 'wakeClear' || enabled != null)) {
            if (!wake || !wakeWord.test(wake.word) || !/^(off|ready|learning|retry|listening|awake|failed)$/.test(wake.state) ||
                typeof wake.enabled !== 'boolean' || !Number.isInteger(wake.count) || wake.count < 0 || wake.count > 3 ||
                !Number.isInteger(wake.remainingMs) || wake.remainingMs < 0 ||
                (enabled != null && enabled !== wake.handsFree) ||
                (word && (wake.word !== word || wake.state !== 'learning')) ||
                (command === 'wakeClear' && (wake.enabled || wake.state !== 'off' || wake.count))) data = null;
            else {
                byId('ai-wake-word').value = wake.word;
                setStatus('ai-wake-state', (wake.enabled ? '已启用 · ' : '') + state.dataset[wake.state] +
                    ' · ' + wake.count + '/3' + (wake.remainingMs ? ' · 刷新时剩余 ' + Math.ceil(wake.remainingMs / 1000) + ' 秒' : ''));
            }
        }
        binding = data && typeof data.bound === 'boolean' && typeof data.pending === 'boolean' &&
            typeof data.failed === 'boolean' ? data : null;
        if (binding && binding.pending && attempts > 0) {
            voiceTimer = setTimeout(function () { refreshVoice('status', attempts - 1); }, 1500);
        }
        syncOnlineEntry();
    }
    async function localVoice(command, button) {
        var forget = command === 'forget', learn = command === 'wakeLearn';
        if (!binding || binding.pending || voiceRequest || document.hidden ||
            (forget ? !binding.bound : !binding.wake || !AppState.isDeveloperModeEnabled())) return;
        var word = learn && byId('ai-wake-word').value;
        var hands = command === 'wakeHandsFree', enabled = hands ? false : null;
        if (hands && binding.wake.handsFree !== true) return;
        if (learn && (!voiceAvailable || !binding.bound)) return;
        if (learn && !wakeWord.test(word)) return setStatus('ai-wake-state', byId('ai-wake-state').dataset.invalid, true);
        var request = voiceRequest = {local:true};
        syncOnlineEntry();
        try {
            var consent = enabled === false || await FBConfirm({title:button.textContent, message:(word ? '「' + word + '」' : '') + button.dataset.confirm,
                confirmText:forget ? '确认解除' : '确认'});
            if (consent === true && voiceRequest === request && (forget || AppState.isDeveloperModeEnabled()))
                await refreshVoice(command, 0, word, enabled);
        } finally {
            if (voiceRequest === request) {
                voiceRequest = null;
                syncOnlineEntry();
            }
        }
    }
    function renderVoice(status, button) {
        var panel = byId('ai-voice-enterprise');
        if (!panel) return;
        var connector = window.FastBeeAiMcpConnector;
        var base = voiceOrigin();
        var supported = latestConfig.voiceBinding === true;
        var bound = binding && binding.bound;
        var free = !supported || (binding && !binding.pending && !bound);
        var ready = !!(free && base && connector && connector.canStartVoiceTrial && connector.canStartVoiceTrial(base));
        showVoice(byId('ai-voice-panel'), base || supported);
        showVoice(byId('ai-voice-refresh'), supported);
        showVoice(byId('ai-voice-bind'), ready && supported && connector.bindVoice);
        showVoice(byId('ai-voice-forget'), bound && !binding.pending);
        showVoice(byId('ai-wake'), binding?.wake && AppState.isDeveloperModeEnabled());
        var hands = byId('ai-wake-handsfree'), wake = binding?.wake;
        if (hands) {
            showVoice(hands, bound && wake?.handsFree === true && AppState.isDeveloperModeEnabled());
            hands.textContent = '关闭免提';
        }
        var learn = byId('ai-wake-learn');
        if (learn) learn.disabled = !bound || binding.pending || !voiceAvailable;
        showVoice(button, ready);
        byId('ai-voice-binding')?.classList.toggle('u-note-card', !!bound);
        setStatus('ai-voice-binding', !supported ? '' :
            !binding ? '设备状态未知，请刷新状态核对。' :
            binding.pending ? '正在核验绑定，稍后可刷新状态。' :
            bound ? (!voiceAvailable ? '本机已绑定。请先启用音频和 AI 语音助手。' :
                binding.failed ? (binding.speech?.reason === 'NETWORK' ?
                    '本机已绑定。上次对话失败，请联网后在触屏重试。' :
                    '本机已绑定。上次对话失败，请在设备屏幕查看结果。') :
                wake?.handsFree ? '本机已绑定，免提已开启。每次提问前请先说唤醒词。' :
                '本机已绑定，可关闭网页。进入触屏「语音对话」，按住说话，松开发送。免提需在触屏确认。') :
            binding.failed ? '本机未绑定，请检查网络及云端授权。' :
            !voiceAvailable ? '请先在功能配置中启用音频和 AI 语音助手。' :
            ready ? '企业会话已连接。绑定一次，今后无需打开网页。' :
            status.selfService ? '当前为自助会话。首次绑定需要切换到企业会话。' :
            status.paired ? '请确认企业会话已连接，等待云端响应。' :
            '首次绑定需要连接企业会话。', !!(binding && binding.failed));
        var scope = byId('ai-voice-scope');
        var read = byId('ai-voice-read-status');
        // 旧版缓存的片段没有只读选项。允许继续普通问答，绝不推断已同意。
        if (scope && read) {
            scope.hidden = !ready;
            scope.classList.toggle('is-hidden', !ready);
            read.disabled = button.disabled;
            if (read.disabled) read.checked = false;
        }
        if (!ready && !(voiceRequest && voiceRequest.local)) {
            if (voiceRequest && connector) connector.cancelVoiceTrial();
            voiceRequest = null;
            setStatus('ai-voice-status', '');
        }
        panel.hidden = !free || !base || !connector || (status.paired && !status.selfService);
        panel.classList.toggle('is-hidden', panel.hidden);
        var fields = byId('ai-voice-credentials');
        if (panel.hidden || status.paired) {
            fields.open = false;
            clearEnterpriseFields();
        }
        showVoice(fields, !status.paired);
        showVoice(byId('ai-voice-switch'), !panel.hidden && status.paired && status.selfService && !pairingBusy);
        byId('ai-voice-pair').disabled = !base || !!status.paired || pairingBusy;
        setStatus('ai-voice-pair-guide', '仅首次连接需要填写。配对信息将发送到 ' + base + '。');
    }
    async function pairEnterprise() {
        var base = voiceOrigin();
        if (!base || pairingBusy || connectorStatusSnapshot().paired || document.hidden) return;
        var code = byId('ai-voice-code').value.trim();
        var license = byId('ai-voice-license').value.trim();
        if (!code || !license) return setStatus('ai-voice-pair-status', '请填写企业一次性配对码和公司授权码。', true);
        clearEnterpriseFields();
        var generation = ++pairingGeneration;
        pairingBusy = true;
        syncOnlineEntry();
        setStatus('ai-voice-pair-status', '正在连接企业会话…');
        try {
            var result = await FastBeeAiMcpConnector.pair(base, code, license);
            if (generation !== pairingGeneration || leaving || base !== voiceOrigin()) return;
            if (!result.ok || !FastBeeAiMcpConnector.start()) throw new Error('PAIR_FAILED');
            setMcpState('MCP_READY', '');
            setPairingStatus('已配对，云端连接确认后可使用语音功能。');
        } catch (_) {
            if (generation === pairingGeneration) setStatus('ai-voice-pair-status', '企业配对失败，请核对服务地址和配对信息。', true);
        } finally {
            if (generation === pairingGeneration) {
                pairingBusy = false;
                renderPairing();
                syncOnlineEntry();
            }
        }
    }
    async function startVoiceTrial(persistent) {
        var base = voiceOrigin();
        var connector = window.FastBeeAiMcpConnector;
        if (!base || voiceRequest || !connector.canStartVoiceTrial(base) ||
            (persistent && !latestConfig.voiceBinding) ||
            (latestConfig.voiceBinding && (!binding || binding.bound || binding.pending))) return;
        var read = byId('ai-voice-read-status');
        var scope = byId('ai-voice-scope');
        var readStatus = !!(scope && !scope.hidden && read && !read.disabled && read.checked === true);
        var request = voiceRequest = {};
        syncOnlineEntry();
        try {
            var consent = await FBConfirm(persistent ? {
                title: '绑定独立语音', message: byId('ai-voice-bind').dataset.confirm + base, confirmText: '同意并绑定'
            } : {
                title: '开启语音试用',
                message: '设备通过核验后，在屏幕上按住说话，松开后录音将上传至 ' + base +
                    ' 进行语音识别和 AI 对话。' + (readStatus ?
                        '本次试用仅允许查询本机最近有效的 MQTT 连接状态和可用内存，不允许控制设备。' :
                        '本次不授权读取设备状态。'),
                confirmText: '同意并继续'
            });
            if (consent !== true || request !== voiceRequest || base !== voiceOrigin()) return;
            setStatus('ai-voice-status', '正在申请本次语音授权…');
            if (persistent) {
                if (!await connector.bindVoice(base, consent)) throw new Error('VOICE_FAILED');
                if (request === voiceRequest) {
                    request.local = true;
                    setStatus('ai-voice-status', '');
                    await refreshVoice('status', 12);
                }
                return;
            }
            if (!await connector.startVoiceTrial(base, consent, readStatus)) throw new Error('VOICE_FAILED');
            if (request === voiceRequest) setStatus('ai-voice-status', '已提交云端核验请求，请在设备屏幕查看结果。');
        } catch (_) {
            if (request === voiceRequest) setStatus('ai-voice-status', '语音授权未确认，请检查设备屏幕和云端连接。', true);
        } finally {
            if (request === voiceRequest) {
                voiceRequest = null;
                syncOnlineEntry();
            }
        }
    }
    /* mcp-voice:end */
    function syncVoice(status) {
        /* mcp-voice:start */
        var button = byId('ai-voice-trial');
        if (button) return renderVoice(status, button);
        /* mcp-voice:end */
        // A cached fragment can outlive a firmware change. Never attach a
        // pairing handler to stale controls or leave credentials visible.
        if (!byId('ai-voice-panel')) return;
        for (var id of ['ai-voice-panel', 'ai-voice-enterprise', 'ai-voice-switch', 'ai-voice-pair'])
            showVoice(byId(id), false);
        var fields = byId('ai-voice-credentials');
        if (fields) fields.open = false;
        clearEnterpriseFields();
    }
    function enterpriseSession(status) {
        return status.paired === true && status.selfService === false && status.sessionExpiresAt > Date.now();
    }
    function syncGrant(status) {
        if (!pairingCode) return;
        // Older servers provide no grant identity. Do not infer redemption from connectivity.
        var state = registeredExpiry && registeredExpiry === status.pairingCodeExpiresAt
            ? status.pairingCodeStatus : '';
        var message = state === 'REDEEMED' ? '配对码已使用。请保持本页打开。'
            : state === 'LOCKED' ? '配对码已锁定。请更新配对码。'
            : state === 'EXPIRED' || Date.now() >= pairingDeadline ? '配对码已过期。请更新配对码。'
            : !status.paired || enterpriseSession(status) || connectorServiceChanged(status) ||
                status.sessionExpiresAt <= Date.now() ? '配对会话已变更。请重新配对。' : '';
        if (!message) return;
        pairingCode = '';
        pairingDeadline = registeredExpiry = 0;
        clearPairingTimers();
        renderPairing();
        setPairingStatus(message, state !== 'REDEEMED');
    }
    function syncOnlineEntry() {
        var status = connectorStatusSnapshot();
        syncVoice(status);
        var background = byId('ai-background-state');
        var selfService = status.selfService === true;
        if (background) {
            background.textContent = selfService ? '后台保持连接：页面打开期间自动开启' : '后台运行授权：' +
                (status.backgroundAllowed === true ? '已允许' : '未允许');
        }
        if (!byId('ai-online-card')) return;
        var available = latestConfig.mcpConfigBridge === true;
        var paired = status.paired === true && !!status.deviceId;
        var backgroundToggle = byId('ai-background-allow');
        var backgroundControl = byId('ai-background-control');
        if (backgroundControl) {
            backgroundControl.hidden = selfService;
            backgroundControl.classList.toggle('is-hidden', selfService);
            backgroundControl.classList.toggle('fb-hidden', selfService);
        }
        if (backgroundToggle) {
            backgroundToggle.checked = status.backgroundAllowed === true;
            backgroundToggle.disabled = selfService || !paired;
        }
        var mismatch = onlineDeploymentMismatch();
        var serviceChanged = connectorServiceChanged(status);
        var unreachable = paired && status.state === 'unreachable';
        var button = byId('ai-open-online');
        if (button) button.disabled = !(available && paired && !mismatch && !serviceChanged && !unreachable);
        var resume = byId('ai-mcp-resume');
        if (resume) resume.classList.toggle('is-hidden', !(available && paired && !status.running));
        var disconnect = byId('ai-mcp-disconnect');
        if (disconnect) disconnect.classList.toggle('is-hidden', !paired);
        var refresh = byId('ai-pairing-refresh');
        var enterprise = enterpriseSession(status);
        if (refresh) refresh.disabled = serviceChanged || pairingBusy || enterprise;
        syncGrant(status);
        if (enterprise) setPairingStatus('当前为企业会话。切换到个人配对前请先断开。');
        var heartbeatError = /^[A-Z][A-Z0-9_]{1,63}$/.test(status.lastHeartbeatError || '')
            ? status.lastHeartbeatError : '';
        var heartbeatFailed = paired && !!heartbeatError;
        var heartbeatConfirmed = paired && status.running === true && !heartbeatFailed &&
            status.lastHeartbeatAt > 0 && status.lastHeartbeatAt <= Date.now() && Date.now() - status.lastHeartbeatAt <= 90000;
        var title = byId('ai-online-title');
        if (title) {
            title.textContent = !available ? 'MCP 配置不可用'
                : serviceChanged ? '服务地址已变更，需要重新配对'
                : heartbeatFailed ? '云端连接异常'
                : unreachable ? '设备暂不可达'
                : heartbeatConfirmed ? '设备已连接，可以开始使用'
                : paired ? (status.running === true ? '正在确认云端连接' : '已配对，连接器未运行')
                /* mcp-voice:start */
                : binding && binding.bound ? '网页助手未连接'
                /* mcp-voice:end */
                : '先配对当前设备';
        }
        var guide = byId('ai-online-guide');
        if (guide) {
            guide.classList.toggle('u-text-danger', !!mismatch || serviceChanged || heartbeatFailed);
            guide.textContent = !available ? '当前固件未编译 MCP 配置桥。'
                : mismatch ? 'onlineAssistantUrl 未同步替换，禁止打开。'
                : serviceChanged ? '请断开旧会话，再使用新服务地址生成配对码。'
                : heartbeatFailed ? '云端心跳失败（' + heartbeatError + '）。请检查网络，恢复当前会话或更新配对码后重试。'
                : unreachable ? '请检查设备供电和局域网连接，恢复后再试。'
                : paired && status.running !== true ? selfService ? '连接器未运行，请恢复当前会话；页面打开期间会自动保持后台连接。'
                : '连接器未运行。请恢复当前会话；需要切换页面时显式允许后台保持连接。'
                : enterprise ? '企业设备请从管理后台进入对话。请保持本页打开。'
                : paired && !heartbeatConfirmed ? '正在等待云端心跳。请保持本页打开。'
                : paired ? '请保持本页打开。返回初始化向导或在线助手填写设备编号和配对码。'
                /* mcp-voice:start */
                : binding && binding.bound ? '触屏对话无需网页连接。如需在线助手，点击下方“更新配对码”。'
                /* mcp-voice:end */
                : '配对码登记成功后即可打开在线助手。';
        }
        syncCustomService();
        renderPairing();
    }
    function readHandoffQuery() {
        if (!window.location.search) return '';
        var params = new URLSearchParams(window.location.search);
        var value = params.get(ONBOARDING_QUERY_PARAM);
        if (value === null) return '';
        window.history.replaceState({}, document.title, window.location.href.split(/[?#]/)[0]);
        return /^[0-9a-f]{32}$/.test(value) ? value : '';
    }
    function handoffTargetOrigin() {
        var parsed;
        try {
            parsed = new URL(String(latestConfig.onlineAssistantUrl || ''));
        } catch (error) {
            return '';
        }
        if (parsed.protocol !== 'https:') return '';
        return parsed.origin;
    }
    function preparePairingHandoff() {
        pairingHandoff = null;
        if (!handoffQueryId || leaving) return;
        var origin = handoffTargetOrigin();
        if (!origin) return;
        pairingHandoff = { handoffId: handoffQueryId, targetOrigin: origin };
    }
    function sendPairingHandoff(deviceId) {
        var handoff = pairingHandoff;
        if (!handoff || leaving) return false;
        syncGrant(connectorStatusSnapshot());
        if (!pairingCode || !pairingDeadline || Date.now() >= pairingDeadline) {
            setPairingStatus('配对码尚未登记成功；请先更新配对码再打开在线助手。', true);
            return false;
        }
        var opener = window.opener;
        if (!opener || typeof opener.postMessage !== 'function') return false;
        try {
            opener.postMessage({
                type: PAIRING_MESSAGE_TYPE,
                handoffId: handoff.handoffId,
                deviceId: deviceId,
                code: pairingCode
            }, handoff.targetOrigin);
        } catch (error) {
            setPairingStatus('在线交接发送失败；请手动复制配对码完成配对。', true);
            return false;
        }
        pairingHandoff = null;
        handoffQueryId = '';
        try { window.opener = null; } catch (error) { }
        setPairingStatus('配对码已发送到在线助手页面；如未完成请手动复制。');
        return true;
    }
    function openOnlineAssistant(button) {
        if (button && button.disabled) return;
        var status = connectorStatusSnapshot();
        var deviceId = status.deviceId;
        if (!(latestConfig.mcpConfigBridge === true && status.paired === true && deviceId) ||
            onlineDeploymentMismatch() || connectorServiceChanged(status)) {
            syncOnlineEntry();
            return;
        }
        if (pairingHandoff && window.opener) {
            if (window.FastBeeAiMcpConnector && FastBeeAiMcpConnector.setBackgroundAllowed) {
                FastBeeAiMcpConnector.setBackgroundAllowed(true);
            }
            syncOnlineEntry();
            sendPairingHandoff(deviceId);
            return;
        }
        var target = String(latestConfig.onlineAssistantUrl || DEFAULT_ONLINE_URL).split(/[?#]/)[0];
        if (window.FastBeeAiMcpConnector && FastBeeAiMcpConnector.setBackgroundAllowed) {
            FastBeeAiMcpConnector.setBackgroundAllowed(true);
        }
        syncOnlineEntry();
        window.open(target + '?deviceId=' + encodeURIComponent(deviceId), '_blank', 'noopener,noreferrer');
    }
    function setPairingStatus(text, error) { setStatus('ai-pairing-status', text, error); }
    function pairingSupported() {
        return !!(window.FastBeeAiMcpConnector &&
            typeof FastBeeAiMcpConnector.pairDeviceGenerated === 'function' &&
            typeof FastBeeAiMcpConnector.registerDevicePairingCode === 'function');
    }
    function updatePairingCountdown() {
        var element = byId('ai-pairing-expiry');
        if (!element) return;
        var text = '';
        if (pairingCode && pairingDeadline) {
            var remain = pairingDeadline - Date.now();
            if (remain <= 0) {
                text = '已过期';
            } else {
                var total = Math.ceil(remain / 1000);
                var minutes = Math.floor(total / 60);
                var seconds = total % 60;
                text = (minutes < 10 ? '0' : '') + minutes + ':' +
                    (seconds < 10 ? '0' : '') + seconds;
            }
        }
        element.textContent = text;
        element.classList.toggle('is-hidden', !text);
    }
    function renderPairing() {
        var codeElement = byId('ai-pairing-code');
        if (!codeElement) return;
        codeElement.textContent = pairingCode || '—';
        var deviceId = connectorStatusSnapshot().deviceId || '';
        var deviceElement = byId('ai-pairing-device');
        if (deviceElement) deviceElement.textContent = deviceId || '—';
        var copyDevice = byId('ai-pairing-device-copy');
        if (copyDevice) copyDevice.disabled = !deviceId;
        var copy = byId('ai-pairing-copy');
        if (copy) copy.disabled = !pairingCode || pairingBusy;
        updatePairingCountdown();
    }
    function clearPairingTimers() {
        if (pairingTickTimer) clearInterval(pairingTickTimer);
        if (pairingExpireTimer) clearTimeout(pairingExpireTimer);
        pairingTickTimer = null;
        pairingExpireTimer = null;
    }
    function schedulePairingTimers() {
        clearPairingTimers();
        if (!pairingCode || !pairingDeadline) return;
        pairingTickTimer = setInterval(function () {
            if (!leaving) {
                syncGrant(connectorStatusSnapshot());
                updatePairingCountdown();
            }
        }, 1000);
        pairingExpireTimer = setTimeout(function () {
            pairingExpireTimer = null;
            if (!leaving) syncGrant(connectorStatusSnapshot());
        }, Math.max(0, pairingDeadline - Date.now()));
    }
    function refreshPairingCode() {
        if (!byId('ai-pairing-code')) return Promise.resolve(false);
        var current = connectorStatusSnapshot();
        if (pairingBusy || enterpriseSession(current) || connectorServiceChanged(current)) return Promise.resolve(false);
        if (!pairingSupported()) {
            setPairingStatus('连接器模块未加载，无法登记配对码。', true);
            return Promise.resolve(false);
        }
        var cloudBase = trimUrl(latestConfig.mcpBaseUrl);
        if (!cloudBase) {
            setPairingStatus('未配置 MCP 云端地址，配对码未登记。', true);
            return Promise.resolve(false);
        }
        var generation = ++pairingGeneration;
        pairingBusy = true;
        pairingCode = '';
        pairingDeadline = 0;
        clearPairingTimers();
        renderPairing();
        setPairingStatus('正在生成配对码…');
        setMcpState('CONNECTING', '');
        return apiPostJson('/api/ai/pairing-code', {}).then(unwrap).then(function (data) {
            if (generation !== pairingGeneration || leaving) return false;
            if (!data || typeof data.code !== 'string' || data.code.length !== 10) {
                throw new Error('AI_INVALID_PAIRING_CODE');
            }
            var code = data.code;
            var status = connectorStatusSnapshot();
            if (enterpriseSession(status) || connectorServiceChanged(status)) return false;
            var sessionValid = status.paired === true && !!status.deviceId &&
                status.sessionExpiresAt > Date.now() && !connectorServiceChanged(status);
            if (status.paired === true && !sessionValid && typeof FastBeeAiMcpConnector.revoke === 'function') {
                FastBeeAiMcpConnector.revoke();
            }
            var registration = sessionValid
                ? FastBeeAiMcpConnector.registerDevicePairingCode(code).then(function (registered) {
                    if (!registered || registered.ok !== true) {
                        throw new Error((registered && registered.error) || 'PAIRING_CODE_REJECTED');
                    }
                    return registered.expiresAt;
                })
                : FastBeeAiMcpConnector.pairDeviceGenerated(cloudBase, code).then(function (paired) {
                    if (!paired || paired.ok !== true) {
                        throw new Error((paired && paired.error) || 'MCP_PAIR_FAILED');
                    }
                    if (generation !== pairingGeneration || leaving) return false;
                    FastBeeAiMcpConnector.start();
                    return paired.pairingCodeExpiresAt;
                });
            return registration.then(function (until) {
                if (generation !== pairingGeneration || leaving) return false;
                pairingCode = code;
                registeredExpiry = Number.isSafeInteger(until) && until > 0 ? until : 0;
                pairingDeadline = registeredExpiry || Date.now() + PAIRING_CODE_TTL_MS;
                setPairingStatus('');
                setMcpState('MCP_READY', '');
                renderPairing();
                schedulePairingTimers();
                syncOnlineEntry();
                return true;
            });
        }).catch(function (error) {
            if (generation !== pairingGeneration || leaving) return false;
            pairingCode = '';
            pairingDeadline = 0;
            if (errorMessage(error) === 'CONNECTOR_SESSION_ACTIVE') {
                setPairingStatus('其他页面正在连接；90 秒后更新。', true);
            } else {
                setPairingStatus('配对失败：' + errorMessage(error) + '；请重试。', true);
            }
            setMcpState('DEGRADED', '');
            renderPairing();
            syncOnlineEntry();
            return false;
        }).finally(function () {
            if (generation === pairingGeneration) {
                pairingBusy = false;
                renderPairing();
                syncOnlineEntry();
            }
        });
    }
    function autoPairingCode() {
        if (leaving || latestConfig.mcpConfigBridge !== true || !pairingSupported()) return;
        var status = connectorStatusSnapshot();
        if (status.paired && status.sessionExpiresAt > Date.now()) {
            renderPairing();
            return;
        }
        refreshPairingCode();
    }
    function copyPairingCode() {
        syncGrant(connectorStatusSnapshot());
        if (!pairingCode || pairingBusy) return;
        copyText(pairingCode, '配对码已复制；仅本次在线连接有效。', '复制失败，请手动选择配对码复制。');
    }
    function copyDeviceId() {
        copyText(connectorStatusSnapshot().deviceId || '', '设备编号已复制。', '复制失败，请手动选择设备编号复制。');
    }
    function copyText(text, successMessage, failureMessage) {
        if (!text) return;
        if (navigator.clipboard && typeof navigator.clipboard.writeText === 'function') {
            var generation = pairingGeneration;
            function valid() {
                return !leaving && generation === pairingGeneration &&
                    (text === pairingCode && Date.now() < pairingDeadline || text === connectorStatusSnapshot().deviceId);
            }
            navigator.clipboard.writeText(text).then(function () {
                if (valid()) setPairingStatus(successMessage);
            }, function () { if (valid()) fallbackCopyText(text, successMessage, failureMessage); });
            return;
        }
        fallbackCopyText(text, successMessage, failureMessage);
    }
    function fallbackCopyText(text, successMessage, failureMessage) {
        var textarea = document.createElement('textarea');
        textarea.value = text;
        textarea.readOnly = true;
        textarea.setAttribute('style', 'position:fixed;top:0;left:0;width:1px;height:1px;padding:0;border:0;opacity:0;');
        document.body.appendChild(textarea);
        var copied = false;
        try {
            textarea.focus();
            textarea.select();
            textarea.setSelectionRange(0, textarea.value.length);
            copied = document.execCommand('copy');
        } catch (error) {
            copied = false;
        }
        textarea.remove();
        setPairingStatus(copied ? successMessage : failureMessage, !copied);
    }
    function restoreMcp() {
        if (!window.FastBeeAiMcpConnector) return false;
        var connector = FastBeeAiMcpConnector.status();
        if (!connector.paired || !connector.deviceId) {
            setMcpState('MCP_UNPAIRED', '');
            syncOnlineEntry();
            return false;
        }
        if (connector.sessionExpiresAt && connector.sessionExpiresAt <= Date.now()) {
            setMcpState('SESSION_EXPIRED', '会话已过期，正在重新配对。');
            syncOnlineEntry();
            return false;
        }
        if (connectorServiceChanged(connector)) {
            setMcpState('SESSION_EXPIRED', '服务地址已变更，请断开旧会话并重新配对。');
            syncOnlineEntry();
            return false;
        }
        FastBeeAiMcpConnector.start();
        setMcpState('MCP_READY', '');
        syncOnlineEntry();
        return true;
    }
    function prepareMcp() {
        var generation = lifecycleGeneration;
        var prepare = function () {
            if (leaving || generation !== lifecycleGeneration) return;
            restoreMcp();
            /* mcp-voice:start */
            if (latestConfig.voiceBinding && (!binding || binding.bound || binding.pending)) return;
            /* mcp-voice:end */
            autoPairingCode();
        };
        if (typeof ModuleLoader === 'undefined') prepare();
        else ModuleLoader.loadModule('ai-mcp', prepare);
    }
    function disconnectMcp() {
        pairingGeneration++;
        pairingBusy = false;
        pairingCode = '';
        pairingDeadline = 0;
        clearPairingTimers();
        if (window.FastBeeAiMcpConnector) FastBeeAiMcpConnector.revoke();
        setMcpState('MCP_UNPAIRED', '');
        setPairingStatus('会话已断开；重新生成配对码后可再次连接。');
        renderPairing();
        syncOnlineEntry();
    }
    function loadConfig() {
        var generation = lifecycleGeneration;
        return apiGet('/api/ai/config').then(unwrap).then(async function (config) {
            if (leaving || generation !== lifecycleGeneration) return;
            latestConfig = config;
            /* mcp-voice:start */
            voiceAvailable = config.voiceChat === true;
            /* mcp-voice:end */
            preparePairingHandoff();
            byId('ai-mcp-url').value = config.mcpBaseUrl || '';
            if (config.mcpConfigBridge !== true) setMcpState('MCP_UNAVAILABLE', '当前固件未编译 MCP 配置桥。');
            else setMcpState(connectorStatusSnapshot().paired ? 'MCP_READY' : 'MCP_UNPAIRED', '');
            syncOnlineEntry();
            /* mcp-voice:start */
            if (config.voiceBinding) await refreshVoice('status', 12);
            /* mcp-voice:end */
            if (leaving || generation !== lifecycleGeneration) return;
            prepareMcp();
        }).catch(function (error) {
            if (leaving || generation !== lifecycleGeneration) return;
            latestConfig = { mcpConfigBridge: false, runtimeReason: 'config_unavailable' };
            setMcpState('MCP_UNAVAILABLE', '连接配置加载失败。');
            if (byId('ai-custom-service')) byId('ai-custom-service').open = true;
            syncOnlineEntry();
            setStatus('ai-config-status', '连接配置加载失败：' + errorMessage(error), true);
        });
    }
    function resetView() {
        stopStatusRefresh();
        /* mcp-voice:start */
        voiceAvailable = false;
        binding = null;
        /* mcp-voice:end */
        latestConfig = {};
        cancelVoiceHandoff();
        syncVoice({});
        lifecycleGeneration++;
        pairingGeneration++;
        pairingBusy = false;
        pairingCode = '';
        pairingDeadline = 0;
        clearPairingTimers();
        handoffQueryId = '';
        pairingHandoff = null;
        renderPairing();
        setPairingStatus('');
    }
    function bind() {
        var root = byId('device-mcp-panel');
        if (!root || root._deviceMcpBound) return;
        root._deviceMcpBound = true;
        byId('ai-pairing-refresh').addEventListener('click', function () { refreshPairingCode(); });
        byId('ai-pairing-device-copy').addEventListener('click', copyDeviceId);
        byId('ai-pairing-copy').addEventListener('click', copyPairingCode);
        byId('ai-open-online').addEventListener('click', function () { openOnlineAssistant(this); });
        byId('ai-background-allow').addEventListener('change', function () {
            var status = connectorStatusSnapshot();
            var allowed = this.checked === true;
            if (!(status.paired === true && status.deviceId) ||
                !window.FastBeeAiMcpConnector || typeof FastBeeAiMcpConnector.setBackgroundAllowed !== 'function' ||
                FastBeeAiMcpConnector.setBackgroundAllowed(allowed) !== true) {
                this.checked = status.backgroundAllowed === true;
            }
            syncOnlineEntry();
        });
        byId('ai-mcp-resume').addEventListener('click', function () { restoreMcp(); });
        byId('ai-mcp-disconnect').addEventListener('click', disconnectMcp);
        /* mcp-voice:start */
        if (byId('ai-voice-trial')) {
            byId('ai-voice-trial').addEventListener('click', function () { return startVoiceTrial(false); });
            if (byId('ai-voice-bind')) {
                byId('ai-voice-bind').addEventListener('click', function () { return startVoiceTrial(true); });
                byId('ai-voice-refresh').addEventListener('click', function () { return refreshVoice('status', 12); });
                byId('ai-voice-forget').addEventListener('click', function () { return localVoice('forget', this); });
                byId('ai-wake-learn')?.addEventListener('click', function () { return localVoice('wakeLearn', this); });
                byId('ai-wake-handsfree')?.addEventListener('click', function () { return localVoice('wakeHandsFree', this); });
                byId('ai-wake-clear')?.addEventListener('click', function () { return localVoice('wakeClear', this); });
            }
        }
        if (byId('ai-voice-pair')) {
            byId('ai-voice-pair').addEventListener('click', pairEnterprise);
            byId('ai-voice-switch')?.addEventListener('click', function () {
                var status = connectorStatusSnapshot();
                if (this.disabled || !status.selfService || !status.paired || document.hidden) return;
                disconnectMcp();
                byId('ai-voice-credentials').open = true;
                byId('ai-voice-code').focus();
            });
            byId('ai-voice-credentials').addEventListener('toggle', function () {
                if (!this.open) clearEnterpriseFields();
            });
        }
        /* mcp-voice:end */
        byId('ai-mcp-form').addEventListener('submit', function (event) {
            event.preventDefault();
            var form = byId('ai-mcp-form');
            var button = byId('ai-save-mcp');
            if (!form.reportValidity() || button.disabled) return;
            button.disabled = true;
            setStatus('ai-config-status', '正在保存服务地址…');
            var cloudBase = byId('ai-mcp-url').value.trim();
            cancelVoiceHandoff();
            syncOnlineEntry();
            apiPut('/api/ai/mcp-config', { mcpBaseUrl: cloudBase }).then(unwrap).then(function () {
                latestConfig.mcpBaseUrl = cloudBase;
                setStatus('ai-config-status', '服务地址已保存。变更云端地址后，请重新配对。');
                syncOnlineEntry();
            }).catch(function (error) {
                if (byId('ai-custom-service')) byId('ai-custom-service').open = true;
                setStatus('ai-config-status', '服务地址保存失败：' + errorMessage(error), true);
            }).finally(function () { button.disabled = false; });
        });
        if (visibilityHandler) document.removeEventListener('visibilitychange', visibilityHandler);
        visibilityHandler = function () {
            if (document.hidden) {
                cancelVoiceHandoff();
                syncOnlineEntry();
                return;
            }
            syncOnlineEntry();
            updatePairingCountdown();
        };
        document.addEventListener('visibilitychange', visibilityHandler);
        if (connectorStatusHandler) window.removeEventListener('fastbee:mcp-connector-status', connectorStatusHandler);
        connectorStatusHandler = function () { if (!leaving) syncOnlineEntry(); };
        window.addEventListener('fastbee:mcp-connector-status', connectorStatusHandler);
        startStatusRefresh();
        if (pagehideHandler) window.removeEventListener('pagehide', pagehideHandler);
        pagehideHandler = function () {
            leaving = true;
            window.removeEventListener('fastbee:mcp-connector-status', connectorStatusHandler);
            connectorStatusHandler = null;
            resetView();
        };
        window.addEventListener('pagehide', pagehideHandler);
    }

    AppState.registerModule('device-mcp', {
        loadDeviceMcpConfig: function () {
            leaving = false;
            resetView();
            handoffQueryId = readHandoffQuery();
            bind();
            return loadConfig();
        },
        unloadDeviceMcpConfig: resetView,
        cancelDeviceVoiceTrial: cancelVoiceHandoff
    });
    if (typeof AppState.onPageHide === 'function') {
        AppState.onPageHide('device-mcp', resetView);
    }
})();
