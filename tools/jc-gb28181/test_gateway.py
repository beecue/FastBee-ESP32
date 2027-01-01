"""Offline gateway regression. Set GB_LIBRARY to the reviewed host DLL/SO."""
import ctypes as ct
from email.message import Message
from io import BytesIO
import json
import os
from pathlib import Path
import re
import secrets
import socket
import sys
import threading
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

import av
import psutil

sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    import gateway as g
    import panel
finally:
    sys.path.pop(0)


LOCAL, BOARD, SIP, MEDIA = (f'10.231.219.{i}' for i in range(11, 15))


def profile(**changes):
    config = dict(panel.DEFAULTS, sipIp=SIP, name='合成画面')
    config.update(changes)
    return dict(version=1, mode='edge', board=BOARD, config=config)


def params():
    return dict(config=panel.session_config(profile()), board=BOARD,
                **{k: secrets.token_hex(12) for k in panel.CREDENTIALS})


class Offline(unittest.TestCase):
    def setUp(self):
        self.enterContext(patch.object(socket, 'create_connection', side_effect=AssertionError('network')))
        self.http = self.enterContext(patch.object(g.http.client, 'HTTPConnection',
                                                   side_effect=AssertionError('unmocked HTTP')))


class ProtocolTests(Offline):
    def test_native_unbound_and_rejected_inputs(self):
        # No successful create here. The syntactically invalid local IP cannot
        # pass the production profile or reach bind(), irrespective of host NICs.
        path = Path(os.environ['GB_LIBRARY']).resolve(strict=True)
        config = panel.session_config(profile(localIp=LOCAL))
        config['localIp'] = 'invalid'
        with self.assertRaises(g.GatewayError):
            g.Endpoint(path, config, secrets.token_hex(8).encode())
        lib = ct.CDLL(str(path))
        ptr = ct.c_void_p
        lib.gb_poll.argtypes, lib.gb_poll.restype = [ptr], ct.c_int
        lib.gb_push.argtypes, lib.gb_push.restype = [ptr, ptr, ct.c_size_t, ct.c_uint64], ct.c_int
        lib.gb_close.argtypes, lib.gb_close.restype = [ptr], None
        for handle in (None, 1, 0x7fffffff):
            self.assertEqual(lib.gb_poll(handle), 0)
            self.assertEqual(lib.gb_push(handle, None, 0, 1), 0)
            self.assertEqual(lib.gb_push(handle, b'not-a-frame', 11, 1), 0)
            lib.gb_close(handle)
            lib.gb_close(handle)
        lib.gb_create.argtypes = [ct.c_char_p] * 10 + [ct.c_uint32] * 7 + [ptr, ct.c_size_t]
        lib.gb_create.restype = ptr
        secret = ct.create_string_buffer(secrets.token_bytes(129))
        args = [config[k].encode() for k in g.STRINGS] + [config[k] for k in g.NUMBERS]
        try:
            for buf, length in ((None, 1), (secret, 0), (secret, 129)):
                self.assertIsNone(lib.gb_create(*args, buf, length))
            for index, value in ((0, None), (9, b'unknown'), (10, 65536), (11, 0)):
                bad = args.copy()
                bad[index] = value
                self.assertIsNone(lib.gb_create(*bad, secret, 16))
        finally:
            ct.memset(secret, 0, len(secret))

    def test_wrapper_rejects_invalid_values_before_loading(self):
        config = panel.session_config(profile(localIp=LOCAL))
        with patch.object(g.ct, 'CDLL') as load:
            for change in ({'extra': 1}, {'name': '\0'}, {'sipPort': True}, {'lease': -1},
                           {'heartbeat': 65536}, {'sipPort': config['rtpPort']},
                           {'firstMediaPort': config['lastMediaPort'] + 1}):
                with self.assertRaises(g.GatewayError):
                    g.Endpoint(__file__, config | change, secrets.token_bytes(8).hex().encode())
            for secret in (b'', b'\0', bytearray(129), None):
                with self.assertRaises(g.GatewayError):
                    g.Endpoint(__file__, config, secret)
            load.assert_not_called()

    def test_wrapper_wipes_temporary_buffer_and_closes_once(self):
        with patch.object(g.ct, 'CDLL') as load:
            lib = load.return_value
            lib.gb_create.return_value = 123
            ep = g.Endpoint(__file__, panel.session_config(profile(localIp=LOCAL)), secrets.token_hex(8).encode())
            buf, length = lib.gb_create.call_args.args[-2:]
            self.assertTrue(length > 0 and not any(buf))
            for unit, pts in ((b'', 0), (b'x', -1), (b'x', True), (b'x', 1 << 64),
                              (bytearray(1), 1), (bytes(512 * 1024 + 1), 1)):
                self.assertFalse(ep.push(unit, pts))
            with patch.object(g.threading, 'get_ident', return_value=ep.thread + 1):
                with self.assertRaises(g.GatewayError):
                    ep.close()
            lib.gb_close.assert_not_called()
            ep.close()
            ep.close()
            self.assertFalse(ep.push(b'x', 1))
            self.assertEqual(ep.poll(), 0)
            lib.gb_poll.assert_not_called()
            lib.gb_push.assert_not_called()
            lib.gb_close.assert_called_once_with(123)

    def test_independent_rgb565_annex_b_frames(self):
        for size in (0, g.SIZE - 1, g.SIZE + 1):
            with self.assertRaises(g.GatewayError):
                g.encode_rgb565(bytes(size))
        for channel, word in enumerate((0xf800, 0x07e0, 0x001f)):
            unit = g.encode_rgb565(word.to_bytes(2, 'little') * (320 * 180))
            self.assertTrue(0 < len(unit) <= 512 * 1024)
            types = [header[0] & 31 for header in re.findall(b'\0\0\x01(.)', unit, re.S)]
            self.assertTrue(types.index(7) < types.index(8) < types.index(5))
            self.assertNotIn(1, types)
            decoder = av.CodecContext.create('h264', 'r')
            frames = decoder.decode(av.Packet(unit)) + decoder.decode(None)
            self.assertEqual(len(frames), 1)
            frame = frames[0]
            self.assertTrue(frame.key_frame)
            self.assertEqual((frame.width, frame.height), (320, 180))
            rgb = frame.reformat(format='rgb24')
            plane = rgb.planes[0]
            start = plane.line_size * 90 + 3 * 160
            pixel = bytes(plane)[start:start + 3]
            self.assertTrue(pixel[channel] > 200 and sum(pixel) - pixel[channel] < 70)

    def test_unique_lan_and_interface_binding(self):
        def address(ip):
            return SimpleNamespace(family=socket.AF_INET, address=ip, netmask='255.255.255.0')
        other = '10.231.219.20'
        stats = {'one': SimpleNamespace(isup=True), 'two': SimpleNamespace(isup=False)}
        addresses = {'one': [address(LOCAL)], 'two': [address(other)]}
        cfg = panel.session_config(profile(mediaIp=MEDIA))
        with patch.object(psutil, 'net_if_stats', return_value=stats), \
                patch.object(psutil, 'net_if_addrs', return_value=addresses):
            self.assertEqual(g.network(cfg, BOARD), LOCAL)
            stats['two'].isup = True
            with self.assertRaises(g.GatewayError):
                g.network(cfg, BOARD)
            cfg['localIp'] = LOCAL
            self.assertEqual(g.network(cfg, BOARD), LOCAL)
            for host in (LOCAL, '127.0.0.1', '192.0.2.1', '10.231.219.255', '10.231.218.101'):
                with self.assertRaises(g.GatewayError):
                    g.network(cfg, host)
            with self.assertRaises(g.GatewayError):
                g.network(cfg | {'mediaIp': '10.231.218.3'}, BOARD)


