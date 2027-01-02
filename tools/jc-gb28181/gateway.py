"""Foreground companion for a JC7 screen. One explicit grant, no recording."""
import ctypes as ct
from fractions import Fraction
import http.client
from ipaddress import IPv4Address, IPv4Network
import json
import os
from pathlib import Path
import re
import socket
import threading
import time
from urllib.parse import urlencode


class GatewayError(Exception):
    """Only fixed, non-sensitive messages may be shown in the operator panel."""


STRINGS = ('localIp', 'sipIp', 'mediaIp', 'server', 'device', 'channel', 'domain', 'realm', 'name', 'algorithm')
NUMBERS = ('serverPort', 'sipPort', 'rtpPort', 'firstMediaPort', 'lastMediaPort', 'lease', 'heartbeat')
LIBRARY = Path(__file__).resolve().with_name('jc_gb28181.dll' if os.name == 'nt' else 'libjc_gb28181.so')
SIZE = 320 * 180 * 2
PRIVATE = tuple(map(IPv4Network, ('10.0.0.0/8', '172.16.0.0/12', '192.168.0.0/16')))


def require(test, message):
    if not test:
        raise GatewayError(message)


class Endpoint:
    """Exclusive, non-reentrant owner. No implicit reconnect or media replay."""
    def __init__(self, library, config, password):
        self.handle = None
        self.thread = threading.get_ident()
        require(set(config) == set(STRINGS + NUMBERS), '平台配置项不完整')
        require(all(isinstance(config[k], str) and 0 < len(config[k]) <= 96 and '\0' not in config[k]
                    for k in STRINGS), '请核对设备、通道和平台信息')
        require(all(type(config[k]) is int and 0 < config[k] <= 65535 for k in NUMBERS)
                and config['firstMediaPort'] <= config['lastMediaPort']
                and config['sipPort'] != config['rtpPort'], '请核对端口、注册有效期和心跳间隔')
        require(isinstance(password, (bytes, bytearray)) and 1 <= len(password) <= 128 and b'\0' not in password,
                '请填写有效的平台密码')
        lib = self.lib = ct.CDLL(str(Path(library).resolve(strict=True)))
        ptr, size = ct.c_void_p, ct.c_size_t
        lib.gb_create.argtypes = [ct.c_char_p] * len(STRINGS) + [ct.c_uint32] * len(NUMBERS) + [ptr, size]
        lib.gb_create.restype = ptr
        lib.gb_poll.argtypes, lib.gb_poll.restype = [ptr], ct.c_int
        lib.gb_push.argtypes, lib.gb_push.restype = [ptr, ptr, size, ct.c_uint64], ct.c_int
        lib.gb_close.argtypes, lib.gb_close.restype = [ptr], None
        buf = (ct.c_ubyte * len(password)).from_buffer_copy(password)
        try:
            self.handle = lib.gb_create(*(config[k].encode() for k in STRINGS),
                                        *(config[k] for k in NUMBERS), buf, len(buf))
        finally:
            ct.memset(buf, 0, len(buf))
        require(self.handle, '启动失败，请检查编号、端口占用和网卡地址')

    def poll(self):
        return self.lib.gb_poll(self.handle) if self.handle else 0

    def push(self, unit, pts90k):
        if (not self.handle or not isinstance(unit, bytes) or not 0 < len(unit) <= 512 * 1024
                or type(pts90k) is not int or not 0 <= pts90k < (1 << 64)):
            return False
        return bool(self.lib.gb_push(self.handle, unit, len(unit), pts90k))

    def close(self):
        if self.handle:
            require(threading.get_ident() == self.thread, '请在原任务中停止发送')
            self.lib.gb_close(self.handle)
            self.handle = None


def encode_rgb565(raw):
    """One independent Annex B access unit. The source has no audio."""
    import av
    require(len(raw) == SIZE, '共享画面不完整')
    image = av.VideoFrame(320, 180, 'rgb565le')
    plane = image.planes[0]
    require(plane.line_size == 640 and plane.buffer_size == SIZE, '当前编码环境不支持此画面')
    plane.update(raw)
    yuv = image.reformat(format='yuv420p')
    enc = av.CodecContext.create('libx264', 'w')
    enc.width, enc.height, enc.pix_fmt = 320, 180, 'yuv420p'
    enc.time_base, enc.framerate = Fraction(1, 2), Fraction(2, 1)
    enc.options = {'preset': 'veryfast', 'tune': 'zerolatency', 'crf': '24',
                   'x264-params': 'keyint=1:bframes=0:repeat-headers=1:annexb=1:threads=1'}
    yuv.pts = 0
    packets = enc.encode(yuv) + enc.encode(None)
    require(len(packets) == 1 and packets[0].is_keyframe, '未能生成可独立播放的画面')
    return bytes(packets[0])


def private_address(text):
    try:
        value = IPv4Address(text)
    except (TypeError, ValueError):
        raise GatewayError('请输入局域网 IPv4 地址') from None
    require(str(value) == text and any(value in net for net in PRIVATE), '仅允许可信内网的 IPv4 地址')
    return value


