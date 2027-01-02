"""Losslessly re-encode the Unicode portion of three pinned U8g2 WQY fonts.

The header (apart from the storage marker), ASCII records and every glyph's
metrics stay in U8g2 format. Rendering still uses U8g2's clipping, rotations
and line writers. No font data is stored in the project or loaded from a FS
on the device. Run through apply-libdeps-patches.py before dependency freeze.
"""
from __future__ import annotations

import ast
from collections import Counter
import hashlib
import os
from pathlib import Path
import tempfile

TARGETS = frozenset((
    "esp32-F4R0", "esp32-F8R0", "esp32-F8R8", "esp32c3-F4R0",
    "esp32c6-F4R0", "esp32c6-F8R0", "esp32s3-F8R0", "esp32s3-F8R8",
))
SHARED_TARGETS = frozenset(("esp32-F4R0", "esp32c3-F4R0", "esp32c6-F4R0"))
FONTS = {
    "u8g2_font_wqy12_t_gb2312": (202690, 7424),
    "u8g2_font_wqy12_t_gb2312a": (109189, 3926),
    "u8g2_font_wqy15_t_gb2312a": (144256, 3926),
}
ORIGINAL = {
    "u8g2_font.c": "3d205ff43e0da767aaf87787777ef38ae930a876702c560e7d0e60183ad9730a",
    "u8g2_fonts.c": "c7ba1d206aaa0e7fb0e1c43873243390c70bd05a5264ddfb412f394727ace9dc",
}
DATA_SHA256 = "ae8f8e1d0968304f94b4ec32d07ccc6a48c63e662f3c84efd9c22ee5d73de252"
SHARED_SHA256 = "1696f59dc1bf07c3ac8e786060804c7a496c28edf31fdf31c09e840f7dbdb243"
DECODER = Path(__file__).resolve().parents[1] / "patches/libdeps/U8g2@2.36.18/fastbee_wqy_decode.inc"


def _sha(data):
    return hashlib.sha256(data).hexdigest()


def _font(source, name):
    # The upstream file contains non-UTF8 comments. Parse only pinned ASCII
    # literals and include the C string terminator in the length check.
    start = source.index(b"const uint8_t " + name.encode() + b"[")
    body = source.index(b"=", start) + 1
    end = source.index(b'";\n', body) + 1
    literals = source[body:end].decode("ascii").strip().splitlines()
    font = b"".join(ast.literal_eval("b" + line.strip()) for line in literals) + b"\0"
    if len(font) != FONTS[name][0] or font[1] != 0:
        raise ValueError("Unexpected WQY font: " + name)
    return font


def _raster(header, data):
    # U8g2 stores little-endian metric fields, followed by repeated pairs
    # (background length, foreground length) and a one-bit repeat flag.
    value = int.from_bytes(data, "little")
    metric_bits = sum(header[4:9])
    width = value & ((1 << header[4]) - 1)
    height = (value >> header[4]) & ((1 << header[5]) - 1)
    if metric_bits not in (23, 24) or width > 15 or height > 17:
        raise ValueError("Unexpected WQY metrics")
    metrics = (value & ((1 << metric_bits) - 1)).to_bytes(3, "little")
    value >>= metric_bits
    zeros, ones = header[2:4]
    count = pixels = 0
    while count < width * height:
        a = value & ((1 << zeros) - 1)
        value >>= zeros
        b = value & ((1 << ones) - 1)
        value >>= ones
        if a + b == 0:
            raise ValueError("Empty WQY run")
        while True:
            pixels |= ((1 << b) - 1) << (count + a)
            count += a + b
            repeat = value & 1
            value >>= 1
            if not repeat:
                break
    if count != width * height:
        raise ValueError("Invalid WQY raster size")
    return metrics, width, height, pixels


