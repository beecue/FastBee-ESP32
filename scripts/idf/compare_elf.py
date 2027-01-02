"""Inspect final ELF sections, GNU ld contributors and atomic dispatch paths."""

import hashlib
import json
import re
import subprocess
from collections import defaultdict


IPC_SOURCE_SHA = "1429b6843566356758c9e4c80ecfcdc4c01c1bf3ad20dc4bfe534d41ece7414f"
IPC_CREATOR = "fastbeeCreateIpcTask"


def verify_ipc_creation(commands, inputs, link_map, elf_symbols):
    """The SDK source, sole renamed call, final functions and map must agree."""
    public = "xTaskCreatePinnedToCore"
    participants = {"TaskStackSnapshot.cpp", "TaskStackIpcOwners.cpp", "TaskStackSnapshotRoute.cpp"}
    creators = []
    for unit in commands:
        path = unit["file"].replace("\\", "/")
        command = unit["command"]
        name = path.rsplit("/", 1)[-1]
        if path.endswith("/components/esp_system/esp_ipc.c"):
            if (inputs.get(path) != IPC_SOURCE_SHA or command.count(public) != 1
                    or command.count(IPC_CREATOR) != 1
                    or f"-D{public}={IPC_CREATOR}" not in command.split()):
                raise ValueError("Unverified IPC constructor compilation")
            creators.append(path)
        elif public in command or IPC_CREATOR in command:
            raise ValueError(f"Unexpected IPC redirect in {name}")
        if name in participants:
            if command.count("FB_IDF_IPC_CREATION") != 1 or "-DFB_IDF_IPC_CREATION=1" not in command.split():
                raise ValueError(f"Missing IPC capture definition in {name}")
            participants.remove(name)
    if len(creators) != 1 or participants:
        raise ValueError("Missing or duplicate IPC compilation unit")

    functions = {}
    for symbol in elf_symbols:
        name = symbol.name
        if "captureCurrentIpcIdentity" in name or "ipcContexts" in name:
            raise ValueError("Unexpected active IPC owner diagnostic in hybrid dual-core build")
        if name in {IPC_CREATOR, public, "esp_ipc_init"}:
            if (name in functions or symbol["st_info"]["type"] != "STT_FUNC" or not symbol["st_size"]
                    or not symbol["st_value"] or symbol["st_shndx"] == "SHN_UNDEF"):
                raise ValueError(f"Invalid IPC function in ELF: {name}")
            functions[name] = symbol["st_value"]
    if len(set(functions.values())) != 3:
        raise ValueError("Missing or aliased IPC function in ELF")

    # GNU ld --cref lists a definition followed by its references. LTO also
    # records the original project translation unit as a plugin symbol.
    table = link_map.split("Cross Reference Table", 1)[-1]

    def references(symbol):
        matches = re.findall(rf"^{symbol}[ \t]+(.+(?:\n[ \t]+.+)*)", table, re.M)
        if len(matches) != 1:
            raise ValueError(f"Missing IPC linker evidence for {symbol}")
        return [item.strip() for item in matches[0].splitlines()]

    origin = "esp-idf/esp_system/libesp_system.a(esp_ipc.c.obj)"
    wrapper = "TaskStackSnapshot.cpp.obj (symbol from plugin)"
    bound, original = references(IPC_CREATOR), references(public)
    if (sorted(bound[1:]) != sorted([origin, wrapper]) or origin in original or wrapper not in original
            or original[0] != "esp-idf/freertos/libfreertos.a(tasks.c.obj)"):
        raise ValueError("IPC creation is not isolated to the SDK constructor")
    return dict(sourceSHA256=IPC_SOURCE_SHA, functions=functions, constructor=origin, forwarder=wrapper)


