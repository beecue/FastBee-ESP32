"""Opt-in FastBee Java + gateway integration test. Same-host UDP, synthetic images.

Requires a local JDK 21 and the offline Maven cache listed in test_platform_fixtures.
No device, Spring application, media service, Maven build or external listener.
"""
import argparse
from collections import Counter
import contextlib
from hashlib import sha256
import json
import logging
from pathlib import Path
import queue
import re
import secrets
import select
import socket
import struct
import subprocess
import sys
import threading
import time

from test_edge import (Arguments, Failure, SERVER, DEVICE, CHANNEL, REALM, READY, RUNNING, STREAMING,
                       bind_local, check_interface, decode, local_ports, make_idr, require)
from test_platform_fixtures import binaries, java_env

RESULT = dict(status='FAIL', verified=False, stage='arguments', synthetic=True, physicalConfirmed=False,
              productionServices=False, mediaServer='local-ps-receiver', signaling='FastBee-JAIN-SIP-UDP',
              plays=0, decoded=0, beforeAck=0, afterBye=0, packets=0, events={}, byeTagMatches=[])


class Peer:
    """Bounded ASCII control pipe. Neither SIP packets nor authentication cross stdout."""
    def __init__(self, command, job):
        self.process = subprocess.Popen(command, cwd=job, env=java_env(), stdin=subprocess.PIPE,
                                        stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                        text=True, encoding='ascii', errors='replace')
        self.lines = queue.Queue(maxsize=256)
        self.counts = Counter()
        self.sources = []
        self.thread = threading.Thread(target=self._read, daemon=True)
        self.thread.start()

    def _read(self):
        for line in self.process.stdout:
            code = line.strip()
            if code in ('BYE_TAG_MATCH', 'BYE_TAG_MISMATCH'):
                # Preserve the observation even if the test fails before the next drain().
                RESULT['byeTagMatches'].append(code == 'BYE_TAG_MATCH')
            else:
                self.lines.put(code)
        self.lines.put('EOF')

    def send(self, *lines):
        self.process.stdin.write(''.join(str(line) + '\n' for line in lines))
        self.process.stdin.flush()

    def drain(self, final=False):
        while True:
            try:
                line = self.lines.get_nowait()
            except queue.Empty:
                return
            if line == 'EOF':
                require(final, 'java_exit')
                return
            if re.fullmatch(r'FAIL_[A-Za-z0-9_]{1,100}', line):
                raise Failure(line)
            if re.fullmatch('SSRC_0[0-9]{9}', line):
                self.sources.append(int(line[5:]))
                continue
            require(re.fullmatch('[A-Z_]{2,32}', line), 'unknown_event')
            self.counts[line] += 1
            RESULT['events'][line] = self.counts[line]

    def until(self, predicate, seconds, code, tick=None, delay=0.01):
        deadline = time.monotonic() + seconds
        while True:
            self.drain()
            if predicate():
                return
            require(time.monotonic() < deadline, code)
            if tick:
                tick()
            time.sleep(delay)

    def close(self):
        try:
            if self.process.poll() is None:
                self.send('EXIT')
                self.process.wait(timeout=6)
        finally:
            if self.process.poll() is None:
                self.process.kill()
                self.process.wait(timeout=3)
            self.thread.join(timeout=1)
            self.process.stdin.close()
            self.process.stdout.close()


