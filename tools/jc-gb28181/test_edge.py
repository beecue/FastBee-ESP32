"""Opt-in, same-host FastBee-Edge GBPlatform interop. No board or deployment config.

Supply a private IPv4 address assigned to this computer. Both SIP peers and
both media sockets use that address. Only the image source is synthetic.
"""

import argparse
import asyncio
import contextlib
import importlib
import ipaddress
import json
import logging
from pathlib import Path
import re
import secrets
import socket
import sys
from types import ModuleType


SERVER = '99000000002000000001'
DEVICE = '99000000001320000001'
CHANNEL = '99000000001320000002'
REALM = SERVER[:10]
RUNNING, REGISTERED, CATALOG, STREAMING = 1, 2, 4, 8
READY = RUNNING | REGISTERED | CATALOG
WIDTH, HEIGHT = 320, 180
STAGE = 'arguments'


class Failure(Exception):
    """Only constant, public reason codes may appear in a failure report."""


def require(ok, code):
    if not ok:
        raise Failure(code)


class Arguments(argparse.ArgumentParser):
    def error(self, message):
        raise Failure('arguments')


def edge_platform(root):
    # Load only the three transport modules. Do not run an Edge worker,
    # bootstrap script, package initializer or an installed package of that name.
    video = root.resolve(strict=True) / 'modules' / 'edge' / 'video'
    for name in ('gb', 'gb_sip', 'gb_rtp'):
        file = video / (name + '.py')
        require(file.is_file() and file.resolve(strict=True) == file, 'edge_module')
    package = ModuleType('_jc_edge_video')
    package.__path__ = [str(video)]
    sys.modules[package.__name__] = package
    return importlib.import_module(package.__name__ + '.gb').GBPlatform


def bind_local(stack, ip, port=0):
    sock = stack.enter_context(socket.socket(socket.AF_INET, socket.SOCK_DGRAM))
    if hasattr(socket, 'SO_EXCLUSIVEADDRUSE'):
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
    sock.bind((ip, port))
    address, number = sock.getsockname()
    require(address == ip and number >= 1024, 'local_bind')
    return number


def check_interface(ip):
    import psutil

    address = ipaddress.IPv4Address(ip)
    private = ('10.0.0.0/8', '172.16.0.0/12', '192.168.0.0/16')
    require(str(address) == ip and any(address in ipaddress.IPv4Network(net) for net in private),
            'private_interface_required')
    online = {name for name, info in psutil.net_if_stats().items() if info.isup}
    require(any(row.family == socket.AF_INET and row.address == ip and row.broadcast != ip
                for name, rows in psutil.net_if_addrs().items() if name in online for row in rows),
            'assigned_interface_required')


def local_ports(ip):
    check_interface(ip)
    with contextlib.ExitStack() as stack:
        # Keep all reservations open until every bind has succeeded. Neither
        # a DNS lookup nor a connection to another host is needed to choose IPs.
        ports = [bind_local(stack, ip) for _ in range(4)]
        require(len(set(ports)) == 4, 'distinct_ports')
        return ports


def bright(x, y, frame):
    # Large tiles with moving boundaries make stale frames observable after
    # lossless transport and lossy H.264 compression.
    return (x + 3 * y + frame) % 7 < 3


