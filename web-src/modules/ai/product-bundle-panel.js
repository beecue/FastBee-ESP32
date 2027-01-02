/*
 * 平台导入包预览面板（设备 AI 会话操作“生成平台导入包”）。
 * 只读采集：/api/mcp/capabilities（revision 前后比对）、/api/device/info、
 * /api/system/info、/api/network/status、/api/peripherals、/api/periph-exec、
 * /api/protocol/config；不调用任何写接口，不要求开发者模式。
 * 生成与下载复用 window.FastBeeProductBundle（同 bundle 内的 Task 1 生成器）；
 * warnings 仅供预览，下载文件不含 warnings 与受控字段。
 * 本面板不是配置编辑器：默认展示摘要、冲突、未映射项和可编辑 JSON，
 * 用户确认且 validate() 无错误后才会下载本地文件，绝不写回设备。
 */
(function (root) {
    'use strict';

    var MAX_COLLECT_ATTEMPTS = 2;

    var overlay = null;
    var state = null;
    var generation = 0;

    function byId(id) { return document.getElementById(id); }
    function isActive(gen) { return gen === generation && !!overlay; }
    function cancelled() {
        var error = new Error('BUNDLE_CANCELLED');
        error.cancelled = true;
        return error;
    }
    function ensureActive(gen) {
        if (!isActive(gen)) throw cancelled();
    }
    function setStatus(text, error) {
        var element = byId('ai-bundle-status');
        if (!element) return;
        element.textContent = text || '';
        element.classList.toggle('ai-error', !!error);
    }
    function errorMessage(error) {
        var data = error && error.data;
        return (data && (data.error || data.message)) || (error && error.message) || 'DEVICE_API_FAILED';
    }
    function unwrap(response) {
        if (!response || response.success !== true) {
            var error = new Error((response && (response.error || response.code)) || 'DEVICE_API_FAILED');
            error.status = response && response.status;
            throw error;
        }
        return response.data === undefined ? response : response.data;
    }
    function readRevision() {
        return apiGet('/api/mcp/capabilities').then(function (response) {
            if (!response || response.success !== true ||
                typeof response.revision !== 'string' || !response.revision) {
                throw new Error('REVISION_UNAVAILABLE');
            }
            return response.revision;
        });
    }
    // 串行只读采集：ESP32 堆受限时不并发请求；每步之间检查代际，离页即废弃
    function collectOnce(gen) {
        var out = {};
        return readRevision().then(function (revision) {
            ensureActive(gen);
            out.revision = revision;
            return apiGet('/api/device/info');
        }).then(function (response) {
            ensureActive(gen);
            var data = unwrap(response) || {};
            out.device = { deviceId: data.deviceId, deviceName: data.deviceName };
            return apiGet('/api/system/info');
        }).then(function (response) {
            ensureActive(gen);
            var data = unwrap(response) || {};
            out.system = { firmwareVersion: data.device ? data.device.firmwareVersion : '' };
            return apiGet('/api/network/status');
        }).then(function (response) {
            ensureActive(gen);
            var data = unwrap(response) || {};
            out.network = { networkType: data.deviceNetworkType };
            return apiGet('/api/peripherals', { pageSize: 100, compact: 1 });
        }).then(function (response) {
            ensureActive(gen);
            out.peripherals = unwrap(response) || [];
            return apiGet('/api/periph-exec', { pageSize: 100 });
        }).then(function (response) {
            ensureActive(gen);
            out.rules = unwrap(response) || [];
            return apiGet('/api/protocol/config');
        }).then(function (response) {
            ensureActive(gen);
            out.protocol = unwrap(response) || {};
            return readRevision();
        }).then(function (revision) {
            ensureActive(gen);
            if (revision !== out.revision) throw new Error('REVISION_CHANGED');
            return out;
        });
    }
    // 生成期间配置变化必须重新读取；连续变化有界重试后失败关闭
    function collect(gen) {
        var attempt = 0;
        var run = function () {
            attempt++;
            return collectOnce(gen).catch(function (error) {
                if (!error || error.cancelled) throw error;
                if (error.message === 'REVISION_CHANGED' && attempt < MAX_COLLECT_ATTEMPTS) {
                    setStatus('设备配置正在变化，正在重新读取…');
                    return run();
                }
                throw error;
            });
        };
        return run();
    }
    function el(tag, className, text) {
        var node = document.createElement(tag);
        if (className) node.className = className;
        if (text !== undefined) node.textContent = text;
        return node;
    }
    function close() {
        generation++;
        state = null;
        if (overlay) {
            overlay.remove();
            overlay = null;
        }
    }
    function summaryRow(label, valueId, value) {
        var row = el('div', 'ai-bundle-row');
        row.appendChild(el('span', 'ai-bundle-label', label));
        row.appendChild(el('span', 'ai-bundle-value', value)).id = valueId;
        return row;
    }
    function syncJson() {
        var input = byId('ai-bundle-json');
        if (input && state) input.value = JSON.stringify(state.bundle, null, 2);
        if (state) state.dirty = false;
    }
    function refreshSummary() {
        if (!state) return;
        var bundle = state.bundle;
        var nameInput = byId('ai-bundle-product-name');
        if (nameInput && bundle.product) nameInput.value = bundle.product.productName || '';
        var count = byId('ai-bundle-models-count');
        if (count) {
            count.textContent = String(Array.isArray(bundle.thingsModels) ? bundle.thingsModels.length : 0);
        }
    }
    function applyJson() {
        if (!state) return false;
        var input = byId('ai-bundle-json');
        var parsed;
        try {
            parsed = JSON.parse(input.value);
        } catch (_) {
            setStatus('JSON_INVALID：编辑内容不是合法 JSON，未应用。', true);
            return false;
        }
        state.bundle = parsed;
        state.dirty = false;
        refreshSummary();
        setStatus('已应用 JSON 修改；下载前会重新校验格式。');
        return true;
    }
    function download(gen) {
        if (!state || !isActive(gen)) return;
        if (state.dirty && !applyJson()) return;
        var errors = root.FastBeeProductBundle.validate(state.bundle);
        if (errors.length) {
            setStatus('校验未通过：' + errors.join('、') + '；请修正后再下载。', true);
            return;
        }
        var revisionAtPreview = state.revision;
        setStatus('正在核对设备配置版本…');
        readRevision().then(function (revision) {
            if (!isActive(gen) || !state) return;
            if (revision !== revisionAtPreview) {
                setStatus('REVISION_STALE：设备配置已变化（' + revisionAtPreview + ' → ' + revision +
                    '），请重新生成后再下载。', true);
                return;
            }
            root.FastBeeProductBundle.download(state.bundle, state.deviceId);
            setStatus('已下载导入包；导入不等于上线，请在平台发布产品并配置 MQTT 凭据。');
        }).catch(function (error) {
            if (!isActive(gen)) return;
            setStatus('版本核对失败：' + errorMessage(error) + '；未下载。', true);
        });
    }
    function actionButton(id, text, primary, onClick) {
        var button = el('button', primary ? 'fb-btn fb-btn-primary' : 'fb-btn', text);
        button.id = id;
        button.type = 'button';
        button.addEventListener('click', onClick);
        return button;
    }
    function renderLoading() {
        var body = byId('ai-bundle-body');
        body.textContent = '';
        body.appendChild(el('div', 'ai-bundle-status', '')).id = 'ai-bundle-status';
        setStatus('正在读取设备配置…');
        var footer = byId('ai-bundle-footer');
        footer.textContent = '';
        footer.appendChild(actionButton('ai-bundle-cancel', '取消', false, close));
    }
    function renderError(gen, error) {
        var body = byId('ai-bundle-body');
        body.textContent = '';
        body.appendChild(el('div', 'ai-bundle-status', '')).id = 'ai-bundle-status';
        if (error && error.message === 'REVISION_CHANGED') {
            setStatus('设备配置持续变化（REVISION_CHANGED），已放弃本次生成；请稍后重新生成。', true);
        } else {
            setStatus('配置读取失败：' + errorMessage(error) + '；未生成导入包。', true);
        }
        var footer = byId('ai-bundle-footer');
        footer.textContent = '';
        footer.appendChild(actionButton('ai-bundle-regenerate', '重新生成', false, function () {
            close();
            open();
        }));
        footer.appendChild(actionButton('ai-bundle-cancel', '关闭', false, close));
    }
    function renderPreview(gen, out) {
        var built = root.FastBeeProductBundle.build({
            device: out.device,
            system: out.system,
            network: out.network,
            peripherals: out.peripherals,
            rules: out.rules,
            protocol: out.protocol
        });
        state = {
            bundle: built.bundle,
            warnings: built.warnings,
            revision: out.revision,
            deviceId: (out.device && out.device.deviceId) || '',
            dirty: false
        };
        var body = byId('ai-bundle-body');
        body.textContent = '';
        body.appendChild(el('div', 'ai-bundle-status', '')).id = 'ai-bundle-status';
        var summary = el('div', 'ai-bundle-summary');
        if (state.bundle.product) {
            var nameRow = el('div', 'ai-bundle-row');
            nameRow.appendChild(el('label', 'ai-bundle-label', '产品名称')).htmlFor = 'ai-bundle-product-name';
            var nameInput = document.createElement('input');
            nameInput.id = 'ai-bundle-product-name';
            nameInput.className = 'ai-config-input';
            nameInput.type = 'text';
            nameInput.maxLength = 64;
            nameInput.value = state.bundle.product.productName || '';
            nameInput.addEventListener('change', function () {
                if (!state || !state.bundle.product) return;
                state.bundle.product.productName = nameInput.value;
                syncJson();
                setStatus('产品名称已更新。');
            });
            nameRow.appendChild(nameInput);
            summary.appendChild(nameRow);
        } else {
            summary.appendChild(summaryRow('导入目标', 'ai-bundle-target',
                '已有产品 ' + state.bundle.targetProductId));
        }
        var device = state.bundle.devices[0] || {};
        summary.appendChild(summaryRow('设备序列号', 'ai-bundle-serial', device.serialNumber || '—'));
        summary.appendChild(summaryRow('固件版本', 'ai-bundle-firmware',
            device.firmware_version === null || device.firmware_version === undefined
                ? '无法解析，请编辑 JSON 填写' : String(device.firmware_version)));
        summary.appendChild(summaryRow('物模型数量', 'ai-bundle-models-count',
            String(state.bundle.thingsModels.length)));
        summary.appendChild(summaryRow('配置版本', 'ai-bundle-revision', state.revision));
        body.appendChild(summary);
        if (!out.peripherals.length) {
            body.appendChild(el('p', 'ai-bundle-note', '当前设备没有外设配置：导入包只包含产品与设备信息，物模型为空。'))
                .id = 'ai-bundle-empty-note';
        }
        var warningsBox = el('div', 'ai-bundle-warnings');
        warningsBox.id = 'ai-bundle-warnings';
        if (state.warnings.length) {
            state.warnings.forEach(function (warning) {
                warningsBox.appendChild(el('div', 'ai-bundle-warning',
                    '[' + warning.code + '] ' + warning.message));
            });
        } else {
            warningsBox.appendChild(el('div', 'ai-bundle-note', '无冲突或未映射项。'));
        }
        body.appendChild(warningsBox);
        body.appendChild(el('p', 'ai-bundle-guidance',
            '导入不等于上线：导入后仍需在 FastBee 平台发布产品并为设备配置 MQTT 凭据，设备才会上线。' +
            '本地下载不修改设备配置，也不会连接平台。')).id = 'ai-bundle-guidance';
        var json = document.createElement('textarea');
        json.id = 'ai-bundle-json';
        json.className = 'ai-bundle-json';
        json.setAttribute('aria-label', '可编辑的导入包 JSON');
        json.spellcheck = false;
        json.addEventListener('input', function () {
            if (state) state.dirty = true;
        });
        body.appendChild(json);
        syncJson();
        var footer = byId('ai-bundle-footer');
        footer.textContent = '';
        footer.appendChild(actionButton('ai-bundle-apply', '应用 JSON 修改', false, applyJson));
        footer.appendChild(actionButton('ai-bundle-regenerate', '重新生成', false, function () {
            close();
            open();
        }));
        footer.appendChild(actionButton('ai-bundle-download', '下载导入包', true, function () {
            download(gen);
        }));
        setStatus('已生成预览（配置版本 ' + state.revision + '）；请核对摘要、警告与 JSON 后下载。');
    }
    function buildOverlay() {
        overlay = el('div', 'modal is-visible ai-bundle-overlay');
        overlay.id = 'ai-bundle-overlay';
        var content = el('div', 'modal-content ai-bundle-modal');
        content.setAttribute('role', 'dialog');
        content.setAttribute('aria-modal', 'true');
        content.setAttribute('aria-label', '平台导入包预览');
        var header = el('div', 'modal-header');
        header.appendChild(el('h3', '', '平台导入包预览'));
        var closeButton = el('button', 'fb-btn fb-btn-sm', '关闭');
        closeButton.id = 'ai-bundle-close';
        closeButton.type = 'button';
        closeButton.addEventListener('click', close);
        header.appendChild(closeButton);
        var body = el('div', 'modal-body');
        body.id = 'ai-bundle-body';
        var footer = el('div', 'modal-footer');
        footer.id = 'ai-bundle-footer';
        content.appendChild(header);
        content.appendChild(body);
        content.appendChild(footer);
        overlay.appendChild(content);
        document.body.appendChild(overlay);
    }
    function open() {
        if (overlay) return;
        if (!root.FastBeeProductBundle) return;
        var gen = ++generation;
        state = null;
        buildOverlay();
        renderLoading();
        collect(gen).then(function (out) {
            if (!isActive(gen)) return;
            renderPreview(gen, out);
        }).catch(function (error) {
            if (!isActive(gen) || (error && error.cancelled)) return;
            renderError(gen, error);
        });
    }

    root.FastBeeProductBundlePanel = {
        open: open,
        close: close,
        isOpen: function () { return !!overlay; }
    };
    // 向 ModuleLoader 登记加载完成：真实管线只在 registerModule 后触发 loadModule 回调
    if (typeof AppState !== 'undefined' && typeof AppState.registerModule === 'function') {
        AppState.registerModule('product-bundle', {});
    }
}(typeof window !== 'undefined' ? window : globalThis));
