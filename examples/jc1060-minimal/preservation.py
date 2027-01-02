"""Read-only checks and in-memory rehearsal. No device or image-output API."""
from hashlib import sha256
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts/idf"))
import jc1060_layout as jc
from compare_images import image_header

SECTOR = 4096
START, SLOT_SIZE = jc.EXPECTED["factory"][2:]
END = START + SLOT_SIZE


def require(ok, message):
    if not ok:
        raise ValueError(message)


def check_identity(record):
    for field, value in dict(port="COM12", chip="ESP32-P4", revision=302, capacity=jc.CAPACITY,
                             jedec="0x184068").items():
        require(record[field] == value, "Wrong acquisition " + field)
    for field in ("written", "erased", "secureBoot", "secureDownload", "encrypted"):
        require(record[field] is False, "Unverified protection state " + field)
    for field in ("success", "sameParentAndInterface", "macMatchesParent", "identityBeforeReset",
                  "samePnpBeforeReset", "sameHandle", "tableVerified", "read1DeviceDigestOK",
                  "read2DeviceDigestOK", "byteEqual", "resetBack", "factoryConfirmed"):
        require(record[field] is True, "Missing acquisition evidence " + field)
    for field in ("loadedFactory", "chip302", "psram32", "memoryTest", "appInit", "p4"):
        require(record["boot"][field] is True, "Missing factory boot evidence " + field)
    require(record["boot"]["panic"] is False and record["boot"]["waiting"] is False,
            "Unexpected factory boot")


def check_table(data, generated):
    parts = jc.partition_map(data)
    require(len(generated) in (0xc00, SECTOR) and
            generated.ljust(SECTOR, b"\xff") == data[jc.TABLE:jc.TABLE + SECTOR],
            "Generated table does not match the whole installed sector")
    return parts


def bounds(address, length):
    require(address == START and 0 < length <= SLOT_SIZE, "Only the JC factory start is valid")
    end = address + length
    erase_end = (end + SECTOR - 1) & ~(SECTOR - 1)
    require(erase_end <= END, "Erase crosses storage")
    return end, erase_end


def image_info(app, elf_sha, stage="T03"):
    bounds(START, len(app))
    require(len(elf_sha) == 64, "Missing ELF hash")
    info = image_header(app, "esp32p4", 16, elf_sha)
    require(info["chipRevision"] == dict(legacyMin=0, minFull=301, maxFull=399)
            and info["frequencyMHz"] == "80" and info["mode"] == "dio",
            "Unexpected chip revision or flash settings")
    require(stage in ("T03", "T04", "T05", "T06", "T07", "T08"), "Unsupported JC stage")
    require(app[48:80].split(b"\0", 1)[0] == (stage + "-r302").encode()
            and app[80:112].split(b"\0", 1)[0] == ("fastbee-jc-" + stage.lower()).encode()
            and app[36:40] == bytes(4) and app[212] == 16, "Unexpected app descriptor")
    return info


def restore_and_compare(candidate, first, second, erase_end):
    require(candidate[:START] == first[:START] and candidate[erase_end:] == first[erase_end:],
            "Change outside proposed erase sectors")
    candidate[START:erase_end] = second[START:erase_end]
    require(candidate == first, "Rollback differs from original full read")
    return sha256(candidate).hexdigest()


def rehearse(first, second, generated, app, elf_sha, stage="T03"):
    original = jc.audit(first, second)
    parts = check_table(first, generated)
    header = image_info(app, elf_sha, stage)
    for role in ("boot", "app"):
        require(all(original[role][key] == header[key] for key in ("mode", "frequencyMHz", "chipRevision")),
                "Incompatible vendor " + role)
    factory_efuse = struct.unpack_from("<HH", first, START + 208)
    require(first[START + 32:START + 36] == app[32:36] and first[START + 212] == app[212],
            "Different factory app descriptor format or MMU page size")
    end, erase_end = bounds(START, len(app))
    affected = (erase_end - START) // SECTOR
    proposal = dict(appOnly=dict(offset=START, size=len(app)))
    protected = {name: part for name, part in parts.items() if name != "factory"}
    protected["beforeFactory"] = dict(offset=0, size=START)
    protected["afterFactory"] = dict(offset=END, size=jc.CAPACITY - END)
    require(not jc.intersections(protected, proposal), "Overlap with protected area")

    candidate = bytearray(first)
    candidate[START:erase_end] = b"\xff" * (erase_end - START)
    candidate[START:end] = app
    inspected = jc.inspect_image(candidate, START, END)
    require(inspected["sha256"] == sha256(app).hexdigest() and inspected["bytes"] == len(app),
            "App readback mismatch")
    regions = dict(bootAndTable=(0, 0x11000), nvs=(0x11000, 0x17000), phy_init=(0x17000, 0x18000),
                   gap=(0x18000, START), unusedFactory=(erase_end, END), storage=(END, 0xf20000),
                   tail=(0xf20000, jc.CAPACITY))
    checked = {}
    for label, (lo, hi) in regions.items():
        require(candidate[lo:hi] == first[lo:hi], "Changed " + label)
        checked[label] = dict(start=hex(lo), endExclusive=hex(hi), bytesCompared=hi-lo, unchanged=True)
    changed = sum(candidate[p:p+SECTOR] != first[p:p+SECTOR] for p in range(0, jc.CAPACITY, SECTOR))
    restored = restore_and_compare(candidate, first, second, erase_end)

    # Rehearse loss of power during erase, an incomplete page program and loss after erase.
    interrupted = {}
    for label, erased, programmed in (("midErase", (affected+1)//2 * SECTOR, 0),
                                       ("allErased", erase_end-START, 0),
                                       ("partialApp", erase_end-START, len(app)//2 + 1)):
        candidate[START:START+erased] = b"\xff" * erased
        candidate[START:START+programmed] = app[:programmed]
        interrupted[label] = restore_and_compare(candidate, first, second, erase_end) == restored
    return dict(mode="memory-only", factoryRevision=302, firmware=inspected,
                factoryEfuseHeader=list(factory_efuse), appEfuseHeader=header["efuseBlockRevision"],
                physicalEfuseBlock="NOT_RUN", tableSectorMatches=True,
                factoryStart=hex(START), slotEndExclusive=hex(END), payloadEndExclusive=hex(end),
                eraseEndExclusive=hex(erase_end), eraseSectors=affected, changedSectors=changed,
                erasePaddingBytes=erase_end-end, protected=checked, rollbackSha256=restored,
                comparedBytes=jc.CAPACITY, interruptedRollback=interrupted, writeAllowed=False,
                written=False, physicalRestore=False, hardware="NOT_RUN")
