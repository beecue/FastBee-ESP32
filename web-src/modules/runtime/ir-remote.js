/**
 * 红外接收头 (53)。外设弹窗在懒加载完成后注入共用面板工厂。
 * 协议随 /config/periph_exec.json 的 irKeys 数组持久化。
 */
(function() {
    let panel;
    AppState.registerModule('ir-remote', {
        _irPanelActive: false,

        initIrManage(create) {
            if (!panel && typeof create !== 'function') return this._initIrManagePanel();
            panel ||= create(this, 'ir', {
                label: '红外', radio: '', hint: 'remote-not-ready', columns: 4,
                fields: data => ({protocol: data?.protocol || ''}),
                describe: (code, {protocol}) => (protocol ? protocol + ' ' : '') + code,
                cells: key => '<td>' + escapeHtml(key.protocol || '--') + '</td>'
            });
            this._irPanelActive = true;
            panel.init();
        },

        teardownIrManage() {
            if (!this._irPanelActive) return;
            this._irPanelActive = false;
            panel?.cancel();
            if (typeof apiPostSilent === 'function') apiPostSilent('/api/ir/learn/stop', {});
        }
    });
})();
