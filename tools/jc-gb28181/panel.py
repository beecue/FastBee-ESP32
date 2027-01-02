"""Interactive, one-session JC7 gateway. Importing this module never starts a connection."""

from collections import deque
import ipaddress
import json
import math
from pathlib import Path
import re
import threading
import time
import tkinter as tk
from tkinter import filedialog, ttk


MODES = {'edge': 'FastBee-Edge', 'platform': 'FastBee Java 平台 · UDP'}
ALGORITHMS = {'md5': 'MD5（qop=auth）', 'legacy': 'MD5（无 qop）', 'sha256': 'SHA-256'}
DEFAULTS = dict(localIp='', sipIp='', mediaIp='', server='99000000002000000001',
                device='99000000001320000001', channel='99000000001320000002',
                domain='9900000000', realm='', name='JC7', algorithm='md5', serverPort=5060,
                sipPort=5062, rtpPort=31002, firstMediaPort=30000, lastMediaPort=30199,
                lease=60, heartbeat=5)
LABELS = {
    'board': '大屏 IPv4', 'username': '开发者用户名', 'board_password': '开发者密码',
    'device': '设备 ID · 20 位', 'channel': '通道 ID · 20 位', 'mode': '接收平台',
    'sipIp': 'SIP 服务器 IPv4', 'server': 'SIP 服务器 ID · 20 位', 'domain': 'SIP 域 · 10 位',
    'platform_password': '平台密码', 'mediaIp': '媒体 IPv4 · 留空与 SIP 服务器相同',
    'localIp': '本机 IPv4 · 留空自动选择', 'name': '通道名称', 'realm': '认证域 Realm · 留空使用 SIP 域',
    'algorithm': '认证方式', 'serverPort': 'SIP 服务器端口', 'sipPort': '本地 SIP 端口',
    'rtpPort': '本地 RTP 端口', 'firstMediaPort': '平台媒体起始端口', 'lastMediaPort': '平台媒体结束端口',
    'lease': '注册有效期（秒）', 'heartbeat': '心跳间隔（秒）'
}
CREDENTIALS = ('username', 'board_password', 'platform_password')
PRIVATE = tuple(ipaddress.IPv4Network(net) for net in ('10.0.0.0/8', '172.16.0.0/12', '192.168.0.0/16'))
INVALID = '配置格式不正确。请选择本工具保存的 JSON 文件。'
ERROR = '网关运行失败，请检查本机依赖和连接设置。'
BG, INK, MUTED, BORDER = '#f2f5f9', '#152c44', '#52677b', '#d8e2eb'
TEAL, BLUE, RED = '#006b61', '#165bb2', '#af342e'
FONT = ('Microsoft YaHei UI', 10)
BOLD = (*FONT, 'bold')


class InvalidField(ValueError):
    def __init__(self, key, message):
        self.key = key
        super().__init__(message)


def require(ok, key, message):
    if not ok:
        raise InvalidField(key, message)


def lan_ip(value):
    try:
        addr = ipaddress.IPv4Address(value)
        return str(addr) == value and any(addr in net for net in PRIVATE)
    except ValueError:
        return False