def verify_atomic_calls(chip, symbols, disassembly):
    """Check linked dispatchers, not just the SDK build flags or opcode counts."""
    if not symbols or chip not in {"esp32", "esp32s3", "esp32c3", "esp32c6"}:
        raise ValueError("Missing atomic symbols or unknown chip")
    # Restrict instructions by symbol address/size. Objdump can emit local
    # labels in the middle of a function and annotations after the target.
    instructions = []
    for line in disassembly.splitlines():
        match = re.match(r"^\s*([0-9a-f]+):\s+[0-9a-f]+\s+(\S+)(?:\s+(.*))?$", line)
        if match:
            instructions.append((int(match[1], 16), match[2], match[3] or ""))
    destinations = {addr: name for name, (addr, _) in symbols.items()}
    if len(destinations) != len(symbols):
        raise ValueError("Ambiguous atomic function address")
    edges = {}
    hardware = {}
    for name, (addr, size) in symbols.items():
        body = [(pc, op, args) for pc, op, args in instructions if addr <= pc < addr + size]
        if not body:
            raise ValueError(f"Missing disassembly for {name}")
        hardware[name] = [hex(pc) for pc, op, _ in body if op == "s32c1i"]
        edges[name] = set()
        for pc, op, args in body:
            if op not in {"call0", "call4", "call8", "call12", "j", "jal", "jalr", "c.j", "c.jal"}:
                continue
            target = re.search(r"(?:^|,|\s)(?:0x)?([0-9a-f]+)(?:\s|$)", args)
            if target:
                address = int(target[1], 16)
                destination = destinations.get(address)
                if destination and (name != destination or op not in {"j", "c.j"}):
                    edges[name].add(destination)
                elif not destination and any(base < address < base + length and other != name
                                             for other, (base, length) in symbols.items()):
                    # Do not silently miss a back edge to dispatcher+offset.
                    raise ValueError(f"Non-entry atomic target from {name} at {pc:#x}")

    # An atomic helper calling back into the public dispatcher can recurse
    # forever. Also reject longer direct cycles among linked atomics.
    def visit(name, chain):
        if name in chain:
            raise ValueError("atomic cycle: " + " -> ".join((*chain, name)))
        for other in sorted(edges[name]):
            visit(other, (*chain, name))

    for symbol in symbols:
        visit(symbol, ())
    prefix = "__atomic_s32c1i_"
    helpers = {key[len(prefix):] for key in symbols if key.startswith(prefix)}
    if chip in {"esp32", "esp32s3"}:
        if not {"exchange_4", "compare_exchange_4", "fetch_add_4"} <= helpers:
            raise ValueError("Missing Xtensa atomic helpers")
        for operation in sorted(helpers):
            helper = prefix + operation
            dispatcher = "__atomic_" + operation
            if helper not in edges.get(dispatcher, ()) or not hardware[helper]:
                raise ValueError(f"Unverified hardware dispatch for {operation}")
    elif helpers:
        raise ValueError("Xtensa atomic helper in RISC-V firmware")
    return {"s32c1i": {k: v for k, v in hardware.items() if v},
            "directCalls": {k: sorted(v) for k, v in edges.items()}, "directCycles": 0}


def discarded_fetch_and(env, symbols, link_map):
    """The 4 MiB S3 profile can link without any 32-bit fetch-and users."""
    if env != "esp32s3-F4R0":
        return False
    objects = {"__atomic_fetch_and_4": "stdatomic.c.obj",
               "__atomic_s32c1i_fetch_and_4": "stdatomic_s32c1i.c.obj"}
    if any(name.startswith(tuple(objects)) for name in symbols):
        return False
    _, start, rest = link_map.partition("Discarded input sections\n")
    discarded, end, _ = rest.partition("Memory Configuration\n")
    if not start or not end:
        return False
    for name, obj in objects.items():
        section = rf"^ \.text\.{name}\n[ \t]+0x0+[ \t]+0x[1-9a-fA-F][0-9a-fA-F]*[ \t]+"
        owner = rf"[^\n]*/libnewlib\.a\({re.escape(obj)}\)$"
        if len(re.findall(section + owner, discarded, re.M)) != 1:
            return False
    return True


def atomic_report(elf, path, chip, tool, env=None, link_map=""):
    symbols = {}
    atomic_names = set()
    required = {"app_main", "__wrap_dns_clear_cache"}
    for sym in elf.get_section_by_name(".symtab").iter_symbols():
        if sym.name.startswith("__atomic_"):
            atomic_names.add(sym.name)
        if sym["st_shndx"] == "SHN_UNDEF":
            continue
        if "7FastBee2A0" in sym.name:
            raise ValueError("Unexpected measurement code in candidate")
        if sym.name in required:
            required.remove(sym.name)
        elif sym.name == "app_main":
            raise ValueError("Multiple app_main symbols")
        if sym.name.startswith("__atomic_") and sym["st_info"]["type"] == "STT_FUNC":
            if sym.name in symbols:
                raise ValueError(f"Ambiguous atomic function {sym.name}")
            symbols[sym.name] = (sym["st_value"], sym["st_size"])
    if required or not symbols:
        raise ValueError(f"Missing required application symbols: {sorted(required)} or atomics")
    discarded = chip == "esp32s3" and discarded_fetch_and(env, atomic_names, link_map)
    if chip in {"esp32", "esp32s3"}:
        operations = {"exchange_1", "compare_exchange_1", "fetch_and_1", "fetch_or_1",
                      "fetch_add_2", "exchange_4", "compare_exchange_4", "fetch_add_4",
                      "fetch_sub_4", "fetch_or_4"}
        if chip == "esp32s3" and not discarded:
            operations.add("fetch_and_4")
        missing = {"__atomic_s32c1i_" + name for name in operations} - symbols.keys()
        if missing:
            raise ValueError(f"Missing baseline Xtensa helpers: {sorted(missing)}")
    start = min(addr for addr, _ in symbols.values())
    end = max(addr + size for addr, size in symbols.values())
    cmd = [str(tool), "-d", f"--start-address={start}", f"--stop-address={end}", str(path)]
    result = subprocess.run(cmd, check=True, capture_output=True, timeout=90)
    report = verify_atomic_calls(chip, symbols, result.stdout.decode("ascii", "replace"))
    if discarded:
        report["discardedNewlibPair"] = "fetch_and_4"
    report.update(command=cmd, exitCode=result.returncode, objdumpSHA256=hashlib.sha256(tool.read_bytes()).hexdigest(),
                  disassembly=result.stdout.decode("ascii", "replace"))
    return report


