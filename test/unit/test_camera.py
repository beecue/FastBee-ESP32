"""Camera host tests. Set FASTBEE_CAMERA_FFMPEG to run the independent decode test."""
import hashlib
import hmac
import os
from pathlib import Path
import re
import secrets
import socket
import struct
import subprocess
import tempfile
import unittest
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[2]


def endpoint():
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind(('127.0.0.1', 0))
    sock.settimeout(5)
    return sock


class CameraTests(unittest.TestCase):
    def test_csi_owns_isp_until_close(self):
        # esp_video 2.6 dereferences the ISP mutex at VIDIOC_STREAMON.
        with tempfile.TemporaryDirectory(dir=self.work) as path:
            folder = Path(path)
            (folder / 'esp_video_device.h').write_text('#pragma once\n', encoding='utf-8')
            (folder / 'esp_video_init.h').write_text(r"""
#define CONFIG_ESP_VIDEO_ENABLE_MIPI_CSI_VIDEO_DEVICE 1
#ifndef CONFIG_ESP_VIDEO_ENABLE_ISP_VIDEO_DEVICE
#define CONFIG_ESP_VIDEO_ENABLE_ISP_VIDEO_DEVICE 1
#endif
#define ESP_VIDEO_MIPI_CSI_DEVICE_NAME "/dev/video0"
#define ESP_VIDEO_INIT_FLAGS_MIPI_CSI 1
#define ESP_VIDEO_INIT_FLAGS_ISP 8
#define ESP_OK 0
using gpio_num_t = int;
struct esp_video_init_csi_config_t {
    struct { bool init_sccb; struct { int port, sda_pin, scl_pin; } i2c_config; int freq; } sccb_config;
    int reset_pin, pwdn_pin;
    bool dont_init_ldo;
};
struct esp_video_init_config_t { esp_video_init_csi_config_t *csi; };
int starts, stops;
int esp_video_init_with_flags(esp_video_init_config_t*, unsigned flags) {
    assert(flags == 9);
    return ++starts == 1 ? -1 : 0;
}
int esp_video_deinit_with_flags(unsigned flags) {
    assert(flags == 9);
    return ++stops == 2 ? -1 : 0;
}
""", encoding='utf-8')
            source = folder / 'slot.cpp'
            source.write_text(r"""
#include <cassert>
#include "camera/p4/CsiSource.h"
struct Board {
    enum { xclk=-1, externalClockHz=24000000, sda=28, scl=29, sccbHz=100000,
           sccbPort=0, reset=-1, powerDown=-1, externalPhySupply=0 };
};
int main() {
    FastBee::Camera::P4::CsiSource<Board> slot;
    assert(!slot.openSlot() && !slot.devicePath() && !slot.openSlot());
    assert(slot.closeSlot() && slot.openSlot() && slot.devicePath());
    assert(!slot.closeSlot() && !slot.devicePath() && !slot.openSlot());
    assert(slot.closeSlot() && slot.closeSlot() && slot.openSlot() && slot.closeSlot());
    assert(starts == 3 && stops == 4);
}
""", encoding='utf-8')
            exe = folder / 'slot.exe'
            missing = subprocess.run(['g++', '-std=c++17', '-I', path, '-I', str(ROOT / 'include'),
                                      '-DCONFIG_ESP_VIDEO_ENABLE_ISP_VIDEO_DEVICE=0', '-fsyntax-only', str(source)],
                                     capture_output=True, timeout=30)
            self.assertNotEqual(missing.returncode, 0)
            self.assertIn(b'CsiSource requires the ISP video device', missing.stderr)
            subprocess.run(['g++', '-std=c++17', '-I', path, '-I', str(ROOT / 'include'),
                            str(source), '-o', str(exe)], check=True, timeout=30)
            subprocess.run([str(exe)], check=True, timeout=5)

    @classmethod
    def setUpClass(cls):
        (ROOT / 'tmp').mkdir(exist_ok=True)
        temp = tempfile.TemporaryDirectory(prefix='fastbee-camera-', dir=ROOT / 'tmp')
        cls.addClassCleanup(temp.cleanup)
        cls.work = Path(temp.name)
        for name in ('camera_harness', 'camera_media', 'camera_sip', 'camera_digest'):
            libraries = []
            if os.name == 'nt' and name in ('camera_sip', 'camera_digest'):
                libraries.append('-lws2_32')
            if name == 'camera_digest':
                libraries.append('-lbcrypt' if os.name == 'nt' else '-lcrypto')
            subprocess.run(['g++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                            '-I', str(ROOT / 'include'), str(ROOT / f'test/unit/cpp/{name}.cpp'),
                            '-o', str(cls.work / (name + '.exe'))] + libraries,
                           check=True, timeout=90)
        for detect in ('0', '1'):
            subprocess.run(['g++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                            '-I', str(ROOT / 'include'), '-DFASTBEE_ENABLE_CAMERA_PERSON=' + detect,
                            str(ROOT / 'test/unit/cpp/camera_service.cpp'),
                            '-o', str(cls.work / f'service{detect}.exe')], check=True, timeout=90)

    def test_sip_dialog(self):
        subprocess.run([str(self.work / 'camera_sip.exe')], check=True, timeout=10)

    def test_digest_policy(self):
        subprocess.run([str(self.work / 'camera_digest.exe')], check=True,
                       input=secrets.token_hex(24).encode() + b'\n', timeout=10)

    def test_digest_udp_registration(self):
        for mode in ('sha', 'md5', 'legacy'):
            with self.subTest(mode=mode):
                self.run_endpoint(mode)

    def run_endpoint(self, mode, sample=None):
        with endpoint() as server, endpoint() as media:
            with endpoint() as client, endpoint() as uplink:
                address = client.getsockname()
                source = uplink.getsockname()
            command = [str(self.work / 'camera_digest.exe'), str(address[1]),
                       str(server.getsockname()[1]), mode, str(source[1]), str(media.getsockname()[1])]
            if sample:
                command.append(str(sample))
            with subprocess.Popen(command, stdin=subprocess.PIPE) as proc:
                secret = secrets.token_hex(24)
                proc.stdin.write(secret.encode() + b'\n')
                proc.stdin.close()
                ps = self.exchange(server, address, mode, secret, media, source)
                self.assertEqual(proc.wait(timeout=5), 0)
                return ps

    @unittest.skipUnless(os.getenv('FASTBEE_CAMERA_FFMPEG'), 'independent FFmpeg decoder not configured')
    def test_udp_video_decode(self):
        cmd = [os.environ['FASTBEE_CAMERA_FFMPEG'], '-nostdin', '-v', 'error', '-xerror']
        sample, received = self.work / 'key.h264', self.work / 'loopback.mpg'
        subprocess.run(cmd + ['-f', 'lavfi', '-i', 'testsrc2=size=640x480:rate=15',
                              '-frames:v', '1', '-c:v', 'libx264', '-profile:v', 'baseline',
                              '-bf', '0', str(sample)], check=True, timeout=30)
        received.write_bytes(self.run_endpoint('sha', sample))
        extracted = subprocess.run(cmd + ['-i', str(received), '-c:v', 'copy', '-f', 'h264', '-'],
                                   check=True, stdout=subprocess.PIPE, timeout=30).stdout
        self.assertTrue(extracted == sample.read_bytes(), 'UDP Annex B payload differs')

        def decode(path):
            # Preserve the actual frame count. FFmpeg's default CFR output can
            # duplicate the single frame when probing a short PS stream.
            return subprocess.run(cmd + ['-i', str(path), '-fps_mode', 'passthrough', '-f', 'rawvideo', '-'],
                                  check=True, stdout=subprocess.PIPE, timeout=30).stdout

        expected = decode(sample)
        self.assertEqual(len(expected), 640 * 480 * 3 // 2)
        self.assertTrue(decode(received) == expected, 'UDP video pixels differ')
        print(f'udp_annexB={sample.stat().st_size} udp_ps={received.stat().st_size} yuv={len(expected)}')

    def exchange(self, server, address, mode, secret, media, source):
        device, realm = '01234567890123456788', '1234567890'
        uri = 'sip:12345678901234567890@' + realm
        nonce = secrets.token_hex(16)
        algorithm = 'SHA-256' if mode == 'sha' else 'MD5'

        def read(prefix, authorized=False):
            packet, source = server.recvfrom(3072)
            self.assertEqual(source, address)
            self.assertTrue(packet.startswith(prefix.encode()))
            self.assertFalse(secret.encode() in packet)
            headers, body = packet.split(b'\r\n\r\n', 1)
            fields = dict(line.split(': ', 1) for line in headers.decode().split('\r\n')[1:])
            self.assertEqual('Authorization' in fields, authorized)
            self.assertEqual(int(fields['Content-Length']), len(body))
            return fields, body

        def reply(fields, status='200 OK', extra=''):
            lines = [f'SIP/2.0 {status}']
            for key in ('Via', 'From', 'To', 'Call-ID', 'CSeq'):
                lines.append(key + ': ' + fields[key] + (';tag=peer' if key == 'To' else ''))
            server.sendto(('\r\n'.join(lines) + '\r\n' + extra +
                           'Content-Length: 0\r\n\r\n').encode(), address)

        def digest(text):
            return hashlib.new(algorithm.lower().replace('-', ''), text.encode()).hexdigest()

        first, _ = read('REGISTER ' + uri)
        challenge = f'WWW-Authenticate: Digest realm="{realm}",nonce="{nonce}",opaque="one,two"'
        if mode != 'legacy':
            challenge += f',algorithm={algorithm},qop="auth,auth-int"'
        reply(first, '401 Unauthorized', challenge + '\r\n')
        signed, _ = read('REGISTER ' + uri, True)
        retry, _ = read('REGISTER ' + uri, True)
        self.assertTrue(retry == signed)
        self.assertEqual(signed['Call-ID'], first['Call-ID'])
        self.assertEqual(signed['CSeq'], '2 REGISTER')
        auth = signed['Authorization']
        self.assertTrue(auth.startswith('Digest '))
        params = {k: v.strip('"') for k, v in re.findall(r'(\w+)=("[^"]*"|[^, ]+)', auth)}
        for k, value in dict(username=device, nonce=nonce, uri=uri, realm=realm,
                             algorithm=algorithm, opaque='one,two').items():
            self.assertTrue(params.get(k) == value)
        pieces = [digest(f'{device}:{realm}:{secret}'), nonce]
        if mode != 'legacy':
            self.assertEqual(params['nc'], '00000001')
            self.assertEqual(params['qop'], 'auth')
            self.assertRegex(params['cnonce'], r'^[0-9a-f]{32}$')
            pieces.extend([params['nc'], params['cnonce'], 'auth'])
        else:
            self.assertFalse({'nc', 'cnonce', 'qop'}.intersection(params))
        pieces.append(digest('REGISTER:' + uri))
        self.assertTrue(hmac.compare_digest(params['response'], digest(':'.join(pieces))))
        reply(signed, extra='Expires: 3600\r\n')
        body = f'<Query><CmdType>Catalog</CmdType><SN>0008</SN><DeviceID>{device}</DeviceID></Query>'
        query = (f'MESSAGE sip:{device}@{realm} SIP/2.0\r\n'
                 'Via: SIP/2.0/UDP 192.0.2.1;branch=z9hG4bKquery\r\n'
                 f'From: <{uri}>;tag=peer\r\nTo: <sip:{device}@{realm}>\r\n'
                 'Call-ID: catalog\r\nCSeq: 1 MESSAGE\r\nContent-Type: Application/MANSCDP+xml\r\n'
                 f'Content-Length: {len(body)}\r\n\r\n{body}')
        server.sendto(query.encode(), address)
        read('SIP/2.0 200 OK')
        catalog, body = read('MESSAGE ' + uri)
        xml = ET.fromstring(body)
        self.assertEqual(xml.findtext('SN'), '0008')
        self.assertEqual(xml.findtext('./DeviceList/Item/DeviceID'), '01234567890123456789')
        reply(catalog)
        heartbeat, body = read('MESSAGE ' + uri)
        self.assertEqual(ET.fromstring(body).findtext('CmdType'), 'Keepalive')
        reply(heartbeat)
        channel = '01234567890123456789'
        target = f'sip:{channel}@192.0.2.10'
        sdp = ('v=0\r\no=server 0 0 IN IP4 192.0.2.1\r\ns=Play\r\n'
               'c=IN IP4 192.0.2.5\r\nt=0 0\r\n'
               f'm=video {media.getsockname()[1]} RTP/AVP 98\r\na=recvonly\r\n'
               'a=rtpmap:98 PS/90000\r\ny=0123456789\r\n')

        def signal(method, to, seq=1, data=''):
            extra = (f'Subject: {channel}:0,12345678901234567890:0\r\n'
                     'Content-Type: application/sdp\r\n') if data else ''
            msg = (f'{method} {target} SIP/2.0\r\n'
                   f'Via: SIP/2.0/UDP 192.0.2.1;branch=z9hG4bK{method}\r\n'
                   f'From: <{uri}>;tag=peer\r\nTo: {to}\r\n'
                   f'Call-ID: live\r\nCSeq: {seq} {method}\r\n{extra}'
                   f'Content-Length: {len(data)}\r\n\r\n{data}')
            server.sendto(msg.encode(), address)

        signal('INVITE', f'<{target}>', data=sdp)
        read('SIP/2.0 100 Trying')
        answer, body = read('SIP/2.0 200 OK')
        self.assertIn(f'm=video {source[1]} RTP/AVP 98'.encode(), body)
        media.settimeout(0.1)
        with self.assertRaises(socket.timeout):
            media.recvfrom(1500)
        signal('ACK', answer['To'])
        media.settimeout(5)
        ps = bytearray()
        for index in range(64):
            packet, origin = media.recvfrom(1500)
            self.assertEqual(origin, source)
            self.assertTrue(12 < len(packet) <= 1212)
            version, pt, sequence, timestamp, ssrc = struct.unpack_from('!BBHII', packet)
            self.assertEqual((version, pt & 127, sequence, timestamp, ssrc),
                             (128, 98, 55 + index, 55, 123456789))
            ps.extend(packet[12:])
            if pt & 128:
                break
        else:
            self.fail('missing frame marker')
        self.assertEqual(ps[:4], b'\0\0\1\xba')
        signal('BYE', answer['To'], 2)
        stopped, _ = read('SIP/2.0 200 OK')
        self.assertEqual(stopped['CSeq'], '2 BYE')
        logout, _ = read('REGISTER ' + uri)
        self.assertEqual(logout['Expires'], '0')
        media.settimeout(0.1)
        with self.assertRaises(socket.timeout):
            media.recvfrom(1500)
        return ps

    def test_udp_loopback(self):
        with endpoint() as server, endpoint() as other:
            with endpoint() as client:
                address = client.getsockname()
            with subprocess.Popen([str(self.work / 'camera_sip.exe'), str(address[1]),
                                   str(server.getsockname()[1])]) as proc:
                invite, source = server.recvfrom(3072)
                self.assertEqual(source, address)
                self.assertTrue(invite.startswith(b'INVITE sip:'))
                other.sendto(b'wrong source', address)
                server.sendto(b'x' * 4096, address)
                server.sendto(invite, address)
                for code in (100, 200):
                    response, source = server.recvfrom(3072)
                    self.assertEqual(source, address)
                    self.assertTrue(response.startswith(f'SIP/2.0 {code} '.encode()))
                self.assertIn(b'a=rtpmap:98 PS/90000', response)
                self.assertEqual(proc.wait(timeout=5), 0)

    def test_service_profiles(self):
        for detect in ('0', '1'):
            result = subprocess.run([str(self.work / f'service{detect}.exe')], check=True,
                                    stdout=subprocess.PIPE, timeout=10)
            docs = [ET.fromstring(b'<?xml' + doc) for doc in result.stdout.split(b'<?xml')[1:]]
            self.assertEqual([doc.findtext('CmdType') for doc in docs],
                             ['Keepalive', 'Catalog', 'DeviceStatus', 'DeviceInfo'])
            for doc in docs:
                self.assertEqual(doc.findtext('DeviceID'), '01234567890123456789')
                self.assertEqual(doc.findtext('SN'), '00042')
            self.assertEqual(docs[1].findtext('SumNum'), '1')
            items = docs[1].findall('./DeviceList/Item')
            self.assertEqual(len(items), 1)
            self.assertEqual(items[0].findtext('DeviceID'), '01234567890123456780')
            self.assertEqual(items[0].findtext('Name'), '入口<&>摄像头')
            self.assertEqual(items[0].findtext('Status'), 'ON')

    def test_board_owner_and_detector(self):
        for name in ('board', 'owner', 'detector', 'channel', 'event_rules', 'runtime'):
            for enabled in (0, 1):
                with self.subTest(name=name, enabled=enabled):
                    binary = self.work / f'{name}{enabled}.exe'
                    extra = ['-DFASTBEE_ENABLE_CAMERA=1', f'-DFASTBEE_ENABLE_CAMERA_PERSON={enabled}']
                    if name == 'event_rules':
                        extra.extend(['-I', str(ROOT / 'test/mocks'), '-DUNIT_TEST',
                                      '-DFASTBEE_CAMERA_PROFILE_VERIFIED=1',
                                      '-DFASTBEE_CAMERA_MIN_DRAM_KB=1', '-DFASTBEE_CAMERA_FLASH_KB=1',
                                      '-DFASTBEE_CAMERA_RAM_BYTES=1'])
                    if name in ('channel', 'event_rules', 'runtime'):
                        headers = next((ROOT / '.pio/libdeps').glob('*/ArduinoJson/src/ArduinoJson.h'))
                        extra.extend(['-I', str(headers.parent)])
                    if name == 'board':
                        extra = ['-DCONFIG_IDF_TARGET_ESP32P4=1', '-DFASTBEE_BOARD_HIWONDER_P4C5_CAM=1',
                                 f'-DFASTBEE_ENABLE_CAMERA={enabled}', str(ROOT / 'src/core/BoardProfile.cpp')]
                    subprocess.run(['g++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                                    '-I', str(ROOT / 'include'), *extra,
                                    str(ROOT / f'test/unit/cpp/camera_{name}.cpp'), '-o', str(binary)],
                                   check=True, timeout=90)
                    subprocess.run([str(binary)], check=True, timeout=10)

    def test_camera_ui(self):
        subprocess.run(['node', 'test/unit/test_camera_ui.cjs'], cwd=ROOT, check=True, timeout=90)

    def test_channel_settings(self):
        headers = next((ROOT / '.pio/libdeps').glob('*/ArduinoJson/src/ArduinoJson.h'))
        binary = self.work / 'camera_settings.exe'
        subprocess.run(['g++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                        '-DFASTBEE_ENABLE_CAMERA=1', '-I', str(headers.parent),
                        '-I', str(ROOT / 'test/unit/fixtures/camera'), '-I', str(ROOT / 'include'),
                        str(ROOT / 'test/unit/cpp/camera_settings.cpp'), '-o', str(binary)],
                       check=True, timeout=90)
        subprocess.run([str(binary)], check=True, input=secrets.token_hex(24).encode() + b'\n', timeout=10)

    def test_compile_guards(self):
        headers = list((ROOT / '.pio/libdeps').glob('*/ArduinoJson/src/ArduinoJson.h'))
        if not headers:
            self.skipTest('ArduinoJson headers unavailable')
        command = ['g++', '-std=c++17', '-x', 'c++', '-fsyntax-only', '-',
                   '-I', str(ROOT / 'include'), '-I', str(headers[0].parent)]
        def check(flags, expected):
            code = '#include "core/FeatureFlags.h"\n'
            if not flags:
                code += 'static_assert(!FASTBEE_ENABLE_CAMERA && !FASTBEE_ENABLE_CAMERA_PERSON);\n'
            result = subprocess.run(command + flags, input=code, text=True, capture_output=True, timeout=30)
            if expected:
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(expected, result.stderr)
            else:
                self.assertEqual(result.returncode, 0, result.stderr)

        check([], None)
        check(['-DFASTBEE_ENABLE_CAMERA_PERSON=1'], 'requires FASTBEE_ENABLE_CAMERA')
        check(['-DFASTBEE_ENABLE_CAMERA=1'], 'verified board profile')
        # Synthetic costs for the preprocessor test only.
        check(['-DFASTBEE_ENABLE_CAMERA=1', '-DFASTBEE_CAMERA_PROFILE_VERIFIED=1',
               '-DFASTBEE_CAMERA_MIN_DRAM_KB=1', '-DFASTBEE_CAMERA_FLASH_KB=1',
               '-DFASTBEE_CAMERA_RAM_BYTES=1'], None)

    def test_camera_transitions(self):
        subprocess.run([str(self.work / 'camera_harness.exe')], check=True, timeout=10)

    def test_capture_faults(self):
        # Only this test uses fake IO. The IDF probe includes the real SDK.
        (self.work / 'sys').mkdir()
        for header in ('sys/ioctl.h', 'esp_video_ioctl.h', 'esp_h264_enc_single_hw.h'):
            (self.work / header).touch()
        for detect in ('0', '1'):
            exe = self.work / f'capture{detect}.exe'
            subprocess.run(['g++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                            '-I', str(self.work), '-I', str(ROOT / 'include'),
                            '-DFASTBEE_ENABLE_CAMERA_PERSON=' + detect,
                            str(ROOT / 'test/unit/cpp/camera_capture.cpp'), '-o', str(exe)],
                           check=True, timeout=90)
            subprocess.run([str(exe)], check=True, timeout=10)

    def test_packet_bounds(self):
        subprocess.run([str(self.work / 'camera_media.exe')], check=True, timeout=10)

    @unittest.skipUnless(os.getenv('FASTBEE_CAMERA_FFMPEG'), 'independent FFmpeg decoder not configured')
    def test_decode_round_trip(self):
        def ffmpeg(*args):
            return subprocess.run([os.environ['FASTBEE_CAMERA_FFMPEG'], '-nostdin', '-v', 'error',
                                   '-xerror', *args], cwd=self.work, check=True,
                                  stdout=subprocess.PIPE, timeout=45).stdout

        ffmpeg('-f', 'lavfi', '-i', 'testsrc2=size=640x480:rate=15', '-frames:v', '45',
               '-c:v', 'libx264', '-profile:v', 'baseline', '-g', '15', '-bf', '0',
               '-b:v', '1M', '-x264-params', 'aud=1:repeat-headers=1', 'source.h264')
        data = (self.work / 'source.h264').read_bytes()
        starts = [m.start() for m in re.finditer(b'\x00\x00\x00\x01\x09', data)]
        self.assertEqual(len(starts), 45)
        with (self.work / 'frames').open('wb') as frames:
            for a, b in zip(starts, starts[1:] + [len(data)]):
                frames.write(struct.pack('=I', b - a) + data[a:b])
        subprocess.run([str(self.work / 'camera_media.exe'), 'frames', 'rtp'], cwd=self.work,
                       check=True, timeout=10)
        packets = (self.work / 'rtp').read_bytes()
        pos = frame = 0
        seq = 65534
        with (self.work / 'received.mpg').open('wb') as ps:
            while pos < len(packets):
                n, = struct.unpack_from('=H', packets, pos)
                pos += 2
                self.assertTrue(12 < n <= 1212 and pos + n <= len(packets))
                v, pt, number, timestamp, ssrc = struct.unpack_from('!BBHII', packets, pos)
                self.assertEqual((v, pt & 127, number, timestamp, ssrc),
                                 (128, 98, seq & 65535, (0xfffffff0 + frame * 6000) & 0xffffffff, 0x12345678))
                ps.write(packets[pos + 12:pos + n])
                pos += n
                seq += 1
                frame += pt >> 7
        self.assertEqual(frame, 45)

        def decoded(path):
            return ffmpeg('-i', path, '-map', '0:v:0', '-fps_mode', 'passthrough', '-f', 'rawvideo', '-')

        original = decoded('source.h264')
        self.assertEqual(len(original), 640 * 480 * 3 // 2 * 45)
        self.assertTrue(original == decoded('received.mpg'), 'decoded YUV frames differ')
        print(f'frames={frame} packets={seq - 65534} annexB={len(data)} ps={pos - 14 * (seq - 65534)}')
