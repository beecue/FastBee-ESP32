import { createSchemeSession, supportsSchemeReview } from './device-scheme-session.mjs';

// Mount in a dedicated container. The host owns pairing, authorization and page lifecycle.
export function mountSchemeReview(root, { scheme, target, bind, access, en = false }) {
    const t = (zh, english) => en ? english : zh;
    const identity = access();
    if (identity?.kind !== 'personal' || identity.active !== true || identity.canConfigure !== true ||
        !identity.context || typeof identity.context !== 'object' || identity.deviceId !== target?.id ||
        !Number.isSafeInteger(identity.expiresAt) || identity.expiresAt <= Date.now() ||
        !supportsSchemeReview(target)) return null;
    const owner = identity.context;
    const deviceId = target.id;
    const page = root.ownerDocument;
    const panel = page.createElement('section');
    panel.style.cssText = 'display:grid;gap:.75rem;min-width:0;overflow-wrap:anywhere';
    panel.setAttribute('aria-label', t('单台设备方案复核', 'Single-device scheme review'));
    const title = page.createElement('strong');
    title.textContent = t('温湿度采集 · ', 'Climate sampling · ') + target.id;
    const status = page.createElement('div');
    status.setAttribute('role', 'status');
    status.textContent = t('仅新增停用的采集配置和定时规则。保存后需另行启用。', 'Adds a disabled sensor and timer. Enable separately after saving.');
    const detail = page.createElement('div');
    detail.style.whiteSpace = 'pre-line';
    const actions = page.createElement('div');
    actions.style.cssText = 'display:flex;flex-wrap:wrap;gap:.5rem';
    panel.append(title, status, detail, actions);
    root.append(panel);
    let closed = false, pending, session;
    const current = () => {
        const scope = access();
        return !closed && panel.isConnected && !page.hidden && scope?.context === owner &&
            scope.kind === 'personal' && scope.deviceId === deviceId && scope.active === true &&
            scope.canConfigure === true && Number.isSafeInteger(scope.expiresAt) && scope.expiresAt > Date.now()
            ? scope : null;
    };
    function button(label, click) {
        const node = page.createElement('button');
        node.type = 'button';
        node.textContent = label;
        node.addEventListener('click', event => {
            if (!event.isTrusted || closed || !node.isConnected) return;
            actions.replaceChildren();
            click();
        });
        actions.append(node);
    }
    function decide(message, label) {
        if (!current()) return false;
        status.textContent = message;
        return new Promise(resolve => {
            pending = resolve;
            button(t('取消', 'Cancel'), () => { pending = null; resolve(false); });
            button(label, () => { pending = null; resolve(true); });
        });
    }
    function showResult(result) {
        if (!current()) { dispose(); return; }
        actions.replaceChildren();
        detail.textContent = t('草案 ', 'Draft ') + result.draftId +
            (result.operationId ? t('\n操作 ', '\nOperation ') + result.operationId : '') +
            (result.deviceOperationId ? t('\n设备操作 ', '\nDevice operation ') + result.deviceOperationId : '');
        if (result.verified) {
            status.textContent = t('两项停用配置均已保存并回读。', 'Both disabled entries were saved and read back. ') +
                (result.pendingRestart ? t('设备报告需重启。', 'Restart required. ') : '') + t('未验证现场采样。', 'Physical sampling has not been verified.');
        } else {
            status.textContent = t('结果待核实，请勿重新提交。', 'Result unknown. Do not resubmit.');
            if (result.operationId) button(t('查询原操作', 'Check original operation'), () => session.readResult().then(showResult));
        }
    }
    function stop() {
        if (closed) return;
        actions.replaceChildren();
        detail.textContent = '';
        status.textContent = t('复核已停止。如已确认过，请先查询原操作。', 'Review stopped. If already confirmed, check the original operation.');
    }
    button(t('预检本机方案', 'Run preflight'), async () => {
        try {
            status.textContent = t('正在核对当前配置和资源…', 'Checking configuration and resources…');
            session = createSchemeSession({
                bind, access: current,
                review: () => decide(t('请核对本机接线、地址及停用内容。', 'Review the local wiring, address and disabled entries.'), t('已核对本机绑定', 'I checked the binding')),
                confirm: () => decide(t('设备请求确认。只保存上方两项停用配置，是否继续？', 'Device confirmation requested. Save only the two disabled entries above?'), t('确认保存到此设备', 'Confirm save to this device'))
            });
            const view = await session.preview(scheme, target);
            if (!current()) { dispose(); return; }
            const input = view.changes[0].patch.peripherals[0];
            const rule = view.changes[1].patch.rules[0];
            const binding = input.type === 38
                ? 'SHT30 · I²C ' + input.params.busPeripheralId + t(' · 地址 ', ' · Address ') + input.params.address
                : 'DHT11 · GPIO ' + input.pins[0];
            detail.textContent = [
                t('设备 ', 'Device ') + view.targetId, t('配置修订 ', 'Revision ') + view.baseRevision,
                t('草案 ', 'Draft ') + view.draftId, t('草案摘要 ', 'Draft hash ') + view.draftHash,
                input.id + ' · ' + binding + t(' · 停用', ' · Disabled'),
                rule.id + t(' · 每 ', ' · Every ') + rule.triggers[0].intervalSec + t(' 秒采集温湿度 · 停用', ' s · Temperature and humidity · Disabled')
            ].join('\n');
            status.textContent = t('预检通过，尚未保存。', 'Preflight passed. Nothing saved. ') + (view.pendingRestart ? t('保存后需重启。', 'Restart required after saving.') : '');
            button(t('取消', 'Cancel'), () => { session.cancel(); stop(); });
            button(t('复核变更', 'Review changes'), async () => {
                try { showResult(await session.submit(view.previewId)); }
                catch { stop(); }
            });
        } catch (error) {
            stop();
            if (current() && ['UPGRADE_REQUIRED', 'UNSUPPORTED_VERSION'].includes(error?.message)) {
                status.textContent = t('此设备不支持该版本或工业待审分节。请升级适配器或在兼容的 Edge 管理页核对完整原文。', 'Unsupported version or review section. Check the original file in a compatible Edge console.');
            }
        }
    });
    function dispose() {
        if (closed) return;
        closed = true;
        if (session?.status() === 'READY') session.cancel();
        if (pending) pending(false);
        panel.remove();
        page.removeEventListener('visibilitychange', onVisibility);
        page.defaultView.removeEventListener('pagehide', dispose);
    }
    function onVisibility() { if (page.hidden) dispose(); }
    page.addEventListener('visibilitychange', onVisibility);
    page.defaultView.addEventListener('pagehide', dispose);
    return dispose;
}