def memory_layout(elf, link_map, chip):
    regions = link_map.split("Memory Configuration\n", 1)[1].split("Linker script and memory map", 1)[0]
    segments = {name: (int(address, 16), int(size, 16)) for name, address, size in
                re.findall(r"^(\w+)\s+(0x\w+)\s+(0x\w+)", regions, re.M)}
    dram, dsize = segments.get("dram0_0_seg", segments.get("sram_seg"))
    iram, isize = segments.get("iram0_0_seg", segments.get("sram_seg"))
    sections = {s.name: (s["sh_addr"], s["sh_size"]) for s in elf.iter_sections()
                if s["sh_flags"] & 2 and s["sh_size"]}
    d_end = dram
    i_end = iram
    for name, (addr, size) in sections.items():
        if not (dram <= addr < dram + dsize or iram <= addr < iram + isize):
            continue
        pattern = rf"^{re.escape(name)}\s+0x0*{addr:x}\s+0x0*{size:x}\b"
        if not re.search(pattern, link_map, re.M):
            raise ValueError(f"ELF/map mismatch for {name}")
        if name.startswith(".iram0."):
            i_end = max(i_end, addr + size)
        elif name in {".dram0.data", ".dram0.bss", ".noinit", ".dram0.heap_start"}:
            d_end = max(d_end, addr + size)
        elif name != ".dram0.dummy":
            raise ValueError(f"Unclassified internal section {name}")
    shared = chip != "esp32"
    if shared and (dsize != isize or sections[".dram0.data"][0] - dram < i_end - iram):
        raise ValueError("Overlapping shared IRAM/DRAM")
    if not (dram < d_end <= dram + dsize and iram < i_end <= iram + isize):
        raise ValueError("Internal RAM exceeds region")
    data, bss = sections[".dram0.data"][1], sections[".dram0.bss"][1]
    profile = dict(data=data, bss=bss, staticDRAM=data + bss,
                   iram=sections.get(".iram0.vectors", (0, 0))[1] + sections[".iram0.text"][1],
                   dramOrSharedFree=dram + dsize - d_end,
                   independentIramFree=None if shared else iram + isize - i_end)
    return profile, sections


def linked_members(link_map, sections):
    # Ignore LOAD-only and discarded inputs. GNU ld can merge overlapping
    # strings. List contributors rather than counting those bytes twice.
    body = link_map.split("Linker script and memory map", 1)[1].split("Cross Reference Table", 1)[0]
    members = defaultdict(set)
    section = None
    for line in body.splitlines():
        if line.startswith("."):
            section = line.split()[0]
        if section not in sections or ".a(" not in line:
            continue
        match = re.match(r"^\s+(?:\S+\s+)?0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+.*?([^/ ]+\.a)\(([^()]+)\)\s*$", line)
        if match and int(match[2], 16):
            addr, size = sections[section]
            if addr <= int(match[1], 16) < addr + size:
                members[match[3]].add(match[4])
    if not {"libnewlib.a", "libfreertos.a", "liblwip.a"} <= members.keys():
        raise ValueError("Missing linked SDK members in map")
    return {key: sorted(value) for key, value in members.items()}


def inspect_elf(directory, chip, tool, env=None):
    from elftools.elf.elffile import ELFFile

    path = directory / "firmware.elf"
    link_map = (directory / "firmware.map").read_text(encoding="utf-8", errors="replace").replace("\\", "/")
    machine = "EM_XTENSA" if chip in {"esp32", "esp32s3"} else "EM_RISCV"
    with path.open("rb") as stream:
        elf = ELFFile(stream)
        if elf["e_machine"] != machine or elf.elfclass != 32 or not elf.little_endian:
            raise ValueError(f"ELF target mismatch for {chip}")
        profile, sections = memory_layout(elf, link_map, chip)
        members = linked_members(link_map, sections)
        atomics = atomic_report(elf, path, chip, tool, env, link_map)
        link = {"sections": sections, "members": members, "atomics": atomics}
        if chip in {"esp32", "esp32s3"} and directory.name == "idf":
            link["ipcCreation"] = verify_ipc_creation(
                json.loads((directory / "compile_commands.json").read_text(encoding="utf-8")),
                json.loads((directory / "inputs.json").read_text(encoding="utf-8")),
                link_map, elf.get_section_by_name(".symtab").iter_symbols())
        elif IPC_CREATOR in link_map:
            raise ValueError("IPC creation redirect outside a hybrid dual-core build")
    return profile, link_map, link
