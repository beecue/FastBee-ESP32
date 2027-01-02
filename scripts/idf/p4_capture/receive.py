"""Receive a single USB-JTAG bench run. No reset, flashing, network or discovery writes."""
import argparse
import datetime
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import time
import zlib

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
import entry

HEADER = struct.Struct("<4sIIIQI")
METRICS = "revision pid count elapsedUs psramSize dram dramMin largest dma dmaLargest psram psramMin psramLargest stack tasks".split()
PERSON_FIELDS = "loadUs inferUs occupied events count dram largest psram stack".split()
SIZES = {"H": 32, "R": 640 * 480 * 2, "M": 4 * len(METRICS), "E": 4, "P": 4 * len(PERSON_FIELDS)}
PRIVATE = entry.ROOT / ".device-config-backups/p4-camera"


def exact(port, length, deadline):
    out = bytearray()
    while len(out) < length:
        if time.monotonic() >= deadline:
            raise TimeoutError("USB transfer incomplete")
        out.extend(port.read(min(length - len(out), 16384)))
    return bytes(out)


def packet(port, deadline, sync=False):
    magic = exact(port, 4, deadline)
    while sync and magic != b"FBC4":
        magic = magic[1:] + exact(port, 1, deadline)
    if magic != b"FBC4":
        raise ValueError("Lost frame synchronization")
    header = magic + exact(port, HEADER.size - 4, deadline)
    _, code, seq, length, stamp, crc = HEADER.unpack(header)
    kind = chr(code)
    if not (1 <= length <= 460800 if kind == "V" else length == SIZES.get(kind)):
        raise ValueError("Invalid record size or type")
    body = exact(port, length, deadline)
    if zlib.crc32(body, zlib.crc32(header[:-4])) != crc:
        raise ValueError("USB CRC mismatch")
    return kind, seq, stamp, body


class TracePort:
    """Preserve the bytes before a framing failure, including a possible panic prefix."""
    def __init__(self, port):
        self.port = port
        self.tail = bytearray()

    def read(self, n):
        data = self.port.read(n)
        self.tail.extend(data)
        del self.tail[:-16384]
        return data

    def write(self, data):
        return self.port.write(data)


def capture(port, folder, expected, soak, person=False):
    trace = TracePort(port)
    try:
        if person:
            return inference(trace, folder, expected)
        return transfer(trace, folder, expected, soak)
    except Exception:
        # USB errors and panic text are never printed. A trace can contain image bytes.
        if hasattr(port, "timeout"):
            deadline = time.monotonic() + 5
            try:
                while time.monotonic() < deadline and len(trace.tail) < 49152:
                    trace.tail.extend(port.read(2048))
            except OSError:
                pass
            (folder / "panic-tail.bin").write_bytes(trace.tail)
        raise


def inference(port, folder, expected):
    kind, cycle, _, app = packet(port, time.monotonic() + 15, sync=True)
    if kind != "H" or cycle >= 8 or app != expected:
        raise ValueError("Unexpected diagnostic application")
    if port.write(b"PERSON!!") != 8:
        raise OSError("Request incomplete")
    stages, samples = [], []
    deadline = time.monotonic() + 110
    with (folder / "inference.jsonl").open("x") as log:
        while True:
            kind, seq, stamp, body = packet(port, min(deadline, time.monotonic() + 10))
            if kind == "H" and not stages and app == body and cycle == seq:
                continue
            if kind == "M":
                fields = dict(zip(METRICS, struct.unpack("<15I", body)), stage=seq, timeUs=stamp)
                if fields["revision"] != 103 or (seq != 0 and fields["pid"] != 0x2145):
                    raise ValueError("Wrong hardware")
                stages.append(seq)
            elif kind == "P" and seq == len(samples) and stages == [0, 1, 10, 2]:
                fields = dict(zip(PERSON_FIELDS, struct.unpack("<9I", body)), index=seq, timeUs=stamp)
                if (not fields["inferUs"] or fields["occupied"] > 1 or
                        (samples and stamp <= samples[-1]["timeUs"])):
                    raise ValueError("Invalid inference sample")
                samples.append(fields)
            elif kind == "E":
                error, = struct.unpack("<I", body)
                if error or stages != [0, 1, 10, 2, 6] or len(samples) != 130:
                    raise ValueError(f"Incomplete inference run, device code {error}")
                break
            else:
                raise ValueError("Unexpected inference frame")
            print(json.dumps(fields), file=log, flush=True)
    return dict(application=app.hex(), cycle=cycle, samples=len(samples),
                positives=sum(x["occupied"] for x in samples),
                meanUs=sum(x["inferUs"] for x in samples) / len(samples),
                maxUs=max(x["inferUs"] for x in samples),
                observedFps=(len(samples) - 1) * 1e6 / (samples[-1]["timeUs"] - samples[0]["timeUs"]))