def network(config, board):
    import psutil
    peers = [private_address(x) for x in (board, config['sipIp'], config['mediaIp'])]
    active = psutil.net_if_stats()
    found = set()
    for name, addresses in psutil.net_if_addrs().items():
        if name not in active or not active[name].isup:
            continue
        for item in addresses:
            if item.family != socket.AF_INET or not item.netmask:
                continue
            if config['localIp'] and item.address != config['localIp']:
                continue
            subnet = IPv4Network((item.address, item.netmask), strict=False)
            if (item.address != board and subnet.prefixlen >= 8
                    and all(p in subnet and p not in (subnet.network_address, subnet.broadcast_address)
                            for p in peers)):
                found.add(item.address)
    require(len(found) == 1, '请确认电脑、大屏、平台和媒体服务位于同一内网，并选对网卡')
    return found.pop()


class Screen:
    """Direct authenticated requests, no proxy/redirect, no persistent session."""
    def __init__(self, host, source):
        self.host, self.source = host, source
        self.cookie = None
        self.grant = 'start'

    def post(self, route, payload, limit, *, frame=False):
        headers = {'Origin': 'http://' + self.host, 'Cache-Control': 'no-store', 'Connection': 'close'}
        if self.cookie:
            headers['Cookie'] = self.cookie
        if frame:
            headers['X-FastBee-View'] = self.grant
        else:
            headers['Content-Type'] = 'application/x-www-form-urlencoded'
        channel = http.client.HTTPConnection(self.host, 80, timeout=3, source_address=(self.source, 0))
        try:
            channel.request('POST', route, payload, headers)
            response = channel.getresponse()
            body = response.read(limit + 1)
            require(len(body) <= limit, '设备响应超出大小限制')
            return response.status, response.headers, body
        finally:
            channel.close()

    def login(self, username, password):
        require(username and password, '请填写大屏登录信息')
        status, headers, body = self.post('/api/auth/login', urlencode(dict(username=username, password=password)), 4096)
        value = headers.get('Set-Cookie', '').split(';', 1)[0]
        require(status == 200 and '=' in value and len(value) < 1024 and '\n' not in value and '\r' not in value
                and json.loads(body).get('success') is True, '大屏登录未成功，请检查地址与凭据')
        self.cookie = value

    def frame(self):
        status, headers, body = self.post('/api/screen-panel/monitor', b'', SIZE, frame=True)
        require(status in (200, 202), '共享未开启、已结束或正被占用，请在大屏确认')
        grant = headers.get('X-FastBee-View', '')
        require(re.fullmatch(r'[1-9][0-9]{0,9}', grant) and int(grant) <= 0xffffffff
                and self.grant in ('start', grant), '共享窗口已变化，已停止本次发送')
        self.grant = grant
        if status == 202:
            return None
        require(headers.get_content_type() == 'application/octet-stream' and len(body) == SIZE,
                '共享画面格式不正确或接收中断')
        return body

    def close(self):
        if self.cookie:
            try:
                status, _, _ = self.post('/api/auth/logout', '', 4096)
                require(status == 200, '已停止发送，大屏退出登录未确认')
            finally:
                self.cookie = None


def stream(endpoint, screen, stop, notify, check_network):
    started = time.monotonic()
    due = next_check = started
    last_state = None
    sent = 0
    deadline = started + 60
    while not stop.is_set() and time.monotonic() < deadline:
        now = time.monotonic()
        if now >= next_check:
            check_network()
            next_check = now + 1
        if stop.is_set() or time.monotonic() >= deadline:
            break
        flags = endpoint.poll()
        require(flags & 1, '国标连接已停止')
        if flags != last_state:
            notify('平台正在点播' if flags & 8 else '已注册，等待点播' if flags & 2 else '等待平台注册确认')
            last_state = flags
        if flags & 8 and now >= due and not stop.is_set():
            frame = screen.frame()
            due = time.monotonic() + .5
            if frame is None:
                continue
            try:
                unit = encode_rgb565(frame)
            finally:
                del frame
            check_network()
            if stop.is_set() or time.monotonic() >= deadline:
                break
            require(time.monotonic() - now <= 3, '画面超时，已停止发送')
            if endpoint.poll() & 8:
                current = time.monotonic()
                if stop.is_set() or current >= deadline:
                    break
                require(current - now <= 3, '画面超时，已停止发送')
                require(endpoint.push(unit, int((current - started) * 90000) + 1), '发送中断，未重发旧画面')
                sent += 1
                notify(f'已送出 {sent} 帧，请在平台核对画面')
            del unit
        stop.wait(.01)
    return sent


def run_session(*, config, board, username, board_password, platform_password, stop, notify):
    """Called once by the panel after the operator approves this destination."""
    if stop.is_set():
        return
    cfg = dict(config)
    cfg['localIp'] = network(cfg, board)
    screen = Screen(board, cfg['localIp'])
    endpoint = None
    def check_network():
        require(network(cfg, board) == cfg['localIp'], '网络发生变化，请重新确认')
    try:
        notify('正在连接大屏')
        if stop.is_set():
            return
        screen.login(username, board_password)
        if stop.is_set():
            return
        secret = bytearray(platform_password, 'utf8')
        try:
            if stop.is_set():
                return
            endpoint = Endpoint(LIBRARY, cfg, secret)
        finally:
            secret[:] = b'\0' * len(secret)
        sent = stream(endpoint, screen, stop, notify, check_network)
    finally:
        try:
            if endpoint:
                endpoint.close()
        finally:
            screen.close()
    notify(f'已停止，本次送出 {sent} 帧。平台可能稍后才显示离线')