class Clock:
    """One deterministic clock and stop event, with no real delays."""
    now = 0
    stopped = False

    def monotonic(self):
        return self.now

    def is_set(self):
        return self.stopped

    def set(self):
        self.stopped = True

    def wait(self, _):
        self.now += .5


def frame_reply(status, grant, body=b'', content='application/octet-stream'):
    headers = Message()
    headers['Content-Type'] = content
    headers['X-FastBee-View'] = grant
    return status, headers, body


class SessionTests(Offline):
    def setUp(self):
        super().setUp()
        self.clock = Clock()
        self.enterContext(patch.object(g, 'time', self.clock))
        self.encode = self.enterContext(patch.object(g, 'encode_rgb565', return_value=b'encoded'))
        self.nic = self.enterContext(patch.object(g, 'network', return_value=LOCAL))
        self.endpoint = Mock()
        self.endpoint.poll.return_value = 11
        self.endpoint.push.return_value = True
        self.open = self.enterContext(patch.object(g, 'Endpoint', return_value=self.endpoint))
        self.screen = g.Screen(BOARD, LOCAL)
        self.notify = Mock()

    def session(self):
        with patch.object(g, 'Screen', return_value=self.screen):
            g.run_session(**params(), stop=self.clock, notify=self.notify)

    def test_http_window_is_pinned_and_revocation_exits(self):
        cookie = 'synthetic=' + secrets.token_hex(8)
        frames = [frame_reply(202, '32'), frame_reply(200, '32', bytes(g.SIZE)),
                  frame_reply(200, '33', bytes(g.SIZE))]
        routes, grants = [], []
        self.http.side_effect = None
        connection = self.http.return_value

        def request(method, url, body, headers):
            self.assertEqual(method, 'POST')
            routes.append(url)
            if url == '/api/auth/login':
                reply = (200, {'Set-Cookie': cookie + '; HttpOnly'}, b'{"success":true}')
            else:
                self.assertTrue(headers.get('Cookie') == cookie)
                if url == '/api/screen-panel/monitor':
                    self.assertEqual(body, b'')
                    grants.append(headers['X-FastBee-View'])
                    reply = frames.pop(0)
                else:
                    self.assertEqual(url, '/api/auth/logout')
                    reply = (200, {}, b'{}')
            status, hdr, data = reply
            connection.getresponse.return_value = SimpleNamespace(
                status=status, headers=hdr, read=lambda n: data[:n])

        connection.request.side_effect = request
        with self.assertRaises(g.GatewayError):
            self.session()
        self.assertEqual(grants, ['start', '32', '32'])
        self.assertEqual(routes.count('/api/auth/login'), 1)
        self.assertEqual(routes.count('/api/auth/logout'), 1)
        self.assertEqual(connection.close.call_count, len(routes))
        self.assertEqual(self.screen.grant, '32')
        self.assertIsNone(self.screen.cookie)
        self.encode.assert_called_once()
        self.endpoint.push.assert_called_once()
        self.endpoint.close.assert_called_once()
        self.open.assert_called_once()
        self.assertFalse(any(self.open.call_args.args[2]))

    def test_denied_missing_short_or_stale_frames(self):
        for answer in (frame_reply(409, '1'), frame_reply(302, '1'), frame_reply(202, ''),
                       frame_reply(202, '0'), frame_reply(202, '4294967296'), frame_reply(200, '1', b'x'),
                       frame_reply(200, '1', bytes(g.SIZE), 'text/html')):
            with patch.object(self.screen, 'post', return_value=answer) as post:
                with self.assertRaises(g.GatewayError):
                    self.screen.frame()
                post.assert_called_once()
        self.http.assert_not_called()

    def test_http_releases_on_oversize_and_failed_logout(self):
        self.http.side_effect = None
        channel = self.http.return_value
        channel.getresponse.return_value.read.return_value = bytes(4097)
        with self.assertRaises(g.GatewayError):
            self.screen.login(secrets.token_hex(), secrets.token_hex())
        channel.close.assert_called_once()
        self.screen.cookie = secrets.token_hex()
        with patch.object(self.screen, 'post', return_value=(500, {}, b'')) as post:
            with self.assertRaises(g.GatewayError):
                self.screen.close()
            self.screen.close()
            post.assert_called_once()
        self.assertIsNone(self.screen.cookie)

    def test_no_ack_or_session_end_during_capture(self):
        screen = Mock()
        self.endpoint.poll.return_value = 3
        self.assertEqual(g.stream(self.endpoint, screen, self.clock, self.notify, self.nic), 0)
        self.assertEqual(self.clock.now, 60)
        screen.frame.assert_not_called()
        self.endpoint.poll.side_effect = [11, 3, 0]
        with self.assertRaises(g.GatewayError):
            g.stream(self.endpoint, screen, self.clock, self.notify, self.nic)
        screen.frame.assert_called_once()
        self.endpoint.push.assert_not_called()

    def test_stop_expiry_and_slow_response_during_last_poll(self):
        for action in ('stop', 'deadline', 'late'):
            with self.subTest(action=action):
                self.clock.now = 0
                self.clock.stopped = False
                calls = 0

                def poll():
                    nonlocal calls
                    calls += 1
                    if calls == 2:
                        if action == 'stop':
                            self.clock.set()
                        else:
                            self.clock.now = 60 if action == 'deadline' else 3.1
                    return 11

                self.endpoint.poll.side_effect = poll
                if action == 'late':
                    with self.assertRaises(g.GatewayError):
                        g.stream(self.endpoint, Mock(), self.clock, self.notify, self.nic)
                else:
                    self.assertEqual(g.stream(self.endpoint, Mock(), self.clock, self.notify, self.nic), 0)
                self.assertEqual(calls, 2)
                self.endpoint.push.assert_not_called()

    def test_cancel_early_and_after_login(self):
        self.screen = Mock()
        self.clock.set()
        self.session()
        self.nic.assert_not_called()
        self.clock.stopped = False
        self.screen.login.side_effect = lambda *_: self.clock.set()
        self.session()
        self.open.assert_not_called()
        self.screen.close.assert_called_once()

    def test_failed_push_is_not_replayed(self):
        self.screen = Mock()
        self.endpoint.push.return_value = False
        with self.assertRaises(g.GatewayError):
            self.session()
        self.endpoint.push.assert_called_once_with(b'encoded', 1)
        self.screen.frame.assert_called_once()
        self.endpoint.close.assert_called_once()
        self.screen.close.assert_called_once()

    def test_setup_and_network_failures_release_both_owners(self):
        self.screen = Mock()
        self.open.side_effect = g.GatewayError('offline')
        with self.assertRaises(g.GatewayError):
            self.session()
        self.assertFalse(any(self.open.call_args.args[2]))
        self.screen.close.assert_called_once()
        self.open.side_effect = None
        self.nic.side_effect = [LOCAL, LOCAL, '10.231.219.77']
        with self.assertRaises(g.GatewayError):
            self.session()
        self.endpoint.push.assert_not_called()
        self.endpoint.close.assert_called_once()
        self.assertEqual(self.screen.close.call_count, 2)
        self.nic.side_effect = None
        self.encode.side_effect = ValueError()
        self.endpoint.close.side_effect = OSError()
        with self.assertRaises(OSError):
            self.session()
        self.assertEqual(self.screen.close.call_count, 3)


