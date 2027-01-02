"""Prepare an offline, private SD media folder. Never address removable devices."""
import argparse
import io
from pathlib import Path
import struct
import wave


def rgb565(src, width, height):
    if not 0 < width <= 2048 or not 0 < height <= 2048 or width * height > 800 * 480:
        raise ValueError("invalid display dimensions")
    if len(src) < 54 or src[:2] != b"BM":
        raise ValueError("24-bit BMP required")
    start, dib, w, h, planes, bits, method = struct.unpack_from("<IIiiHHI", src, 10)
    stride = (width * 3 + 3) & ~3
    if (w != width or abs(h) != height or dib < 40 or start < 14 + dib or
            planes != 1 or bits != 24 or method or start + stride * height > len(src)):
        raise ValueError("uncompressed 24-bit BMP must match the rotated display dimensions")
    payload = bytearray()
    for y in range(height):
        row = start + stride * (height - y - 1 if h > 0 else y)
        for offset in range(row, row + width * 3, 3):
            b, g, r = src[offset:offset + 3]
            payload.extend(struct.pack("<H", (r >> 3) << 11 | (g >> 2) << 5 | b >> 3))
    checksum = 2166136261
    for byte in payload:
        checksum = ((checksum ^ byte) * 16777619) & 0xffffffff
    return struct.pack("<4sHHI", b"FBG1", width, height, checksum) + payload


def check_pcm_header(src):
    # wave reports rounded sample widths in bytes and ignores the declared
    # byte rate and block alignment. Inspect the actual fmt chunk before use.
    if len(src) < 12 or src[:4] != b"RIFF" or src[8:12] != b"WAVE":
        raise ValueError("expected RIFF WAVE")
    end = struct.unpack_from("<I", src, 4)[0] + 8
    if end > len(src):
        raise ValueError("incomplete WAV")
    pos, found = 12, False
    while pos + 8 <= end:
        name, size = struct.unpack_from("<4sI", src, pos)
        pos += 8
        if size > end - pos:
            raise ValueError("incomplete WAV chunk")
        if name == b"fmt ":
            if found or size < 16:
                raise ValueError("invalid WAV format chunk")
            tag, channels, rate, byte_rate, align, bits = struct.unpack_from("<HHIIHH", src, pos)
            if (channels, rate, byte_rate, align, bits) != (1, 16000, 32000, 2, 16):
                raise ValueError("expected mono PCM16 16 kHz WAV")
            if tag == 0xfffe and (size < 40 or struct.unpack_from("<H", src, pos + 18)[0] != 16):
                raise ValueError("expected 16 valid PCM bits")
            found = True
        elif name == b"data":
            if not found or not size or size % 2:
                raise ValueError("invalid WAV sample data")
            return
        pos += size + (size & 1)  # RIFF pads odd-sized metadata chunks.
    raise ValueError("missing WAV sample data")


def canonical_wav(src):
    check_pcm_header(src)
    with wave.open(io.BytesIO(src), "rb") as reader:
        if (reader.getcomptype() != "NONE" or reader.getnchannels() != 1 or reader.getframerate() != 16000
                or reader.getsampwidth() != 2 or not 0 < reader.getnframes() <= 16000 * 300):
            raise ValueError("expected mono PCM16 16 kHz WAV, at most 300 s")
        count = reader.getnframes()
        data = reader.readframes(count + 1)
        if len(data) != count * 2:
            raise ValueError("incomplete WAV")
    return struct.pack("<4sI4s4sIHHIIHH4sI", b"RIFF", 36 + len(data), b"WAVE",
                       b"fmt ", 16, 1, 1, 16000, 32000, 2, 16, b"data", len(data)) + data


def bounded(path, limit):
    if not path.is_file() or path.stat().st_size > limit:
        raise ValueError("input is missing or exceeds the limit")
    with path.open("rb") as stream:
        data = stream.read(limit + 1)
    if len(data) > limit:
        raise ValueError("input size changed")
    return data


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bmp", type=Path)
    parser.add_argument("--size", type=int, nargs=2, metavar=("WIDTH", "HEIGHT"))
    parser.add_argument("--wav", type=Path)
    parser.add_argument("--name", required=True, help="new local output name, e.g. panel01")
    args = parser.parse_args()
    if not (args.bmp or args.wav) or bool(args.bmp) != bool(args.size):
        parser.error("choose --bmp with --size and/or --wav")
    if not args.name.isascii() or not args.name.isalnum() or len(args.name) > 32:
        parser.error("use a short alphanumeric name")
    files = {}
    if args.bmp:
        files["bg.rgb"] = rgb565(bounded(args.bmp, 2 * 1024 * 1024), *args.size)
    if args.wav:
        files["music.wav"] = canonical_wav(bounded(args.wav, 10 * 1024 * 1024))
    tmp = Path(__file__).resolve().parents[1] / "tmp"
    if tmp.resolve() != tmp:
        raise ValueError("local tmp folder must not be redirected")
    folder = tmp / ("fastbee-media-" + args.name)
    folder.mkdir(parents=True, exist_ok=False)
    out = folder / "fastbee"
    out.mkdir()
    for name, data in files.items():
        with (out/name).open("xb") as stream:
            if stream.write(data) != len(data):
                raise IOError("incomplete output")
        if (out/name).read_bytes() != data:
            raise IOError("output readback mismatch")
    print(out)


if __name__ == "__main__":
    main()