def make_idr(encode, frame):
    rows = []
    for y in range(HEIGHT // 20):
        row = b''.join((b'\xff\xff' if bright(x, y, frame) else b'\0\0') * 20
                       for x in range(WIDTH // 20))
        rows.append(row * 20)
    unit = encode(b''.join(rows))
    types = [m[1][0] & 31 for m in re.finditer(rb'\x00\x00\x01(.)', unit, re.S)]
    require(7 in types and 8 in types and 5 in types and types.index(7) < types.index(8) < types.index(5)
            and not any(1 <= t <= 4 for t in types), 'annexb_idr')
    return unit


def decode(av, unit, frame):
    # A fresh decoder per unit also tests independent playback after a new INVITE.
    decoder = av.CodecContext.create('h264', 'r')
    decoder.thread_count = 1
    frames = decoder.decode(av.Packet(unit)) + decoder.decode(None)
    require(len(frames) == 1 and frames[0].key_frame and
            (frames[0].width, frames[0].height) == (WIDTH, HEIGHT), 'decoded_idr')
    plane = frames[0].planes[0]
    pixels = bytes(plane)
    for y in range(HEIGHT // 20):
        for x in range(WIDTH // 20):
            luma = pixels[(20 * y + 10) * plane.line_size + 20 * x + 10]
            require(luma >= 180 if bright(x, y, frame) else luma <= 65, 'decoded_pattern')


async def until(predicate, timeout, code):
    loop = asyncio.get_running_loop()
    deadline = loop.time() + timeout
    while not predicate():
        require(loop.time() < deadline, code)
        await asyncio.sleep(0.01)


async def play(edge, endpoint, av, encode, call, result):
    global STAGE
    STAGE = 'invite'
    stream = edge.stream(DEVICE, CHANNEL)
    task = asyncio.create_task(anext(stream))
    try:
        def awaiting_ack():
            # Edge sends its real ACK while the endpoint owner is between
            # polls. Do not poll again until the inactive push has been tested.
            require(not task.done(), 'invite_ended')
            if edge.status(DEVICE, CHANNEL)['mediaState'] == 'waiting':
                return True
            require(endpoint.poll() == READY, 'premature_stream')
            return False

        await until(awaiting_ack, 3, 'invite_timeout')
        STAGE = 'before_ack'
        receiver = edge._calls[DEVICE, CHANNEL].rtp
        start = (call - 1) * 5
        require(not endpoint.push(make_idr(encode, start), (start + 1) * 9000), 'push_before_ack')
        await asyncio.sleep(0.05)
        require(not task.done() and receiver.sequence is None and not receiver.received_at and
                receiver.dropped == 0 and edge.status(DEVICE, CHANNEL)['mediaState'] == 'waiting',
                'media_before_ack')
        result['blockedBeforeAck'] += 1
        await until(lambda: endpoint.poll() == (READY | STREAMING), 2, 'ack_not_processed')

        STAGE = 'media'
        for index in range(1, 4):
            frame = start + index
            if index > 1:
                task = asyncio.create_task(anext(stream))
                await asyncio.sleep(0.1)
            unit = make_idr(encode, frame)
            require(endpoint.poll() == (READY | STREAMING), 'stream_state')
            require(endpoint.push(unit, (frame + 1) * 9000), 'send_failed')
            received = await asyncio.wait_for(task, timeout=2)
            require(received == unit, 'ps_payload')
            decode(av, received, frame)
            state = edge.status(DEVICE, CHANNEL)
            require(state['mediaState'] == 'receiving' and state['dropped'] == 0, 'media_loss')
            result['decoded'] += 1
    finally:
        if not task.done():
            task.cancel()
        await asyncio.gather(task, return_exceptions=True)
        await stream.aclose()  # GBPlatform sends a real BYE.

    STAGE = 'bye'
    await until(lambda: endpoint.poll() == READY and edge.bye_ok == call, 2, 'bye_not_acknowledged')
    require(edge.status(DEVICE, CHANNEL)['mediaState'] == 'idle' and
            not endpoint.push(make_idr(encode, start + 4), (start + 5) * 9000), 'push_after_bye')
    result['blockedAfterBye'] += 1
    result['plays'] += 1
    await asyncio.sleep(0.05)


async def exercise(args):
    global STAGE
    STAGE = 'interface'
    ip = args.ip
    server_port, sip_port, rtp_port, media_port = local_ports(ip)
    STAGE = 'dependencies'
    import av
    from gateway import Endpoint, encode_rgb565

    platform = edge_platform(args.edge_root)
    library = args.library.resolve(strict=True)
    require(library.is_file(), 'endpoint_library')
    loop = asyncio.get_running_loop()
    loop.set_debug(False)
    errors = []
    loop.set_exception_handler(lambda *_: errors.append(True))

    class Observer(platform):
        # The production platform does not expose BYE responses in status().
        # Count these without storing any datagrams or altering the protocol.
        bye_ok = 0

        def datagram_received(self, data, addr):
            if (addr == (ip, sip_port) and data.startswith(b'SIP/2.0 200 OK\r\n') and
                    b'\r\nCSeq: 2 BYE\r\n' in data):
                self.bye_ok += 1
            super().datagram_received(data, addr)

    cfg = dict(localIp=ip, sipIp=ip, mediaIp=ip, server=SERVER, device=DEVICE, channel=CHANNEL,
               domain=REALM, realm=REALM, name='Synthetic', algorithm='md5', serverPort=server_port,
               sipPort=sip_port, rtpPort=rtp_port, firstMediaPort=media_port, lastMediaPort=media_port,
               lease=60, heartbeat=5)
    result = dict(plays=0, decoded=0, blockedBeforeAck=0, blockedAfterBye=0,
                  source='synthetic-rgb565', transport='same-host-udp', physicalConfirmed=False)
    STAGE = 'start'
    password = secrets.token_hex(24)
    edge = Observer(SERVER, REALM, {DEVICE: (ip, password)}, host=ip, port=server_port,
                    media_ports=(media_port, media_port), heartbeat_timeout=7, catalog_ttl=60)
    try:
        await edge.start()
        require(edge.address == (ip, server_port), 'platform_bind')
        endpoint = Endpoint(library, cfg, password.encode('ascii'))
        del password
        try:
            STAGE = 'registration'

            def ready():
                flags = endpoint.poll()
                require(flags & RUNNING and not flags & STREAMING, 'unexpected_endpoint_state')
                state = edge.status(DEVICE, CHANNEL)
                return (flags == READY and state['registration'] == 'registered' and
                        state['catalogState'] == 'ready' and edge.channels(DEVICE) == {CHANNEL: 'online'})

            await until(ready, 5, 'registration_or_catalog')
            STAGE = 'heartbeat'
            await until(lambda: ready() and bool(edge._devices[DEVICE].seen), 6, 'heartbeat')
            require(ready(), 'lost_registration')
            for call in (1, 2):
                check_interface(ip)
                await play(edge, endpoint, av, encode_rgb565, call, result)
        finally:
            endpoint.close()
        STAGE = 'stop'
        require(endpoint.poll() == 0 and edge.bye_ok == 2, 'stop_endpoint')
        with contextlib.ExitStack() as stack:
            bind_local(stack, ip, sip_port)
            bind_local(stack, ip, rtp_port)
        # A best-effort logout closes immediately. Edge can require a new
        # challenge, in which case only its heartbeat expiry proves removal.
        await until(lambda: edge.status(DEVICE, CHANNEL)['registration'] in ('unregistered', 'lost'),
                    8, 'platform_not_offline')
        stopped = edge.status(DEVICE, CHANNEL)
        require(not edge.channels(DEVICE) and stopped['mediaState'] == 'idle', 'retained_media')
        result.update(registered=True, catalog=True, heartbeat=True, byes=edge.bye_ok,
                      endpointStopped=True, platformStop=stopped['registration'])
    finally:
        await edge.close()
    STAGE = 'cleanup'
    with contextlib.ExitStack() as stack:
        for port in (server_port, sip_port, rtp_port, media_port):
            bind_local(stack, ip, port)
    require(not errors, 'async_error')
    require(result['plays'] == result['blockedBeforeAck'] == result['blockedAfterBye'] == 2 and
            result['decoded'] == 6, 'coverage')
    result.update(status='PASS', verified=True, portsReleased=True)
    return result


def main():
    sys.dont_write_bytecode = True
    logging.disable(logging.CRITICAL)
    parser = Arguments(description=__doc__, allow_abbrev=False)
    parser.add_argument('--edge-root', type=Path, required=True)
    parser.add_argument('--ip', required=True, help='Assigned private IPv4 of this host, not a remote peer')
    parser.add_argument('--library', type=Path, required=True)
    args = parser.parse_args()

    async def run():
        return await asyncio.wait_for(exercise(args), timeout=30)

    print(json.dumps(asyncio.run(run()), sort_keys=True))


if __name__ == '__main__':
    try:
        main()
    except Exception as exc:
        reason = str(exc) if isinstance(exc, Failure) else 'operation_failed'
        print(json.dumps(dict(status='FAIL', verified=False, stage=STAGE, reason=reason)))
        raise SystemExit(1) from None
