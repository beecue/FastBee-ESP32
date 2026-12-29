"""In-memory JC V3 migration rehearsal. No port, files, writes or flash authorization."""
import hashlib
import struct
from compare_images import decode_partitions
from jc1060_layout import CAPACITY, EXPECTED as FACTORY, TABLE, partition_map

SECTOR = 0x1000
APP = FACTORY["factory"][2]
END = APP + FACTORY["factory"][3]
# Do not expose the original NVS, PHY, storage, gaps or flash tail in the
# proposed table. No OTA slot. All three entries fit inside the old app.
PLAN = {
    "factory": (0, 0, APP, 0x580000),
    "nvs": (1, 2, 0x5A0000, 0x10000),
    "spiffs": (1, 130, 0x5B0000, 0x170000),
}


def decode(block):
    parts = decode_partitions(block, CAPACITY)
    return {name: tuple(p[k] for k in ("type", "subtype", "offset", "size"))
            for name, p in parts.items()}


def table(parts):
    rows = b"".join(struct.pack("<HBBII16sI", 0x50AA, t, st, at, size, name.encode("ascii"), 0)
                    for name, (t, st, at, size) in parts.items())
    digest = hashlib.md5(rows, usedforsecurity=False).digest()
    blob = (rows + b"\xeb\xeb" + b"\xff" * 14 + digest).ljust(0xC00, b"\xff")
    if decode(blob) != parts:
        raise ValueError("invalid table round trip")
    return blob


def fit(app_bytes, fs_bytes, reserve_bytes=0):
    # An ELF's PT_LOAD total is not the length of an IDF application image.
    for n in (app_bytes, fs_bytes, reserve_bytes):
        if type(n) is not int or n < 0:
            raise ValueError("invalid length")
    if not app_bytes or not fs_bytes:
        raise ValueError("missing image")
    rounded = (app_bytes + SECTOR - 1) // SECTOR * SECTOR
    if rounded > PLAN["factory"][3] or fs_bytes + reserve_bytes > PLAN["spiffs"][3]:
        raise ValueError("insufficient independent space")
    return {"appSectorSlack": PLAN["factory"][3] - rounded,
            "fsSlack": PLAN["spiffs"][3] - fs_bytes - reserve_bytes}


def rehearse(first, second):
    if first is second or len(first) != CAPACITY or first != second:
        raise ValueError("need two matching 16 MiB inputs")
    partition_map(first)  # Also rejects an independently valid table at 0x8000.
    proposed = table(PLAN)
    limit = APP
    for _, _, start, size in decode(proposed).values():
        if start != limit or start + size > END:
            raise ValueError("outside former application")
        limit += size
    if limit != END:
        raise ValueError("incomplete layout")
    scratch = bytearray(first)
    changed = []
    checked = 0

    def replace(at, block):
        if len(block) != SECTOR or at % SECTOR or not (at == TABLE or APP <= at < END):
            raise ValueError("protected sector")
        scratch[at:at + SECTOR] = block
        changed.append(at)

    def check_protected():
        for lo, hi in ((0, TABLE), (TABLE + SECTOR, APP), (END, CAPACITY)):
            if scratch[lo:hi] != first[lo:hi]:
                raise ValueError("protected data changed")

    # Erasure, partially populated data, absent table and complete proposed
    # table are distinct simulated failures. No boot or flash operation.
    for checkpoint in ("first-sector", "mid-app", "nvs", "data", "table-erased", "new-table"):
        for address in range(APP, END, SECTOR):
            replace(address, b"\xA5" * SECTOR)
            if (checkpoint, address) in (("first-sector", APP), ("mid-app", 0x300000),
                                         ("nvs", PLAN["nvs"][2]), ("data", PLAN["spiffs"][2])):
                break
        if checkpoint in ("table-erased", "new-table"):
            replace(TABLE, (proposed if checkpoint == "new-table" else b"").ljust(SECTOR, b"\xff"))
        check_protected()
        for address in reversed(changed):
            scratch[address:address + SECTOR] = second[address:address + SECTOR]
        if scratch != first:
            raise ValueError("rollback mismatch")
        changed.clear()
        checked += 1
    return dict(tableOffset=TABLE, proposed=PLAN, recoveryCases=checked,
                tableDigest=hashlib.sha256(proposed).hexdigest(), protectedBytes=CAPACITY - SECTOR - (END - APP),
                ota=False, physicalRestore=False, powerLossSafe=False, writeAllowed=False)