class ProfileTests(Offline):
    def test_explicit_java_selection(self):
        saved = profile(algorithm='legacy')
        self.assertEqual(panel.session_config(saved)['algorithm'], 'legacy')
        java = saved | {'mode': 'platform'}
        cfg = panel.session_config(java)
        self.assertEqual(cfg['algorithm'], 'java')
        self.assertEqual(cfg['realm'], cfg['domain'])
        self.assertEqual(java['config']['algorithm'], 'legacy')
        self.assertEqual(panel.session_config(profile())['algorithm'], 'md5')
        for key, value in (('algorithm', 'md5'), ('algorithm', 'java'), ('algorithm', 'sha256'),
                           ('realm', 'other'), ('name', 'JC7📷')):
            wrong = java | {'config': java['config'] | {key: value}}
            with self.subTest(key=key, value=value), self.assertRaises(panel.InvalidField) as err:
                panel.session_config(wrong)
            self.assertEqual(err.exception.key, key)

    def test_schema_defaults_and_rejected_fields(self):
        src = profile()
        cfg = panel.session_config(src)
        self.assertEqual(cfg['realm'], cfg['domain'])
        self.assertEqual(cfg['mediaIp'], SIP)
        self.assertEqual(src['config']['mediaIp'], '')
        for invalid in (src | {'version': True}, src | {'username': ''}, src | {'board': '127.0.0.1'},
                        src | {'mode': 'other'}, profile(extra=''), profile(serverPort=False)):
            with self.assertRaises(panel.InvalidField):
                panel.validated(invalid)
        for k, value in [('device', '1'), ('channel', 'x' * 20), ('server', '01'), ('domain', 'a' * 10),
                         ('sipIp', '192.0.2.5'), ('mediaIp', '::1'), ('name', '测' * 33), ('realm', 'a:b'),
                         ('serverPort', 1023), ('serverPort', 30000), ('sipPort', 0), ('rtpPort', 5062),
                         ('lastMediaPort', 29999), ('lastMediaPort', 30256), ('algorithm', 'other'),
                         ('lease', 59), ('heartbeat', 30)]:
            with self.subTest(key=k), self.assertRaises(panel.InvalidField) as err:
                panel.validated(profile(**{k: value}))
            self.assertEqual(err.exception.key, k)

    def test_loader_and_cancelled_worker(self):
        def load(data):
            return panel.load_profile(SimpleNamespace(open=lambda _: BytesIO(data)))
        data = json.dumps(profile()).encode()
        self.assertEqual(load(b'\xef\xbb\xbf' + data), profile())
        for bad in (b'{"version":1,' + data[1:], data + b' ' * 8193):
            with self.assertRaises(panel.InvalidField):
                load(bad)
        stop = threading.Event()
        stop.set()
        pending, updates = params(), []
        with patch.object(g, 'run_session', side_effect=OSError(secrets.token_hex())) as run:
            panel.run_once(pending, stop, updates)
            run.assert_not_called()
            self.assertFalse(pending or updates)
            stop.clear()
            pending = params()
            panel.run_once(pending, stop, updates)
            self.assertFalse(pending)
            self.assertEqual(updates, [('error', panel.ERROR)])


