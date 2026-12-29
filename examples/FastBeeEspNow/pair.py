"""Pair a bench node and collector over trusted local USB. Requires pyserial."""
import argparse
from contextlib import ExitStack
import os
import re
import secrets
import sys
import time

READY = re.compile(rb"FB_NOW_READY ([0-9A-F]{12}) ([1-9]|10|11) ([0-9A-F]{8})")
STATUS = re.compile(rb"UPTIME_S [0-9]{1,10}|POLL_QUEUED|SEND_FAILED|STALE|NO_REPLY|STOPPED")


def read_line(port):
    # Never echo boot logs, binary fragments, identifiers or USB exceptions.
    data = port.read_until(b"\n", 96)
    if not data.endswith(b"\n"):
        return b""
    line = data[:-2] if data.endswith(b"\r\n") else data[:-1]
    if line in (b"PAIR_FAILED", b"CLEANUP_FAILED"):
        raise SystemExit(line.decode() + ". Verify both boards locally.")
    return line


def write(port, data):
    if port.write(data) != len(data):
        raise SystemExit("Incomplete USB write. Verify both boards locally.")


def identify(port, expected):
    end = time.monotonic() + 18
    while time.monotonic() < end:
        line = read_line(port)
        match = re.fullmatch(rb"FB_READY ([0-9A-F]{12})", line)
        if match:
            if match[1].decode() != expected:
                raise SystemExit("Wrong board. No pairing data sent.")
            return bytes.fromhex(expected)
    raise SystemExit("No bench greeting. Check firmware, identity and boot window.")


def challenge(port, expected, channel, previous=None):
    # Opening USB may reset the collector. Only discovery can be retried.
    for _ in range(18):
        port.reset_input_buffer()
        sent = time.monotonic()
        write(port, b"FB_NOW?\n")
        while time.monotonic() - sent < 1.8:
            line = read_line(port)
            if not line.startswith((b"FB_NOW_READY", b"FB_READY")):
                continue
            match = READY.fullmatch(line)
            if not match or match[1].decode() != expected:
                raise SystemExit("Wrong collector or malformed firmware greeting.")
            if int(match[2]) != channel:
                raise SystemExit("Collector channel mismatch. No channel change attempted.")
            nonce = int(match[3], 16).to_bytes(4, "little")
            if not any(nonce) or nonce == previous:
                raise SystemExit("Invalid or repeated collector challenge. Restart pairing.")
            return nonce, sent + 30
    raise SystemExit("No firmware greeting. Check local espNow enablement and STA connection.")


def configure(port, role, channel, addresses, keys, header):
    frame = bytearray(header + bytes((role, channel)) + addresses[role] + addresses[1 - role])
    frame.extend(keys)
    try:
        write(port, frame)
    finally:
        frame[:] = bytes(len(frame))
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        line = read_line(port)
        if line == b"PAIRED_LOCAL":
            print(("collector" if role else "node"), "PAIRED_LOCAL")
            return
        if line == b"STOPPED":
            break
    raise SystemExit("Local setup unconfirmed. Verify both boards locally.")


def observe(ports, active, end, shutting_down=False):
    while active and time.monotonic() < end:
        for i in tuple(active):
            if time.monotonic() >= end:
                return
            line = read_line(ports[i])
            if not STATUS.fullmatch(line):
                continue
            print(("collector" if i else "node"), line.decode(), flush=True)
            if line == b"STOPPED":
                active.remove(i)
                if not shutting_down:
                    return  # Stop the peer as soon as one side exits.


def pair(ports, ids, channel, firmware_collector):
    addresses = [identify(ports[0], ids[0])]
    if firmware_collector:
        initial, _ = challenge(ports[1], ids[1], channel)
        addresses.append(bytes.fromhex(ids[1]))
    else:
        addresses.append(identify(ports[1], ids[1]))
    if input("Both boards match. Start 5-minute wireless bench? Type YES: ") != "YES":
        return
    collector_header = b"FBP1"
    if firmware_collector:
        nonce, expires = challenge(ports[1], ids[1], channel, initial)
        collector_header = b"FBN1" + nonce
        # Discard queued greetings from before the operator confirmation.
        ports[0].reset_input_buffer()
        identify(ports[0], ids[0])
    active = set()
    try:
        keys = bytearray(secrets.token_bytes(32))
        end = time.monotonic() + 300
        try:
            for i, header in enumerate((b"FBP1", collector_header)):
                if firmware_collector and time.monotonic() >= expires:
                    raise SystemExit("Collector challenge expired. Restart pairing.")
                active.add(i)
                configure(ports[i], i, channel, addresses, keys, header)
        finally:
            keys[:] = bytes(len(keys))
        print("Local setup accepted. Wait for UPTIME_S. Ctrl+C stops both boards.")
        try:
            observe(ports, active, end)
        except KeyboardInterrupt:
            pass
    finally:
        for i in active:
            try:
                write(ports[i], b"X")
            except (OSError, ValueError, SystemExit):
                print("USB stop unconfirmed. Verify automatic shutdown locally.")
    observe(ports, active, time.monotonic() + 3, shutting_down=True)
    if active:
        raise SystemExit("Shutdown unconfirmed. Inspect both boards.")


def local_port(name):
    if re.fullmatch(r"COM[1-9][0-9]*", name, re.I):
        return name.upper()
    if os.name != "nt" and name.startswith("/dev/"):
        path = os.path.realpath(name)
        if path.startswith(("/dev/tty", "/dev/cu.")):
            return path
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--node", nargs=2, required=True, metavar=("PORT", "STA_MAC"))
    parser.add_argument("--collector", nargs=2, required=True, metavar=("PORT", "STA_MAC"))
    parser.add_argument("--channel", type=int, choices=range(1, 12), required=True)
    parser.add_argument("--firmware-collector", action="store_true",
                        help="Collector runs custom FastBee S3-F16R8 firmware on an existing STA link")
    args = parser.parse_args()
    ends = [args.node, args.collector]
    names = [local_port(name) for name, _ in ends]
    ids = [addr.upper().replace(":", "") for _, addr in ends]
    if not sys.stdin.isatty():
        parser.error("Confirm in a local interactive terminal")
    if None in names or names[0] == names[1] or ids[0] == ids[1] or not all(
            re.fullmatch(r"(?:[a-fA-F0-9]{2}:){5}[a-fA-F0-9]{2}|[a-fA-F0-9]{12}", raw)
            for _, raw in ends) or not all(
            int(addr, 16) and not (int(addr[:2], 16) & 1)
            for addr in ids):
        parser.error("Provide two distinct local USB ports and two known STA MACs")

    import serial
    with ExitStack() as stack:
        ports = [stack.enter_context(serial.Serial(name, 115200, timeout=0.3, write_timeout=1))
                 for name in names]
        pair(ports, ids, args.channel, args.firmware_collector)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyboardInterrupt, EOFError):
        raise SystemExit("USB session interrupted. Verify shutdown on both boards.") from None