def transfer(port, folder, expected, soak):
    kind, cycle, _, app = packet(port, time.monotonic() + 15, sync=True)
    if kind != "H" or cycle >= 8 or app != expected:
        raise ValueError("Unexpected diagnostic application")
    if port.write(b"SOAK30M!" if soak else b"CAPTURE!") != 8:
        raise OSError("Request incomplete")
    samples, stamps, sizes, idr = [], [], [], []
    raw = False
    deadline = time.monotonic() + (1900 if soak else 60)
    with (folder / "stream.h264").open("xb") as stream, (folder / "metrics.jsonl").open("x") as log:
        while True:
            kind, seq, stamp, body = packet(port, min(deadline, time.monotonic() + 20))
            if kind == "H" and not samples and app == body and cycle == seq:
                continue
            if kind == "M":
                sample = dict(zip(METRICS, struct.unpack("<15I", body)), stage=seq, timeUs=stamp)
                samples.append(sample)
                print(json.dumps(sample), file=log, flush=True)
            elif kind == "V" and seq == len(stamps) < 90 and (not stamps or stamp > stamps[-1]):
                stamps.append(stamp)
                sizes.append(len(body))
                if any(nal[1][0] & 31 == 5 for nal in re.finditer(rb"\x00\x00\x01(.)", body, re.S)):
                    idr.append(seq)
                stream.write(body)
            elif kind == "R" and seq == 0 and len(stamps) == 90 and stamp == stamps[0] and not raw:
                (folder / "first.rgb565le").write_bytes(body)
                raw = True
            elif kind == "E":
                error, = struct.unpack("<I", body)
                if error:
                    raise RuntimeError(f"Device capture failed at code {error}")
                break
            else:
                raise ValueError("Invalid packet order or frame index")
    if (not raw or not 90 <= seq <= 36000 or [x["stage"] for x in samples[:6]] != [0, 1, 10, 2, 11, 3]
            or [x["stage"] for x in samples[-2:]] != [5, 6] or samples[-1]["count"] != seq
            or samples[-1]["pid"] != 0x2145 or not samples[-1]["elapsedUs"]
            or (samples[-1]["elapsedUs"] < 1800000000 if soak else seq != 90)):
        raise ValueError("Incomplete sensor or resource evidence")
    interval = [b - a for a, b in zip(stamps, stamps[1:])]
    return {"application": app.hex(), "cycle": cycle, "observedFps": (seq - 1) * 1e6 / samples[-1]["elapsedUs"],
            "encodedFrames": seq, "sampleFrames": len(stamps), "frameTimeUs": stamps,
            "sampleBitrateBps": round(sum(sizes) * 8 * (len(stamps) - 1) * 1e6 / (len(stamps) * sum(interval))),
            "sampleFrameBytes": sizes, "sampleIdrIndices": idr,
            "maxIntervalUs": max(interval), "minIntervalUs": min(interval), "decoded": False}


def timestamp_filter(stamps):
    if len(stamps) != 90 or any(type(t) is not int for t in stamps):
        raise ValueError("Invalid sample timestamps")
    durations = [b - a for a, b in zip(stamps, stamps[1:])]
    if min(durations) <= 0 or max(durations) > 0x7fffffff:
        raise ValueError("Invalid frame duration")

    def lookup(lo, hi):
        if hi - lo == 1:
            return str(stamps[lo] - stamps[0])
        mid = (lo + hi) // 2
        return f"if(lt(N,{mid}),{lookup(lo, mid)},{lookup(mid, hi)})"

    # The final sample has no successor. Hold it for the preceding interval.
    durations.append(durations[-1])
    return f"setts=ts='{lookup(0, len(stamps))}':duration={durations[-1]}:time_base=1/1000000", durations