class HiddenPanelTests(Offline):
    def setUp(self):
        super().setUp()
        self.root = panel.tk.Tk()
        self.root.withdraw()
        self.addCleanup(self.root.destroy)
        self.ui = panel.Panel(self.root)
        self.assertEqual(self.root.state(), 'withdrawn')
        self.enterContext(patch.object(self.root, 'after'))
        self.work = SimpleNamespace(Event=threading.Event, Timer=Mock(), Thread=Mock())
        self.enterContext(patch.object(panel, 'threading', self.work))
        for key in panel.CREDENTIALS:
            self.ui.values[key].set(secrets.token_hex(12))
        self.ui.values['board'].set(BOARD)
        self.ui.values['sipIp'].set(SIP)

    def test_cancel_import_save_and_abandon(self):
        ui = self.ui
        self.assertTrue(set(ui.profile()['config']).isdisjoint(panel.CREDENTIALS))
        with patch.object(panel.filedialog, 'asksaveasfilename', return_value=''), \
                patch.object(panel.filedialog, 'askopenfilename', return_value=''), \
                patch.object(Path, 'write_text') as write:
            ui.save()
            ui.load()
            write.assert_not_called()
        with patch.object(panel.filedialog, 'asksaveasfilename', return_value='synthetic.json'), \
                patch.object(Path, 'write_text') as write:
            ui.save()
            self.assertTrue(json.loads(write.call_args.args[0]) == ui.profile())
        with patch.object(self.root, 'destroy') as destroy:
            ui.close()
            destroy.assert_called_once()
        self.assertTrue(all(not ui.values[k].get() for k in panel.CREDENTIALS))
        self.work.Thread.assert_not_called()

    def test_single_consent_change_cancel_and_wait_for_exit(self):
        ui = self.ui
        ui.start_or_stop()
        self.work.Thread.assert_not_called()
        ui.consent.set(True)
        ui.values['mediaIp'].set(MEDIA)
        self.assertFalse(ui.consent.get())
        ui.consent.set(True)
        ui.start_or_stop()
        worker = self.work.Thread.return_value
        timer = self.work.Timer.return_value
        worker.start.assert_called_once()
        self.assertFalse(ui.consent.get())
        self.assertTrue(all(not ui.values[k].get() for k in panel.CREDENTIALS))
        self.assertEqual(self.work.Timer.call_args.args[0], 60)
        ui.start_or_stop()
        self.assertTrue(ui.stop.is_set())
        self.work.Thread.assert_called_once()
        with patch.object(self.root, 'destroy') as destroy:
            ui.close()
            destroy.assert_not_called()
            worker.is_alive.return_value = False
            ui.poll()
            worker.join.assert_called_once()
            timer.cancel.assert_called_once()
            destroy.assert_called_once()

    def test_reload_and_worker_start_failure(self):
        ui = self.ui
        ui.consent.set(True)
        with patch.object(panel.filedialog, 'askopenfilename', return_value='synthetic.json'), \
                patch.object(panel, 'load_profile', return_value=profile()):
            ui.load()
        self.assertFalse(ui.consent.get())
        self.assertTrue(all(not ui.values[k].get() for k in panel.CREDENTIALS))
        for key in panel.CREDENTIALS:
            ui.values[key].set(secrets.token_hex(12))
        self.work.Thread.return_value.start.side_effect = RuntimeError()
        ui.consent.set(True)
        ui.start_or_stop()
        self.assertIsNone(ui.worker)
        self.assertTrue(ui.stop.is_set())
        self.assertFalse(self.work.Thread.call_args.kwargs['args'][0])
        self.work.Timer.return_value.cancel.assert_called_once()
        self.assertEqual(ui.note.get(), panel.ERROR)


if __name__ == '__main__':
    unittest.main()
