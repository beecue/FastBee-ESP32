"""JC V3.8 application-only slot. Never emit a bootloader or physical partition table."""
import hashlib
import shutil
import struct

import jc1060_fit as fit
from compare_images import image_header

PARTITION_SHA = "6b6ef93d601c0b845cf58e699d64643bfa313fd85ded00a79c699cddd8fd514c"
MISC_SHA = "398491ccb76c01d6632b3cc15d6474827c4115335f52763a6c6f3f631ee8b240"
OEM_SHA = "6eaa677a1ef4fe4d62c652b9f376a983e03b3b1e8161a19252899be305b91642"
PARTS = {k: dict(zip(("type", "subtype", "offset", "size"), v)) for k, v in fit.PLAN.items()}


def digest(data):
    return hashlib.sha256(data).hexdigest()


def maps():
    limit = fit.APP
    for _, _, start, size in fit.PLAN.values():
        if start != limit or size <= 0 or size % fit.SECTOR:
            raise ValueError("Invalid private partition boundary")
        limit += size
    oem, private = (fit.table(plan).ljust(fit.SECTOR, b"\xff") for plan in (fit.FACTORY, fit.PLAN))
    if limit != fit.END or digest(oem) != OEM_SHA or fit.TABLE != 0x10000:
        raise ValueError("Unsupported factory slot")
    return oem, private


def stage(work, idf):
    """Replace only the project-local *application* component. The ROM boot path is unchanged."""
    target = work / "components/esp_partition"
    shutil.copytree(idf / "components/esp_partition", target)
    path = target / "partition.c"
    if digest(path.read_bytes()) != PARTITION_SHA:
        raise ValueError("Review IDF partition component")
    text = path.read_text(encoding="utf8")
    marker = "    p_start += partition_pad;\n"
    if text.count(marker) != 1:
        raise ValueError("Invalid partition load path")
    # No writable alias for OEM NVS, PHY, storage, bootloader or partition table.
    # Compare the entire physical sector before even the first NVS lookup.
    declarations = ""
    for name, data in zip(("jc_oem", "jc_app"), maps()):
        rows = [",".join(f"0x{b:02x}" for b in data[i:i + 16]) for i in range(0, len(data), 16)]
        declarations += "    static const uint8_t " + name + "[] __attribute__((aligned(4))) = {\n"
        declarations += ",\n".join(rows) + "\n    };\n"
    gate = """    _Static_assert(ESP_PARTITION_TABLE_OFFSET == 0x10000, "wrong OEM offset");
    if (mapped_size != sizeof(jc_oem) || memcmp(p_start, jc_oem, sizeof(jc_oem)) != 0) {
        spi_flash_munmap(handle);
        return ESP_ERR_INVALID_STATE;
    }
    p_start = jc_app;
"""
    path.write_text(text.replace(marker, marker + declarations + gate), encoding="utf8")
    misc = work / "components/framework-arduinoespressif32/cores/esp32/esp32-hal-misc.c"
    if digest(misc.read_bytes()) != MISC_SHA:
        raise ValueError("Review Arduino NVS startup")
    text = misc.read_text(encoding="utf8")
    start = text.index("  if (err == ESP_ERR_NVS_NO_FREE_PAGES")
    end = text.index("#if (defined(CONFIG_BLUEDROID", start)
    misc.write_text(text[:start] + """  if (err != ESP_OK) {
    log_e("JC private NVS unavailable");
    for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
  }
""" + text[end:], encoding="utf8")
    return {p.relative_to(work).as_posix(): digest(p.read_bytes()) for p in (path, misc)}