def verify_timing(data, durations):
    # Single-track, non-fragmented MP4 emitted by this receiver.
    def box(parent, name):
        pos = 0
        while pos + 8 <= len(parent):
            size, kind = struct.unpack_from(">I4s", parent, pos)
            if size < 8 or pos + size > len(parent):
                raise ValueError("Invalid MP4 box")
            if kind == name:
                return parent[pos + 8:pos + size]
            pos += size
        raise ValueError(f"Missing MP4 box {name!r}")

    media = box(box(box(memoryview(data), b"moov"), b"trak"), b"mdia")
    header = box(media, b"mdhd")
    offset = 20 if header and header[0] == 1 else 12
    if int.from_bytes(header[offset:offset + 4], "big") != 1000000:
        raise ValueError("Unexpected MP4 timescale")
    table = box(box(box(media, b"minf"), b"stbl"), b"stts")
    if len(table) != 8 + 8 * int.from_bytes(table[4:8], "big"):
        raise ValueError("Invalid MP4 timing table")
    pos = 0
    for count, delta in struct.iter_unpack(">II", table[8:]):
        if not count or pos + count > len(durations) or durations[pos:pos + count] != [delta] * count:
            raise ValueError("MP4 frame timing mismatch")
        pos += count
    if pos != len(durations):
        raise ValueError("MP4 frame count mismatch")


def decode(folder, ffmpeg, stamps):
    def run(*args):
        subprocess.run([ffmpeg, "-nostdin", "-v", "error", "-xerror", "-n", *args],
                       cwd=folder, check=True, timeout=60)
    run("-f", "rawvideo", "-pix_fmt", "rgb565le", "-s", "640x480", "-i", "first.rgb565le",
        "-frames:v", "1", "first.png")
    run("-f", "h264", "-i", "stream.h264", "-fps_mode", "passthrough", "-f", "framemd5", "frames.md5")
    rows = (folder / "frames.md5").read_text().splitlines()
    if sum(not row.startswith("#") for row in rows) != 90 or not any(
            row.startswith("#dimensions") and row.endswith("640x480") for row in rows):
        raise ValueError("Unexpected decoded count or dimensions")
    timing, durations = timestamp_filter(stamps)
    run("-f", "h264", "-i", "stream.h264", "-c:v", "copy", "-bsf:v", timing,
        "-video_track_timescale", "1000000", "-movflags", "+faststart", "sample.mp4")
    verify_timing((folder / "sample.mp4").read_bytes(), durations)
    return durations[-1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--elf", type=Path, required=True)
    parser.add_argument("--usb-file", type=Path, required=True, help="Private file containing only the USB serial")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--soak", action="store_true")
    mode.add_argument("--person", action="store_true")
    args = parser.parse_args()
    entry.require_lock()
    import serial
    import serial.tools.list_ports
    if PRIVATE.resolve() != PRIVATE or PRIVATE not in args.usb_file.resolve().parents:
        raise ValueError("Invalid private directory")
    expected = hashlib.sha256(args.elf.read_bytes()).digest()
    usb = args.usb_file.read_text(encoding="utf-8-sig").strip()
    ports = [p for p in serial.tools.list_ports.comports() if p.device.upper() == "COM11"]
    if (not usb or len(ports) != 1 or (ports[0].vid, ports[0].pid, ports[0].serial_number)
            != (0x303A, 0x1001, usb)):
        raise ValueError("COM11 identity mismatch")
    folder = PRIVATE / datetime.datetime.now().strftime("capture-%Y%m%d-%H%M%S-%f")
    subprocess.run(["git", "check-ignore", "-q", "--", str(folder / "stream.h264")],
                   cwd=entry.ROOT, check=True)
    folder.mkdir()
    print(folder, flush=True)
    port = serial.Serial(port=None, baudrate=115200, timeout=0.15, write_timeout=1)
    port.dtr = port.rts = False
    port.port = "COM11"
    with port:
        port.reset_input_buffer()
        report = capture(port, folder, expected, args.soak, args.person)
    summary = folder / "result.json"
    summary.write_text(json.dumps(report, indent=2))
    if args.person:
        return
    ffmpeg = os.getenv("FASTBEE_CAMERA_FFMPEG") or shutil.which("ffmpeg")
    if not ffmpeg:
        raise RuntimeError("Private samples recorded, independent FFmpeg decode pending")
    report["lastFrameHoldUs"] = decode(folder, ffmpeg, report["frameTimeUs"])
    report["mp4TimingVerified"] = True
    report["decoded"] = True
    report["sha256"] = {p.name: entry.sha(p) for p in folder.iterdir() if p != summary}
    summary.write_text(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