def validated(profile):
    """Validate the entire nonsecret file before displaying any of it."""
    require(isinstance(profile, dict) and set(profile) == {'version', 'mode', 'board', 'config'}
            and type(profile['version']) is int and profile['version'] == 1
            and profile['mode'] in tuple(MODES), '', INVALID)
    c = profile['config']
    require(isinstance(c, dict) and c.keys() == DEFAULTS.keys()
            and all(type(c[k]) is type(v) for k, v in DEFAULTS.items())
            and type(profile['board']) is str, '', INVALID)
    for key in ('board', 'sipIp', 'mediaIp', 'localIp'):
        value = profile['board'] if key == 'board' else c[key]
        if value or key in ('board', 'sipIp'):
            require(lan_ip(value), key, '请填写可信内网的 IPv4 地址。')
    for key in ('server', 'device', 'channel', 'domain'):
        length = 10 if key == 'domain' else 20
        require(re.fullmatch('[0-9]{%d}' % length, c[key]), key, f'请填写 {length} 位数字。')
    require(c['algorithm'] in ALGORITHMS, 'algorithm', '请选择平台支持的认证方式。')
    require(re.fullmatch(r'[\x20-\x7e]{0,64}', c['realm']) and not re.search(r'["\\:]', c['realm']),
            'realm', '请使用不含双引号、反斜杠或冒号的英文字符，最多 64 位。')
    require(c['name'].strip() and c['name'].isprintable() and len(c['name'].encode()) <= 96,
            'name', '请填写通道名称，最多 96 个 UTF-8 字节。')
    if profile['mode'] == 'platform':
        require(c['algorithm'] == 'legacy', 'algorithm', 'FastBee Java 平台使用 MD5（无 qop）。')
        require(not c['realm'] or c['realm'] == c['domain'], 'realm', '认证域请留空或填写同一 SIP 域。')
        try:
            c['name'].encode('gb2312')
        except UnicodeEncodeError:
            raise InvalidField('name', '请使用 GB2312 能表示的中文或英文名称。') from None
    for key in ('serverPort', 'sipPort', 'rtpPort', 'firstMediaPort', 'lastMediaPort'):
        require(1 <= c[key] <= 65535, key, '端口范围为 1 到 65535。')
    require(c['sipPort'] != c['rtpPort'], 'rtpPort', '请使用与本地 SIP 不同的端口。')
    require(c['firstMediaPort'] <= c['lastMediaPort'], 'lastMediaPort', '结束端口应大于或等于起始端口。')
    if profile['mode'] == 'edge':
        for key in ('serverPort', 'firstMediaPort', 'lastMediaPort'):
            require(c[key] >= 1024, key, 'FastBee-Edge 平台端口不得小于 1024。')
        require(c['lastMediaPort'] - c['firstMediaPort'] < 256, 'lastMediaPort',
                'FastBee-Edge 媒体端口范围最多包含 256 个端口。')
        require(not c['firstMediaPort'] <= c['serverPort'] <= c['lastMediaPort'], 'serverPort',
                'FastBee-Edge 媒体端口范围内不能包含 SIP 服务器端口。')
    require(60 <= c['lease'] <= 65535, 'lease', '注册有效期应为 60 到 65535 秒。')
    require(5 <= c['heartbeat'] < c['lease'] // 2, 'heartbeat', '心跳间隔至少 5 秒，且应小于注册有效期的一半。')
    return profile


def unique_object(pairs):
    data = dict(pairs)
    require(len(data) == len(pairs), '', INVALID)
    return data


def load_profile(path):
    with path.open('rb') as stream:
        content = stream.read(8193)
    require(len(content) <= 8192, '', INVALID)
    return validated(json.loads(content.decode('utf-8-sig'), object_pairs_hook=unique_object))


def session_config(profile):
    c = validated(profile)['config'].copy()
    c['mediaIp'] = c['mediaIp'] or c['sipIp']
    c['realm'] = c['realm'] or c['domain']
    # Only the selected Java profile requests the wire adapter. Selecting
    # legacy MD5 on another receiver must never change its protocol.
    if profile['mode'] == 'platform':
        c['algorithm'] = 'java'
    return c


def run_once(params, stop, updates):
    """Only the owning worker enters the blocking gateway. Never call Tk here."""
    def notify(text):
        updates.append(('status', text))

    try:
        if stop.is_set():
            return
        import gateway
        try:
            if not stop.is_set():
                gateway.run_session(**params, stop=stop, notify=notify)
        except gateway.GatewayError as exc:
            updates.append(('error', str(exc)))
    except BaseException:
        updates.append(('error', ERROR))
    finally:
        params.clear()


class Panel:
    def __init__(self, root):
        self.root = root
        root.title('FastBee · JC7 视频网关')
        root.configure(bg=BG)
        root.geometry(f'{min(940, root.winfo_screenwidth() - 40)}x{min(846, root.winfo_screenheight() - 90)}')
        root.minsize(342, 460)
        root.protocol('WM_DELETE_WINDOW', self.close)
        root.report_callback_exception = self.callback_error
        self.worker = None
        self.closing = False
        self.expanded = False
        self.wide = None
        self.fields = {}
        self.values = {}
        self.consent = tk.BooleanVar(root, False)
        self.note = tk.StringVar(root, '已关闭')
        self.target = tk.StringVar(root)
        self.remaining = tk.StringVar(root)
        self.controls = []
        style = ttk.Style(root)
        if 'clam' in style.theme_names():
            style.theme_use('clam')
        style.configure('TEntry', padding=6, foreground=INK, bordercolor=BORDER, lightcolor=BORDER, darkcolor=BORDER)
        style.configure('TCombobox', padding=6, bordercolor=BORDER, foreground=INK)
        style.map('TCombobox', fieldbackground=[('readonly', 'white')])
        root.option_add('*TCombobox*Listbox.font', FONT)
        self.build_header()
        self.build_footer()
        pane = tk.Frame(root, bg=BG)
        pane.pack(fill='both', expand=True)
        scroll = ttk.Scrollbar(pane, orient='vertical')
        scroll.pack(side='right', fill='y')
        self.canvas = tk.Canvas(pane, bg=BG, bd=0, highlightthickness=0, yscrollcommand=scroll.set)
        self.canvas.pack(side='left', fill='both', expand=True)
        scroll.configure(command=self.canvas.yview)
        self.form = tk.Frame(self.canvas, bg=BG)
        self.window = self.canvas.create_window(0, 0, anchor='nw', window=self.form)
        self.form.bind('<Configure>', lambda _: self.canvas.configure(scrollregion=self.canvas.bbox('all')))
        self.canvas.bind('<Configure>', self.fit)
        root.bind_all('<MouseWheel>', self.wheel)
        root.bind_all('<Button-4>', self.wheel)
        root.bind_all('<Button-5>', self.wheel)
        self.help = tk.Label(self.form, text='保持电脑运行。在大屏进入「摄像头监控」，点「监控」后开启局域网共享。'
                             '请按平台分配的信息核对示例编号。', font=FONT, bg=BG, fg=MUTED, justify='left', anchor='w')
        self.help.grid(row=0, column=0, columnspan=2, sticky='ew', padx=17, pady=(12, 6))
        self.groups = [
            self.group('01   大屏与通道', ('board', 'username', 'board_password', 'device', 'channel')),
            self.group('02   接收平台', ('mode', 'sipIp', 'server', 'domain', 'platform_password')),
            self.group('地址与注册', ('mediaIp', 'localIp', 'name', 'realm', 'algorithm', 'serverPort')),
            self.group('端口与心跳', ('sipPort', 'rtpPort', 'firstMediaPort', 'lastMediaPort', 'lease', 'heartbeat'))
        ]
        self.advanced = self.button(self.form, '＋ 高级设置 · 媒体地址、端口与认证', self.toggle)
        self.tip = tk.Label(self.form, text='媒体端口范围须与平台一致。注册有效期不会延长本次共享时间。'
                            '保存设置仅包含地址、编号和连接参数。', font=FONT, fg=MUTED, bg=BG, justify='left', anchor='w')
        for value in self.values.values():
            value.trace_add('write', self.changed)
        self.consent.trace_add('write', self.update_button)
        self.changed()
        self.fields['board'].focus_set()

    def button(self, parent, text, command):
        return tk.Button(parent, text=text, command=command, bg='white', fg=BLUE, activeforeground=TEAL,
                         activebackground='#e7f3f3', relief='flat', bd=0, font=FONT, padx=10, pady=6, cursor='hand2')

    def build_header(self):
        head = tk.Frame(self.root, bg='white', padx=12, pady=9)
        head.pack(fill='x')
        tk.Label(head, text='JC7 视频网关', font=('Microsoft YaHei UI', 13, 'bold'),
                 fg=INK, bg='white').pack(side='left')
        for title, method in [('保存设置', self.save), ('载入设置', self.load)]:
            button = self.button(head, title, method)
            button.pack(side='right')
            self.controls.append(button)

    def build_footer(self):
        foot = tk.Frame(self.root, bg='white', padx=14, pady=9)
        foot.pack(side='bottom', fill='x')
        self.hint = tk.Label(foot, textvariable=self.target, bg='white', fg=MUTED, font=FONT, anchor='w', justify='left')
        self.hint.pack(fill='x')
        agree = tk.Checkbutton(foot, text='我同意仅向上述平台推送本次视频，最长 60 秒', variable=self.consent,
                               font=FONT, bg='white', activebackground='white', fg=INK, justify='left', anchor='w')
        agree.pack(fill='x', pady=(3, 7))
        self.controls.append(agree)
        row = tk.Frame(foot, bg='white')
        row.pack(fill='x')
        self.action = self.button(row, '启动推流', self.start_or_stop)
        self.action.configure(bg=TEAL, fg='white', activebackground='#085a53',
                              activeforeground='white', disabledforeground='#ecf0f4', padx=18, font=BOLD)
        self.action.pack(side='right')
        tk.Label(row, textvariable=self.remaining, bg='white', fg=TEAL, font=BOLD).pack(side='right', padx=5)
        self.status = tk.Label(row, textvariable=self.note, bg='white', fg=MUTED, font=FONT, anchor='w', justify='left')
        self.status.pack(side='left', fill='x', expand=True)
        foot.bind('<Configure>', lambda e: (self.hint.configure(wraplength=max(160, e.width - 36)),
                                         agree.configure(wraplength=max(150, e.width - 68)),
                                         self.status.configure(wraplength=max(130, e.width - 230))))

    def group(self, title, keys):
        card = tk.Frame(self.form, bg='white', padx=15, pady=12, highlightthickness=1, highlightbackground=BORDER)
        tk.Label(card, text=title, bg='white', fg=TEAL, font=BOLD).pack(anchor='w', pady=(0, 3))
        for key in keys:
            tk.Label(card, text=LABELS[key], bg='white', fg=MUTED, font=FONT).pack(anchor='w', pady=(5, 2))
            options = MODES if key == 'mode' else ALGORITHMS if key == 'algorithm' else None
            initial = next(iter(options.values())) if options else str(DEFAULTS.get(key, ''))
            value = self.values[key] = tk.StringVar(self.root, initial)
            if options:
                field = ttk.Combobox(card, textvariable=value, values=list(options.values()),
                                     state='readonly', font=FONT, width=15)
                for sequence in ('<MouseWheel>', '<Button-4>', '<Button-5>'):
                    field.bind(sequence, self.wheel)
                if key == 'mode':
                    field.bind('<<ComboboxSelected>>', self.preset)
            else:
                field = ttk.Entry(card, textvariable=value, font=FONT, width=15, exportselection=False,
                                  show='•' if key.endswith('password') else '')
            field.pack(fill='x')
            field.bind('<FocusIn>', lambda e: self.root.after_idle(self.reveal, e.widget))
            self.fields[key] = field
            self.controls.append(field)
        return card

    def fit(self, event):
        self.canvas.itemconfigure(self.window, width=event.width)
        for text in (self.help, self.tip):
            text.configure(wraplength=max(160, event.width - 40))
        wide = event.width >= 740
        if wide != self.wide:
            self.wide = wide
            self.arrange()

    def arrange(self):
        columns = 2 if self.wide else 1
        self.form.columnconfigure(0, weight=1, uniform='column')
        self.form.columnconfigure(1, weight=int(bool(self.wide)), uniform='column' if self.wide else '')
        for index, card in enumerate(self.groups):
            if index >= 2 and not self.expanded:
                card.grid_forget()
                continue
            row = 1 + index // columns + int(index >= 2)
            card.grid(row=row, column=index % columns, sticky='nsew', padx=10, pady=6)
        self.advanced.grid(row=1 + 2 // columns, column=0, columnspan=2, padx=10, pady=5, sticky='ew')
        self.tip.grid(row=2 + 4 // columns, column=0, columnspan=2, padx=15, pady=(4, 12), sticky='ew')

    def toggle(self):
        self.expanded = not self.expanded
        self.advanced.configure(text='－ 收起高级设置' if self.expanded else '＋ 高级设置 · 媒体地址、端口与认证')
        self.arrange()
        if self.expanded:
            self.root.after_idle(self.reveal, self.fields['mediaIp'])

    def reveal(self, field):
        if not field.winfo_ismapped():
            return
        top = field.winfo_rooty() - self.canvas.winfo_rooty()
        bottom = top + field.winfo_height() + 12 - self.canvas.winfo_height()
        delta = top - 38 if top < 38 else max(0, bottom)
        if delta:
            self.canvas.yview_moveto((self.canvas.canvasy(0) + delta) / max(1, self.form.winfo_height()))

    def wheel(self, event):
        if self.form.winfo_height() > self.canvas.winfo_height():
            upward = event.num == 4 or (event.num != 5 and event.delta > 0)
            self.canvas.yview_scroll(-2 if upward else 2, 'units')
        return 'break'

    def preset(self, _):
        edge = self.values['mode'].get() == MODES['edge']
        self.values['algorithm'].set(ALGORITHMS['md5' if edge else 'legacy'])

    def changed(self, *_):
        if self.worker:
            return
        self.consent.set(False)
        mode = self.values['mode'].get()
        sip = self.values['sipIp'].get().strip()
        port = self.values['serverPort'].get().strip()
        media = self.values['mediaIp'].get().strip() or sip
        target = f'{sip}:{int(port)}' if (lan_ip(sip) and re.fullmatch('[0-9]{1,5}', port)
                                         and 1 <= int(port) <= 65535) else '待填写'
        if media != sip:
            target += ' · 媒体 ' + (media if lan_ip(media) else '待填写')
        self.target.set(f'仅限同一可信内网，传输未加密。接收方为 {mode}  {target}')

    def update_button(self, *_):
        if not self.worker:
            enabled = self.consent.get()
            self.action.configure(text='启动推流', state='normal' if enabled else 'disabled',
                                  bg=TEAL if enabled else '#8193a8', activebackground='#085a53')

    def message(self, text, error=False):
        self.note.set(text)
        self.status.configure(fg=RED if error else MUTED)

    def show_error(self, exc):
        if exc.key:
            field = self.fields[exc.key]
            if field.master in self.groups[2:] and not self.expanded:
                self.toggle()
            field.focus_set()
            self.root.after_idle(self.reveal, field)
        self.message(str(exc), True)

    def profile(self):
        # Whitelist from the public configuration only. Never read login fields here.
        config = {}
        for key, default in DEFAULTS.items():
            value = self.values[key].get().strip()
            if type(default) is int:
                require(re.fullmatch('[0-9]{1,5}', value), key, '请输入 1 到 5 位数字。')
                value = int(value)
            elif key == 'algorithm':
                value = next((k for k, v in ALGORITHMS.items() if v == value), '')
            config[key] = value
        mode = next((k for k, v in MODES.items() if v == self.values['mode'].get()), '')
        return validated(dict(version=1, mode=mode, board=self.values['board'].get().strip(), config=config))

    def clear_login(self):
        for key in CREDENTIALS:
            self.values[key].set('')

    def save(self):
        if self.worker:
            return
        try:
            profile = self.profile()
            name = filedialog.asksaveasfilename(parent=self.root, title='保存设置（不含账号或密码）',
                                                defaultextension='.json', filetypes=[('JSON 设置', '*.json')])
            if name:
                require(Path(name).suffix.lower() == '.json', '', '请保存为 JSON 文件。')
                Path(name).write_text(json.dumps(profile, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
                self.message('已保存设置，未保存账号或密码。')
        except InvalidField as exc:
            self.show_error(exc)
        except Exception:
            self.message('保存失败，请检查文件位置与写入权限。', True)

    def load(self):
        if self.worker:
            return
        try:
            name = filedialog.askopenfilename(parent=self.root, title='载入设置', filetypes=[('JSON 设置', '*.json')])
            if not name:
                return
            profile = load_profile(Path(name))
            self.clear_login()
            self.values['mode'].set(MODES[profile['mode']])
            self.values['board'].set(profile['board'])
            for key, value in profile['config'].items():
                self.values[key].set(ALGORITHMS[value] if key == 'algorithm' else str(value))
            self.message('设置已载入，请核对接收方并重新填写账号和密码。')
            self.fields['username'].focus_set()
        except InvalidField as exc:
            self.message('未载入。' + str(exc), True)
        except Exception:
            self.message('无法读取设置，请检查文件及格式。', True)

    def freeze(self, busy):
        for control in self.controls:
            state = 'readonly' if isinstance(control, ttk.Combobox) else 'normal'
            control.configure(state='disabled' if busy else state)

    def start_or_stop(self):
        if self.worker:
            self.request_stop()
            return
        if not self.consent.get() or self.closing:
            return
        try:
            profile = self.profile()
            params = dict(board=profile['board'], config=session_config(profile))
            for key in CREDENTIALS:
                value = self.values[key].get()
                require(value and '\0' not in value and (key != 'username' or value.strip()),
                        key, '请填写' + LABELS[key] + '。')
                if key == 'platform_password':
                    require(len(value.encode()) <= 128, key, '平台密码最多 128 个 UTF-8 字节。')
                params[key] = value
        except InvalidField as exc:
            self.show_error(exc)
            return

        self.stop = threading.Event()
        self.updates = deque(maxlen=1)
        self.deadline = time.monotonic() + 60
        self.timer = threading.Timer(60, self.stop.set)
        self.timer.daemon = True
        self.worker = threading.Thread(target=run_once, args=(params, self.stop, self.updates), daemon=False)
        self.consent.set(False)
        self.clear_login()
        self.freeze(True)
        self.action.configure(text='停止推流', bg=RED, activebackground='#922d27', state='normal')
        self.message('正在启动网关')
        try:
            self.timer.start()
            self.worker.start()
        except Exception:
            params.clear()
            self.stop.set()
            self.timer.cancel()
            self.worker = None
            self.freeze(False)
            self.update_button()
            self.message(ERROR, True)
            return
        self.poll()

    def request_stop(self):
        self.stop.set()
        self.action.configure(state='disabled', text='正在停止')
        self.remaining.set('')
        self.message('正在释放连接，请稍候。')

    def poll(self):
        # Only the latest status matters. Keep it through shutdown, including any error.
        done = not self.worker.is_alive()
        if done:
            self.worker.join()
            self.timer.cancel()
        kind, text = self.updates[-1] if self.updates else ('', '')
        if done:
            self.worker = None
            if self.closing:
                self.root.destroy()
                return
            self.remaining.set('')
            self.freeze(False)
            self.update_button()
            if kind == 'error' or text.startswith('已停止'):
                self.message(text, kind == 'error')
            else:
                self.message('已停止，本次授权已结束。')
            return
        if self.stop.is_set():
            if self.action.cget('state') != 'disabled':
                self.request_stop()
        else:
            self.remaining.set(f'{max(0, math.ceil(self.deadline - time.monotonic()))} 秒')
            if kind and self.note.get() != text:
                self.message(text, kind == 'error')
        self.root.after(100, self.poll)

    def close(self):
        self.closing = True
        if self.worker:
            self.request_stop()
        else:
            self.clear_login()
            self.root.destroy()

    def callback_error(self, *_):
        # Suppress Tk's default traceback and fail closed on unexpected UI errors.
        if self.worker:
            self.stop.set()
            self.root.quit()
        else:
            self.consent.set(False)
            self.message(ERROR, True)


def main():
    root = tk.Tk()
    panel = Panel(root)
    try:
        root.mainloop()
    finally:
        if panel.worker:
            panel.stop.set()
            panel.timer.cancel()
            if panel.worker.ident is not None:
                panel.worker.join()


if __name__ == '__main__':
    main()