def boot_layout(app):
    """Check the linker output against the actual V3.8 loader, independent of sdkconfig."""
    if len(app) < 24 or app[0] != 0xe9 or not 1 <= app[1] <= 16:
        raise ValueError("Invalid application header")
    entry, = struct.unpack_from("<I", app, 4)
    floor = 0x4ff40000
    # Lowest address used by the retained OEM loader, from its own image.
    ceiling = 0x4ffab2c0
    pos = 24
    mapped, loaded = [], []
    for _ in range(app[1]):
        if pos + 8 > len(app):
            raise ValueError("Incomplete segment header")
        addr, size = struct.unpack_from("<II", app, pos)
        pos += 8
        end = addr + size
        if not size or pos + size > len(app):
            raise ValueError("Incomplete segment")
        if floor <= addr < end <= ceiling:
            loaded.append((addr, end, pos))
        elif 0x48000000 <= addr < end <= 0x4a000000:
            if (fit.APP + pos - addr) % 0x10000:
                raise ValueError("Unaligned V3.8 XIP page")
            mapped.append((addr, end))
        elif not (0x30100000 <= addr < end <= 0x30102000 or
                  0x50108000 <= addr < end <= 0x50110000 or
                  (addr == 0 and not any(app[pos:pos + size]))):
            raise ValueError("Segment outside V3.8 memory map")
        pos += size
    if len(mapped) != 2 or min(mapped)[0] != 0x48000020 or min(mapped)[1] > max(mapped)[0]:
        raise ValueError("Expected nonoverlapping V3.8 PSRAM text and rodata")
    if not loaded or loaded[0][0] != floor or entry % 2 or not floor <= entry <= loaded[0][1] - 2:
        raise ValueError("Entry must start in the first V3.8 IRAM segment")
    if any(a[1] > b[0] for a, b in zip(loaded, loaded[1:])):
        raise ValueError("Overlapping V3.8 SRAM segments")
    at = loaded[0][2] + entry - floor
    if app[at:at + 2] in (b"\0\0", b"\xff\xff"):
        raise ValueError("Empty application entry")
    return dict(entry=entry, iramStart=floor, iramEnd=loaded[-1][1], xipStart=min(mapped)[0])


def pack(app, filesystem, elf_hash):
    if len(filesystem) != fit.PLAN["spiffs"][3] or len(elf_hash) != 64:
        raise ValueError("Missing full filesystem or ELF identity")
    fits = fit.fit(len(app), len(filesystem))
    oem, private = maps()
    header = image_header(app, "esp32p4", 16, elf_hash)
    rev = header["chipRevision"]
    if (header["mode"] != "dio" or header["frequencyMHz"] != "80" or
            rev["minFull"] != 301 or not 302 <= rev["maxFull"] <= 399):
        raise ValueError("Incompatible application")
    slot = app.ljust(fit.PLAN["spiffs"][2] - fit.APP, b"\xff") + filesystem
    if len(slot) != fit.END - fit.APP:
        raise ValueError("Slot overflow")
    return slot, dict(offset=fit.APP, end=fit.END, slotSha=digest(slot), elfSha=elf_hash,
                      image=header, bootLayout=boot_layout(app), bytes=len(app), appSha=digest(app),
                      fsSha=digest(filesystem),
                      physicalTableSha=digest(oem), applicationMapSha=digest(private), layout=PARTS,
                      **fits)


def rehearse(first, second, slot):
    """Check the original and reverse overlay without ever touching a port or emitting flash data."""
    if first is second or first != second or len(first) != fit.CAPACITY or len(slot) != fit.END - fit.APP:
        raise ValueError("Need independent matching reads and one complete slot")
    fit.partition_map(first)
    if first[fit.TABLE:fit.TABLE + fit.SECTOR] != maps()[0]:
        raise ValueError("Unexpected physical table sector")
    old = first[fit.APP:fit.END]
    scratch = bytearray(first)
    # Hold the image header erased until the tail is complete and verified.
    for end in (fit.SECTOR, 0x100000, fit.PLAN["nvs"][2] - fit.APP,
                fit.PLAN["spiffs"][2] - fit.APP, len(slot), len(slot) + 1):
        scratch[fit.APP:fit.APP + fit.SECTOR] = b"\xff" * fit.SECTOR
        stop = min(end, len(slot))
        scratch[fit.APP + fit.SECTOR:fit.APP + stop] = slot[fit.SECTOR:stop]
        if end > len(slot):
            scratch[fit.APP:fit.APP + fit.SECTOR] = slot[:fit.SECTOR]
            if scratch[fit.APP:fit.END] != slot:
                raise ValueError("Slot mismatch")
        if scratch[:fit.APP] != first[:fit.APP] or scratch[fit.END:] != first[fit.END:]:
            raise ValueError("Protected data changed")
        scratch[fit.APP + fit.SECTOR:fit.END] = old[fit.SECTOR:]
        scratch[fit.APP:fit.APP + fit.SECTOR] = old[:fit.SECTOR]
        if scratch != first:
            raise ValueError("Rollback failed")
    return dict(cases=6, physicalTableChanged=False, outsideSlotChanged=False)