def read_frame(media, source, expected, previous_seq, previous_stamp, expected_ssrc):
    """Parse one complete RTP access unit and the PS pack/map/video PES boundaries."""
    ps = bytearray()
    stamp = None
    while True:
        require(len(ps) <= 524288 and RESULT['packets'] < 3000, 'rtp_limit')
        packet, remote = media.recvfrom(2048)
        require(remote == source and 12 < len(packet) <= 1212, 'rtp_source')
        version, pt, sequence, ts, ssrc = struct.unpack_from('!BBHII', packet)
        require(version == 128 and pt & 127 == 96 and ssrc == expected_ssrc, 'rtp_header')
        require(previous_seq is None or sequence == (previous_seq + 1) & 65535, 'rtp_sequence')
        require(stamp is None or ts == stamp, 'rtp_fragment_timestamp')
        stamp, previous_seq = ts, sequence
        ps.extend(packet[12:])
        RESULT['packets'] += 1
        if pt & 128:
            break
    require(previous_stamp is None or (stamp - previous_stamp) & 0xffffffff == 9000, 'rtp_clock')
    require(ps.startswith(b'\0\0\1\xba') and len(ps) > 49, 'ps_header')
    offset = 14 + (ps[13] & 7)
    for stream_id in (0xbb, 0xbc):
        require(ps[offset:offset+4] == bytes((0, 0, 1, stream_id)), 'ps_structure')
        size = int.from_bytes(ps[offset+4:offset+6], 'big')
        if stream_id == 0xbc:
            require(size == 14 and ps[offset+10:offset+16] == bytes((0,4,0x1b,0xe0,0,0)), 'ps_map')
        offset += 6 + size
    unit = bytearray()
    while offset < len(ps):
        require(ps[offset:offset+4] == b'\0\0\1\xe0' and len(ps) >= offset + 9, 'video_only')
        end = offset + 6 + int.from_bytes(ps[offset+4:offset+6], 'big')
        start = offset + 9 + ps[offset+8]
        require(start < end <= len(ps), 'pes_length')
        unit.extend(ps[start:end])
        offset = end
    require(unit == expected, 'video_payload')
    return bytes(unit), previous_seq, stamp


def quiet(media):
    require(not select.select([media], [], [], 0.08)[0], 'unexpected_media')


def play(peer, endpoint, media, source, call, av, encode):
    RESULT['stage'] = 'invite_' + str(call)
    check_interface(source[0])
    require(endpoint.poll() == READY, 'pre_invite')
    peer.send('PLAY' + str(call - 1))
    peer.until(lambda: len(peer.sources) == call and peer.counts['INVITE'] >= call, 4, 'invite_not_sent')
    start = 5 * (call - 1)

    def before_ack():
        require(endpoint.poll() == READY, 'premature_stream')

    # One incoming datagram per endpoint poll. Let NIST process the 200 and
    # transmit ACK, then try pushing before the owner consumes that ACK.
    peer.until(lambda: peer.counts['ACK'] >= call and peer.counts['INVITE_OK'] >= call,
               4, 'ack_not_sent', before_ack, delay=0.10)
    require(not endpoint.push(make_idr(encode, start), (start+1)*9000), 'sent_before_ack')
    quiet(media)
    RESULT['beforeAck'] += 1
    peer.until(lambda: endpoint.poll() == READY | STREAMING, 2, 'ack_not_processed')
    RESULT['stage'] = 'media_' + str(call)
    seq = stamp = None
    for frame in range(start+1, start+4):
        unit = make_idr(encode, frame)
        require(endpoint.poll() == READY | STREAMING, 'lost_stream')
        require(endpoint.push(unit, (frame+1)*9000), 'frame_rejected')
        received, seq, stamp = read_frame(media, source, unit, seq, stamp, peer.sources[-1])
        decode(av, received, frame)
        RESULT['decoded'] += 1
        time.sleep(0.10)
    RESULT['stage'] = 'bye_' + str(call)
    peer.send('STOP')
    peer.until(lambda: peer.counts['BYE_OK'] == call and peer.counts['RELEASED'] == call
               and endpoint.poll() == READY, 4, 'bye_unconfirmed', endpoint.poll)
    require(not endpoint.push(make_idr(encode, start+4), (start+5)*9000), 'sent_after_bye')
    quiet(media)
    RESULT['afterBye'] += 1
    RESULT['plays'] += 1


