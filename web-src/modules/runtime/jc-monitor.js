// JC V3 only. The camera remains under the control of the physical display.
(function() {
    function openJcMonitor(root, model) {
        const create = tag => document.createElement(tag);
        function makeButton(text, className) {
            const button = create('button');
            button.className = className;
            button.textContent = text;
            return button;
        }
        const app = document.getElementById('app-container');
        if (model.stopJcMonitor || document.hidden || app?.classList.contains('fb-hidden')) return;
        const dialog = create('dialog'), status = create('p'), canvas = create('canvas');
        const done = makeButton('关闭', 'fb-btn'), view = makeButton('查看画面', 'fb-btn fb-btn-primary');
        const hint = '请在实屏点「监控」并开启共享。仅限可信局域网，HTTP 画面未加密，最长 60 秒。';
        status.textContent = hint;
        status.setAttribute('role', 'status');
        canvas.width = 320;
        canvas.height = 180;
        canvas.style.width = 'min(70vw,640px)';
        canvas.hidden = true;
        dialog.setAttribute('aria-label', '本机监控');
        dialog.style.cssText = 'max-width:94vw;border:0;border-radius:12px;padding:20px;color:inherit;background:var(--card-bg,#fff)';
        status.style.cssText = 'max-width:min(70vw,640px);line-height:1.6';
        done.style.marginLeft = '8px';
        dialog.append(status, canvas, create('br'), view, done);
        root.appendChild(dialog);
        dialog.showModal();
        let timer, deadline, timeout, controller;
        // A separate API request can expire the session while a frame is pending.
        const session = new MutationObserver(() => {
            if (app.classList.contains('fb-hidden')) close();
        });
        if (app) session.observe(app, { attributes: true, attributeFilter: ['class'] });
        const close = model.stopJcMonitor = () => {
            if (model.stopJcMonitor !== close) return;
            model.stopJcMonitor = null;
            session.disconnect();
            clearTimeout(timer);
            clearTimeout(deadline);
            clearTimeout(timeout);
            controller?.abort();
            canvas.width = 320;
            document.removeEventListener('visibilitychange', close);
            dialog.remove();
            window.removeEventListener('pagehide', close);
        };
        document.addEventListener('visibilitychange', close);
        window.addEventListener('pagehide', close);
        // Keep layout shortcuts out of the modal without suppressing native Escape.
        dialog.onkeydown = event => event.stopPropagation();
        done.onclick = dialog.oncancel = dialog.onclose = close;
        view.onclick = () => {
            if (view.disabled || model.stopJcMonitor !== close) return;
            view.disabled = true;
            view.style.display = 'none';
            view.hidden = true;
            status.textContent = '等待实屏画面…';
            const header = 'X-FastBee-View';
            let grant = 'start', waiting = 0;
            deadline = setTimeout(close, 60000);
            async function read() {
                if (model.stopJcMonitor !== close) return;
                controller = new AbortController();
                timeout = setTimeout(() => controller.abort(), 3500);
                try {
                    const response = await fetch('/api/screen-panel/monitor', {
                        method: 'POST', headers: { [header]: grant }, signal: controller.signal,
                        cache: 'no-store', mode: 'same-origin', redirect: 'error'
                    });
                    if (response.status === 401) return close();
                    const id = response.headers.get(header);
                    if (controller.signal.aborted || !response.ok || !/^[1-9]\d{0,9}$/.test(id) || Number(id) > 0xffffffff ||
                        (grant !== 'start' && id !== grant))
                        throw Error();
                    grant = id;
                    if (response.status === 202 && ++waiting <= 2) {
                        canvas.hidden = true;
                        canvas.width = 320;
                        status.textContent = '等待实屏画面…';
                        timer = setTimeout(read, 500);
                        return;
                    }
                    if (response.status !== 200) throw Error();
                    const data = new Uint16Array(await response.arrayBuffer());
                    if (controller.signal.aborted || data.length !== 57600 || document.hidden ||
                        !dialog.isConnected || model.stopJcMonitor !== close) throw Error();
                    waiting = 0;
                    const context = canvas.getContext('2d'), image = context.createImageData(320, 180);
                    data.forEach((v, i) => {
                        const n = 4 * i;
                        image.data[n] = (v >> 11) * 255 / 31;
                        image.data[n+1] = (v >> 5 & 63) * 255 / 63;
                        image.data[n+2] = (v & 31) * 255 / 31;
                        image.data[n+3] = 255;
                    });
                    context.putImageData(image, 0, 0);
                    canvas.hidden = false;
                    status.textContent = '正在查看 · 关闭窗口仅停止本机查看';
                    timer = setTimeout(read, 500);
                } catch (_) {
                    if (model.stopJcMonitor !== close) return;
                    controller.abort();
                    canvas.hidden = true;
                    canvas.width = 320;
                    view.hidden = false;
                    view.disabled = false;
                    view.style.display = '';
                    clearTimeout(deadline);
                    status.textContent = '共享已结束或不可用。请用设备 IP 登录并在实屏确认共享。';
                } finally { clearTimeout(timeout); }
            }
            read();
        };
    }
    AppState.registerModule('jc-monitor', {openJcMonitor});
})();
