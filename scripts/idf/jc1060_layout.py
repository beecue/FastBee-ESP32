"""Offline audit of the JC P4 factory layout. Never selects a write target."""
import argparse
import hashlib
import json
from pathlib import Path
import struct

from compare_images import decode_partitions, image_header
from p4_firmware import OFFSETS as C5_OFFSETS, PARTITIONS as C5_LAYOUT

CAPACITY = 16 << 20
TABLE = 0x10000
EXPECTED = {
    "nvs": (1, 2, 0x11000, 0x6000), "phy_init": (1, 1, 0x17000, 0x1000),
    "factory": (0, 0, 0x20000, 0x700000), "storage": (1, 130, 0x720000, 0x800000),
}


def intersections(parts, proposals):
    conflicts = []
    for label, candidate in proposals.items():
        address, size = candidate["offset"], candidate["size"]
        if address < 0 or size <= 0 or address + size > CAPACITY:
            raise ValueError("Range outside flash")
        # Protect erase sectors, even for a partial write to a sector.
        first, last = address & ~4095, (address + size + 4095) & ~4095
        for name, part in parts.items():
            start = max(first, part["offset"])
            end = min(last, part["offset"] + part["size"])
            if start < end:
                conflicts.append(dict(candidate=label, protected=name, start=hex(start),
                                      endExclusive=hex(end), bytes=end-start))
    return conflicts


def partition_map(data):
    if len(data) not in (0xF20000, CAPACITY):
        raise ValueError("Expected the JC factory distribution or a complete 16 MiB read")
    if data[0x8000:0x8002] == b"\xaaP":
        try:
            decode_partitions(data[0x8000:0x8c00], CAPACITY)
        except ValueError:
            pass  # Bytes in the bootloader are not necessarily a second table.
        else:
            raise ValueError("Ambiguous second partition table")
    parts = decode_partitions(data[TABLE:TABLE+0xc00], CAPACITY)
    if {k: (p["type"], p["subtype"], p["offset"], p["size"]) for k, p in parts.items()} != EXPECTED:
        raise ValueError("Unexpected JC partition layout")
    return parts


def inspect_image(data, offset, end):
    if not 1 <= data[offset+1] <= 16:
        raise ValueError("Unexpected segment count")
    pos = offset + 24
    for _ in range(data[offset+1]):
        if pos + 8 > end:
            raise ValueError("Segment exceeds image area")
        pos += 8 + struct.unpack_from("<I", data, pos+4)[0]
    pos = (pos | 15) + 33
    if pos > end:
        raise ValueError("Image exceeds protected partition")
    blob = data[offset:pos]
    header = image_header(blob, "esp32p4", 16)
    return dict(offset=hex(offset), bytes=len(blob), sha256=hashlib.sha256(blob).hexdigest(), **header)


def boot_intersection(boot):
    start = int(boot["offset"], 0)
    table = C5_OFFSETS["partitions.bin"]
    return intersections({"bootloader": dict(offset=start, size=boot["bytes"])},
                         {"partitions.bin": dict(offset=table, size=4096)})


def rehearse(first, second):
    """Reconstruct in memory only. Include all gaps, including the last 896 KiB."""
    if len(first) != CAPACITY or len(second) != CAPACITY:
        raise ValueError("Recovery requires two complete images")
    restored = bytearray(CAPACITY)
    for off in range(0, CAPACITY, 4096):
        sector = first[off:off+4096]
        if sector != second[off:off+4096]:
            raise ValueError(f"Recovery sector mismatch at {off:#x}")
        restored[off:off+4096] = sector
    if restored != second:
        raise ValueError("Offline reconstruction failed")
    return dict(mode="memory-only", sectors=CAPACITY // 4096,
                sha256=hashlib.sha256(restored).hexdigest(), physicalRestore=False)


def audit(data, second=None):
    if second is not None and (len(data) != CAPACITY or data != second):
        raise ValueError("Two identical full reads required")
    parts = partition_map(data)
    boot = inspect_image(data, 0x2000, TABLE)
    app = inspect_image(data, 0x20000, 0x720000)
    protected = {"bootAndTable": dict(offset=0, size=TABLE+4096), **parts}
    return dict(bytes=len(data), sha256=hashlib.sha256(data).hexdigest(), doubleRead=second is not None,
                table=hex(TABLE), partitions=parts, boot=boot, app=app,
                c5Conflicts=intersections(protected, C5_LAYOUT), c5TableConflicts=boot_intersection(boot),
                recovery=rehearse(data, second) if second is not None else None,
                writeAllowed=False, restoreTested=False, activeSlotObserved=False)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    parser.add_argument("--second", type=Path)
    args = parser.parse_args()
    if args.second and args.image.samefile(args.second):
        parser.error("Second path must be an independent read")
    print(json.dumps(audit(args.image.read_bytes(), args.second.read_bytes() if args.second else None), indent=2))
