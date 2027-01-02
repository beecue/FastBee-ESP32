"""Jazzy loopback only. Compare actual DDS samples with the independent C++ receipt path."""
import os
import select
import socket
import struct
import subprocess
import tempfile
import threading
import time
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack, contextmanager
from pathlib import Path

import rclpy
from fastbee_robot_command_link import Review
from fastbee_robot_command_link.broker import Broker
from fastbee_robot_command_link.writer import JazzyWriter
from fastbee_robot_sim.isolation import check
from robot_ros_interactive import build, isolated_fixture


def spin_until(node, ready):
    deadline = time.monotonic() + 8
    while not ready():
        if time.monotonic() > deadline:
            raise TimeoutError('DDS loopback')
        rclpy.spin_once(node, timeout_sec=0.02)


@contextmanager
def receiver_process(exe, robot=''):
    with subprocess.Popen([exe, *([robot] if robot else [])],
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE) as child:
        lock = threading.Lock()
        closed = False

        def request(op, payload=b''):
            nonlocal closed
            with lock:
                if closed:
                    return op == 'X'
                ok = exchange(op, payload)
                if op == 'X' and ok:
                    closed = True
                return ok

        def exchange(op, payload):
            line = op + (' ' + payload.hex() if payload else '')
            child.stdin.write((line + '\n').encode('ascii'))
            child.stdin.flush()
            if not select.select([child.stdout], [], [], 2)[0]:
                raise TimeoutError('C++ receiver')
            reply = child.stdout.readline(8)
            assert reply in (b'OK\n', b'DENY\n'), reply
            return reply == b'OK\n'
        try:
            yield request
        finally:
            try:
                assert request('X')
                assert child.wait(timeout=2) == 0
            finally:
                if child.poll() is None:
                    child.kill()


def loopback(node, request, review, connection=None):
    frames, messages, cuts = [], [], []

    def receiver(op):
        def capture(msg):
            if op == 1:
                assert not any((msg.linear.y, msg.linear.z, msg.angular.x, msg.angular.y))
                x, y = msg.linear.x, msg.angular.z
            else:
                x, y = msg.data, 0
            sample = struct.pack('!Bdd', op, x, y)
            assert request('C', sample)
            messages.append(sample)
        return capture

    for topic, (op, kind) in review.ports.items():
        node.create_subscription(kind, topic, receiver(op), 1)

    def reserve(review, frame):
        if cuts or len(frames) != len(messages):
            return False
        if not request('R', frame) or not request('V'):
            return False
        frames.append(frame)
        return True

    def inhibit(grant):
        assert request('X')
        cuts.append(grant)

    with ThreadPoolExecutor(1) as pool, ExitStack() as resources:
        if connection is None:
            a, b = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
            resources.enter_context(a)
            resources.enter_context(b)
        else:
            a, b = resources.enter_context(connection)
        client = JazzyWriter(a, None if connection else os.getpid(), review)
        resources.callback(client.destroy_node)
        spin_until(node, client.ready)
        peer = Broker(b, review, lambda _: (1010000 + 10000 * len(frames), 2000000),
                      reserve, inhibit)
        supervisor = pool.submit(peer.supervise)
        for args in [('/cmd_vel', 0.125, -0.25), ('/servo_s1', 15), ('/servo_s2', -10),
                     ('/beep', 1)]:
            seq = client.send(review.namespace + args[0], *args[1:])
            spin_until(node, lambda: len(messages) == seq)
        # A second publisher must invalidate the socket, without sending any command.
        beep = review.namespace + '/beep'
        extra = node.create_publisher(review.ports[beep][1], beep, 1)
        spin_until(node, lambda: client.count_publishers(beep) == 2)
        try:
            client.ready()
        except PermissionError:
            assert a.fileno() == -1
        else:
            raise AssertionError('duplicate publisher accepted')
        finally:
            node.destroy_publisher(extra)
        supervisor.result(timeout=2)
        assert cuts == [review] and len(frames) == len(messages) == 4
    return frames, messages


def main():
    if not __debug__ or os.environ.get('ROS_DISTRO') != 'jazzy':
        raise RuntimeError('require Jazzy with assertions')
    check('rb1')
    with tempfile.TemporaryDirectory(dir=os.environ['TMPDIR']) as work:
        exe = Path(work) / 'verify'
        build(exe)
        rclpy.init(args=[])
        fixture = isolated_fixture()
        try:
            with fixture['temporary_identities']() as identities:
                for robot in ('', 'rb1', 'rb2'):
                    review = Review(9, 3, 7, 1000000, 0.5, 1.0, (-85, 85), (-60, 20), robot)
                    channel = fixture['connected'](identities, review) if robot else None
                    node = rclpy.create_node('fastbee_command_probe')
                    try:
                        with receiver_process(exe, robot) as request:
                            frames, messages = loopback(node, request, review, channel)
                    finally:
                        node.destroy_node()
                    reject_invalid(exe, robot, frames, messages)
                    print('PASS', robot or 'legacy', 'four DDS samples, reserve, permit readback, '
                          'consume, mismatch, replay, expiration, duplicate publisher and cutoff')
        finally:
            rclpy.shutdown()


def reject_invalid(exe, robot, frames, messages):
    with receiver_process(exe, robot) as request:
        assert request('R', frames[0])
        assert not request('C', struct.pack('!Bdd', 1, 0.25, -0.25))
        assert not request('R', frames[1])
    with receiver_process(exe, robot) as request:
        assert request('R', frames[0]) and request('C', messages[0])
        assert not request('R', frames[0])
    with receiver_process(exe, robot) as request:
        assert request('R', frames[0])  # cutoff with an unconsumed slot
    with receiver_process(exe, robot) as request:
        assert request('R', frames[0]) and request('D') and request('V')
        assert not request('C', messages[0])
    for other in ('', 'rb1', 'rb2'):
        if other != robot:
            with receiver_process(exe, other) as request:
                assert not request('R', frames[0])
                assert not request('V')


if __name__ == '__main__':
    main()
