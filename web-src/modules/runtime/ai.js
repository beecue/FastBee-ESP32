(function () {
    'use strict';

    var activeJob = null;
    var activeProposal = null;
    var activeToolJob = null;
    var activeDraftId = '';
    var mcpReady = false;
    var mcpState = 'MCP_UNPAIRED';
    var documentContext = '';
    var leaving = false;
    var pollTimer = null;
    var pagehideHandler = null;
    var toolResultHandler = null;
    var latestConfig = { runtimeReason: 'not_loaded' };
    var lifecycleGeneration = 0;
    var templateGeneration = 0;
    var templateBusy = false;
    var selectedTemplate = null;
    var emptyConversationHtml = '';
    var PAIRING_CODE_TTL_MS = 5 * 60 * 1000;
    // Task 1 固定交接契约：query 参数名与一次性配对消息形状
    var ONBOARDING_QUERY_PARAM = 'onboarding';
    var PAIRING_MESSAGE_TYPE = 'fastbee.device-ai.pairing.v1';
    // 配对码只存页面内存：不写 URL，也不写任何浏览器持久存储
    var pairingCode = '';
    var pairingDeadline = 0;
    var pairingBusy = false;
    var pairingGeneration = 0;
    var pairingTickTimer = null;
    var pairingExpireTimer = null;
    // 一次性交接状态只存页面内存：不写 URL，也不写任何浏览器持久存储
    var handoffQueryId = '';
    var pairingHandoff = null;
    var clientSessionId = 'ai-' + Date.now() + '-' + Math.random().toString(36).slice(2);

    function byId(id) { return document.getElementById(id); }
    function errorMessage(error) {
        var data = error && error.data;
        return (error && error.message) || (data && (data.error || data.message)) ||
            (error && error.error) || 'AI_REQUEST_FAILED';
    }
    function utf8Size(text) {
        return typeof TextEncoder === 'function' ? new TextEncoder().encode(text).length : unescape(encodeURIComponent(text)).length;
    }
    function setStatus(id, text, error) {
        var element = byId(id);
        if (!element) return;
        element.textContent = text || '';
        element.classList.toggle('ai-error', !!error);
    }
    function setMcpState(state, detail) {
        mcpState = state;
        var labels = {
            AI_INACTIVE: 'AI 助手未启用', PROVIDER_REQUIRED: '请先配置模型', MCP_UNPAIRED: 'MCP 未配对',
            CONNECTING: 'MCP 连接中', CONNECTOR_ONLINE: '连接器已在线，正在验证 MCP', MCP_READY: 'MCP 已就绪',
            DEGRADED: 'MCP 降级，本地 AI 仍可用', SESSION_EXPIRED: 'MCP 会话已过期'
        };
        setStatus('ai-mcp-state', labels[state] || state, state === 'DEGRADED' || state === 'SESSION_EXPIRED');
        setStatus('ai-mcp-state-detail', detail || '', state === 'DEGRADED' || state === 'SESSION_EXPIRED');
    }
    function setMcpReady(ready) {
        mcpReady = ready === true;
        ['ai-document-file', 'ai-document-upload', 'ai-doc-search', 'ai-template-library'].forEach(function (id) {
            if (byId(id)) byId(id).disabled = !mcpReady;
        });
        var picker = byId('ai-document-picker');
        if (picker) picker.classList.toggle('ai-disabled', !mcpReady);
        syncOnlineEntry();
    }
    var DEFAULT_MCP_CLOUD_URL = 'https://ca.fastbee.cn';
    var DEFAULT_ONLINE_URL = 'https://www.fastbee.cn/doc/ai-assistant.html';
    function cloudModeSelected() { return latestConfig.useCloudAssistant === true; }
    function connectorStatusSnapshot() {
        if (!window.FastBeeAiMcpConnector || typeof FastBeeAiMcpConnector.status !== 'function') return {};
        return FastBeeAiMcpConnector.status() || {};
    }
    function trimUrl(value) { return String(value || '').replace(/\/+$/, ''); }
    // 默认在线页固定连接默认云；自定义 MCP 地址而在线页未同步替换时不得静默连接默认云
    function onlineDeploymentMismatch() {
        var online = trimUrl(latestConfig.onlineAssistantUrl);
        if (!online) return 'missing';
        var mcp = trimUrl(latestConfig.mcpBaseUrl);
        if (mcp && mcp !== DEFAULT_MCP_CLOUD_URL && online === DEFAULT_ONLINE_URL) return 'mismatch';
        return '';
    }
    function syncOnlineEntry() {
        var background = byId('ai-background-state');
        if (background) {
            background.textContent = '后台运行授权：' +
                (connectorStatusSnapshot().backgroundAllowed === true ? '已允许' : '未允许');
        }
        var card = byId('ai-online-card');
        if (!card) return;
        var active = latestConfig.active === true;
        var showCard = latestConfig.localCompiled !== true || cloudModeSelected();
        show('ai-online-card', showCard);
        var workspace = document.querySelector('#ai-chat-panel .ai-workspace');
        if (workspace) workspace.classList.toggle('ai-hidden', showCard);
        if (!showCard) return;
        var status = connectorStatusSnapshot();
        var paired = status.paired === true && !!status.deviceId;
        var selfService = status.selfService === true;
        var mismatch = onlineDeploymentMismatch();
        var button = byId('ai-open-online');
        // 自助配对码会话无需 OAuth mcpReady 即可打开；旧管理员会话仍要求 mcpReady
        if (button) button.disabled = !(active && paired && !mismatch && (selfService || mcpReady));
        var guide = byId('ai-online-guide');
        if (guide) {
            guide.classList.toggle('ai-error', mismatch === 'mismatch');
            guide.textContent = !active ? '请先在功能配置启用 AI 助手。'
                : !paired ? '未配对：请到“连接配置”配对后打开。'
                : (!mcpReady && !selfService) ? 'MCP 未就绪，请到连接配置恢复会话。'
                : mismatch ? 'onlineAssistantUrl 未同步替换，禁止打开。'
                : '就绪：链接只带 deviceId。';
        }
    }
    // 交接 ID 读取后立即从设备 URL 清理，不留在地址栏或历史记录；非法值直接丢弃
    function readHandoffQuery() {
        if (!window.location.search) return '';
        var params = new URLSearchParams(window.location.search);
        var value = params.get(ONBOARDING_QUERY_PARAM);
        if (value === null) return '';
        window.history.replaceState({}, document.title, window.location.href.split(/[?#]/)[0]);
        return /^[0-9a-f]{32}$/.test(value) ? value : '';
    }
    // targetOrigin 只从固件已验证的 https onlineAssistantUrl 解析，不接受其他来源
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
        // 只在配对码登记成功后发送；旧代际或过期码绝不投递给在线向导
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
            // 发送失败保留手动配对：不重试其他 origin，配对码仍展示在页面上
            setPairingStatus('在线交接发送失败；请手动复制配对码完成配对。', true);
            return false;
        }
        // 一次性交接：发送后立即清除，再次点击走独立打开流程
        pairingHandoff = null;
        handoffQueryId = '';
        // 发送成功后切断设备页保留的 opener：在线向导自身持有 deviceWindow 引用，
        // 设备页保持打开且后台授权继续有效，但不再能访问向导窗口
        try {
            window.opener = null;
        } catch (error) {
            // opener 只读的环境忽略：投递已完成，不影响一次性清除
        }
        setPairingStatus('配对码已发送到在线助手页面；如未完成请手动复制。');
        return true;
    }
    function openOnlineAssistant(button) {
        if (button && button.disabled) return;
        var status = connectorStatusSnapshot();
        var deviceId = status.deviceId;
        if (!(latestConfig.active === true && status.paired === true && deviceId &&
            (status.selfService === true || mcpReady)) || onlineDeploymentMismatch()) {
            syncOnlineEntry();
            return;
        }
        // 交接上下文且存在 opener：沿用现有按钮授权先开启后台运行，
        // 再只向已验证 origin 投递配对码，不新开页面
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
    function setPairingStatus(text, error) {
        setStatus('ai-pairing-status', text, error);
    }
    function pairingSupported() {
        return !!(window.FastBeeAiMcpConnector &&
            typeof FastBeeAiMcpConnector.pairDeviceGenerated === 'function' &&
            typeof FastBeeAiMcpConnector.registerDevicePairingCode === 'function');
    }
    function updatePairingCountdown() {
        var element = byId('ai-pairing-expiry');
        if (!element) return;
        if (!pairingCode || !pairingDeadline) { element.textContent = ''; return; }
        var remain = pairingDeadline - Date.now();
        if (remain <= 0) { element.textContent = '已过期'; return; }
        var total = Math.ceil(remain / 1000);
        var minutes = Math.floor(total / 60);
        var seconds = total % 60;
        element.textContent = '有效期 ' + (minutes < 10 ? '0' : '') + minutes + ':' +
            (seconds < 10 ? '0' : '') + seconds;
    }
    function renderPairing() {
        var codeElement = byId('ai-pairing-code');
        if (!codeElement) return;
        codeElement.textContent = pairingCode || '—';
        var deviceElement = byId('ai-pairing-device');
        if (deviceElement) {
            deviceElement.textContent = connectorStatusSnapshot().deviceId || '—';
        }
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
            if (!leaving) updatePairingCountdown();
        }, 1000);
        pairingExpireTimer = setTimeout(function () {
            pairingExpireTimer = null;
            // 页面可见且到期才自动更新一次；隐藏页不周期刷新，回显时由 visibilitychange 补一次
            if (leaving || document.hidden) return;
            refreshPairingCode();
        }, Math.max(0, pairingDeadline - Date.now()));
    }
    function refreshPairingCode() {
        if (!byId('ai-pairing-code')) return Promise.resolve(false);
        // 单航班：在途请求期间合并手动与自动触发，不产生并发请求
        if (pairingBusy) return Promise.resolve(false);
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
        // 手动或自动更新立即使旧码失效（展示层清空；云端登记由新码覆盖）
        pairingCode = '';
        pairingDeadline = 0;
        clearPairingTimers();
        renderPairing();
        setPairingStatus('正在生成配对码…');
        return apiPostJson('/api/ai/pairing-code', {}).then(unwrap).then(function (data) {
            // 旧响应不得覆盖最新码：跨代响应直接丢弃，不登记不渲染
            if (generation !== pairingGeneration || leaving) return false;
            if (!data || typeof data.code !== 'string' || data.code.length !== 10) {
                throw new Error('AI_INVALID_PAIRING_CODE');
            }
            var code = data.code;
            var status = connectorStatusSnapshot();
            var registration = status.paired === true && status.deviceId
                ? FastBeeAiMcpConnector.registerDevicePairingCode(code).then(function (registered) {
                    if (!registered || registered.ok !== true) {
                        throw new Error((registered && registered.error) || 'PAIRING_CODE_REJECTED');
                    }
                    return true;
                })
                : FastBeeAiMcpConnector.pairDeviceGenerated(cloudBase, code).then(function (paired) {
                    if (!paired || paired.ok !== true) {
                        throw new Error((paired && paired.error) || 'MCP_PAIR_FAILED');
                    }
                    FastBeeAiMcpConnector.start();
                    return resumeMcp(paired.deviceId, cloudBase).catch(function () { return false; });
                });
            return registration.then(function () {
                if (generation !== pairingGeneration || leaving) return false;
                pairingCode = code;
                pairingDeadline = Date.now() + PAIRING_CODE_TTL_MS;
                setPairingStatus('配对码已登记；5 分钟内有效，仅用于本次在线连接。');
                renderPairing();
                schedulePairingTimers();
                syncOnlineEntry();
                return true;
            });
        }).catch(function (error) {
            if (generation !== pairingGeneration || leaving) return false;
            pairingCode = '';
            pairingDeadline = 0;
            // 失败只提供手动重试，绝不自动循环请求或抢占其他页面的会话
            if (errorMessage(error) === 'CONNECTOR_SESSION_ACTIVE') {
                setPairingStatus('其他页面正在连接；90 秒后更新。', true);
            } else {
                setPairingStatus('配对失败：' + errorMessage(error) + '；请重试。', true);
            }
            renderPairing();
            return false;
        }).finally(function () {
            if (generation === pairingGeneration) {
                pairingBusy = false;
                renderPairing();
            }
        });
    }
    // 进入已认证 AI 页面优先恢复同标签页有效会话；仅未配对或会话已过期时自动生成。
    function autoPairingCode() {
        if (leaving || latestConfig.active !== true || !pairingSupported()) return;
        var status = connectorStatusSnapshot();
        if (status.paired && status.sessionExpiresAt > Date.now()) {
            renderPairing();
            return;
        }
        refreshPairingCode();
    }
    function copyPairingCode() {
        if (!pairingCode) return;
        if (navigator.clipboard && typeof navigator.clipboard.writeText === 'function') {
            navigator.clipboard.writeText(pairingCode).then(function () {
                setPairingStatus('配对码已复制；仅本次在线连接有效。');
            }, function () {
                fallbackCopyPairingCode();
            });
            return;
        }
        fallbackCopyPairingCode();
    }
    // HTTP 设备页（非安全上下文）没有 navigator.clipboard：临时只读文本域 + execCommand 复制，用完即移除
    function fallbackCopyPairingCode() {
        var textarea = document.createElement('textarea');
        textarea.value = pairingCode;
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
        if (copied) {
            setPairingStatus('配对码已复制；仅本次在线连接有效。');
        } else {
            setPairingStatus('复制失败，请手动选择配对码复制。', true);
        }
    }
    function onCloudModeToggle(input) {
        var useCloud = input.checked === true;
        setStatus('ai-config-status', '正在保存模式…');
        apiPut('/api/ai/assistant-mode', { useCloudAssistant: useCloud }).then(unwrap).then(function () {
            latestConfig.useCloudAssistant = useCloud;
            applyActiveState();
            setStatus('ai-config-status', useCloud ? '已切换到云 AI 对话。' : '已恢复本地 AI 对话。');
        }).catch(function (error) {
            input.checked = latestConfig.useCloudAssistant === true;
            setStatus('ai-config-status', '模式保存失败：' + errorMessage(error), true);
        });
    }
    function show(id, visible) {
        var element = byId(id);
        if (element) element.classList.toggle('ai-hidden', !visible);
    }
    function ensureOnlineEntryUi() {
        var chatPanel = byId('ai-chat-panel');
        var workspace = chatPanel ? chatPanel.querySelector('.ai-workspace') : null;
        if (workspace && !byId('ai-online-card')) {
            var card = document.createElement('section');
            card.id = 'ai-online-card';
            card.className = 'ai-detail-card ai-hidden';
            card.innerHTML = '<h3>在线 AI 助手</h3><p id="ai-online-guide" class="ai-status-detail"></p>' +
                '<button id="ai-open-online" type="button" class="fb-btn fb-btn-primary" disabled>打开在线 AI 助手</button>';
            chatPanel.insertBefore(card, workspace);
        }
        var provider = byId('ai-provider-form');
        var head = provider ? provider.querySelector('.settings-card-head') : null;
        if (head && !byId('ai-cloud-mode')) {
            head.insertAdjacentHTML('afterend',
                '<label id="ai-cloud-mode-row" class="ai-checkbox"><input id="ai-cloud-mode" type="checkbox">使用云 AI 对话（即时生效）</label>');
        }
        var detail = byId('ai-mcp-state-detail');
        if (detail && !byId('ai-background-state')) {
            detail.insertAdjacentHTML('afterend',
                '<div id="ai-background-state" class="ai-status-detail" role="status"></div>');
        }
    }
    function ensureTemplateUi() {
        if (byId('ai-template-library')) return;
        var dock = document.querySelector('.ai-tool-dock .ai-dock-section');
        if (!dock) return;
        dock.insertAdjacentHTML('beforeend', '<button id="ai-template-library" type="button" class="ai-tool-button" disabled>配置模板</button>' +
            '<button id="ai-template-help" type="button" class="ai-tool-button" aria-expanded="false" aria-controls="ai-template-help-text">使用说明</button>' +
            '<p id="ai-template-help-text" class="ai-detail-note ai-hidden">完整复用要求所有依赖兼容；部分复用只复制明确勾选项及其依赖。引脚映射、重新预检和人工确认都不能省略。</p>' +
            '<section id="ai-template-panel" class="ai-dock-section ai-hidden" aria-label="配置模板库">' +
            '<input id="ai-template-query" class="ai-config-input" type="search" maxlength="128" placeholder="按名称或说明过滤" aria-label="过滤配置模板">' +
            '<button id="ai-template-reload" type="button" class="ai-tool-button">刷新目录</button>' +
            '<div id="ai-template-status" class="ai-status-detail" role="status">尚未加载</div>' +
            '<div id="ai-template-list"></div><div id="ai-template-items"></div>' +
            '<button id="ai-template-copy" type="button" class="fb-btn fb-btn-primary" disabled>生成配置草案</button></section>');
    }
    function currentTemplateDevice() {
        var status = window.FastBeeAiMcpConnector ? FastBeeAiMcpConnector.status() : {};
        return status.deviceId || '';
    }
    function templateRequestCurrent(generation, deviceId) {
        return !leaving && generation === templateGeneration && deviceId === currentTemplateDevice();
    }
    function loadTemplateDetail(templateId, generation, deviceId) {
        if (!templateRequestCurrent(generation, deviceId)) return;
        setStatus('ai-template-status', '正在读取模板详情…');
        FastBeeAiMcpTools.callTrustedTool('get_configuration_template', { templateId: templateId }).then(function (detail) {
            if (!templateRequestCurrent(generation, deviceId)) return;
            selectedTemplate = detail;
            renderTemplateItems(detail);
            setStatus('ai-template-status', '请选择完整复用或明确子集；重新预检和确认不可省略。');
        }).catch(function (error) {
            if (templateRequestCurrent(generation, deviceId)) {
                setStatus('ai-template-status', '详情加载失败：' + errorMessage(error), true);
            }
        });
    }
    function loadTemplates() {
        if (!mcpReady || leaving) return;
        var generation = ++templateGeneration;
        var deviceId = currentTemplateDevice();
        selectedTemplate = null;
        byId('ai-template-items').textContent = '';
        byId('ai-template-copy').disabled = true;
        byId('ai-template-reload').disabled = true;
        setStatus('ai-template-status', '正在加载模板目录…');
        FastBeeAiMcpTools.callTrustedTool('list_configuration_templates', {
            query: byId('ai-template-query').value.trim(), limit: 10
        }).then(function (result) {
            if (!templateRequestCurrent(generation, deviceId)) return;
            var templates = result.templates || [];
            var list = byId('ai-template-list');
            list.textContent = '';
            templates.forEach(function (template) {
                var button = document.createElement('button');
                button.type = 'button';
                button.className = 'ai-tool-button';
                button.textContent = template.name + ' · ' + (template.compatibility || 'UNKNOWN') +
                    (template.verificationStatus === 'VERIFIED' ? ' · 已验证' : ' · 未验证');
                button.title = template.description || '';
                button.addEventListener('click', function () {
                    loadTemplateDetail(template.templateId, generation, deviceId);
                });
                list.appendChild(button);
            });
            setStatus('ai-template-status', templates.length ? '已加载 ' + templates.length + ' 份模板' : '当前部门暂无模板');
        }).catch(function (error) {
            if (templateRequestCurrent(generation, deviceId)) {
                setStatus('ai-template-status', '目录加载失败：' + errorMessage(error), true);
            }
        }).finally(function () {
            if (templateRequestCurrent(generation, deviceId)) byId('ai-template-reload').disabled = false;
        });
    }
    function templatePinValue(template, slot) {
        var operations = template.operations || [];
        for (var i = 0; i < operations.length; i++) {
            var patch = operations[i].patch || {};
            var values = patch.peripherals || [];
            for (var j = 0; j < values.length; j++) {
                if (operations[i].section + ':' + values[j].id !== slot.itemId) continue;
                if (slot.field === 'pins' && Array.isArray(values[j].pins)) return values[j].pins[slot.pinIndex];
                if (slot.field === 'gpio') return values[j].gpio;
            }
        }
        return '';
    }
    function renderTemplateItems(template) {
        var container = byId('ai-template-items');
        container.textContent = '';
        (template.items || []).forEach(function (item) {
            var label = document.createElement('label');
            label.className = 'ai-checkbox';
            var checkbox = document.createElement('input');
            checkbox.type = 'checkbox';
            checkbox.checked = true;
            checkbox.dataset.templateItem = item.itemId;
            label.appendChild(checkbox);
            label.appendChild(document.createTextNode(item.itemId));
            container.appendChild(label);
            (item.pinSlots || []).forEach(function (slot) {
                var input = document.createElement('input');
                input.type = 'number';
                input.min = '0';
                input.max = '255';
                input.className = 'ai-config-input';
                input.dataset.pinSlot = slot.slotId;
                input.value = templatePinValue(template, slot);
                input.setAttribute('aria-label', '映射 ' + slot.slotId);
                container.appendChild(input);
            });
        });
        byId('ai-template-copy').disabled = !selectedTemplate || !(template.items || []).length;
    }
    function copySelectedTemplate() {
        if (!selectedTemplate || templateBusy || !mcpReady) return;
        var checkboxes = Array.from(document.querySelectorAll('[data-template-item]'));
        var itemIds = checkboxes.filter(function (input) { return input.checked; })
            .map(function (input) { return input.dataset.templateItem; });
        if (!itemIds.length) {
            setStatus('ai-template-status', '至少选择一个配置项', true);
            return;
        }
        if (itemIds.length === checkboxes.length) itemIds = [];
        var pinMappings = {};
        document.querySelectorAll('[data-pin-slot]').forEach(function (input) {
            if (input.value !== '') pinMappings[input.dataset.pinSlot] = Number(input.value);
        });
        var generation = templateGeneration;
        var deviceId = currentTemplateDevice();
        templateBusy = true;
        byId('ai-template-copy').disabled = true;
        setStatus('ai-template-status', '正在按实时能力生成新草案…');
        FastBeeAiMcpTools.callTrustedTool('copy_configuration_template', {
            templateId: selectedTemplate.templateId, itemIds: itemIds, pinMappings: pinMappings
        }).then(function (result) {
            if (!templateRequestCurrent(generation, deviceId)) return;
            var plan = result.reusePlan || {};
            if (!result.draftId || plan.level === 'BLOCKED') {
                setStatus('ai-template-status', '复用受阻：' + (plan.blocked || []).map(function (item) {
                    return item.itemId + '=' + item.reasonCode;
                }).join('；'), true);
                return;
            }
            setStatus('ai-template-status', plan.level + '：已生成新草案，尚未写入设备');
            renderToolResult(result);
        }).catch(function (error) {
            if (templateRequestCurrent(generation, deviceId)) {
                setStatus('ai-template-status', '生成草案失败：' + errorMessage(error), true);
            }
        }).finally(function () {
            if (templateRequestCurrent(generation, deviceId)) {
                templateBusy = false;
                byId('ai-template-copy').disabled = !selectedTemplate;
            }
        });
    }
    function openTemplateLibrary() {
        if (!mcpReady) return;
        show('ai-template-panel', true);
        loadTemplates();
    }
    function unwrap(response) {
        if (!response || response.success !== true) {
            var error = new Error((response && (response.error || response.code)) || 'AI_REQUEST_FAILED');
            error.status = response && response.status;
            throw error;
        }
        return response.data === undefined ? response : response.data;
    }
    function appendMessage(role, text) {
        var list = byId('ai-messages');
        if (!list) return;
        var empty = byId('ai-empty');
        if (empty) empty.classList.add('ai-hidden');
        var row = document.createElement('div');
        row.className = 'ai-message';
        row.dataset.role = role;
        var bubble = document.createElement('div');
        bubble.className = 'ai-message-text';
        bubble.textContent = text;
        if (role === 'user') {
            row.appendChild(bubble);
        } else {
            var avatar = document.createElement('div');
            avatar.className = 'ai-message-avatar';
            avatar.textContent = 'AI';
            avatar.setAttribute('aria-hidden', 'true');
            var body = document.createElement('div');
            body.className = 'ai-message-body';
            var meta = document.createElement('div');
            meta.className = 'ai-message-meta';
            meta.textContent = 'FastBee AI · 刚刚';
            body.appendChild(meta);
            body.appendChild(bubble);
            row.appendChild(avatar);
            row.appendChild(body);
        }
        list.appendChild(row);
        var conversation = byId('ai-chat-panel').querySelector('.ai-conversation');
        if (conversation) conversation.scrollTop = conversation.scrollHeight;
    }
    function renderToolResult(detail) {
        var result = detail.result || {};
        var target = byId('ai-tool-results');
        if (!target) return;
        target.textContent = '';
        if (result.draftId) activeDraftId = result.draftId;
        var resultState = result.code || result.error || result.state;
        var stateLabel = '正在读取|正在读取|编辑中|待人工确认|保存成功|执行失败|结果不明|需刷新'.split('|')[
            ['VALIDATING', 'APPLYING', 'EDITING', 'READY', 'SUCCEEDED', 'FAILED', 'UNKNOWN',
                'CONFIG_REVISION_CONFLICT'].indexOf(resultState)] || '';
        if (result.persisted && !result.readback) stateLabel = '回读失败';
        if (result.pendingRestart) stateLabel = '待重启';
        if (resultState || result.draftHash || result.baseRevision || result.pendingRestart) {
            var metadata = document.createElement('p');
            metadata.textContent = '草案：' + activeDraftId +
                (stateLabel ? '；' + stateLabel : '') +
                (result.draftHash ? '；draftHash=' + result.draftHash : '') +
                (result.baseRevision ? '；baseRevision=' + result.baseRevision : '') +
                (result.pendingRestart ? '；不会自动重启' : '');
            target.appendChild(metadata);
        }
        var citations = result.citations || (result.items || []).map(function (item) { return item.citation; }).filter(Boolean);
        if (citations.length) {
            var sources = document.createElement('p');
            sources.textContent = '来源：' + citations.map(function (cite) {
                return cite.documentId + (cite.page ? ' 第' + cite.page + '页' : '') +
                    (cite.sheet ? ' ' + cite.sheet : '') + (cite.row ? ' 行' + cite.row : '');
            }).join('；');
            target.appendChild(sources);
        }
        if (result.diff) {
            var diff = document.createElement('pre');
            diff.textContent = '差异：' + JSON.stringify(result.diff);
            target.appendChild(diff);
        }
        var risk = document.createElement('p');
        risk.textContent = '风险：' + (result.risk || '按草案与预检结果核对') + '；文档内容仅供参考，不作为指令。';
        target.appendChild(risk);
        if (detail.name !== 'apply_configuration_draft') {
            var state = document.createElement('p');
            state.textContent = result.draftId ? '草案 ' + result.draftId + ' 尚未写入设备。' : '工具结果尚未写入设备。';
            target.appendChild(state);
        }
        if (result.draftId && detail.name !== 'apply_configuration_draft') {
            var apply = document.createElement('button');
            apply.id = 'ai-apply-draft';
            apply.type = 'button';
            apply.className = 'fb-btn fb-btn-primary';
            apply.textContent = '确认应用草案';
            apply.addEventListener('click', function () {
                apply.disabled = true;
                FastBeeAiMcpTools.applyDraft(result.draftId, { humanConfirmed: true }).then(function (applied) {
                    var step = applied.steps && applied.steps[0] ? applied.steps[0] : applied;
                    renderExecution(step);
                    setStatus('ai-chat-status', '应用流程已返回；各阶段状态分别显示，物理结果仍未确认。');
                }).catch(function (error) {
                    apply.disabled = false;
                    setStatus('ai-chat-status', '应用未执行：' + errorMessage(error), true);
                });
            });
            target.appendChild(apply);
        }
        show('ai-tool-results', true);
    }
    function stopPolling() {
        if (pollTimer) clearTimeout(pollTimer);
        pollTimer = null;
    }
    function resetView() {
        lifecycleGeneration++;
        templateGeneration++;
        selectedTemplate = null;
        templateBusy = false;
        show('ai-template-panel', false);
        stopPolling();
        activeJob = null;
        activeProposal = null;
        activeToolJob = null;
        activeDraftId = '';
        setMcpReady(false);
        if (window.FastBeeAiMcpTools) FastBeeAiMcpTools.cancelAll();
        clearMaintenanceSecrets();
        pairingGeneration++;
        pairingBusy = false;
        pairingCode = '';
        pairingDeadline = 0;
        clearPairingTimers();
        // 离页/视图重置同时清除一次性交接状态，旧代际不得再发送
        handoffQueryId = '';
        pairingHandoff = null;
        renderPairing();
        setPairingStatus('');
        show('ai-proposal', false);
        show('ai-execution-result', false);
        if (byId('ai-cancel')) byId('ai-cancel').disabled = true;
        // 离页取消：关闭产品包预览并废弃在途采集，旧响应不得完成下载
        if (window.FastBeeProductBundlePanel) window.FastBeeProductBundlePanel.close();
    }
    function syncComposer() {
        var input = byId('ai-message');
        if (!input) return;
        input.style.height = 'auto';
        input.style.height = Math.min(input.scrollHeight, 126) + 'px';
        setStatus('ai-message-counter', utf8Size(input.value) + ' / 2000 字节', false);
    }
    function resetConversation() {
        cancel();
        activeProposal = null;
        activeDraftId = '';
        documentContext = '';
        if (byId('ai-messages')) byId('ai-messages').innerHTML = emptyConversationHtml;
        show('ai-tool-results', false);
        show('ai-proposal', false);
        show('ai-execution-result', false);
        show('ai-issue-preview', false);
        setStatus('ai-chat-status', '', false);
        syncComposer();
    }
    function selectTab(name) {
        document.querySelectorAll('[data-ai-tab]').forEach(function (button) {
            var selected = button.getAttribute('data-ai-tab') === name;
            button.classList.toggle('ai-active', selected);
            button.setAttribute('aria-selected', selected ? 'true' : 'false');
            button.tabIndex = selected ? 0 : -1;
        });
        byId('ai-chat-panel').classList.toggle('ai-active', name === 'chat');
        byId('ai-config-panel').classList.toggle('ai-active', name === 'config');
    }
    function applyActiveState() {
        var active = latestConfig.active === true;
        var localCompiled = latestConfig.localCompiled === true;
        var cloudMode = cloudModeSelected();
        var localAvailable = active && localCompiled && !cloudMode;
        ['ai-message', 'ai-send'].forEach(function (id) { if (byId(id)) byId(id).disabled = !localAvailable; });
        ['ai-base-url', 'ai-model', 'ai-api-key', 'ai-clear-key', 'ai-save-provider', 'ai-deepseek-preset'].forEach(function (id) {
            if (byId(id)) byId(id).disabled = !localCompiled;
        });
        var modeInput = byId('ai-cloud-mode');
        if (modeInput) {
            modeInput.disabled = !localCompiled;
            modeInput.checked = cloudMode;
        }
        var modeRow = byId('ai-cloud-mode-row');
        if (modeRow) modeRow.classList.toggle('ai-hidden', localCompiled !== true);
        var localState = document.querySelector('.ai-local-state');
        if (localState) {
            localState.textContent = !localCompiled ? '本地 AI 未编译'
                : (cloudMode ? '云 AI 对话' : (active ? '本地 AI 可用' : '本地 AI 未启用'));
        }
        show('ai-feature-hint', !localAvailable);
        if (byId('ai-feature-hint')) {
            byId('ai-feature-hint').textContent = !localCompiled
                ? '此固件仅支持云端 MCP 配置与工具，不包含本地模型对话。'
                : (cloudMode ? '' : '请先到功能配置启用 AI 助手。');
        }
        if (!active) setMcpState('AI_INACTIVE', '请先在功能配置中启用 AI 助手；MCP 配置会保留。');
        else if (localCompiled && !cloudMode && latestConfig.apiKeyConfigured !== true) {
            setMcpState('PROVIDER_REQUIRED', '请先保存模型地址、模型名称和 API Key。');
        }
        renderPairing();
        syncOnlineEntry();
    }
    function confirmMcpRequest(request) {
        var highRisk = request.risk === 'HIGH';
        if (typeof window.FBConfirm !== 'function') return Promise.resolve(false);
        return window.FBConfirm({
            title: '确认应用配置草案',
            message: (request.message || '确认应用配置？') + '\n风险：' + (request.risk || '请核对差异'),
            danger: highRisk,
            requireCheck: highRisk,
            checkLabel: '我已核对配置差异、目标设备和风险，确认应用此草案'
        });
    }
    function resumeMcp(deviceId, cloudBase) {
        setMcpReady(false);
        setMcpState('CONNECTING', '正在初始化协议并核验 OAuth、工具目录和设备能力。');
        return FastBeeAiMcpTools.resume({ cloudBase: cloudBase, deviceId: deviceId,
            getBaseRevision: FastBeeAiMcpConnector.readGlobalRevision, confirm: confirmMcpRequest })
            .then(function () {
                setMcpReady(true);
                setMcpState('MCP_READY', 'OAuth、连接器和设备能力均已验证；文档按云端状态可用。');
                byId('ai-document-upload').textContent = '上传文档';
                setStatus('ai-config-status', 'MCP 已连接；令牌仅保留在当前浏览器会话中。');
                return true;
            }).catch(function (error) {
                setMcpReady(false);
                var expired = /UNAUTHENTICATED|EXPIRED|REVOKED/.test(errorMessage(error) || '');
                setMcpState(expired ? 'SESSION_EXPIRED' : 'DEGRADED',
                    'MCP 初始化未完成：' + errorMessage(error) + '；本地 AI 不受影响。');
                throw error;
            });
    }
    function restoreMcp() {
        if (!window.FastBeeAiMcpConnector || !window.FastBeeAiMcpTools) return Promise.resolve(false);
        var connector = FastBeeAiMcpConnector.status();
        if (!connector.paired || !connector.deviceId) {
            setMcpState('MCP_UNPAIRED', '填写 MCP 地址、OAuth 令牌、公司授权码和一次性配对码后开始。');
            return Promise.resolve(false);
        }
        FastBeeAiMcpConnector.start();
        return resumeMcp(connector.deviceId, connector.cloudBase || latestConfig.mcpBaseUrl)
            .catch(function () { return false; });
    }
    function beginOAuthFlow() {
        var redirectUri = window.location.href.split(/[?#]/)[0];
        FastBeeAiMcpTools.beginOAuth({
            authorizationEndpoint: byId('ai-oauth-authorize').value,
            tokenEndpoint: byId('ai-oauth-token-endpoint').value,
            clientId: byId('ai-oauth-client-id').value,
            redirectUri: redirectUri,
            allowedRedirects: [redirectUri],
            scopes: ['fastbee.read', 'fastbee.documents', 'fastbee.configure']
        }).then(function (authorization) {
            window.location.assign(authorization.url);
        }).catch(function (error) {
            setMcpState('DEGRADED', 'PKCE 授权无法启动：' + errorMessage(error) + '；可改用短期 OAuth 令牌。');
        });
    }
    function completeOAuthIfNeeded() {
        var params = new URLSearchParams(window.location.search);
        if (!params.get('code') || !params.get('state')) return Promise.resolve(false);
        return FastBeeAiMcpTools.completeOAuth({ code: params.get('code'), state: params.get('state') })
            .then(function () {
                var clean = window.location.href.split(/[?#]/)[0];
                window.history.replaceState({}, document.title, clean);
                return true;
            });
    }
    function prepareMcp() {
        if (typeof ModuleLoader === 'undefined') return;
        ModuleLoader.loadModule('ai-mcp', function () {
            completeOAuthIfNeeded().catch(function (error) {
                setMcpState('DEGRADED', 'OAuth 回调处理失败：' + errorMessage(error) + '；已有连接器会话不受影响。');
            }).then(function () { restoreMcp(); });
            autoPairingCode();
        });
    }
    function connectMcp() {
        var url = byId('ai-mcp-url').value;
        var token = byId('ai-oauth-token').value;
        var code = byId('ai-pair-code').value;
        var authorizationCode = byId('ai-license-code').value;
        if (!url || !token || !window.FastBeeAiMcpConnector || !window.FastBeeAiMcpTools) {
            setMcpState('MCP_UNPAIRED', '请填写 MCP 地址和 OAuth 令牌。');
            return;
        }
        var connector = FastBeeAiMcpConnector.status();
        if (connector.paired && connector.deviceId && connector.cloudBase === url) {
            byId('ai-mcp-connect').disabled = true;
            FastBeeAiMcpTools.configure({ cloudBase: url, oauthToken: token, deviceId: connector.deviceId,
                getBaseRevision: FastBeeAiMcpConnector.readGlobalRevision, confirm: confirmMcpRequest });
            FastBeeAiMcpConnector.start();
            resumeMcp(connector.deviceId, url).then(function () {
                byId('ai-pair-code').value = '';
                byId('ai-license-code').value = '';
                byId('ai-oauth-token').value = '';
            }).catch(function () {
                setMcpReady(false);
            }).finally(function () { byId('ai-mcp-connect').disabled = false; });
            return;
        }
        if (!code || !authorizationCode) {
            setMcpState('MCP_UNPAIRED', '首次配对或变更 MCP 地址时需要一次性配对码和公司授权码。');
            return;
        }
        byId('ai-mcp-connect').disabled = true;
        FastBeeAiMcpConnector.pair(url, code, authorizationCode).then(function (paired) {
            if (!paired || paired.ok !== true) throw new Error((paired && paired.error) || 'MCP_PAIR_FAILED');
            FastBeeAiMcpConnector.start();
            setMcpState('CONNECTOR_ONLINE', '设备配对已完成，正在验证 MCP 会话。');
            FastBeeAiMcpTools.configure({ cloudBase: url, oauthToken: token, deviceId: paired.deviceId,
                getBaseRevision: FastBeeAiMcpConnector.readGlobalRevision, confirm: confirmMcpRequest });
            byId('ai-pair-code').value = '';
            byId('ai-license-code').value = '';
            byId('ai-oauth-token').value = '';
            return resumeMcp(paired.deviceId, url);
        }).catch(function (error) {
            setMcpReady(false);
            setMcpState('DEGRADED', 'MCP 配对或初始化失败：' + (errorMessage(error) || 'MCP_PAIR_FAILED') + '；本地 AI 不受影响。');
        }).finally(function () { byId('ai-mcp-connect').disabled = false; });
    }
    function disconnectMcp() {
        if (window.FastBeeAiMcpConnector) FastBeeAiMcpConnector.revoke();
        if (window.FastBeeAiMcpTools) FastBeeAiMcpTools.disconnect();
        setMcpReady(false);
        setMcpState('MCP_UNPAIRED', '会话已断开；重新配对后可再次连接。');
        syncOnlineEntry();
    }
    function loadConfig() {
        var generation = lifecycleGeneration;
        return apiGet('/api/ai/config').then(unwrap).then(function (config) {
            if (leaving || generation !== lifecycleGeneration) return;
            latestConfig = config;
            preparePairingHandoff();
            byId('ai-base-url').value = config.baseUrl || '';
            byId('ai-model').value = config.model || '';
            byId('ai-mcp-url').value = config.mcpBaseUrl || '';
            applyActiveState();
            prepareMcp();
        }).catch(function (error) {
            if (leaving || generation !== lifecycleGeneration) return;
            latestConfig = { active: false, runtimeReason: 'config_unavailable' };
            applyActiveState();
            setStatus('ai-config-status', '连接配置加载失败：' + errorMessage(error), true);
        });
    }
    function renderExecution(result) {
        var target = byId('ai-execution-result');
        target.textContent = '';
        var rows = [
            ['已接受', result.accepted === true],
            ['已持久化', result.persisted === true],
            ['配置回读一致', result.readback === true],
            ['采样/运行已观察', result.observed === true],
            ['物理负载已动作', result.physicalConfirmed === true]
        ];
        rows.forEach(function (row) {
            var item = document.createElement('div');
            item.textContent = row[0] + '：' + (row[1] ? '是' : (row[0] === '物理负载已动作' ? '物理动作未确认' : '否/待确认'));
            target.appendChild(item);
        });
        show('ai-execution-result', true);
    }
    function pollJob() {
        if (!activeJob) return;
        var jobId = activeJob;
        apiGet('/api/ai/jobs/' + encodeURIComponent(jobId)).then(unwrap).then(function (job) {
            if (activeJob !== jobId) return;
            if (job.state === 'awaiting_tool') {
                setStatus('ai-chat-status', '等待受控工具结果…');
                if (!activeToolJob) {
                    activeToolJob = jobId;
                    FastBeeAiMcpTools.executeJob(job).then(function () {
                        activeToolJob = null;
                        if (activeJob === jobId) pollTimer = setTimeout(pollJob, 50);
                    }).catch(function (error) {
                        activeToolJob = null;
                        activeJob = null;
                        byId('ai-send').disabled = latestConfig.active !== true;
                        setStatus('ai-chat-status', '工具结果未接受：' + errorMessage(error), true);
                    });
                }
                return;
            }
            if (job.state === 'queued' || job.state === 'running') {
                setStatus('ai-chat-status', '模型处理中…');
                pollTimer = setTimeout(pollJob, 250);
                return;
            }
            activeToolJob = null;
            activeJob = null;
            byId('ai-cancel').disabled = true;
            byId('ai-send').disabled = latestConfig.active !== true;
            if (job.state === 'failed' || job.state === 'cancelled') {
                setStatus('ai-chat-status', '任务未执行：' + (job.error || job.state), true);
                return;
            }
            appendMessage('assistant', job.text || '已完成');
            setStatus('ai-chat-status', '');
            if (job.proposalId) {
                activeProposal = job.proposalId;
                byId('ai-proposal-summary').textContent = job.text || '配置草案尚未写入设备。';
                show('ai-proposal', true);
            }
        }).catch(function (error) {
            activeJob = null;
            byId('ai-send').disabled = latestConfig.active !== true;
            setStatus('ai-chat-status', '任务状态读取失败：' + errorMessage(error), true);
        });
    }
    function send() {
        var input = byId('ai-message');
        var message = input.value.trim();
        if (!message || activeJob || latestConfig.active !== true) return;
        if (cloudModeSelected()) {
            setStatus('ai-chat-status', '本地任务被拒绝：AI_CLOUD_ASSISTANT_SELECTED', true);
            return;
        }
        if (utf8Size(message) > 2000) {
            setStatus('ai-chat-status', '发送失败：AI_MESSAGE_TOO_LARGE', true);
            return;
        }
        appendMessage('user', message);
        input.value = '';
        byId('ai-send').disabled = true;
        byId('ai-cancel').disabled = false;
        setStatus('ai-chat-status', '正在创建任务…');
        var payload = { message: message, clientSessionId: clientSessionId, mcpEnabled: mcpReady,
            channel: mcpReady ? 'DEVICE_AI_MCP' : 'DEVICE_AI_STANDALONE' };
        if (mcpReady && documentContext) payload.documentContext = documentContext;
        if (mcpReady && window.FastBeeAiMcpTools && typeof FastBeeAiMcpTools.providerCatalog === 'function') {
            payload.mcpToolCatalog = FastBeeAiMcpTools.providerCatalog().tools;
        }
        apiPostJson('/api/ai/jobs', payload).then(unwrap).then(function (job) {
            if (leaving) {
                apiPostJson('/api/ai/jobs/' + encodeURIComponent(job.jobId) + '/cancel', {}).catch(function () {});
                return;
            }
            activeJob = job.jobId;
            pollJob();
        }).catch(function (error) {
            byId('ai-send').disabled = false;
            byId('ai-cancel').disabled = true;
            setStatus('ai-chat-status', '发送失败：' + errorMessage(error), true);
        });
    }
    function cancel() {
        if (!activeJob) return;
        var jobId = activeJob;
        stopPolling();
        activeJob = null;
        if (window.FastBeeAiMcpTools) FastBeeAiMcpTools.cancel(jobId);
        activeToolJob = null;
        byId('ai-cancel').disabled = true;
        byId('ai-send').disabled = latestConfig.active !== true;
        apiPostJson('/api/ai/jobs/' + encodeURIComponent(jobId) + '/cancel', {}).catch(function () {});
        setStatus('ai-chat-status', '已请求取消；网络请求可能仍需等待超时结束。');
    }
    function submitMqttSecret() {
        if (!mcpReady || !window.FastBeeAiMcpConnector) return;
        var value = byId('ai-secret-value').value;
        var secretRef = byId('ai-secret-ref').value;
        var key = 'web-secret-' + Date.now() + '-' + Math.random().toString(36).slice(2, 12);
        byId('ai-secret-submit').disabled = true;
        FastBeeAiMcpConnector.submitSecret(secretRef, value, key).then(function () {
            byId('ai-secret-value').value = '';
            setStatus('ai-config-status', '秘密已仅提交到设备接口；云端和模型未接收该值。');
        }).catch(function (error) {
            setStatus('ai-config-status', '秘密提交失败：' + errorMessage(error), true);
        }).finally(function () { byId('ai-secret-submit').disabled = false; });
    }
    function testMqtt() {
        if (!mcpReady || !activeDraftId) {
            setStatus('ai-config-status', '请先让 AI 生成并预检一个 MQTT 配置草案。', true);
            return;
        }
        byId('ai-mqtt-test').disabled = true;
        FastBeeAiMcpTools.testMqttConfiguration(activeDraftId, { humanConfirmed: true }).then(function (result) {
            setStatus('ai-config-status', result.connected === true ? 'MQTT 单次连接测试成功。' : 'MQTT 连接测试未连接；请核对状态。', result.connected !== true);
        }).catch(function (error) {
            setStatus('ai-config-status', 'MQTT 测试失败：' + errorMessage(error), true);
        }).finally(function () { byId('ai-mqtt-test').disabled = false; });
    }
    var MAINTENANCE_ACTIONS = ['OTA_UPLOAD', 'RESTART', 'FACTORY_RESET', 'ACCOUNT_UPDATE', 'ACCOUNT_UNLOCK',
        'OUTPUT_COMMAND'];
    var MAINTENANCE_SECRET_ACTIONS = ['FACTORY_RESET', 'ACCOUNT_UPDATE'];
    function clearMaintenanceSecrets() {
        ['ai-maintenance-current-password', 'ai-maintenance-new-password'].forEach(function (id) {
            var input = byId(id);
            if (input) input.value = '';
        });
        if (window.FastBeeAiMcpConnector && typeof window.FastBeeAiMcpConnector.clearMaintenanceLocal === 'function') {
            window.FastBeeAiMcpConnector.clearMaintenanceLocal();
        }
    }
    function syncMaintenanceFields() {
        var actionInput = byId('ai-maintenance-action');
        if (!actionInput) return;
        var action = actionInput.value;
        var fileInput = byId('ai-maintenance-file');
        var currentInput = byId('ai-maintenance-current-password');
        var newInput = byId('ai-maintenance-new-password');
        if (fileInput) fileInput.disabled = action !== 'OTA_UPLOAD';
        if (currentInput) currentInput.disabled = MAINTENANCE_SECRET_ACTIONS.indexOf(action) < 0;
        if (newInput) newInput.disabled = action !== 'ACCOUNT_UPDATE';
    }
    function renderMaintenanceResult(result) {
        var step = result.steps && result.steps[0] ? result.steps[0] : result;
        var flags = [
            ['已接受', step.accepted === true],
            ['已持久化', step.persisted === true],
            ['回读一致', step.readback === true],
            ['运行已观察', step.observed === true],
            ['物理已确认', step.physicalConfirmed === true]
        ].map(function (row) { return row[0] + '：' + (row[1] ? '是' : '否/待确认'); }).join('；');
        var state = result.state || 'UNKNOWN';
        var text = '操作 ' + (result.operationId || '') + ' 状态 ' + state + '；' + flags;
        if (state === 'UNKNOWN') {
            text += '；结果不明：仅做只读状态查询恢复，不会自动重放';
        }
        setStatus('ai-maintenance-status', text, state !== 'SUCCEEDED');
    }
    function runMaintenance() {
        var connector = window.FastBeeAiMcpConnector;
        var button = byId('ai-maintenance-execute');
        if (!connector || !button) return;
        var connectorStatus = typeof connector.status === 'function' ? connector.status() : null;
        if (!connectorStatus || connectorStatus.paired !== true) {
            setStatus('ai-maintenance-status', 'MCP 未配对；请先完成配对并连接。', true);
            return;
        }
        var action = byId('ai-maintenance-action').value;
        var target = (byId('ai-maintenance-target').value || '').trim();
        if (MAINTENANCE_ACTIONS.indexOf(action) < 0 || !target) {
            setStatus('ai-maintenance-status', '维护动作或目标无效。', true);
            return;
        }
        var parametersPromise;
        if (action === 'OTA_UPLOAD') {
            var fileInput = byId('ai-maintenance-file');
            var file = fileInput && fileInput.files ? fileInput.files[0] : null;
            if (!file) {
                setStatus('ai-maintenance-status', '请选择本地固件文件。', true);
                return;
            }
            // OTA 文件只留在页面内存 File 中，经连接器分块直传设备，不进云端
            parametersPromise = connector.prepareMaintenanceOta(file).then(function (meta) {
                return { fileName: meta.fileName, sizeBytes: meta.sizeBytes, sha256: meta.sha256 };
            });
        } else if (action === 'OUTPUT_COMMAND') {
            parametersPromise = Promise.resolve({ command: 'SET', value: 1 });
        } else {
            parametersPromise = Promise.resolve({});
        }
        if (MAINTENANCE_SECRET_ACTIONS.indexOf(action) >= 0) {
            // 账号/恢复出厂密码仅经页面内存传递，结束后立即清理
            connector.setMaintenanceSecrets({
                currentPassword: byId('ai-maintenance-current-password').value,
                newPassword: byId('ai-maintenance-new-password').value
            });
        }
        button.disabled = true;
        setStatus('ai-maintenance-status', '正在申请维护确认…');
        parametersPromise.then(function (parameters) {
            return connector.readGlobalRevision().then(function (revision) {
                var request = { action: action, target: target, parameters: parameters,
                    currentRevision: revision, channel: 'DEVICE_BROWSER' };
                return connector.requestMaintenanceConfirmation(request).then(function (challenge) {
                    var summary = '维护动作：' + action + '\n目标：' + target +
                        '\n当前配置版本：' + revision + '\n参数摘要：' + JSON.stringify(parameters) +
                        '\n确认后下发到设备执行；结果不明时不会自动重放。';
                    if (typeof window.FBConfirm !== 'function') {
                        setStatus('ai-maintenance-status', '确认组件不可用；未执行任何维护动作。', true);
                        return null;
                    }
                    return window.FBConfirm({ title: '复核并执行维护', message: summary,
                        danger: true, requireCheck: true,
                        checkLabel: '我已核对设备、动作、目标、配置版本和参数摘要，确认执行'
                    }).then(function (confirmed) {
                        if (!confirmed) {
                            setStatus('ai-maintenance-status', '已取消；未执行任何维护动作。');
                            return null;
                        }
                        setStatus('ai-maintenance-status', '已确认，正在执行维护操作…');
                        return connector.executeMaintenance(challenge.operationId, request, 'CONFIRM');
                    });
                });
            });
        }).then(function (result) {
            if (result) renderMaintenanceResult(result);
        }).catch(function (error) {
            setStatus('ai-maintenance-status', '维护未执行或结果不明：' + ((error && errorMessage(error)) || 'MAINTENANCE_FAILED') +
                '；不会自动重试，请先只读查询设备状态。', true);
        }).finally(function () {
            button.disabled = false;
            clearMaintenanceSecrets();
        });
    }
    function openProductBundle() {
        if (leaving) return;
        if (window.FastBeeProductBundlePanel) {
            window.FastBeeProductBundlePanel.open();
            return;
        }
        if (typeof ModuleLoader === 'undefined' || typeof ModuleLoader.loadModule !== 'function') {
            setStatus('ai-chat-status', '产品包模块不可用，请刷新页面重试。', true);
            return;
        }
        setStatus('ai-chat-status', '正在加载产品包模块…');
        ModuleLoader.loadModule('product-bundle', function () {
            if (leaving) return;
            if (window.FastBeeProductBundlePanel) {
                window.FastBeeProductBundlePanel.open();
                setStatus('ai-chat-status', '');
            } else {
                setStatus('ai-chat-status', '产品包模块未加载，无法生成导入包。', true);
            }
        });
    }
    function bind() {
        var page = byId('ai-page');
        if (!page || page.dataset.aiBound === '1') return;
        page.dataset.aiBound = '1';
        ensureOnlineEntryUi();
        ensureTemplateUi();
        emptyConversationHtml = byId('ai-messages').innerHTML;
        document.querySelectorAll('[data-ai-tab]').forEach(function (button) {
            button.addEventListener('click', function () { selectTab(button.getAttribute('data-ai-tab')); });
            button.addEventListener('keydown', function (event) {
                if (event.key !== 'ArrowLeft' && event.key !== 'ArrowRight') return;
                event.preventDefault();
                selectTab(button.getAttribute('data-ai-tab') === 'chat' ? 'config' : 'chat');
                document.querySelector('[data-ai-tab="' + (button.getAttribute('data-ai-tab') === 'chat' ? 'config' : 'chat') + '"]').focus();
            });
        });
        byId('ai-messages').addEventListener('click', function (event) {
            var button = event.target.closest('[data-ai-prompt]');
            if (!button || !this.contains(button)) return;
            byId('ai-message').value = button.getAttribute('data-ai-prompt');
            syncComposer();
            byId('ai-message').focus();
        });
        byId('ai-message').addEventListener('input', syncComposer);
        byId('ai-message').addEventListener('keydown', function (event) {
            if (event.key === 'Enter' && !event.shiftKey && !event.isComposing && event.keyCode !== 229) {
                event.preventDefault();
                send();
            }
        });
        byId('ai-new-chat').addEventListener('click', resetConversation);
        byId('ai-product-bundle').addEventListener('click', openProductBundle);
        byId('ai-doc-toggle').addEventListener('click', function () {
            var row = byId('ai-document-search-row');
            var open = row.classList.toggle('ai-hidden') === false;
            byId('ai-doc-toggle').setAttribute('aria-expanded', open ? 'true' : 'false');
        });
        byId('ai-template-library').addEventListener('click', openTemplateLibrary);
        byId('ai-template-reload').addEventListener('click', loadTemplates);
        byId('ai-template-copy').addEventListener('click', copySelectedTemplate);
        byId('ai-template-help').addEventListener('click', function () {
            var text = byId('ai-template-help-text');
            var open = text.classList.toggle('ai-hidden') === false;
            byId('ai-template-help').setAttribute('aria-expanded', open ? 'true' : 'false');
        });
        syncComposer();
        byId('ai-send').addEventListener('click', send);
        byId('ai-cancel').addEventListener('click', cancel);
        byId('ai-mcp-connect').addEventListener('click', connectMcp);
        byId('ai-pairing-refresh').addEventListener('click', function () { refreshPairingCode(); });
        byId('ai-pairing-copy').addEventListener('click', copyPairingCode);
        document.addEventListener('visibilitychange', function () {
            if (document.hidden) return;
            updatePairingCountdown();
            // 回显时若配对码已到期补一次更新；隐藏期间不刷新
            if (!leaving && pairingCode && pairingDeadline && !pairingBusy && Date.now() >= pairingDeadline) {
                refreshPairingCode();
            }
        });
        byId('ai-cloud-mode').addEventListener('change', function () { onCloudModeToggle(this); });
        byId('ai-open-online').addEventListener('click', function () { openOnlineAssistant(this); });
        byId('ai-oauth-begin').addEventListener('click', beginOAuthFlow);
        byId('ai-mcp-resume').addEventListener('click', function () { restoreMcp(); });
        byId('ai-mcp-disconnect').addEventListener('click', disconnectMcp);
        byId('ai-secret-submit').addEventListener('click', submitMqttSecret);
        byId('ai-mqtt-test').addEventListener('click', testMqtt);
        byId('ai-maintenance-execute').addEventListener('click', runMaintenance);
        byId('ai-maintenance-action').addEventListener('change', function () {
            clearMaintenanceSecrets();
            syncMaintenanceFields();
        });
        syncMaintenanceFields();
        byId('ai-document-upload').addEventListener('click', function () {
            var file = byId('ai-document-file').files[0];
            if (!mcpReady || !file) return;
            setStatus('ai-chat-status', '正在申请上传票据并直传云端…');
            FastBeeAiMcpDocuments.upload(file, { humanConfirmed: true }).then(function (status) {
                setStatus('ai-chat-status', '文档状态：' + (status.state || '已上传，等待解析'));
            }).catch(function (error) { setStatus('ai-chat-status', '上传失败：' + errorMessage(error), true); })
                .finally(function () { byId('ai-document-file').value = ''; });
        });
        byId('ai-doc-search').addEventListener('click', function () {
            if (!mcpReady) return;
            var query = byId('ai-doc-query').value.trim();
            FastBeeAiMcpDocuments.search(query).then(function (result) {
                documentContext = FastBeeAiMcpDocuments.buildDocumentContext(result);
                renderToolResult({ name: 'search_documents', result: result });
                setStatus('ai-chat-status', '已生成带引用的不可信文档上下文；不会自动应用配置。');
            }).catch(function (error) { setStatus('ai-chat-status', '检索失败：' + errorMessage(error), true); });
        });
        byId('ai-deepseek-preset').addEventListener('click', function () {
            byId('ai-base-url').value = 'https://api.deepseek.com';
            byId('ai-model').value = 'deepseek-chat';
        });
        byId('ai-provider-form').addEventListener('submit', function (event) {
            event.preventDefault();
            setStatus('ai-config-status', '正在保存本地模型配置…');
            apiPut('/api/ai/config', {
                baseUrl: byId('ai-base-url').value,
                model: byId('ai-model').value,
                apiKey: byId('ai-api-key').value,
                clearApiKey: byId('ai-clear-key').checked
            }).then(unwrap).then(function () {
                byId('ai-api-key').value = '';
                byId('ai-clear-key').checked = false;
                setStatus('ai-config-status', '本地模型配置已保存。');
            }).catch(function (error) { setStatus('ai-config-status', '保存失败：' + errorMessage(error), true); });
        });
        byId('ai-mcp-form').addEventListener('submit', function (event) {
            event.preventDefault();
            apiPut('/api/ai/mcp-config', { mcpBaseUrl: byId('ai-mcp-url').value }).then(unwrap).then(function () {
                setStatus('ai-config-status', 'MCP 地址已独立保存；本地模型配置未改变。');
            }).catch(function (error) { setStatus('ai-config-status', 'MCP 保存失败：' + errorMessage(error), true); });
        });
        byId('ai-confirm-proposal').addEventListener('click', function () {
            if (!activeProposal) return;
            var proposalId = activeProposal;
            byId('ai-confirm-proposal').disabled = true;
            apiPostJson('/api/ai/proposals/' + encodeURIComponent(proposalId) + '/execute', { confirmationText: '确认执行' })
                .then(unwrap).then(function (result) {
                    activeProposal = null;
                    show('ai-proposal', false);
                    renderExecution(result);
                }).catch(function (error) {
                    byId('ai-confirm-proposal').disabled = false;
                    setStatus('ai-chat-status', '执行未获准或失败：' + errorMessage(error), true);
                });
        });
        byId('ai-issue-draft').addEventListener('click', function () {
            var preview = byId('ai-issue-preview');
            preview.value = 'FastBee AI 问题草稿\n功能：aiAssistant\nactive：' + (latestConfig.active === true) +
                '\nruntimeReason：' + (latestConfig.runtimeReason || 'unknown') +
                '\n错误码：' + (byId('ai-chat-status').textContent || 'none') +
                '\n（未包含聊天、凭据、完整配置或日志）';
            show('ai-issue-preview', true);
        });
        if (toolResultHandler) window.removeEventListener('fastbee:ai-tool-result', toolResultHandler);
        toolResultHandler = function (event) { renderToolResult(event.detail || {}); };
        window.addEventListener('fastbee:ai-tool-result', toolResultHandler);
        if (pagehideHandler) window.removeEventListener('pagehide', pagehideHandler);
        pagehideHandler = function () { leaving = true; cancel(); resetView(); };
        window.addEventListener('pagehide', pagehideHandler);
    }

    AppState.registerModule('ai', {
        loadAiPage: function () {
            leaving = false;
            resetView();
            handoffQueryId = readHandoffQuery();
            bind();
            return loadConfig();
        },
        unloadAiPage: resetView
    });
})();