def exercise(args):
    RESULT['stage'] = 'dependencies'
    import av
    from gateway import Endpoint, encode_rgb565

    library = args.library.resolve(strict=True)
    require(library.is_file(), 'library')
    RESULT['librarySha'] = sha256(library.read_bytes()).hexdigest()
    RESULT['fixtureSha'] = {f.name:sha256(f.read_bytes()).hexdigest() for f in (
        Path(__file__).with_name(name) for name in ('test_platform.py', 'test_platform_fixtures.py',
                                                     'test_platform.java', 'test_edge.py', 'gateway.py'))}
    RESULT['stage'] = 'compile'
    require(re.fullmatch(r'java[a-z0-9_-]{1,30}', args.job), 'job_name')
    job = Path(__file__).resolve().parents[2] / 'tmp/fastbee-jc7-resume-2343' / args.job
    job.mkdir(parents=True, exist_ok=False)
    command = binaries(args, job, RESULT)
    RESULT['stage'] = 'interface'
    ip = args.ip
    server_port, sip_port, rtp_port, media_port = local_ports(ip)
    cfg = dict(localIp=ip, sipIp=ip, mediaIp=ip, server=SERVER, device=DEVICE, channel=CHANNEL,
               domain=REALM, realm=REALM, name='模拟视频', algorithm='java', serverPort=server_port,
               sipPort=sip_port, rtpPort=rtp_port, firstMediaPort=media_port, lastMediaPort=media_port,
               lease=60, heartbeat=5)
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as media:
        if hasattr(socket, 'SO_EXCLUSIVEADDRUSE'):
            media.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
        media.bind((ip,media_port))
        media.connect((ip,rtp_port))
        media.settimeout(2)
        RESULT['stage'] = 'java_start'
        peer = Peer(command, job)
        try:
            password = secrets.token_hex(24)
            peer.send(server_port, sip_port, media_port, ip, password)
            peer.until(lambda: peer.counts['READY'] == 1, 12, 'stack_not_ready')
            RESULT['stage'] = 'endpoint'
            endpoint = Endpoint(library, cfg, password.encode('ascii'))
            del password
            try:
                def tick():
                    flags = endpoint.poll()
                    require(flags & RUNNING and not flags & STREAMING, 'registration_state')

                events = peer.counts
                RESULT['stage'] = 'registration_catalog'
                peer.until(lambda: events['CHALLENGE'] and events['REGISTERED'] and events['INFO']
                           and events['CATALOG'] and events['MESSAGE_OK'] >= 2 and endpoint.poll() == READY,
                           7, 'registration_or_catalog', tick)
                RESULT['stage'] = 'heartbeat'
                peer.until(lambda: events['HEARTBEAT'] and events['CATALOG'] >= 2 and events['MESSAGE_OK'] >= 3,
                           7, 'heartbeat_or_recatalog', tick)
                require(events['QUERY_INFO'] and events['QUERY_CATALOG'] >= 2, 'catalog_requests')
                for call in (1, 2):
                    play(peer, endpoint, media, (ip,rtp_port), call, av, encode_rgb565)
            finally:
                endpoint.close()
            RESULT['stage'] = 'shutdown'
            require(endpoint.poll() == 0, 'endpoint_not_stopped')
            # Best effort REGISTER Expires=0 is observed separately. A further
            # 401 is allowed and does not prove server-side deregistration.
            peer.until(lambda: events['LOGOUT_REQUEST'] > 0, 2, 'logout_not_seen')
            quiet(media)
        finally:
            peer.close()
        peer.drain(final=True)
        require(peer.process.returncode == 0, 'java_shutdown')
    RESULT['stage'] = 'cleanup'
    with contextlib.ExitStack() as stack:
        for port in (server_port, sip_port, rtp_port, media_port):
            bind_local(stack, ip, port)
    require(RESULT['plays'] == RESULT['beforeAck'] == RESULT['afterBye'] == events['BYE_OK'] == 2
            and RESULT['decoded'] == 6, 'coverage')
    RESULT.update(status='PASS', stage='complete', verified=True, portsReleased=True, endpointStopped=True,
                  platformDeregistrationConfirmed=False, transport='same-host-udp',
                  standardSdp=True, seniorSdp=True, alarmSubscription=False)


def main():
    logging.disable(logging.CRITICAL)
    parser = Arguments(description=__doc__, allow_abbrev=False)
    parser.add_argument('--jdk', type=Path, required=True)
    parser.add_argument('--platform-root', type=Path, required=True)
    parser.add_argument('--m2', type=Path, default=Path.home() / '.m2/repository')
    parser.add_argument('--ip', required=True, help='Assigned private IPv4 address of this computer')
    parser.add_argument('--library', type=Path, required=True)
    parser.add_argument('--job', required=True, help='Fresh local job such as java1')
    exercise(parser.parse_args())


if __name__ == '__main__':
    try:
        main()
    except Exception as exc:
        RESULT['reason'] = str(exc) if isinstance(exc, Failure) else type(exc).__name__
    print(json.dumps(RESULT, sort_keys=True))
    sys.exit(0 if RESULT['verified'] else 1)
