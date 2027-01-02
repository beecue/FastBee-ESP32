/**
 * RF 模块 (48)。复用外设弹窗注入的面板工厂，保留 RF 的位数、脉宽及公开回调。
 * 按键持久化到 /config/rf_keys.json。
 */
(function() {
    let panel;
    AppState.registerModule('rf-remote', {
        _rfPanelActive: false,

        initRfManage(create) {
            if (!panel && typeof create !== 'function') return this._initRfManagePanel();
            panel ||= create(this, 'rf', {
                label: ' RF ', radio: ' RF ', hint: 'not-ready', columns: 5,
                fields(data, set) {
                    const bits = data?.bits || 24, pulse = data?.pulse || 350;
                    set('bits', data ? bits : '');
                    set('pulse', data ? pulse + 'μs' : '');
                    return {bits, pulse};
                },
                describe: (code, {bits, pulse}) => code + '（' + bits + '位, 脉宽' + pulse + 'μs）',
                cells: key => '<td>' + escapeHtml(String(key.bits || 24)) + '</td><td>' +
                    escapeHtml(String(key.pulse || 350)) + 'μs</td>'
            });
            this._rfPanelActive = true;
            panel.init();
        },

        _rfLoadStatus() { panel?.loadStatus(); },
        _rfLoadKeys() { panel?.loadKeys(); },
        _rfOnCaptured(code, bits, pulse) { panel?.capture({code, bits, pulse}); },

        teardownRfManage() {
            if (!this._rfPanelActive) return;
            this._rfPanelActive = false;
            panel?.cancel();
            if (typeof apiPostSilent === 'function') apiPostSilent('/api/rf/learn/stop', {});
        }
    });
})();