def _symbols(width, height, pixels):
    # Context: last two pixels in this row, four in each of the last
    # two rows, and the pixel three rows above. Outside the box is zero.
    prev = prev2 = prev3 = 0
    for _ in range(height):
        row = 0
        for x in range(width):
            context = (((row << 2) >> x) & 3) | (((prev << 4) >> x) & 60)
            context |= (((prev2 << 7) >> x) & 960) | (((prev3 << 10) >> x) & 1024)
            pixel = pixels & 1
            pixels >>= 1
            row |= pixel << x
            yield context, pixel
        prev3, prev2, prev = prev2, prev, row


def _encode(symbols, model):
    # Binary arithmetic coding with 16-bit normalized range. The firmware
    # reads the shortest in-range binary fraction and supplies trailing zeros.
    low, size, n = 0, 65536, 16
    for context, pixel in symbols:
        cut = size * model[context] >> 8
        if pixel:
            size = cut
        else:
            low += cut
            size -= cut
        while size < 32768:
            low <<= 1
            size <<= 1
            n += 1
    if not low:
        return b""
    high = low + size - 1
    shift = ((low - 1) ^ high).bit_length() - 1
    value = high >> shift
    bits = n - shift
    return (value << (-bits % 8)).to_bytes((bits + 7) // 8, "big")


def pack(font, expected, shared_keys=None):
    header = bytearray(font[:23 + int.from_bytes(font[21:23], "big")])
    header[1] = 0xfb
    start = len(header)
    pos = start + int.from_bytes(font[start:start + 2], "big")
    glyphs = {}
    zeros = [1] * 2048
    ones = [1] * 2048
    counts = zeros, ones
    last = 255
    while True:
        code = int.from_bytes(font[pos:pos + 2], "big")
        if code == 0:
            break
        length = font[pos + 2]
        if length < 6 or pos + length > len(font) or code <= last:
            raise ValueError("Invalid Unicode record")
        last = code
        metrics, *raster = _raster(font, font[pos + 3:pos + length])
        glyphs[code] = metrics, raster
        for context, pixel in _symbols(*raster):
            counts[pixel][context] += 1
        pos += length
    if len(glyphs) != expected or font[pos:pos + 2] != b"\0\0":
        raise ValueError("Wrong number of Unicode glyphs")
    model = bytes(max(1, min(255, (256 * b + (a + b) // 2) // (a + b)))
                  for a, b in zip(zeros, ones))
    frequent = Counter(metrics for metrics, _ in glyphs.values()).most_common(7)
    slots = {key: i for i, (key, _) in enumerate(frequent)}
    if len(slots) != 7:
        raise ValueError("Incomplete metric dictionary")
    # The prefix holds size before the trailing byte, seven 3-byte metrics, probability table
    # and 256 little-endian offsets. Page h spans offsets h-1 .. h.
    prefix = bytearray(3) + b"".join(slots) + model
    pages = [bytearray() for _ in range(256)]
    for code, (metrics, raster) in glyphs.items():
        slot = slots.get(metrics, 7)
        payload = (metrics if slot == 7 else b"") + _encode(_symbols(*raster), model)
        length = len(payload) + 2
        if length > 31:
            raise ValueError("Compact WQY record exceeds five-bit length")
        page = pages[code >> 8]
        if shared_keys is None:
            page.append(code & 255)
        else:
            shared_keys[code >> 8].append(code & 255)
        page.append((slot << 5) | length)
        page.extend(payload)
    if shared_keys is not None:
        # Zero discriminator (legacy first offset starts with 0x18).
        # Keep the 5-bit logical length including the omitted key. Each
        # subset has 92 nonempty pages and fits in 16-bit relative offsets.
        pages = [page for page in pages if page]
        prefix.append(0)
        offset = len(prefix) + 2 * (len(pages) + 1)
        prefix.extend(offset.to_bytes(2, "little"))
    else:
        offset = len(prefix) + 3 * len(pages)
    for page in pages:
        offset += len(page)
        prefix.extend(offset.to_bytes(2 if shared_keys is not None else 3, "little"))
    # A trailing byte keeps U8g2's aligned metric look-ahead in range.
    prefix[:3] = (len(header) + offset).to_bytes(3, "little")
    return bytes(header + prefix + b"".join(pages) + b"\0")


def _shared_index(keys):
    # Zero maps to an empty page. Nonempty pages are numbered from one.
    # Offset deltas distinguish sorted low-byte lists from 256-bit masks.
    directory = bytearray(256)
    pages = []
    for high, lows in enumerate(keys):
        if not lows:
            continue
        if len(lows) < 32:
            pages.append(lows)
        else:
            pages.append(sum(1 << low for low in lows).to_bytes(32, "little"))
        directory[high] = len(pages)
    offset = len(directory) + 2 * (len(pages) + 1)
    directory.extend(offset.to_bytes(2, "little"))
    for page in pages:
        offset += len(page)
        directory.extend(offset.to_bytes(2, "little"))
    if len(pages) != 92 or offset != 2872:
        raise ValueError("Unexpected WQY shared index layout")
    return bytes(directory + b"".join(pages))


def _generate(source, shared=False):
    lines = ["/* Generated from the adjoining pinned U8g2 WenQuanYi definitions. */"]
    arrays = {}
    reference = None
    for name, (_, count) in FONTS.items():
        keys = [bytearray() for _ in range(256)] if shared and name.endswith("gb2312a") else None
        arrays[name] = pack(_font(source, name), count, keys)
        if keys is not None:
            if reference is not None and reference != keys:
                raise ValueError("WQY subsets have different codepoints")
            reference = keys
    if shared:
        arrays["fb_wqy_keys"] = _shared_index(reference)
    for name, packed in arrays.items():
        lines.append(f'const uint8_t {name}[{len(packed)}] U8G2_FONT_SECTION("{name}") = {{')
        for i in range(0, len(packed), 32):
            lines.append("  " + ",".join(map(str, packed[i:i + 32])) + ",")
        lines.append("};")
    return ("\n".join(lines) + "\n").encode("ascii")


# Keep original definitions (and all notices) for inspection and deterministic
# regeneration. Only the three named definitions are excluded from compilation.
_INCLUDE = b'#include "fastbee_wqy_data.inc"\n'
_BEGIN = b"#if 0 /* FastBee: WQY source */\n"
_END = b"#endif /* FastBee: WQY source */\n"
_SHARED = b"#define FB_WQY_SHARED 1\n"


def _patch_fonts(source):
    for index, name in enumerate(FONTS):
        pos = source.index(b"const uint8_t " + name.encode() + b"[")
        end = source.index(b'";\n', pos) + 3
        source = (source[:pos] + (_INCLUDE if index == 0 else b"") + _BEGIN
                  + source[pos:end] + _END + source[end:])
    return source


def _decoder_changes():
    yield b"#define U8G2_FONT_DATA_STRUCT_SIZE 23\n", (
        b'#define U8G2_FONT_DATA_STRUCT_SIZE 23\n#include "fastbee_wqy_decode.inc"\n')
    yield b"font_info->bbx_mode = u8g2_font_get_byte(font, 1);", (
        b"font_info->bbx_mode = font[1] == FB_WQY_MARKER ? 0 : u8g2_font_get_byte(font, 1);")
    yield b"const uint8_t *font = font_arg;\n", (
        b"const uint8_t *font = font_arg;\n"
        b"  if (font[1] == FB_WQY_MARKER)\n"
        b"    return fb_wqy_u24(font + U8G2_FONT_DATA_STRUCT_SIZE + u8g2_font_get_word(font, 21)) + 1u;\n")
    yield b"decode->decode_ptr = glyph_data;", b"decode->decode_ptr = fb_wqy_metrics(u8g2, glyph_data);"
    yield b"const uint8_t *font = u8g2->font;\n", (
        b"const uint8_t *font = u8g2->font;\n"
        b"  if (encoding > 255 && font[1] == FB_WQY_MARKER)\n"
        b"    return fb_wqy_find(u8g2, encoding);\n")
    for scale in (b"", b"2x_"):
        signature = b"int8_t u8g2_font_" + scale + b"decode_glyph("
        yield signature, b""  # Scope the next insertion to this decoder.
        yield b"    /* decode glyph */\n", (
            b"    if (fb_wqy_packed(u8g2, glyph_data))\n"
            b"      fb_wqy_draw(u8g2, glyph_data, u8g2_font_" + scale + b"decode_len);\n"
            b"    else /* original RLE */\n")


def _decoder(source, reverse=False):
    start = 0
    for old, new in _decoder_changes():
        if not new:
            start = source.index(old)
            continue
        if reverse:
            old, new = new, old
        pos = source.index(old, start)
        source = source[:pos] + new + source[pos + len(old):]
    return source


def restore_original(clib: Path) -> tuple[bytes, bytes]:
    """Read and authenticate both vendor sources without touching the cache."""
    code, fonts = ((clib / name).read_bytes().replace(b"\r\n", b"\n") for name in ORIGINAL)
    code = code.removeprefix(_SHARED)
    fonts = fonts.removeprefix(_SHARED)
    if b'#include "fastbee_wqy_decode.inc"' in code:
        code = _decoder(code, reverse=True)
    if _INCLUDE in fonts:
        fonts = fonts.replace(_INCLUDE, b"").replace(_BEGIN, b"").replace(_END, b"")
    if [_sha(code), _sha(fonts)] != list(ORIGINAL.values()):
        raise ValueError("Unexpected U8g2 2.36.18 WQY sources")
    return code, fonts


def _replace(path, data):
    fd, name = tempfile.mkstemp(dir=path.parent)
    temp = Path(name)
    try:
        with os.fdopen(fd, "wb") as stream:
            stream.write(data)
        os.replace(temp, path)
    finally:
        temp.unlink(missing_ok=True)


def apply(clib: Path, *, shared=False) -> bool:
    """Install the matched decoder and arrays together before PIO freezes libdeps."""
    clib = Path(clib)
    data = clib / "fastbee_wqy_data.inc"
    decoder = clib / "fastbee_wqy_decode.inc"
    for path in (data, decoder, clib / "u8g2_font.c", clib / "u8g2_fonts.c"):
        if path.is_symlink() or path.resolve().parent != clib.resolve():
            raise ValueError("Unexpected linked U8g2 file")
    code, fonts = restore_original(clib)
    patch = DECODER.read_bytes().replace(b"\r\n", b"\n")
    if not shared:
        # Preserve the existing generated F8 decoder byte for byte.
        while b"#ifdef FB_WQY_SHARED\n" in patch:
            start = patch.index(b"#ifdef FB_WQY_SHARED\n")
            end = patch.index(b"#endif\n", start) + len(b"#endif\n")
            patch = patch[:start] + patch[end:]
    digest = SHARED_SHA256 if shared else DATA_SHA256
    arrays = data.read_bytes() if data.is_file() else b""
    if _sha(arrays) != digest:
        arrays = _generate(fonts, shared)
    if _sha(arrays) != digest:
        raise ValueError("Unexpected generated WQY arrays")
    # Invalidate cached objects even in builders that miss include changes.
    prefix = _SHARED if shared else b""
    outputs = {data: arrays, decoder: patch, clib / "u8g2_font.c": prefix + _decoder(code),
               clib / "u8g2_fonts.c": prefix + _patch_fonts(fonts)}
    original = {}
    for path, payload in outputs.items():
        previous = path.read_bytes() if path.exists() else None
        if previous != payload:
            original[path] = previous
    written = []
    try:
        for path in original:
            _replace(path, outputs[path])
            written.append(path)
            if path.read_bytes() != outputs[path]:
                raise OSError(f"Cannot verify {path.name}")
    except Exception:
        for path in reversed(written):
            if original[path] is None:
                path.unlink()
            else:
                _replace(path, original[path])
        raise
    return bool(written)
